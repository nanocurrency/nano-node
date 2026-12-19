#pragma once

#include <nano/lib/async.hpp>

#include <chrono>
#include <utility>

namespace nano::async
{
// Settings of an accept loop
struct accept_loop_params
{
	std::chrono::milliseconds retry_delay{ 100 }; // Wait after a failed accept before the loop accepts again
};

// A handler an accept loop calls by name with each connection it accepts and each accept that failed
template <typename Handler, typename Socket>
concept accept_loop_handler = requires (Handler & handler, Socket socket, boost::system::error_code const & ec) {
	handler.on_accept (std::move (socket));
	handler.on_accept_error (ec);
};

/*
 * Accepts connections on an acceptor and hands each one to a handler, until the coroutine running the loop is cancelled
 * A failed accept goes to the handler too, and the loop waits for the retry delay before it accepts again
 * The loop turns the acceptor's enable_connection_aborted option on, and accepts again at once after a connection its peer aborted, without reporting it
 * The owner runs the loop in a `nano::async::task` on the strand the acceptor uses, the handler is called on that strand, and the strand, the acceptor and the handler outlive the loop
 */
template <typename Protocol>
class accept_loop final
{
public:
	using protocol_type = Protocol;
	using acceptor_type = asio::basic_socket_acceptor<Protocol>;
	// The protocol's socket on the io_context's own executor rather than the loop's strand, so that its owner can give it a strand of its own
	using socket_type = typename Protocol::socket::template rebind_executor<asio::io_context::executor_type>::other;

public:
	accept_loop (nano::async::strand &, acceptor_type &, accept_loop_params = {});

	// Accepts connections and hands them to the handler until the coroutine is cancelled
	template <typename Handler>
	asio::awaitable<void> run (Handler &)
		requires accept_loop_handler<Handler, socket_type>;

private:
	nano::async::strand & strand;
	acceptor_type & acceptor;
	accept_loop_params const params;
};

// The accept loop for TCP connections
using tcp_accept_loop = accept_loop<asio::ip::tcp>;

// Whether an accept failed only because its peer aborted the connection before it was accepted, which leaves the acceptor as it was
bool aborted_by_peer (boost::system::error_code const &);
}

/*
 * accept_loop
 */

template <typename Protocol>
nano::async::accept_loop<Protocol>::accept_loop (nano::async::strand & strand_a, acceptor_type & acceptor_a, accept_loop_params params_a) :
	strand{ strand_a },
	acceptor{ acceptor_a },
	params{ params_a }
{
}

template <typename Protocol>
template <typename Handler>
asio::awaitable<void> nano::async::accept_loop<Protocol>::run (Handler & handler)
	requires accept_loop_handler<Handler, socket_type>
{
	debug_assert (strand.running_in_this_thread ());

	// Have aborted accepts reported here: on Windows asio restarts them itself, and a cancellation that arrives during the restart is lost
	boost::system::error_code ec_ignore;
	acceptor.set_option (asio::socket_base::enable_connection_aborted (true), ec_ignore);

	// A cancellation only ends the wait in progress when it arrives, and an accept started after it would wait for a connection forever
	while (!co_await nano::async::cancelled ())
	{
		// The connection goes on the io_context's own executor, so that its owner can give it a strand of its own
		auto accepted = co_await acceptor.async_accept (strand.get_inner_executor (), nano::async::use_result);
		debug_assert (strand.running_in_this_thread ());

		if (accepted)
		{
			handler.on_accept (std::move (accepted.value ()));
		}
		else if (accepted.error () == asio::error::operation_aborted)
		{
			break; // Cancelled
		}
		else if (aborted_by_peer (accepted.error ()))
		{
			continue; // The acceptor is fine, so the next accept starts at once
		}
		else
		{
			handler.on_accept_error (accepted.error ());

			// An error such as running out of file descriptors fails every accept while it lasts, so the next one waits rather than spin on it
			auto const slept = co_await nano::async::sleep_for (params.retry_delay);
			if (!slept)
			{
				break; // Cancelled
			}
		}
	}
}
