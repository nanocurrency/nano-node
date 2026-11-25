#include <nano/boost/asio/ip/address_v6.hpp>
#include <nano/lib/errors.hpp>
#include <nano/messages/node_id_handshake.hpp>
#include <nano/node/network.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/transport/tcp_listener.hpp>
#include <nano/node/transport/tcp_socket.hpp>
#include <nano/node/transport/transport.hpp>
#include <nano/test_common/peer.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <boost/asio/error.hpp>
#include <boost/system/system_error.hpp>

#include <chrono>
#include <deque>
#include <memory>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;

/*
 * At the inbound connection cap a further peer is left waiting instead of being refused, and it is accepted once one of the connections closes.
 * The inbound count never exceeds the cap
 */
TEST (tcp_listener, max_connections)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.tcp->max_inbound_connections = 2;
	auto & node = *system.add_node (config);

	// Two peers take both slots, a third connects at the TCP level but is not accepted
	std::deque<nano::test::peer> peers;
	for (int i = 0; i < 3; ++i)
	{
		peers.emplace_back (node);
	}
	ASSERT_TIMELY_EQ (5s, 2, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_success, nano::stat::dir::in));
	ASSERT_ALWAYS_EQ (500ms, 2, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_success, nano::stat::dir::in));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_rejected, nano::stat::dir::in));
	ASSERT_TRUE (peers.back ().alive ());

	// Closing the first peer frees its slot once the listener purges the dead connection, and the third one gets in
	peers.front ().close ();
	ASSERT_TIMELY_EQ (5s, 3, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_success, nano::stat::dir::in));
	ASSERT_EQ (2, node.tcp_listener.connection_count (nano::transport::connection_type::inbound));
}

/*
 * One peer more than the per IP limit allows is refused: the listener counts the refusal and closes the connection, while the others stay accepted
 */
TEST (tcp_listener, max_connections_per_ip)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.network->max_peers_per_ip = 3;
	auto & node = *system.add_node (config);

	// Every peer connects from the loopback address, the last one past the limit
	std::deque<nano::test::peer> peers;
	for (int i = 0; i < 4; ++i)
	{
		peers.emplace_back (node);
	}
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::tcp_listener_rejected, nano::stat::detail::max_per_ip, nano::stat::dir::in));
	ASSERT_EQ (3, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_success, nano::stat::dir::in));

	// The refused peer finds its connection closed
	ASSERT_TIMELY (5s, !peers.back ().alive ());
	ASSERT_EQ (3, node.tcp_listener.connection_count (nano::transport::connection_type::inbound));
}

/*
 * One peer more than the per subnetwork limit allows is refused and its connection closed. The per IP limit is off,
 * since every peer connects from the same address and so also from the same subnetwork
 */
TEST (tcp_listener, max_connections_per_subnetwork)
{
	nano::test::system system;
	nano::node_flags flags;
	flags.disable_max_peers_per_ip = true;
	nano::node_config config = system.default_config ();
	config.network->max_peers_per_subnetwork = 3;
	auto & node = *system.add_node (config, flags);

	// The last peer is past the subnetwork limit
	std::deque<nano::test::peer> peers;
	for (int i = 0; i < 4; ++i)
	{
		peers.emplace_back (node);
	}
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::tcp_listener_rejected, nano::stat::detail::max_per_subnetwork, nano::stat::dir::in));
	ASSERT_EQ (3, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_success, nano::stat::dir::in));

	// The refused peer finds its connection closed
	ASSERT_TIMELY (5s, !peers.back ().alive ());
	ASSERT_EQ (3, node.tcp_listener.connection_count (nano::transport::connection_type::inbound));
}

/*
 * With the per IP limit disabled by its flag, peers past the configured limit are all accepted
 */
TEST (tcp_listener, max_connections_per_ip_disabled)
{
	nano::test::system system;
	nano::node_flags flags;
	flags.disable_max_peers_per_ip = true;
	nano::node_config config = system.default_config ();
	config.network->max_peers_per_ip = 3;
	auto & node = *system.add_node (config, flags);

	// One more peer than the limit would allow, all accepted
	std::deque<nano::test::peer> peers;
	for (int i = 0; i < 4; ++i)
	{
		peers.emplace_back (node);
	}
	ASSERT_TIMELY_EQ (5s, 4, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_success, nano::stat::dir::in));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::tcp_listener_rejected, nano::stat::detail::max_per_ip, nano::stat::dir::in));
}

