#include <nano/lib/config.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/thread_runner.hpp>
#include <nano/messages/messages.hpp>
#include <nano/node/network.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/transport/tcp_listener.hpp>
#include <nano/node/transport/tcp_socket.hpp>
#include <nano/node/transport/transport.hpp>
#include <nano/test_common/network.hpp>
#include <nano/test_common/peer.hpp>
#include <nano/test_common/shared_values.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <boost/scope/defer.hpp>

#include <future>
#include <memory>
#include <thread>
#include <tuple>
#include <vector>

using namespace std::chrono_literals;

/*
 * A connection that carries no traffic is closed once the silence timeout passes, and counted as a silent drop rather than an I/O timeout.
 * The test peer is not a node socket, so the node's side of the connection is the only socket counted
 */
TEST (socket_timeout, silence)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	// The pending handshake read must not time out first
	config.tcp->io_timeout = std::chrono::seconds::max ();
	config.tcp->silent_timeout = 2s;
	auto & node = *system.add_node (config);

	// Keep the node's socket for the connection about to be accepted
	std::promise<std::shared_ptr<nano::transport::tcp_socket>> accepted;
	node.tcp_listener.connection_accepted.add ([&accepted] (auto const & socket, auto const & server) {
		accepted.set_value (socket);
	});

	// A peer connects and stays silent
	nano::test::peer peer{ node };
	auto future = accepted.get_future ();
	ASSERT_EQ (std::future_status::ready, future.wait_for (5s));
	auto const socket = future.get ();

	// The node closes its side for the silence, not for a stalled read
	ASSERT_TIMELY (10s, !socket->alive ());
	ASSERT_TRUE (socket->has_timed_out ());
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp_socket_timeout, nano::stat::detail::timeout_silence));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp, nano::stat::detail::tcp_silent_connection_drop, nano::stat::dir::in));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::tcp, nano::stat::detail::tcp_io_timeout_drop, nano::stat::dir::in));
}

/*
 * A connect that gets no answer within the connect timeout fails with timed_out, and the socket is closed and counted as a connect timeout.
 * It needs an endpoint that leaves connects unanswered, so it is skipped where the network turns them down instead
 */
TEST (socket_timeout, connect)
{
	auto const unanswered = nano::test::unanswered_endpoint ();
	if (!unanswered.has_value ())
	{
		GTEST_SKIP () << "The network turns down a connect that should stay unanswered";
	}

	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.tcp->connect_timeout = 1s;
	auto & node = *system.add_node (config);

	// A socket starts a connect that nothing answers
	auto const socket = std::make_shared<nano::transport::tcp_socket> (node);
	// Ends a connect that is still pending when a check below fails, so it does not outlive the node
	boost::scope::defer_guard const close_socket{ [socket] () {
		socket->close ();
	} };
	nano::test::shared_result<boost::system::error_code> result;
	socket->async_connect (unanswered.value (), [result] (boost::system::error_code const & ec) {
		result.set (ec);
	});

	// The connect ran out of time, which closed the socket and ended it with timed_out
	ASSERT_TIMELY (10s, result.is_set ());
	auto const [ec] = result.get ();
	ASSERT_EQ (boost::asio::error::timed_out, ec);
	ASSERT_FALSE (socket->alive ());
	ASSERT_TRUE (socket->has_timed_out ());
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp_socket_timeout, nano::stat::detail::timeout_connect));
}

/*
 * A read that gets no data within the I/O timeout fails, and the socket is closed and counted as an inbound I/O timeout
 */
TEST (socket_timeout, read)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	node.config.tcp->io_timeout = 2s;

	// A listener that holds the connection and never sends
	nano::test::peer_listener listener{ node };
	auto const socket = std::make_shared<nano::transport::tcp_socket> (node);
	ASSERT_FALSE (socket->blocking_connect (listener.endpoint ()));

	// The read waits until the timeout closes the socket
	ASSERT_TRUE (socket->blocking_read (std::make_shared<std::vector<uint8_t>> (1), 1));
	ASSERT_TRUE (socket->has_timed_out ());
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp, nano::stat::detail::tcp_read_error));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp_socket_timeout, nano::stat::detail::timeout_receive));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp, nano::stat::detail::tcp_io_timeout_drop, nano::stat::dir::in));
}

/*
 * A write that cannot complete within the I/O timeout, because the peer reads nothing and the buffers on both sides are full, fails,
 * and the socket is closed and counted as an outbound I/O timeout
 */
