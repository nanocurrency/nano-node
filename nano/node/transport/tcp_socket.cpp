#include <nano/boost/asio/bind_executor.hpp>
#include <nano/boost/asio/read.hpp>
#include <nano/lib/enum_util.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/network_formatting.hpp>
#include <nano/node/node.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/transport/tcp_config.hpp>
#include <nano/node/transport/tcp_socket.hpp>
#include <nano/node/transport/transport.hpp>

#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <memory>
#include <utility>

nano::transport::tcp_socket::tcp_socket (nano::node & node_a, nano::transport::socket_endpoint endpoint_type_a) :
	node{ node_a },
	strand{ node_a.io_ctx.get_executor () },
	task{ strand },
	watchdog{ strand, node_a.config.tcp->checkup_interval, [this] (nano::transport::socket_deadline deadline) { on_deadline (deadline); } },
	raw_socket{ node_a.io_ctx },
	endpoint_type{ endpoint_type_a }
{
	start ();
}

nano::transport::tcp_socket::tcp_socket (nano::node & node_a, asio::ip::tcp::socket raw_socket_a, nano::endpoint const & remote_endpoint_a, nano::transport::socket_endpoint endpoint_type_a) :
	node{ node_a },
	strand{ node_a.io_ctx.get_executor () },
	task{ strand },
	watchdog{ strand, node_a.config.tcp->checkup_interval, [this] (nano::transport::socket_deadline deadline) { on_deadline (deadline); } },
	raw_socket{ std::move (raw_socket_a) },
	remote_endpoint{ remote_endpoint_a },
	endpoint_type{ endpoint_type_a },
	connected{ true }
{
	// Best effort, this side's endpoint does not depend on the peer still being there
	boost::system::error_code ec_ignored;
	local_endpoint = raw_socket.local_endpoint (ec_ignored);

	if (raw_socket.is_open ())
	{
		// A connection has to carry traffic in both directions from the start
		watchdog.set (socket_deadline::receive_silence, node.config.tcp->silent_timeout);
		watchdog.set (socket_deadline::send_silence, node.config.tcp->silent_timeout);
		start ();
	}
	else
	{
		// Handed over closed, so there is nothing to serve and nothing to watch
		node.stats.inc (nano::stat::type::tcp_socket, nano::stat::detail::already_closed);
		closed = true;
	}
}

nano::transport::tcp_socket::~tcp_socket ()
{
	close ();
}

void nano::transport::tcp_socket::close ()
{
	stop ();

	if (closed) // Avoid closing the socket multiple times
	{
		return;
	}

	// Node context must be running to gracefully stop async tasks
	debug_assert (!node.io_ctx.stopped ());
	// Ensure that we are not trying to await the task while running on the same thread / io_context
	debug_assert (!node.io_ctx.get_executor ().running_in_this_thread ());

	// Dispatch close raw socket to the strand, wait synchronously for the operation to complete
	auto fut = asio::dispatch (strand, asio::use_future ([this] () {
		close_impl ();
	}));
	fut.wait (); // Blocking call
}

void nano::transport::tcp_socket::async_close (std::function<void (boost::system::error_code const &)> callback)
{
	// Node context must be running to gracefully stop async tasks
	debug_assert (!node.io_ctx.stopped ());

	asio::dispatch (strand, [this, /* lifetime guard */ this_s = shared_from_this (), callback = std::move (callback)] () {
		auto const result = close_impl ();
		if (callback)
		{
			callback (result.error ()); // Empty once the socket is closed
		}
	});
}

auto nano::transport::tcp_socket::co_close () -> asio::awaitable<nano::io_result<void>>
{
	debug_assert (strand.running_in_this_thread ());

	co_return close_impl ();
}

auto nano::transport::tcp_socket::close_impl () -> nano::io_result<void>
{
	debug_assert (strand.running_in_this_thread ());

	if (closed.exchange (true)) // Avoid closing the socket multiple times
	{
		return nano::io_success (); // Already closed
	}

	// A closed socket has nothing left that could run out of time
	watchdog.cancel ();

	boost::system::error_code ec;
	raw_socket.shutdown (asio::ip::tcp::socket::shutdown_both, ec); // Best effort, ignore errors
	raw_socket.close (ec); // Best effort, ignore errors
	if (!ec)
	{
		node.stats.inc (nano::stat::type::tcp_socket, nano::stat::detail::close);
		node.logger.debug (nano::log::type::tcp_socket, "Closed socket: {}", remote_endpoint);

		return nano::io_success ();
	}
	else
	{
		node.stats.inc (nano::stat::type::tcp_socket, nano::stat::detail::close_error);
		node.logger.debug (nano::log::type::tcp_socket, "Closed socket, ungracefully: {} ({})", remote_endpoint, ec.message ());

		return ec;
	}
}