/*
 * A peer that connects and never starts the handshake is disconnected at the handshake timeout, which is counted
 */
TEST (tcp_listener, handshake_timeout)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.tcp->handshake_timeout = 2s;
	auto & node = *system.add_node (config);

	// A peer that connects and sends nothing
	nano::test::peer peer{ node };
	ASSERT_TIMELY_EQ (5s, 1, node.tcp_listener.connection_count ());

	// The listener closes the connection for the timeout
	ASSERT_TIMELY (10s, !peer.alive ());
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::handshake_timeout));
	ASSERT_TIMELY_EQ (5s, 0, node.tcp_listener.connection_count ());
}

/*
 * A peer that sends a handshake query but never answers the node's own query is disconnected at the handshake timeout, which is counted
 */
TEST (tcp_listener, handshake_timeout_after_query)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.tcp->handshake_timeout = 2s;
	auto & node = *system.add_node (config);

	// A peer that opens the handshake and goes quiet once the node has answered
	nano::test::peer peer{ node };
	ASSERT_TRUE (peer.send (nano::test::handshake_v3 ().query ()));
	ASSERT_TIMELY_EQ (5s, 1, peer.received<nano::messages::node_id_handshake> ().size ());
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp_server, nano::stat::detail::node_id_handshake, nano::stat::dir::in));

	// The node waits for a response that never comes, until the timeout closes the connection
	ASSERT_TIMELY (10s, !peer.alive ());
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::handshake_timeout));
	ASSERT_TIMELY_EQ (5s, 0, node.tcp_listener.connection_count ());
}

/*
 * A connect whose handshake makes a channel reports success to its callback with an empty error code, and not before the channel is there
 */
TEST (tcp_listener, connect_callback_reports_success)
{
	nano::test::system system;
	// Neither node reaches out on its own, so the only connection is the one made below
	nano::node_flags node_flags;
	node_flags.disable_reachout = true;
	auto node = system.add_node (node_flags);
	auto const peer = system.make_disconnected_node (system.default_config (), node_flags);
	auto const target = peer->tcp_listener.endpoint ();

	// The callback receives the outcome once the handshake is over
	nano::test::shared_result<std::error_code> result;
	node->tcp_listener.connect (target.address (), target.port (), [result] (nano::tcp_endpoint const &, std::error_code ec) {
		result.set (ec);
	});
	ASSERT_TIMELY (5s, result.is_set ());

	// Success carries no error, and the channel it stands for exists
	auto const [ec] = result.get ();
	ASSERT_FALSE (ec);
	ASSERT_NE (nullptr, node->network.find_node_id (peer->get_node_id ()));
}

/*
 * A connect to a port nothing listens on reports the network error that ended it, outside the category of refusals by this node
 */
TEST (tcp_listener, connect_callback_reports_failure)
{
	nano::test::system system{ 1 };
	auto node = system.nodes[0];

	// Reserve then immediately release a loopback port so nothing is listening on it
	boost::asio::ip::tcp::endpoint dead_endpoint;
	{
		boost::asio::io_context io_ctx;
		boost::asio::ip::tcp::acceptor acceptor{ io_ctx, boost::asio::ip::tcp::endpoint{ boost::asio::ip::address_v6::loopback (), 0 } };
		dead_endpoint = acceptor.local_endpoint ();
	}

	// The attempt starts and its callback receives the failure
	nano::test::shared_result<std::error_code> result;
	node->tcp_listener.connect (dead_endpoint.address (), dead_endpoint.port (), [result] (nano::tcp_endpoint const &, std::error_code ec) {
		result.set (ec);
	});
	ASSERT_TIMELY (5s, result.is_set ());

	// The error comes from the connect itself, not from a refusal by this node
	auto const [ec] = result.get ();
	ASSERT_TRUE (ec);
	ASSERT_NE (nano::error_network_category (), ec.category ());
	ASSERT_FALSE (ec.message ().empty ());
}

/*
 * Outbound connections do not consume the inbound connection budget: with as many of them open as the inbound cap, inbound peers up to the cap are still accepted
 */