TEST (socket_timeout, write)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	node.config.tcp->io_timeout = 2s;

	// A listener that holds the connection and never reads from it
	nano::test::peer_listener listener{ node };
	auto const socket = std::make_shared<nano::transport::tcp_socket> (node);
	ASSERT_FALSE (socket->blocking_connect (listener.endpoint ()));

	// Writes succeed until the buffers fill, then one stalls until the timeout closes the socket
	auto const buffer = std::make_shared<std::vector<uint8_t>> (128 * 1024);
	boost::system::error_code ec;
	for (auto i = 0; i < 1024 && !ec; ++i)
	{
		ec = socket->blocking_write (buffer, buffer->size ());
	}

	ASSERT_TRUE (ec);
	ASSERT_TRUE (socket->has_timed_out ());
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp, nano::stat::detail::tcp_write_error));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp_socket_timeout, nano::stat::detail::timeout_send));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp, nano::stat::detail::tcp_io_timeout_drop, nano::stat::dir::out));
}

/*
 * The I/O timeout applies to each read on its own: after a read that received data, the next one still times out when no more data comes
 */
TEST (socket_timeout, read_after_receive)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	node.config.tcp->io_timeout = 2s;

	// A peer that sends one byte and then nothing
	nano::test::peer_listener listener{ node };
	auto const socket = std::make_shared<nano::transport::tcp_socket> (node);
	ASSERT_FALSE (socket->blocking_connect (listener.endpoint ()));
	auto const peer = listener.accept ();
	ASSERT_NE (nullptr, peer);
	std::vector<uint8_t> const byte (1);
	ASSERT_TRUE (peer->send_bytes (byte));

	// The first read gets the byte, the second waits until the timeout closes the socket
	auto const buffer = std::make_shared<std::vector<uint8_t>> (1);
	ASSERT_FALSE (socket->blocking_read (buffer, 1));
	ASSERT_TRUE (socket->blocking_read (buffer, 1));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp, nano::stat::detail::tcp_read_error));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp, nano::stat::detail::tcp_io_timeout_drop, nano::stat::dir::in));
}

/*
 * The I/O timeout applies to each write on its own: after a write that went through, a later one still times out once the buffers are full
 */
TEST (socket_timeout, write_after_send)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	node.config.tcp->io_timeout = 2s;

	// A listener that holds the connection and never reads from it
	nano::test::peer_listener listener{ node };
	auto const socket = std::make_shared<nano::transport::tcp_socket> (node);
	ASSERT_FALSE (socket->blocking_connect (listener.endpoint ()));

	// The first write goes through, later ones fill the buffers until one stalls and the timeout closes the socket
	ASSERT_FALSE (socket->blocking_write (std::make_shared<std::vector<uint8_t>> (1), 1));
	auto const buffer = std::make_shared<std::vector<uint8_t>> (128 * 1024);
	boost::system::error_code ec;
	for (auto i = 0; i < 1024 && !ec; ++i)
	{
		ec = socket->blocking_write (buffer, buffer->size ());
	}

	ASSERT_TRUE (ec);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp, nano::stat::detail::tcp_write_error));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp, nano::stat::detail::tcp_io_timeout_drop, nano::stat::dir::out));
}

/*
 * A socket that connected by itself is closed for silence like one the node accepted, once the silence timeout passes without traffic
 */
TEST (socket_timeout, silence_after_connect)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	node.config.tcp->silent_timeout = 1s;

	// A socket connected to a listener that holds the connection, with nothing sent either way
	nano::test::peer_listener listener{ node };
	auto const socket = std::make_shared<nano::transport::tcp_socket> (node);
	ASSERT_FALSE (socket->blocking_connect (listener.endpoint ()));

	// It is closed for the silence
	ASSERT_TIMELY (10s, !socket->alive ());
	ASSERT_TRUE (socket->has_timed_out ());
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp_socket_timeout, nano::stat::detail::timeout_silence));
}

/*
 * Traffic postpones the silence timeout: a connection that keeps receiving and sending stays open for longer than the timeout.
 * The timeout is ten times the pause between two exchanges, so that a test thread that is late for one of them does not let it run out
 */
