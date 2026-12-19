#include <nano/lib/asio/accept_loop.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/thread_runner.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <vector>

using namespace std::chrono_literals;

namespace
{
// An io_context that one thread runs, with the strand an accept loop runs on
class test_context
{
public:
	std::shared_ptr<asio::io_context> io_ctx{ std::make_shared<asio::io_context> () };
	nano::logger logger;
	nano::thread_runner runner{ io_ctx, logger, /* num_threads */ 1 };
	nano::async::strand strand{ io_ctx->get_executor () };
};

// An endpoint on the loopback address that the system picks a free port for
asio::ip::tcp::endpoint loopback_any_port ()
{
	return { asio::ip::address_v6::loopback (), 0 };
}

// Records what an accept loop hands over, on the loop's strand: the counts can be read while the loop runs, the rest once its task has ended
class recording_handler final
{
public:
	void on_accept (nano::async::tcp_accept_loop::socket_type socket)
	{
		boost::system::error_code ec;
		remotes.push_back (socket.remote_endpoint (ec));
		++accepted;
		if (after_accept)
		{
			after_accept ();
		}
	}

	void on_accept_error (boost::system::error_code const & ec)
	{
		errors.push_back (ec);
		error_timestamps.push_back (std::chrono::steady_clock::now ());
		++failed;
	}

	std::atomic<std::size_t> accepted{ 0 };
	std::atomic<std::size_t> failed{ 0 };
	std::vector<asio::ip::tcp::endpoint> remotes; // Remote endpoint of each connection handed over
	std::vector<boost::system::error_code> errors; // Error of each failed accept
	std::vector<std::chrono::steady_clock::time_point> error_timestamps; // When each failure was reported
	std::function<void ()> after_accept; // Runs after each connection handed over
};
}

/*
 * The loop hands each connection it accepts to its handler and goes on accepting
 */
TEST (accept_loop, hands_over_connections)
{
	nano::test::system system;
	test_context ctx;
	asio::ip::tcp::acceptor acceptor{ ctx.strand, loopback_any_port () };
	auto const endpoint = acceptor.local_endpoint ();

	// A loop with the default settings that records what it hands over
	recording_handler handler;
	nano::async::tcp_accept_loop loop{ ctx.strand, acceptor };
	nano::async::task task{ ctx.strand, loop.run (handler) };

	// Two clients connect, the second once the first has been handed over
	asio::io_context client_ctx;
	asio::ip::tcp::socket first{ client_ctx };
	first.connect (endpoint);
	ASSERT_TIMELY_EQ (5s, 1, handler.accepted.load ());
	asio::ip::tcp::socket second{ client_ctx };
	second.connect (endpoint);
	ASSERT_TIMELY_EQ (5s, 2, handler.accepted.load ());

	// The cancellation ends the loop, which returns rather than throwing it, before the test reads what the loop wrote
	task.cancel ();
	ASSERT_TIMELY (5s, task.ready ());
	ASSERT_NO_THROW (task.get_future ().get ());

	// Each connection handed over is the server's end of one of the clients, and no accept failed
	ASSERT_EQ (2, handler.remotes.size ());
	ASSERT_EQ (first.local_endpoint (), handler.remotes[0]);
	ASSERT_EQ (second.local_endpoint (), handler.remotes[1]);
	ASSERT_EQ (0, handler.failed.load ());
}

/*
 * Cancelling the loop while it waits for a connection ends it, and the cancelled accept is not reported as a failure
 * Otherwise every shutdown would count and log an accept error
 */
TEST (accept_loop, cancel_during_accept)
{
	nano::test::system system;
	test_context ctx;
	asio::ip::tcp::acceptor acceptor{ ctx.strand, loopback_any_port () };

	// A loop that records the failures it reports
	recording_handler handler;
	nano::async::tcp_accept_loop loop{ ctx.strand, acceptor };
	nano::async::task task{ ctx.strand, loop.run (handler) };

	// No client connects, so the loop keeps waiting
	ASSERT_NEVER (100ms, task.ready ());

	// The cancellation ends the wait and the loop, which returns rather than throwing it, without a failure for it
	task.cancel ();
	ASSERT_TIMELY (5s, task.ready ());
	ASSERT_NO_THROW (task.get_future ().get ());
	ASSERT_EQ (0, handler.failed.load ());
}

/*
 * After a failed accept the loop waits for the retry delay before it accepts again
 * An error such as running out of file descriptors fails every accept while it lasts, so retrying at once would spin on it
 */
TEST (accept_loop, error_delays_retry)
{
	nano::test::system system;
	test_context ctx;

	// An acceptor that never listened, so that every accept fails at once
	asio::ip::tcp::acceptor acceptor{ ctx.strand };

	// A loop with a retry delay other than the default that records each failure and when it came
	recording_handler handler;
	nano::async::tcp_accept_loop loop{ ctx.strand, acceptor, { .retry_delay = 250ms } };
	nano::async::task task{ ctx.strand, loop.run (handler) };

	// The loop accepts again after its first failure
	ASSERT_TIMELY (5s, handler.failed.load () >= 2);

	// The cancellation ends the loop, which returns rather than throwing it, before the test reads what the loop wrote
	task.cancel ();
	ASSERT_TIMELY (5s, task.ready ());
	ASSERT_NO_THROW (task.get_future ().get ());

	// Every failure is the accept on a socket that does not exist, and each came at least the retry delay after the one before
	for (auto const & ec : handler.errors)
	{
		ASSERT_EQ (asio::error::bad_descriptor, ec);
	}
	for (std::size_t i = 1; i < handler.error_timestamps.size (); ++i)
	{
		ASSERT_GE (handler.error_timestamps[i] - handler.error_timestamps[i - 1], 250ms);
	}
}