TEST (tcp_listener, max_connections_excludes_outbound)
{
	nano::test::system system;

	nano::node_flags node_flags;
	// All connections share the loopback address
	node_flags.disable_max_peers_per_ip = true;
	node_flags.disable_max_peers_per_subnetwork = true;
	nano::node_config node_config = system.default_config ();
	node_config.tcp->max_inbound_connections = 2;
	auto node = system.add_node (node_config, node_flags);

	// A listening peer nobody accepts from, the kernel completes the handshakes and keeps the outbound connections open
	nano::test::peer_listener listener{ *node };
	auto const target = listener.endpoint ();

	// Open as many outbound connections as the inbound limit; the peer never handshakes, so the listener's own count tells when they are up
	for (auto idx = 0; idx < 2; ++idx)
	{
		node->tcp_listener.connect (target.address (), target.port ());
	}
	ASSERT_TIMELY_EQ (5s, 2, node->tcp_listener.connection_count (nano::transport::connection_type::outbound));

	// Inbound connections up to the limit are still accepted
	std::deque<nano::test::peer> peers;
	for (auto idx = 0; idx < 2; ++idx)
	{
		peers.emplace_back (*node);
	}
	ASSERT_TIMELY_EQ (5s, node->tcp_listener.connection_count (nano::transport::connection_type::inbound), 2);
}

/*
 * A closed inbound connection keeps counting toward the per IP limit for the reconnect cooldown: a client that connects, disconnects and comes back inside the window is refused, and admitted again once the window has passed
 */
TEST (tcp_listener, reconnect_cooldown_inbound)
{
	nano::test::system system;

	// One connection per IP, and a closed one keeps its slot for a few seconds
	nano::node_config node_config = system.default_config ();
	node_config.network->max_peers_per_ip = 1;
	node_config.tcp->reconnect_cooldown = 3s;
	auto node = system.add_node (node_config);

	// Opens a client connection to the node, which the node either accepts or refuses
	auto connect = [&node] () {
		return std::make_unique<nano::test::peer> (*node);
	};

	// The first client takes the only slot
	auto client1 = connect ();
	ASSERT_TIMELY_EQ (5s, 1, node->stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_success));

	// Closing it evicts the connection but keeps the slot occupied
	client1->close ();
	ASSERT_TIMELY_EQ (5s, 1, node->stats.count (nano::stat::type::tcp_listener, nano::stat::detail::erase_dead));
	ASSERT_EQ (0, node->tcp_listener.connection_count ());

	// A client arriving inside the cooldown is refused as one too many for the IP
	auto client2 = connect ();
	ASSERT_TIMELY_EQ (5s, 1, node->stats.count (nano::stat::type::tcp_listener_rejected, nano::stat::detail::max_per_ip));
	ASSERT_EQ (1, node->stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_success));

	// Connects a fresh client and waits for the node's verdict on it, true when it was accepted
	std::deque<std::unique_ptr<nano::test::peer>> clients;
	auto try_connect = [&] () {
		auto const accepted_before = node->stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_success);
		auto const rejected_before = node->stats.count (nano::stat::type::tcp_listener_rejected, nano::stat::detail::max_per_ip);
		clients.push_back (connect ());
		while (node->stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_success) == accepted_before && node->stats.count (nano::stat::type::tcp_listener_rejected, nano::stat::detail::max_per_ip) == rejected_before)
		{
			if (system.poll ())
			{
				return false; // Deadline passed, the loop below reports it
			}
		}
		return node->stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_success) > accepted_before;
	};

	// Fresh clients keep trying until the cooldown has expired and one of them is accepted
	system.deadline_set (10s);
	while (!try_connect ())
	{
		ASSERT_NO_ERROR (system.poll (100ms));
	}
	ASSERT_EQ (2, node->stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_success));
}

/*
 * The cooldown applies to connections this node opens as well: after it closes its own outbound connection, a connect to the same address inside the window is refused before any socket is opened, its callback naming the per IP limit, and goes through again once the window has passed
 */
