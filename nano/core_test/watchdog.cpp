#include <nano/lib/async_watchdog.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/thread_runner.hpp>
#include <nano/test_common/shared_values.hpp>

#include <gtest/gtest.h>

#include <boost/asio.hpp>
#include <boost/scope/defer.hpp>

#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <thread>
#include <tuple>

using namespace std::chrono_literals;

namespace
{
enum class kind
{
	first,
	second,
};

class test_context
{
public:
	std::shared_ptr<asio::io_context> io_ctx{ std::make_shared<asio::io_context> () };
	nano::logger logger;
	nano::thread_runner runner{ io_ctx, logger, 1 };
	nano::async::strand strand{ io_ctx->get_executor () };
};

// What an operation of a watched object waits on, the way a read waits on its socket: `release` ends the wait from any thread
using shared_gate_timer = std::shared_ptr<asio::steady_timer>;

shared_gate_timer make_gate (nano::async::strand & strand)
{
	return std::make_shared<asio::steady_timer> (strand, asio::steady_timer::time_point::max ());
}

void release (nano::async::strand & strand, shared_gate_timer const & gate)
{
	asio::post (strand, [gate] () {
		gate->cancel ();
	});
}

// An operation that waits until its gate is released and succeeds then
asio::awaitable<nano::io_result<void>> wait_released (shared_gate_timer gate)
{
	std::ignore = co_await gate->async_wait (nano::async::use_result);
	co_return nano::io_success ();
}

// Starts an operation of the watched object under a deadline of `deadline`, and runs `then` on the strand right behind the start, before any tick can come
std::shared_future<nano::io_result<void>> start_operation (nano::async::strand & strand, nano::async::watchdog<kind> & watchdog, shared_gate_timer const & gate, kind deadline, std::chrono::milliseconds timeout, std::function<void ()> then = nullptr)
{
	auto const ended = std::make_shared<std::promise<nano::io_result<void>>> ();
	asio::post (strand, [&strand, &watchdog, gate, deadline, timeout, ended, then] () {
		asio::co_spawn (strand, watchdog.timed (deadline, timeout, wait_released (gate)), [ended] (std::exception_ptr const & exception, nano::io_result<void> result) {
			if (exception)
			{
				// An operation that threw did not return a result, so whoever waits for one gets the exception
				ended->set_exception (exception);
			}
			else
			{
				ended->set_value (result);
			}
		});
		if (then)
		{
			then ();
		}
	});
	return ended->get_future ().share ();
}
}

/*
 * An operation that outlasts its deadline is ended: the watchdog tells the object which deadline passed, the object ends what the operation waits on, and the operation reports timed_out.
 * That happens no earlier than the timeout, and the object is told once
 */
TEST (watchdog, passed_deadline_ends_operation)
{
	test_context ctx;
	auto const gate = make_gate (ctx.strand);
	nano::test::shared_counter reports;
	nano::test::shared_result<kind> reported;

	// An object that ends its wait when it is told of a passed deadline
	auto const end_wait = [gate, reports, reported] (kind passed) {
		reports.inc ();
		reported.set (passed);
		gate->cancel ();
	};
	nano::async::watchdog<kind> watchdog{ ctx.strand, 50ms, end_wait };
	nano::async::task watching{ ctx.strand, watchdog.run () };

	// An operation that would wait forever starts under a deadline of 200 ms
	auto const started = std::chrono::steady_clock::now ();
	auto const operation = start_operation (ctx.strand, watchdog, gate, kind::first, 200ms);
	// However the test goes, the operation and the watch end before the watchdog is gone
	boost::scope::defer_guard const cleanup{ [&] () {
		release (ctx.strand, gate);
		operation.wait ();
		watching.cancel ();
		watching.join ();
	} };

	// It ends with timed_out, after its whole timeout
	ASSERT_EQ (std::future_status::ready, operation.wait_for (5s));
	auto const elapsed = std::chrono::steady_clock::now () - started;
	auto const result = operation.get ();
	ASSERT_TRUE (result.has_error ());
	ASSERT_EQ (asio::error::timed_out, result.error ());
	ASSERT_GE (elapsed, 200ms);

	// The object heard of that deadline, and only once
	ASSERT_EQ (1, reports.value ());
	auto const [passed] = reported.get ();
	ASSERT_EQ (kind::first, passed);
}

/*
 * An operation that ends within its deadline returns its own result, and its deadline goes with it: nothing is reported later
 */
TEST (watchdog, operation_in_time_keeps_result)
{
	test_context ctx;
	auto const gate = make_gate (ctx.strand);
	nano::test::shared_counter reports;

	// An object that counts the deadlines it is told of
	auto const count_report = [reports] (kind) {
		reports.inc ();
	};
	nano::async::watchdog<kind> watchdog{ ctx.strand, 50ms, count_report };
	nano::async::task watching{ ctx.strand, watchdog.run () };

	// An operation starts under a deadline of 200 ms, and what it waits for comes at once
	auto const come_at_once = [gate] () {
		gate->cancel ();
	};
	auto const operation = start_operation (ctx.strand, watchdog, gate, kind::first, 200ms, come_at_once);
	// However the test goes, the operation and the watch end before the watchdog is gone
	boost::scope::defer_guard const cleanup{ [&] () {
		release (ctx.strand, gate);
		operation.wait ();
		watching.cancel ();
		watching.join ();
	} };

	// It succeeds
	ASSERT_EQ (std::future_status::ready, operation.wait_for (5s));
	auto const result = operation.get ();
	ASSERT_TRUE (result.has_value ());

	// Well past the timeout nothing has been reported, the deadline ended with the operation
	std::this_thread::sleep_for (500ms);
	ASSERT_EQ (0, reports.value ());
}