/*
 * Cancelling the loop while it waits after a failed accept ends the wait at once
 */
TEST (accept_loop, cancel_during_retry)
{
	nano::test::system system;
	test_context ctx;

	// An acceptor that never listened, so that the first accept fails at once
	asio::ip::tcp::acceptor acceptor{ ctx.strand };

	// A retry delay long enough that only the cancellation can end the wait while the test runs
	recording_handler handler;
	nano::async::tcp_accept_loop loop{ ctx.strand, acceptor, { .retry_delay = 60s } };
	nano::async::task task{ ctx.strand, loop.run (handler) };

	// The first accept fails, so the loop waits before the next
	ASSERT_TIMELY_EQ (5s, 1, handler.failed.load ());

	// The loop is still waiting well past what a short delay would last
	ASSERT_ALWAYS_EQ (500ms, 1, handler.failed.load ());
	ASSERT_FALSE (task.ready ());

	// The cancellation ends the wait and the loop, which returns rather than throwing it, without another accept
	task.cancel ();
	ASSERT_TIMELY (5s, task.ready ());
	ASSERT_NO_THROW (task.get_future ().get ());
	ASSERT_EQ (1, handler.failed.load ());
}

/*
 * A cancellation that reaches the loop between two accepts ends it before the next one
 * The cancellation only ends the wait in progress when it arrives, so an accept started after it would wait for a connection forever
 */
TEST (accept_loop, cancel_between_accepts)
{
	nano::test::system system;
	test_context ctx;
	asio::ip::tcp::acceptor acceptor{ ctx.strand, loopback_any_port () };
	auto const endpoint = acceptor.local_endpoint ();

	// The handler cancels the loop's own task, so the cancellation arrives on the strand while the loop waits for nothing
	recording_handler handler;
	nano::async::task task{ ctx.strand };
	handler.after_accept = [&task] () {
		task.cancel ();
	};
	nano::async::tcp_accept_loop loop{ ctx.strand, acceptor };
	task = nano::async::task (ctx.strand, loop.run (handler));

	// Passing through the strand makes the assigned task visible to the handler, which runs there
	asio::post (ctx.strand, asio::use_future).get ();

	// One client connects
	asio::io_context client_ctx;
	asio::ip::tcp::socket client{ client_ctx };
	client.connect (endpoint);

	// The loop ends once it has handed that connection over, without waiting for another, and returns rather than throwing the cancellation
	ASSERT_TIMELY (5s, task.ready ());
	ASSERT_NO_THROW (task.get_future ().get ());
	ASSERT_EQ (1, handler.accepted.load ());
}

/*
 * The loop has its acceptor report a connection its peer aborted before it was accepted, instead of leaving asio to retry that accept on its own
 * On Windows that retry misses a cancellation arriving meanwhile, which would leave the loop waiting for another connection
 */
TEST (accept_loop, enables_connection_aborted)
{
	nano::test::system system;
	test_context ctx;
	asio::ip::tcp::acceptor acceptor{ ctx.strand, loopback_any_port () };

	// A new acceptor leaves aborted connections to asio
	asio::socket_base::enable_connection_aborted initial;
	acceptor.get_option (initial);
	ASSERT_FALSE (initial.value ());

	// A loop that waits for a connection
	recording_handler handler;
	nano::async::tcp_accept_loop loop{ ctx.strand, acceptor };
	nano::async::task task{ ctx.strand, loop.run (handler) };

	// The option as the loop left it, read on the strand after the loop's first step
	auto read = asio::post (ctx.strand, asio::use_future ([&acceptor] () {
		asio::socket_base::enable_connection_aborted option;
		acceptor.get_option (option);
		return option.value ();
	}));
	auto const enabled = read.get ();

	// The cancellation ends the loop, which returns rather than throwing it
	task.cancel ();
	ASSERT_TIMELY (5s, task.ready ());
	ASSERT_NO_THROW (task.get_future ().get ());

	// The loop had the acceptor report aborted connections
	ASSERT_TRUE (enabled);
}

/*
 * An accept that failed because its peer aborted the connection is told apart from a failure of the acceptor, after which the loop reports the error and waits
 */
TEST (accept_loop, aborted_by_peer)
{
	// The errors that stand for a connection its peer aborted before it was accepted
	ASSERT_TRUE (nano::async::aborted_by_peer (asio::error::connection_aborted));
	ASSERT_TRUE (nano::async::aborted_by_peer (boost::system::errc::make_error_code (boost::system::errc::protocol_error)));

	// Failures of the acceptor, and the cancellation, are not among them
	ASSERT_FALSE (nano::async::aborted_by_peer (asio::error::no_descriptors));
	ASSERT_FALSE (nano::async::aborted_by_peer (asio::error::bad_descriptor));
	ASSERT_FALSE (nano::async::aborted_by_peer (asio::error::operation_aborted));
}