TEST (tcp_listener, reconnect_cooldown_outbound)
{
	nano::test::system system;

	// One connection per IP, and a closed one keeps its slot for a few seconds
	nano::node_config node_config = system.default_config ();
	node_config.network->max_peers_per_ip = 1;
	node_config.tcp->reconnect_cooldown = 3s;
	auto node = system.add_node (node_config);

	// A listening peer nobody accepts from, so no handshake or reachout adds connections of its own
	nano::test::peer_listener listener{ *node };
	auto const target = listener.endpoint ();

	// The first attempt takes the only slot; the peer never handshakes, so the listener's own count tells when the connection is up
	node->tcp_listener.connect (target.address (), target.port ());
	ASSERT_TIMELY_EQ (5s, 1, node->tcp_listener.connection_count (nano::transport::connection_type::outbound));

	// Closing the connection evicts it but keeps the slot occupied
	auto sockets = node->tcp_listener.all_sockets ();
	ASSERT_EQ (1, sockets.size ());
	sockets.front ()->close ();
	ASSERT_TIMELY_EQ (5s, 1, node->stats.count (nano::stat::type::tcp_listener, nano::stat::detail::erase_dead));
	ASSERT_EQ (0, node->tcp_listener.connection_count ());

	// An attempt inside the cooldown is refused before any socket is opened, and its callback says why
	nano::test::shared_result<std::error_code> refused;
	node->tcp_listener.connect (target.address (), target.port (), [refused] (nano::tcp_endpoint const &, std::error_code ec) {
		refused.set (ec);
	});
	ASSERT_TIMELY (5s, refused.is_set ());
	auto const [refused_ec] = refused.get ();
	ASSERT_EQ (nano::error_network::max_connections_per_ip, refused_ec);
	ASSERT_EQ (1, node->stats.count (nano::stat::type::tcp_listener_rejected, nano::stat::detail::max_per_ip, nano::stat::dir::out));
	ASSERT_EQ (0, node->tcp_listener.attempt_count ());

	// Starts a connect and waits for the listener's verdict on it, true when the connection went through
	auto try_connect = [&] () {
		auto const connected_before = node->stats.count (nano::stat::type::tcp_listener, nano::stat::detail::connect_success, nano::stat::dir::out);
		auto const rejected_before = node->stats.count (nano::stat::type::tcp_listener_rejected, nano::stat::detail::max_per_ip, nano::stat::dir::out);
		node->tcp_listener.connect (target.address (), target.port ());
		while (node->stats.count (nano::stat::type::tcp_listener, nano::stat::detail::connect_success, nano::stat::dir::out) == connected_before && node->stats.count (nano::stat::type::tcp_listener_rejected, nano::stat::detail::max_per_ip, nano::stat::dir::out) == rejected_before)
		{
			if (system.poll ())
			{
				return false; // Deadline passed, the loop below reports it
			}
		}
		return node->stats.count (nano::stat::type::tcp_listener, nano::stat::detail::connect_success, nano::stat::dir::out) > connected_before;
	};

	// Fresh attempts keep trying until the cooldown has expired and one of them goes through
	system.deadline_set (10s);
	while (!try_connect ())
	{
		ASSERT_NO_ERROR (system.poll (100ms));
	}
	ASSERT_EQ (2, node->stats.count (nano::stat::type::tcp_listener, nano::stat::detail::connect_success, nano::stat::dir::out));
}

/*
 * A connect whose handshake ends without a channel reports the reason to its callback: a node that connects to its own listener learns that the peer has its own id
 */
TEST (tcp_listener, connect_callback_reports_own_node_id)
{
	nano::test::system system{ 1 };
	auto node = system.nodes[0];
	auto const target = node->tcp_listener.endpoint ();

	// The TCP connection to the node's own listener goes through, the handshake over it cannot
	nano::test::shared_result<std::error_code> result;
	node->tcp_listener.connect (target.address (), target.port (), [result] (nano::tcp_endpoint const &, std::error_code ec) {
		result.set (ec);
	});
	ASSERT_TIMELY (5s, result.is_set ());

	// The callback names what ended the handshake, and no channel was made
	auto const [ec] = result.get ();
	ASSERT_EQ (nano::error_handshake::own_node_id, ec);
	ASSERT_EQ (1, node->stats.count (nano::stat::type::tcp_listener, nano::stat::detail::connect_success, nano::stat::dir::out));
	ASSERT_EQ (0, node->network.size ());
}

/*
 * A handshake the peer never answers is reported as timed out, once the handshake timeout has closed the connection
 */
TEST (tcp_listener, connect_callback_reports_handshake_timeout)
{
	nano::test::system system;
	// A handshake gets two seconds
	nano::node_config node_config = system.default_config ();
	node_config.tcp->handshake_timeout = 2s;
	auto node = system.add_node (node_config);

	// A listening peer nobody accepts from: the connection is made and the node's query stays unanswered
	nano::test::peer_listener listener{ *node };
	auto const target = listener.endpoint ();
	nano::test::shared_result<std::error_code> result;
	node->tcp_listener.connect (target.address (), target.port (), [result] (nano::tcp_endpoint const &, std::error_code ec) {
		result.set (ec);
	});

	// The listener gives up on the handshake and the callback names the timeout
	ASSERT_TIMELY (10s, result.is_set ());
	auto const [ec] = result.get ();
	ASSERT_EQ (std::errc::timed_out, ec);
	ASSERT_EQ (0, node->network.size ());
}