/*
 * A deadline that is not tied to an operation, set before the watchdog starts, is reported once its timeout has gone by
 */
TEST (watchdog, set_deadline_is_reported)
{
	test_context ctx;
	auto const reported = std::make_shared<std::promise<kind>> ();
	auto passed = reported->get_future ();

	// A deadline of 100 ms from the start
	auto const report = [reported] (kind passed) {
		reported->set_value (passed);
	};
	nano::async::watchdog<kind> watchdog{ ctx.strand, 50ms, report };
	watchdog.set (kind::second, 100ms);
	auto const started = std::chrono::steady_clock::now ();
	nano::async::task watching{ ctx.strand, watchdog.run () };
	// However the test goes, the watch ends before the watchdog is gone
	boost::scope::defer_guard const cleanup{ [&] () {
		watching.cancel ();
		watching.join ();
	} };

	// The object hears of it, after the whole timeout
	ASSERT_EQ (std::future_status::ready, passed.wait_for (5s));
	auto const elapsed = std::chrono::steady_clock::now () - started;
	ASSERT_EQ (kind::second, passed.get ());
	ASSERT_GE (elapsed, 100ms);
}

/*
 * Cancelling a watchdog ends its watch: nothing is reported afterwards, and an operation whose deadline would have passed runs to its own end
 */
TEST (watchdog, cancel_ends_watch)
{
	test_context ctx;
	auto const gate = make_gate (ctx.strand);
	nano::test::shared_counter reports;

	// An object that counts the deadlines it is told of
	auto const count_report = [reports] (kind) {
		reports.inc ();
	};
	nano::async::watchdog<kind> watchdog{ ctx.strand, 50ms, count_report };
	nano::async::task watching{ ctx.strand, watchdog.run () };

	// An operation starts under a deadline of 200 ms, and the watchdog is cancelled right away
	auto const cancel_at_once = [&watchdog] () {
		watchdog.cancel ();
	};
	auto const operation = start_operation (ctx.strand, watchdog, gate, kind::first, 200ms, cancel_at_once);
	// However the test goes, the operation and the watch end before the watchdog is gone
	boost::scope::defer_guard const cleanup{ [&] () {
		release (ctx.strand, gate);
		operation.wait ();
		watching.cancel ();
		watching.join ();
	} };

	// The watch is over, so no deadline can be reported any more, and the operation still waits
	ASSERT_EQ (std::future_status::ready, watching.get_future ().wait_for (5s));
	ASSERT_EQ (0, reports.value ());
	ASSERT_EQ (std::future_status::timeout, operation.wait_for (0ms));

	// It ends with its own result once what it waits for comes
	release (ctx.strand, gate);
	ASSERT_EQ (std::future_status::ready, operation.wait_for (5s));
	auto const result = operation.get ();
	ASSERT_TRUE (result.has_value ());
}

/*
 * With an interval of zero the watchdog never ticks, so no deadline is ever found, and its watch lasts until its task is cancelled instead of ending at once
 */
TEST (watchdog, zero_interval_never_ticks)
{
	test_context ctx;
	nano::test::shared_counter reports;

	// A deadline of a millisecond on a watchdog without an interval
	auto const count_report = [reports] (kind) {
		reports.inc ();
	};
	nano::async::watchdog<kind> watchdog{ ctx.strand, 0ms, count_report };
	watchdog.set (kind::first, 1ms);
	nano::async::task watching{ ctx.strand, watchdog.run () };
	// However the test goes, the watch ends before the watchdog is gone
	boost::scope::defer_guard const cleanup{ [&] () {
		watching.cancel ();
		watching.join ();
	} };

	// Long after the timeout nothing has been reported, and the watch is still on
	std::this_thread::sleep_for (300ms);
	ASSERT_EQ (0, reports.value ());
	ASSERT_TRUE (watching.running ());
}

/*
 * A watch without an interval ends when the watchdog is cancelled, although it never ticks and so never wakes by itself
 */
TEST (watchdog, cancel_ends_watch_without_interval)
{
	test_context ctx;

	// A watch without an interval is on
	nano::async::watchdog<kind> watchdog{ ctx.strand, 0ms };
	nano::async::task watching{ ctx.strand, watchdog.run () };
	// However the test goes, the watch ends before the watchdog is gone
	boost::scope::defer_guard const cleanup{ [&] () {
		watching.cancel ();
		watching.join ();
	} };

	// Cancelling the watchdog from its strand ends it
	asio::post (ctx.strand, [&watchdog] () {
		watchdog.cancel ();
	});
	ASSERT_EQ (std::future_status::ready, watching.get_future ().wait_for (5s));
}

/*
 * A watchdog that was cancelled before its watch starts never watches: the watch ends at once instead of waiting for its first tick
 */
TEST (watchdog, cancel_before_watch)
{
	test_context ctx;

	// A watchdog whose first tick is an hour away is cancelled on its strand, and only then does its watch start
	nano::async::watchdog<kind> watchdog{ ctx.strand, 1h };
	asio::post (ctx.strand, [&watchdog] () {
		watchdog.cancel ();
	});
	nano::async::task watching{ ctx.strand, watchdog.run () };
	// However the test goes, the watch ends before the watchdog is gone
	boost::scope::defer_guard const cleanup{ [&] () {
		watching.cancel ();
		watching.join ();
	} };

	// The watch is over
	ASSERT_EQ (std::future_status::ready, watching.get_future ().wait_for (5s));
}