void nano::transport::tcp_socket::start ()
{
	release_assert (!task.joinable ());
	task = nano::async::task (strand, ongoing_checkup ());
}

void nano::transport::tcp_socket::stop ()
{
	if (task.running ())
	{
		task.cancel ();
		task.join ();
	}
}

auto nano::transport::tcp_socket::ongoing_checkup () -> asio::awaitable<void>
{
	debug_assert (strand.running_in_this_thread ());

	auto const ended = co_await nano::async::settle (watchdog.run ());
	debug_assert (strand.running_in_this_thread ());

	// A bug in one connection must not take the node down, so it only closes that connection
	if (ended.unexpected)
	{
		node.logger.error (nano::log::type::tcp_socket, "Checkup stopped by an unexpected exception: {} ({})", *ended.unexpected, remote_endpoint);
		debug_assert (false, "unexpected exception");
	}

	// Close the socket if checkup task is canceled for any reason
	close_impl ();
}

void nano::transport::tcp_socket::on_deadline (nano::transport::socket_deadline deadline)
{
	debug_assert (strand.running_in_this_thread ());

	node.stats.inc (nano::stat::type::tcp_socket, nano::stat::detail::timeout);
	node.stats.inc (nano::stat::type::tcp_socket_timeout, to_stat_detail (deadline));

	// A stalled or silent connection also counts as a drop
	switch (deadline)
	{
		case socket_deadline::receive:
		{
			node.stats.inc (nano::stat::type::tcp, nano::stat::detail::tcp_io_timeout_drop, nano::stat::dir::in);
		}
		break;
		case socket_deadline::send:
		{
			node.stats.inc (nano::stat::type::tcp, nano::stat::detail::tcp_io_timeout_drop, nano::stat::dir::out);
		}
		break;
		case socket_deadline::receive_silence:
		case socket_deadline::send_silence:
		{
			node.stats.inc (nano::stat::type::tcp, nano::stat::detail::tcp_silent_connection_drop, nano::stat::dir::in);
		}
		break;
		// A connect and a phase that ran out of time have no drop counter
		case socket_deadline::connect:
		case socket_deadline::phase:
			break;
	}

	node.logger.debug (nano::log::type::tcp_socket, "Timed out, closing socket: {} ({})", remote_endpoint, nano::enum_to_string (deadline));

	// Closing ends whatever the socket waits on
	timed_out = true;
	close_impl ();
}

auto nano::transport::tcp_socket::co_connect (nano::endpoint endpoint) -> asio::awaitable<nano::io_result<void>>
{
	debug_assert (strand.running_in_this_thread ());
	debug_assert (endpoint_type == socket_endpoint::client);

	// A closed socket stays closed, where a connect would open it again
	if (closed)
	{
		co_return asio::error::operation_aborted;
	}

	debug_assert (!raw_socket.is_open ());
	debug_assert (connect_in_progress.exchange (true) == false);

	// Until the peer answers, the endpoint asked for stands for it
	remote_endpoint = endpoint;

	node.stats.inc (nano::stat::type::tcp_socket, nano::stat::detail::connect_initiate);

	auto const reported = co_await watchdog.timed (socket_deadline::connect, node.config.tcp->connect_timeout, raw_socket.async_connect (endpoint, nano::async::use_result));
	debug_assert (connect_in_progress.exchange (false) == true);

	// What kept the socket from connecting, nothing once it is connected
	boost::system::error_code failure;
	nano::endpoint peer;
	if (closed && !timed_out)
	{
		// A close ends the connect of a socket closed meanwhile, whatever the connect itself reports: closing can make a pending connect look answered
		failure = asio::error::operation_aborted;
	}
	else if (!reported)
	{
		// The connect failed, or ran out of time
		failure = reported.error ();
	}
	else
	{
		// The peer is whoever answered, which need not be the endpoint asked for; one that is gone already cannot be named, and there is no connection with it
		peer = raw_socket.remote_endpoint (failure);
	}

	if (failure)
	{
		node.stats.inc (nano::stat::type::tcp, nano::stat::detail::tcp_connect_error);
		node.stats.inc (nano::stat::type::tcp_socket, nano::stat::detail::connect_error);
		node.stats.inc (nano::stat::type::tcp_socket_connect_ec, nano::to_stat_detail (failure));
		node.logger.debug (nano::log::type::tcp_socket, "Failed to connect to: {} ({})", endpoint, failure);

		error = true;
		close_impl ();

		co_return failure;
	}

	// Best effort, this side's endpoint does not depend on the peer still being there
	boost::system::error_code ec_ignored;
	local_endpoint = raw_socket.local_endpoint (ec_ignored);
	remote_endpoint = peer;

	connected = true; // Mark as connected

	// From here on the connection has to carry traffic in both directions
	watchdog.set (socket_deadline::receive_silence, node.config.tcp->silent_timeout);
	watchdog.set (socket_deadline::send_silence, node.config.tcp->silent_timeout);

	node.stats.inc (nano::stat::type::tcp, nano::stat::detail::tcp_connect_success);
	node.stats.inc (nano::stat::type::tcp_socket, nano::stat::detail::connect_success);
	node.logger.debug (nano::log::type::tcp_socket, "Successfully connected to: {} from local: {}",
	remote_endpoint, local_endpoint);

	co_return nano::io_success ();
}