/*
 * A handshake message stamped for another network ends the handshake, and the callback says the peer is on a different network
 */
TEST (tcp_listener, connect_callback_reports_wrong_network)
{
	nano::test::system system;
	auto node = system.add_node ();
	nano::test::peer_listener listener{ *node };
	auto const target = listener.endpoint ();

	// The node connects out and the peer greets it with a query stamped for the live network
	nano::test::shared_result<std::error_code> result;
	node->tcp_listener.connect (target.address (), target.port (), [result] (nano::tcp_endpoint const &, std::error_code ec) {
		result.set (ec);
	});
	auto const peer = listener.accept ();
	ASSERT_NE (nullptr, peer);
	auto query = nano::test::handshake_v3 ().query ();
	query.header.network = nano::network_type::nano_live_network;
	ASSERT_NE (query.header.network, node->network_params.network.current_network);
	ASSERT_TRUE (peer->send (query));

	// The callback names the reason
	ASSERT_TIMELY (5s, result.is_set ());
	auto const [ec] = result.get ();
	ASSERT_EQ (nano::error_handshake::wrong_network, ec);
	ASSERT_EQ (0, node->network.size ());
}

/*
 * A handshake with a peer the node already has a channel to ends without a second channel, and the callback says the peer is already connected
 */
TEST (tcp_listener, connect_callback_reports_duplicate_channel)
{
	nano::test::system system;
	auto node = system.add_node ();
	nano::keypair id;

	// A peer with the id connects to the node first
	nano::test::peer connected{ *node };
	ASSERT_TRUE (connected.handshake (nano::test::handshake_v3 ({ .node_id = id })));
	ASSERT_EQ (1, node->network.size ());

	// The node then connects out to a peer that answers its query under the same id
	nano::test::peer_listener listener{ *node };
	auto const target = listener.endpoint ();
	nano::test::shared_result<std::error_code> result;
	node->tcp_listener.connect (target.address (), target.port (), [result] (nano::tcp_endpoint const &, std::error_code ec) {
		result.set (ec);
	});
	auto const peer = listener.accept ();
	ASSERT_NE (nullptr, peer);
	ASSERT_TIMELY_EQ (5s, 1, peer->received<nano::messages::node_id_handshake> ().size ());
	auto const opening = peer->received<nano::messages::node_id_handshake> ().front ();
	ASSERT_TRUE (opening.query.has_value ());
	ASSERT_TRUE (peer->send (nano::test::handshake_v3 ({ .node_id = id }).response (opening.query->cookie)));

	// The callback names the reason and the first channel stays the only one
	ASSERT_TIMELY (5s, result.is_set ());
	auto const [ec] = result.get ();
	ASSERT_EQ (nano::error_handshake::channel_duplicate, ec);
	ASSERT_EQ (1, node->network.size ());
}

/*
 * A peer that hangs up in the middle of the handshake ends the attempt with the socket's own error, which is neither a refusal by this node nor a handshake reason
 */
TEST (tcp_listener, connect_callback_reports_hangup)
{
	nano::test::system system;
	auto node = system.add_node ();
	nano::test::peer_listener listener{ *node };
	auto const target = listener.endpoint ();

	// The node connects out and the peer closes the connection without answering
	nano::test::shared_result<std::error_code> result;
	node->tcp_listener.connect (target.address (), target.port (), [result] (nano::tcp_endpoint const &, std::error_code ec) {
		result.set (ec);
	});
	auto const peer = listener.accept ();
	ASSERT_NE (nullptr, peer);
	peer->close ();

	// The callback receives the error the socket ended with
	ASSERT_TIMELY (5s, result.is_set ());
	auto const [ec] = result.get ();
	ASSERT_TRUE (ec);
	ASSERT_NE (nano::error_handshake_category (), ec.category ());
	ASSERT_NE (nano::error_network_category (), ec.category ());
}

/*
 * Stopping the listener cancels the accept it is waiting on, which ends the accept loop without being counted as a failed accept
 */
TEST (tcp_listener, stop_cancels_accept)
{
	nano::test::system system;
	auto node = system.add_node ();

	// With no peer connecting, the accept loop stays in its first accept from the moment the listener starts
	ASSERT_EQ (0, node->stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_success, nano::stat::dir::in));

	// Stopping the node stops the listener, which cancels that accept
	system.stop_node (*node);

	// The cancelled accept is not an accept error
	ASSERT_EQ (0, node->stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_error, nano::stat::dir::in));
}