TEST (socket_timeout, traffic_postpones_silence)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	node.config.tcp->silent_timeout = 2s;

	// A socket connected to a peer that it can exchange bytes with
	nano::test::peer_listener listener{ node };
	auto const socket = std::make_shared<nano::transport::tcp_socket> (node);
	ASSERT_FALSE (socket->blocking_connect (listener.endpoint ()));
	auto const peer = listener.accept ();
	ASSERT_NE (nullptr, peer);

	// Five times a second a byte arrives and a keepalive goes out, for well over the timeout and the checkups it takes to notice it
	// The pause is slept and not polled, so that scaled test deadlines do not stretch it past the timeout
	std::vector<uint8_t> const byte (1);
	auto const buffer = std::make_shared<std::vector<uint8_t>> (1);
	auto const keepalive = nano::messages::keepalive{ nano::dev::network_params.network }.to_bytes ();
	for (auto i = 0; i < 22; ++i)
	{
		ASSERT_TRUE (peer->send_bytes (byte));
		ASSERT_FALSE (socket->blocking_read (buffer, 1));
		ASSERT_FALSE (socket->blocking_write (keepalive, keepalive->size ()));
		std::this_thread::sleep_for (200ms);
		ASSERT_TRUE (socket->alive ());
	}

	// Nothing timed out
	ASSERT_FALSE (socket->has_timed_out ());
	ASSERT_EQ (0, node.stats.count (nano::stat::type::tcp_socket, nano::stat::detail::timeout));
}

/*
 * Silence counts for each direction on its own: a connection that keeps receiving but sends nothing is closed once the silence timeout passes
 */
TEST (socket_timeout, silence_one_way)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	node.config.tcp->silent_timeout = 1s;

	// A socket connected to a peer that can send to it
	nano::test::peer_listener listener{ node };
	auto const socket = std::make_shared<nano::transport::tcp_socket> (node);
	ASSERT_FALSE (socket->blocking_connect (listener.endpoint ()));
	auto const peer = listener.accept ();
	ASSERT_NE (nullptr, peer);

	// Five times a second a byte arrives and is read, and nothing ever goes out, until the socket is closed for it
	std::vector<uint8_t> const byte (1);
	auto const buffer = std::make_shared<std::vector<uint8_t>> (1);
	auto received = 0;
	// Neither call is checked, the socket may be closed at any point of the loop
	for (auto i = 0; i < 50 && socket->alive (); ++i)
	{
		std::ignore = peer->send_bytes (byte);
		auto const read = socket->blocking_read (buffer, 1);
		received += read ? 0 : 1;
		std::this_thread::sleep_for (200ms);
	}

	// Bytes kept arriving up to the end, so it is not the silence coming in that ran out
	ASSERT_GE (received, 2);

	// The traffic coming in did not keep the connection, which timed out for the silence going out
	ASSERT_FALSE (socket->alive ());
	ASSERT_TRUE (socket->has_timed_out ());
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp_socket_timeout, nano::stat::detail::timeout_silence));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::tcp, nano::stat::detail::tcp_io_timeout_drop, nano::stat::dir::in));
}

/*
 * A socket that was closed is not timed out afterwards: its time limits end with it
 */
TEST (socket_timeout, none_after_close)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	node.config.tcp->silent_timeout = 1s;

	// A connected socket that carries no traffic, so its silence timeout is running
	nano::test::peer_listener listener{ node };
	auto const socket = std::make_shared<nano::transport::tcp_socket> (node);
	ASSERT_FALSE (socket->blocking_connect (listener.endpoint ()));

	// It is closed from the io context right away
	nano::test::shared_result<boost::system::error_code> closed;
	socket->async_close ([closed] (boost::system::error_code const & ec) {
		closed.set (ec);
	});
	ASSERT_TIMELY (5s, closed.is_set ());
	ASSERT_FALSE (socket->alive ());

	// Well past the timeout and the checkups it takes to notice it, no timeout was counted
	ASSERT_ALWAYS_EQ (3s, 0, node.stats.count (nano::stat::type::tcp_socket, nano::stat::detail::timeout));
	ASSERT_FALSE (socket->has_timed_out ());

	// The blocking close waits for the strand, so the test holds the last reference when the socket goes
	socket->close ();
}

/*
 * With a checkup interval of zero a socket never checks its timeouts: it stays open through a silence that would otherwise close it
 */
TEST (socket_timeout, none_without_checkups)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.tcp->checkup_interval = 0s;
	config.tcp->silent_timeout = 1s;
	auto & node = *system.add_node (config);

	// A connected socket that carries no traffic
	nano::test::peer_listener listener{ node };
	auto const socket = std::make_shared<nano::transport::tcp_socket> (node);
	ASSERT_FALSE (socket->blocking_connect (listener.endpoint ()));

	// Well past the silence timeout it is still open, and no timeout was counted
	ASSERT_ALWAYS (3s, socket->alive ());
	ASSERT_EQ (0, node.stats.count (nano::stat::type::tcp_socket, nano::stat::detail::timeout));
}