void nano::transport::tcp_socket::async_connect (nano::endpoint endpoint, std::function<void (boost::system::error_code const &)> callback)
{
	spawn_for_callback (co_connect (endpoint), std::move (callback));
}

void nano::transport::tcp_socket::spawn_for_callback (asio::awaitable<nano::io_result<void>> operation, std::function<void (boost::system::error_code const &)> callback)
{
	debug_assert (callback);
	// The callback runs on the strand, and settle lets no exception reach it
	asio::co_spawn (strand, nano::async::settle (std::move (operation)), [callback, /* lifetime guard */ this_s = shared_from_this ()] (std::exception_ptr const &, nano::async::settled<void> const & ended) {
		// A bug in one connection must not take the node down, so it only closes that connection
		if (ended.unexpected)
		{
			this_s->node.logger.error (nano::log::type::tcp_socket, "Operation stopped by an unexpected exception: {} ({})", *ended.unexpected, this_s->remote_endpoint);
			debug_assert (false, "unexpected exception");
			this_s->close_impl ();
		}
		callback (ended.result.error ()); // Empty on success
	});
}

boost::system::error_code nano::transport::tcp_socket::blocking_connect (nano::endpoint endpoint)
{
	auto fut = asio::co_spawn (strand, co_connect (endpoint), asio::use_future);
	fut.wait (); // Blocking call
	auto const result = fut.get ();
	return result.error (); // Empty on success
}

auto nano::transport::tcp_socket::co_read (nano::shared_buffer buffer, size_t target_size) -> asio::awaitable<nano::io_result<void>>
{
	debug_assert (strand.running_in_this_thread ());
	debug_assert (read_in_progress.exchange (true) == false);
	release_assert (target_size <= buffer->size (), "read buffer size mismatch");

	auto const size_read = co_await watchdog.timed (socket_deadline::receive, node.config.tcp->io_timeout, asio::async_read (raw_socket, asio::buffer (buffer->data (), target_size), nano::async::use_result));
	debug_assert (read_in_progress.exchange (false) == true);

	if (!size_read)
	{
		node.stats.inc (nano::stat::type::tcp, nano::stat::detail::tcp_read_error);
		node.stats.inc (nano::stat::type::tcp_socket_read_ec, nano::to_stat_detail (size_read.error ()));
		node.logger.debug (nano::log::type::tcp_socket, "Error reading from: {} ({})", remote_endpoint, size_read.error ());

		error = true;
		close_impl ();

		co_return size_read.error ();
	}

	// Callers take the whole buffer as read, so a completed read must have filled it
	release_assert (*size_read == target_size, "read completed without filling the buffer");

	// Data arrived, so the silence starts over
	watchdog.set (socket_deadline::receive_silence, node.config.tcp->silent_timeout);
	node.stats.add (nano::stat::type::traffic_tcp, nano::stat::detail::all, nano::stat::dir::in, *size_read);

	co_return nano::io_success ();
}