/*
 * An outbound connect to an address that already has one in flight is refused at the per IP attempt limit before any socket is opened, and counted.
 * Once the first attempt has finished and been purged, the address can be tried again. The first attempt goes to a port nothing listens on and is held in the callback
 * reporting its refused connect, which runs inside the attempt, since a loopback connect finishes at once and the cleanup could purge it before the second connect is made
 */
TEST (tcp_listener, max_attempts_per_ip)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.tcp->max_attempts_per_ip = 1;
	auto & node = *system.add_node (config);

	// Reserve then immediately release a loopback port so nothing is listening on it
	boost::asio::ip::tcp::endpoint target;
	{
		boost::asio::io_context io_ctx;
		boost::asio::ip::tcp::acceptor acceptor{ io_ctx, boost::asio::ip::tcp::endpoint{ boost::asio::ip::address_v6::loopback (), 0 } };
		target = acceptor.local_endpoint ();
	}

	// The first attempt starts and is held in the callback reporting its failed connect, which keeps it recorded
	nano::test::shared_gate gate;
	node.tcp_listener.connect (target.address (), target.port (), [gate] (nano::tcp_endpoint const &, std::error_code) {
		EXPECT_TRUE (gate.wait ());
	});
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::connect_initiate, nano::stat::dir::out));

	// A second attempt to the same address is refused and counted, its callback naming the limit
	nano::test::shared_result<std::error_code> refused;
	node.tcp_listener.connect (target.address (), target.port (), [refused] (nano::tcp_endpoint const &, std::error_code ec) {
		refused.set (ec);
	});
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp_listener_rejected, nano::stat::detail::max_attempts_per_ip, nano::stat::dir::out));
	ASSERT_EQ (1, node.tcp_listener.attempt_count ());

	// Once the first attempt finishes, the cleanup purges it and the address can be tried again
	gate.open ();
	ASSERT_TIMELY (5s, refused.is_set ());
	auto const [refused_ec] = refused.get ();
	ASSERT_EQ (nano::error_network::max_attempts_per_ip, refused_ec);
	ASSERT_TIMELY_EQ (5s, 0, node.tcp_listener.attempt_count ());
	node.tcp_listener.connect (target.address (), target.port ());
	ASSERT_EQ (2, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::connect_initiate, nano::stat::dir::out));
}

/*
 * An outbound connect that gets no answer is cancelled once it is older than the connect timeout: its callback reports the cancellation,
 * the timeout is counted and the attempt is purged. It needs an address that swallows connects, so it is skipped where the network refuses them at once
 */
TEST (tcp_listener, connect_timeout)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.tcp->connect_timeout = 1s;
	auto & node = *system.add_node (config);

	// A documentation address (RFC 5737), which no network assigns, so nothing can answer the connect
	auto const address = boost::asio::ip::make_address_v6 ("::ffff:192.0.2.1");
	nano::test::shared_result<std::error_code> result;
	node.tcp_listener.connect (address, /* port */ 1234, [result] (nano::tcp_endpoint const &, std::error_code ec) {
		result.set (ec);
	});

	// The callback runs either way, after the timeout or when the network refuses the connect
	ASSERT_TIMELY (10s, result.is_set ());
	auto const [ec] = result.get ();
	if (node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::attempt_timeout) == 0)
	{
		GTEST_SKIP () << "The network ended the connect before it could time out: " << ec.message ();
	}

	// The timeout cancelled the connect and the attempt goes away with the next purge
	ASSERT_EQ (std::errc::operation_canceled, ec);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::attempt_timeout));
	ASSERT_TIMELY_EQ (5s, 0, node.tcp_listener.attempt_count ());
}

/*
 * An exception a connection observer throws costs only the connection it was thrown for: the listener counts it, closes that connection and keeps accepting,
 * so the next peer still gets in. The observer throws the error type asio throws, which would end the accept loop and abort the node if it got that far
 */