/*
 * async_close closes the socket without waiting and runs its callback once the socket is closed, with no error.
 * Closing it again reports the same, since the socket stays closed
 */
TEST (socket, async_close)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// A socket connected to a listener that holds the connection
	nano::test::peer_listener listener{ node };
	auto const socket = std::make_shared<nano::transport::tcp_socket> (node);
	ASSERT_FALSE (socket->blocking_connect (listener.endpoint ()));

	// The callback hears the close once the socket is closed
	nano::test::shared_result<boost::system::error_code, bool> closed;
	socket->async_close ([closed, socket] (boost::system::error_code const & ec) {
		closed.set (ec, socket->alive ());
	});
	ASSERT_TIMELY (5s, closed.is_set ());
	auto const [ec, alive] = closed.get ();
	ASSERT_FALSE (ec);
	ASSERT_FALSE (alive);

	// A second close finds it closed and reports the same
	nano::test::shared_result<boost::system::error_code> again;
	socket->async_close ([again] (boost::system::error_code const & ec) {
		again.set (ec);
	});
	ASSERT_TIMELY (5s, again.is_set ());
	auto const [second] = again.get ();
	ASSERT_FALSE (second);

	// The blocking close waits for the strand and the socket's watchdog, so the test holds the last reference when the socket goes
	socket->close ();
}

/*
 * A socket made from a raw socket that is not open counts as closed from the start, and is counted as handed over closed
 */
TEST (socket, handed_over_closed)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// A raw socket that was never opened
	boost::asio::ip::tcp::socket raw_socket{ node.io_ctx };
	nano::endpoint const remote{ boost::asio::ip::address_v6::loopback (), 1234 };
	auto const socket = std::make_shared<nano::transport::tcp_socket> (node, std::move (raw_socket), remote);

	// Nothing is left to serve
	ASSERT_FALSE (socket->alive ());
	ASSERT_FALSE (socket->has_timed_out ());
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp_socket, nano::stat::detail::already_closed));

	// Closing it is harmless
	socket->close ();
}

/*
 * A socket that connects by itself knows both ends of its connection, and names the endpoint it connected to as its peer
 */
TEST (socket, connect)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// A listener that takes the connection
	nano::test::peer_listener listener{ node };
	auto const socket = std::make_shared<nano::transport::tcp_socket> (node);
	ASSERT_FALSE (socket->has_connected ());
	ASSERT_FALSE (socket->blocking_connect (listener.endpoint ()));

	// The socket is connected, with the listener as its peer
	ASSERT_TRUE (socket->has_connected ());
	ASSERT_TRUE (socket->alive ());
	ASSERT_EQ (listener.endpoint (), socket->get_remote_endpoint ());
	ASSERT_NE (0, socket->get_local_endpoint ().port ());
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp_socket, nano::stat::detail::connect_success));
}

/*
 * A closed socket does not connect: the connect fails at once and leaves the socket closed
 */
TEST (socket, connect_after_close)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// A listener that would take the connection, and a socket that was closed before it connected
	nano::test::peer_listener listener{ node };
	auto const socket = std::make_shared<nano::transport::tcp_socket> (node);
	socket->close ();
	ASSERT_FALSE (socket->alive ());

	// The connect is refused before anything is opened for it
	ASSERT_EQ (boost::asio::error::operation_aborted, socket->blocking_connect (listener.endpoint ()));
	ASSERT_FALSE (socket->alive ());
	ASSERT_FALSE (socket->has_connected ());
	ASSERT_EQ (0, node.stats.count (nano::stat::type::tcp_socket, nano::stat::detail::connect_error));
}

/*
 * The peer of a connected socket is whoever answered its connect, which need not be the endpoint the socket was asked to connect to:
 * a connect to the unspecified address reaches this machine, and the socket then names the loopback address that answered
 */
TEST (socket, connect_names_answering_peer)
{
	if (nano::is_windows_build ())
	{
		GTEST_SKIP () << "Windows does not connect to the unspecified address";
	}

	nano::test::system system;
	auto & node = *system.add_node ();

	// A listener on the loopback address is reached through the unspecified address
	nano::test::peer_listener listener{ node };
	nano::endpoint const unspecified{ boost::asio::ip::address_v6::any (), listener.endpoint ().port () };
	auto const socket = std::make_shared<nano::transport::tcp_socket> (node);
	ASSERT_FALSE (socket->blocking_connect (unspecified));

	// The socket names the listener that answered
	ASSERT_EQ (listener.endpoint (), socket->get_remote_endpoint ());
}
