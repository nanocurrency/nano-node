#pragma once

#include <nano/lib/asio.hpp>
#include <nano/lib/async.hpp>
#include <nano/lib/async_watchdog.hpp>
#include <nano/lib/network_types.hpp>
#include <nano/node/fwd.hpp>
#include <nano/node/transport/common.hpp>
#include <nano/node/transport/fwd.hpp>

#include <atomic>
#include <chrono>
#include <memory>

namespace nano::transport
{
// What each time limit of a socket bounds; the socket closes when one of them runs out
enum class socket_deadline
{
	connect, // The connect of a socket that starts out unconnected
	phase, // A stretch of reads and writes run under `tcp_socket::with_deadline`
	receive, // The read in progress
	send, // The write in progress
	receive_silence, // The time since data last arrived
	send_silence, // The time since data was last sent
};

class tcp_socket final : public std::enable_shared_from_this<tcp_socket>
{
public:
	/** Construct a new (unconnected) socket */
	explicit tcp_socket (nano::node &, nano::transport::socket_endpoint = socket_endpoint::client);

	/** Construct from an existing (connected) socket and its remote endpoint, which cannot be read from the socket once the peer is gone */
	tcp_socket (nano::node &, asio::ip::tcp::socket, nano::endpoint const & remote_endpoint, nano::transport::socket_endpoint = socket_endpoint::server);

	~tcp_socket ();

	void close ();
	// Closes the socket without waiting, the callback runs once it is closed; safe to call from io context
	void async_close (std::function<void (boost::system::error_code const &)> callback = nullptr);

	nano::endpoint get_remote_endpoint () const;
	nano::endpoint get_local_endpoint () const;
	nano::transport::socket_endpoint get_endpoint_type () const;

	// The strand the socket's operations run on, which its server and channel run on as well
	nano::async::strand & get_strand ();

	bool alive () const;

	bool has_connected () const;
	bool has_timed_out () const;

public:
	// Connects an unconnected socket to the endpoint within the connect timeout; a socket closed before or during the connect fails with operation_aborted; runs on the socket's strand
	asio::awaitable<nano::io_result<void>> co_connect (nano::endpoint endpoint);
	// Reads `size` bytes into the buffer, failing unless all of them arrive; runs on the socket's strand
	asio::awaitable<nano::io_result<void>> co_read (nano::shared_buffer, size_t size);
	// Writes `size` bytes from the buffer, failing unless all of them are sent; runs on the socket's strand
	asio::awaitable<nano::io_result<void>> co_write (nano::shared_buffer, size_t size);
	// Runs a stretch of reads and writes with a time limit of its own: when it runs out the socket closes and the stretch ends with timed_out; runs on the socket's strand
	template <typename Value>
	asio::awaitable<nano::io_result<Value>> with_deadline (std::chrono::seconds timeout, asio::awaitable<nano::io_result<Value>> phase);
	// Closes the socket, failing only with the error of the close itself; runs on the socket's strand
	asio::awaitable<nano::io_result<void>> co_close ();

	// Adapters for callback style code, an empty error code reports success
	void async_connect (nano::endpoint endpoint, std::function<void (boost::system::error_code const &)> callback);
	void async_read (nano::shared_buffer, size_t size, std::function<void (boost::system::error_code const &)> callback = nullptr);
	void async_write (nano::shared_buffer, std::function<void (boost::system::error_code const &)> callback = nullptr);

	// Adapters for sync style code, an empty error code reports success
	boost::system::error_code blocking_connect (nano::endpoint endpoint);
	boost::system::error_code blocking_read (nano::shared_buffer, size_t size);
	boost::system::error_code blocking_write (nano::shared_buffer, size_t size);

private:
	// Runs an operation for the callback adapters, closing the socket if it throws
	void spawn_for_callback (asio::awaitable<nano::io_result<void>>, std::function<void (boost::system::error_code const &)> callback);

public: // TODO: Remove these
	nano::transport::socket_type type () const
	{
		return type_m;
	};
	void type_set (nano::transport::socket_type type)
	{
		type_m = type;
	}

private:
	void start ();
	void stop ();

	// Closes the socket on its strand, failing only with the error of the close itself
	nano::io_result<void> close_impl ();

	// Runs the watchdog, and closes the socket however that ends, an exception included
	asio::awaitable<void> ongoing_checkup ();
	// Closes the socket for a time limit that ran out, and counts it
	void on_deadline (nano::transport::socket_deadline);

private:
	nano::node & node;

	nano::async::strand strand;
	nano::async::task task;
	nano::async::watchdog<nano::transport::socket_deadline> watchdog; // The socket's time limits, checked every `tcp_config::checkup_interval`
	asio::ip::tcp::socket raw_socket;

	nano::endpoint remote_endpoint;
	nano::endpoint local_endpoint;
	nano::transport::socket_endpoint const endpoint_type;

	std::atomic<bool> connected{ false };
	std::atomic<bool> closed{ false };
	std::atomic<bool> error{ false };
	std::atomic<bool> timed_out{ false };

	// Guard against conflicting concurrent async operations
	std::atomic<bool> connect_in_progress{ false };
	std::atomic<bool> read_in_progress{ false };
	std::atomic<bool> write_in_progress{ false };

	std::atomic<nano::transport::socket_type> type_m{ nano::transport::socket_type::undefined };

public: // Logging
	void operator() (nano::object_stream &) const;
};

// The stat a time limit that ran out is counted under
nano::stat::detail to_stat_detail (nano::transport::socket_deadline);
}

template <typename Value>
auto nano::transport::tcp_socket::with_deadline (std::chrono::seconds timeout, asio::awaitable<nano::io_result<Value>> phase) -> asio::awaitable<nano::io_result<Value>>
{
	return watchdog.timed (nano::transport::socket_deadline::phase, timeout, std::move (phase));
}