TEST (tcp_listener, observer_exception_inbound)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// An observer that fails for the first connection it hears of and lets the later ones pass
	nano::test::shared_flag thrown;
	node.tcp_listener.connection_accepted.add ([thrown] (auto const &, auto const &) {
		if (!thrown.is_set ())
		{
			thrown.set ();
			throw boost::system::system_error{ boost::asio::error::fault };
		}
	});

	// The first peer's connection is already tracked when the observer throws, so the listener closes it and the cleanup evicts it
	nano::test::peer first{ node };
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_error, nano::stat::dir::in));
	ASSERT_TIMELY (5s, !first.alive ());
	ASSERT_TIMELY_EQ (5s, 0, node.tcp_listener.connection_count ());

	// The accept loop is still running: a second peer is accepted and stays connected
	nano::test::peer second{ node };
	ASSERT_TIMELY_EQ (5s, 2, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_success, nano::stat::dir::in));
	ASSERT_TIMELY_EQ (5s, 1, node.tcp_listener.connection_count ());
	ASSERT_TRUE (second.alive ());
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_error, nano::stat::dir::in));
}

/*
 * The same holds for a connection the node opens itself: an observer's exception drops the connection, and the attempt's callback is told
 * that it failed with an exception instead of hearing of a success, or of nothing at all
 */
TEST (tcp_listener, observer_exception_outbound)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// A listening peer that takes the node's connection and never starts a handshake
	nano::test::peer_listener listener{ node };
	auto const target = listener.endpoint ();

	// An observer that fails for every connection
	node.tcp_listener.connection_accepted.add ([] (auto const &, auto const &) {
		throw std::runtime_error{ "observer failure" };
	});

	// The connect itself succeeds, then the observer throws over the connection it made
	nano::test::shared_result<std::error_code> result;
	node.tcp_listener.connect (target.address (), target.port (), [result] (nano::tcp_endpoint const &, std::error_code ec) {
		result.set (ec);
	});

	// The callback hears of the exception, and the attempt is counted as failed
	ASSERT_TIMELY (5s, result.is_set ());
	auto const [ec] = result.get ();
	ASSERT_EQ (std::error_code{ nano::error_common::exception }, ec);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_error, nano::stat::dir::out));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::connect_failure, nano::stat::dir::out));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::connect_success, nano::stat::dir::out));

	// The connection is closed and the cleanup evicts it
	ASSERT_TIMELY_EQ (5s, 0, node.tcp_listener.connection_count ());
}

/*
 * Stopping the listener ends its accept loop even when the cancellation arrives just after the loop's wait for a free inbound slot ran out.
 * A cancellation only ends the wait in progress, so the accept that follows has to find it by itself, or the stop would wait forever for a peer to connect.
 * A connect callback holds the listener's strand while the node stops, so the cancellation runs only after the slot wait's timer has expired.
 * Should the stop get stuck in the accept, a late connection frees it and the test fails instead of hanging
 */
TEST (tcp_listener, stop_after_slot_wait_expires)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	// With no inbound slots the accept loop never accepts and goes round its slot wait
	config.tcp->max_inbound_connections = 0;
	auto & node = *system.add_node (config);

	// Reserve then immediately release a loopback port so a connect to it is refused at once
	boost::asio::ip::tcp::endpoint dead_endpoint;
	{
		boost::asio::io_context io_ctx;
		boost::asio::ip::tcp::acceptor acceptor{ io_ctx, boost::asio::ip::tcp::endpoint{ boost::asio::ip::address_v6::loopback (), 0 } };
		dead_endpoint = acceptor.local_endpoint ();
	}

	// The failed connect's callback runs on the listener's strand and holds it for longer than a slot wait lasts
	nano::test::shared_gate held;
	node.tcp_listener.connect (dead_endpoint.address (), dead_endpoint.port (), [held] (nano::tcp_endpoint const &, std::error_code) {
		held.open ();
		std::this_thread::sleep_for (300ms);
	});
	ASSERT_TRUE (held.wait ());

	// A rescuer that connects to the node if the stop takes far too long, which completes an accept that missed the cancellation
	auto const endpoint = nano::transport::map_endpoint_to_tcp (node.network.endpoint ());
	nano::test::shared_gate stopped;
	std::atomic<bool> rescued{ false };
	std::thread rescuer{ [&] () {
		if (!stopped.wait (5s))
		{
			rescued = true;
			boost::asio::io_context io_ctx;
			boost::asio::ip::tcp::socket socket{ io_ctx };
			boost::system::error_code ec_ignored;
			socket.connect (endpoint, ec_ignored);
		}
	} };

	// The stop's cancellation queues behind the callback and runs once the timer has expired, too late to cancel it
	system.stop_node (node);
	stopped.open ();
	rescuer.join ();

	// The stop returned on its own, and the accept it ended is not an accept error
	ASSERT_FALSE (rescued.load ());
	ASSERT_EQ (0, node.stats.count (nano::stat::type::tcp_listener, nano::stat::detail::accept_error, nano::stat::dir::in));
}