void nano::transport::tcp_socket::async_read (nano::shared_buffer buffer, size_t size, std::function<void (boost::system::error_code const &)> callback)
{
	spawn_for_callback (co_read (buffer, size), std::move (callback));
}

boost::system::error_code nano::transport::tcp_socket::blocking_read (nano::shared_buffer buffer, size_t size)
{
	auto fut = asio::co_spawn (strand, co_read (buffer, size), asio::use_future);
	fut.wait (); // Blocking call
	auto const result = fut.get ();
	return result.error (); // Empty on success
}

auto nano::transport::tcp_socket::co_write (nano::shared_buffer buffer, size_t target_size) -> asio::awaitable<nano::io_result<void>>
{
	debug_assert (strand.running_in_this_thread ());
	debug_assert (write_in_progress.exchange (true) == false);
	release_assert (target_size <= buffer->size (), "write buffer size mismatch");

	auto const size_written = co_await watchdog.timed (socket_deadline::send, node.config.tcp->io_timeout, asio::async_write (raw_socket, asio::buffer (buffer->data (), target_size), nano::async::use_result));
	debug_assert (write_in_progress.exchange (false) == true);

	if (!size_written)
	{
		node.stats.inc (nano::stat::type::tcp, nano::stat::detail::tcp_write_error);
		node.stats.inc (nano::stat::type::tcp_socket_write_ec, nano::to_stat_detail (size_written.error ()));
		node.logger.debug (nano::log::type::tcp_socket, "Error writing to: {} ({})", remote_endpoint, size_written.error ());

		error = true;
		close_impl ();

		co_return size_written.error ();
	}

	debug_assert (*size_written == target_size);

	// Data went out, so the silence starts over
	watchdog.set (socket_deadline::send_silence, node.config.tcp->silent_timeout);
	node.stats.add (nano::stat::type::traffic_tcp, nano::stat::detail::all, nano::stat::dir::out, *size_written);

	co_return nano::io_success ();
}

void nano::transport::tcp_socket::async_write (nano::shared_buffer buffer, std::function<void (boost::system::error_code const &)> callback)
{
	spawn_for_callback (co_write (buffer, buffer->size ()), std::move (callback));
}

boost::system::error_code nano::transport::tcp_socket::blocking_write (nano::shared_buffer buffer, size_t size)
{
	auto fut = asio::co_spawn (strand, co_write (buffer, size), asio::use_future);
	fut.wait (); // Blocking call
	auto const result = fut.get ();
	return result.error (); // Empty on success
}

nano::endpoint nano::transport::tcp_socket::get_remote_endpoint () const
{
	// Using cached value to avoid calling tcp_socket.remote_endpoint() which may be invalid (throw) after closing the socket
	return remote_endpoint;
}

nano::endpoint nano::transport::tcp_socket::get_local_endpoint () const
{
	// Using cached value to avoid calling tcp_socket.local_endpoint() which may be invalid (throw) after closing the socket
	return local_endpoint;
}

nano::transport::socket_endpoint nano::transport::tcp_socket::get_endpoint_type () const
{
	return endpoint_type;
}

nano::async::strand & nano::transport::tcp_socket::get_strand ()
{
	return strand;
}

bool nano::transport::tcp_socket::alive () const
{
	return !closed;
}

bool nano::transport::tcp_socket::has_connected () const
{
	return connected;
}

bool nano::transport::tcp_socket::has_timed_out () const
{
	return timed_out;
}

void nano::transport::tcp_socket::operator() (nano::object_stream & obs) const
{
	obs.write ("remote_endpoint", remote_endpoint);
	obs.write ("local_endpoint", local_endpoint);
	obs.write ("type", type_m.load ());
	obs.write ("endpoint_type", endpoint_type);
}

/*
 *
 */

nano::stat::detail nano::transport::to_stat_detail (nano::transport::socket_deadline deadline)
{
	switch (deadline)
	{
		case socket_deadline::connect:
			return nano::stat::detail::timeout_connect;
		case socket_deadline::phase:
			return nano::stat::detail::timeout_phase;
		case socket_deadline::receive:
			return nano::stat::detail::timeout_receive;
		case socket_deadline::send:
			return nano::stat::detail::timeout_send;
		case socket_deadline::receive_silence:
		case socket_deadline::send_silence:
			return nano::stat::detail::timeout_silence;
	}
	debug_assert (false);
	return nano::stat::detail::timeout;
}