/*
 * A connection whose socket closes while the observers run never starts its server: the attempt's callback is told that this node dropped the connection,
 * no handshake is sent, and the cleanup evicts the connection
 */
TEST (tcp_listener, closed_during_observers)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// A listening peer that takes the node's connection and never starts a handshake
	nano::test::peer_listener listener{ node };
	auto const target = listener.endpoint ();

	// An observer that closes the connection it hears of and holds on until the close has landed
	node.tcp_listener.connection_accepted.add ([] (auto const & socket, auto const &) {
		socket->close_async ();
		auto const deadline = std::chrono::steady_clock::now () + 5s;
		while (socket->alive () && std::chrono::steady_clock::now () < deadline)
		{
			std::this_thread::yield ();
		}
	});

	// The connect itself succeeds, then the listener finds the socket closed
	nano::test::shared_result<std::error_code> result;
	node.tcp_listener.connect (target.address (), target.port (), [result] (nano::tcp_endpoint const &, std::error_code ec) {
		result.set (ec);
	});
	ASSERT_TIMELY (5s, result.is_set ());
	auto const [ec] = result.get ();
	ASSERT_EQ (nano::error_network::connection_rejected_locally, ec);

	// The server never ran its handshake, and the dead connection goes away with the next cleanup
	ASSERT_EQ (0, node.stats.count (nano::stat::type::tcp_server, nano::stat::detail::handshake_initiate, nano::stat::dir::out));
	ASSERT_TIMELY_EQ (5s, 0, node.tcp_listener.connection_count ());
}

/*
 * A connect made after the listener has stopped still reports its refusal: nothing is left to run the callback later, so it runs before the call returns
 */
TEST (tcp_listener, connect_callback_reports_after_stop)
{
	nano::test::system system;
	auto node = system.add_node ();
	system.stop_node (*node);

	// The stopped listener refuses the connect and says so at once
	nano::test::shared_result<std::error_code> result;
	node->tcp_listener.connect (boost::asio::ip::address_v6::loopback (), /* port */ 1234, [result] (nano::tcp_endpoint const &, std::error_code ec) {
		result.set (ec);
	});
	ASSERT_TRUE (result.is_set ());
	auto const [ec] = result.get ();
	ASSERT_EQ (nano::error_network::connection_rejected_locally, ec);
}

/*
 * A refused connect whose callback is still waiting for the listener's strand when the node stops is reported by the stop itself.
 * The strand is held by the callback of a first attempt, which only the refused connect's callback releases, so nothing but the stop can have run it.
 * A callback queued ahead of it that throws, against its contract, does not cost it its report
 */
TEST (tcp_listener, connect_callback_reports_on_stop)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.tcp->max_attempts_per_ip = 1;
	auto node = system.add_node (config);

	// Reserve then immediately release a loopback port so nothing is listening on it
	boost::asio::ip::tcp::endpoint target;
	{
		boost::asio::io_context io_ctx;
		boost::asio::ip::tcp::acceptor acceptor{ io_ctx, boost::asio::ip::tcp::endpoint{ boost::asio::ip::address_v6::loopback (), 0 } };
		target = acceptor.local_endpoint ();
	}

	// The first attempt fails and parks in its callback, which holds the listener's strand
	nano::test::shared_gate gate;
	node->tcp_listener.connect (target.address (), target.port (), [gate] (nano::tcp_endpoint const &, std::error_code) {
		EXPECT_TRUE (gate.wait ());
	});
	ASSERT_TIMELY_EQ (5s, 1, gate.waiting ());

	// Two more attempts are refused at the per IP limit, and their callbacks cannot run on the held strand. The first of them throws
	node->tcp_listener.connect (target.address (), target.port (), [] (nano::tcp_endpoint const &, std::error_code) {
		throw std::runtime_error{ "callback failure" };
	});
	nano::test::shared_result<std::error_code> refused;
	node->tcp_listener.connect (target.address (), target.port (), [refused, gate] (nano::tcp_endpoint const &, std::error_code ec) {
		refused.set (ec);
		gate.open ();
	});
	ASSERT_FALSE (refused.is_set ());

	// Stopping the node reports both refusals, and the second releases the strand for the stop to finish
	system.stop_node (*node);
	ASSERT_TRUE (refused.is_set ());
	auto const [ec] = refused.get ();
	ASSERT_EQ (nano::error_network::max_attempts_per_ip, ec);
}
