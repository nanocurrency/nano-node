#include <nano/lib/stats.hpp>
#include <nano/node/network.hpp>
#include <nano/node/node.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/peer_penalties.hpp>
#include <nano/node/transport/channel.hpp>
#include <nano/secure/network_params.hpp>
#include <nano/test_common/peer.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <chrono>

using namespace std::chrono_literals;

/*
 * A reported peer loses its connection and its address takes a first strike, which bans nothing
 */
TEST (peer_penalties, report)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	auto const now = std::chrono::steady_clock::now ();

	// A peer the node holds a channel to
	nano::test::peer peer{ node };
	ASSERT_TRUE (peer.handshake ());
	auto const channel = node.network.find_node_id (peer.node_id ());
	ASSERT_NE (nullptr, channel);
	auto const address = channel->get_remote_endpoint ().address ();

	node.peer_penalties.report (channel, nano::peer_offense::vote_signature, now);

	// The offense and the warning are counted, and the address is not banned
	ASSERT_EQ (1, node.stats.count (nano::stat::type::peer_penalties_offense, nano::stat::detail::vote_signature));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::peer_penalties, nano::stat::detail::warned));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::peer_penalties, nano::stat::detail::banned));
	ASSERT_FALSE (node.peer_penalties.banned (address, now));

	// The connection is closed without the report waiting for it, which the peer sees at its end
	ASSERT_TIMELY (5s, !channel->alive ());
	ASSERT_TIMELY (5s, !peer.alive ());
}

/*
 * A report on a second connection from a struck address bans the address, for the network's initial ban time and no longer
 */
TEST (peer_penalties, ban)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	auto const now = std::chrono::steady_clock::now ();

	// Two peers at one address, each with a channel
	nano::test::peer first{ node };
	ASSERT_TRUE (first.handshake ());
	auto const first_channel = node.network.find_node_id (first.node_id ());
	ASSERT_NE (nullptr, first_channel);
	nano::test::peer second{ node };
	ASSERT_TRUE (second.handshake ());
	auto const second_channel = node.network.find_node_id (second.node_id ());
	ASSERT_NE (nullptr, second_channel);
	auto const address = first_channel->get_remote_endpoint ().address ();
	ASSERT_EQ (address, second_channel->get_remote_endpoint ().address ());

	// The first report warns, the second one bans the address both connected from
	node.peer_penalties.report (first_channel, nano::peer_offense::vote_signature, now);
	ASSERT_FALSE (node.peer_penalties.banned (address, now));
	node.peer_penalties.report (second_channel, nano::peer_offense::block_signature, now);
	ASSERT_TRUE (node.peer_penalties.banned (address, now));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::peer_penalties, nano::stat::detail::warned));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::peer_penalties, nano::stat::detail::banned));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::peer_penalties_offense, nano::stat::detail::block_signature));

	// Both connections are closed
	ASSERT_TIMELY (5s, !first.alive ());
	ASSERT_TIMELY (5s, !second.alive ());

	// The ban ends when its time has passed
	auto const ban = node.network_params.peer_penalties.ban_initial;
	ASSERT_TRUE (node.peer_penalties.banned (address, now + ban - 1s));
	ASSERT_FALSE (node.peer_penalties.banned (address, now + ban));
}

/*
 * A connection is penalized once: further reports on it are counted and neither strike its address again nor ban it
 */
TEST (peer_penalties, once_per_connection)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	auto const now = std::chrono::steady_clock::now ();

	// A peer the node holds a channel to
	nano::test::peer peer{ node };
	ASSERT_TRUE (peer.handshake ());
	auto const channel = node.network.find_node_id (peer.node_id ());
	ASSERT_NE (nullptr, channel);
	auto const address = channel->get_remote_endpoint ().address ();

	// Three offenses found in what one connection delivered
	node.peer_penalties.report (channel, nano::peer_offense::vote_signature, now);
	node.peer_penalties.report (channel, nano::peer_offense::vote_signature, now);
	node.peer_penalties.report (channel, nano::peer_offense::block_signature, now);

	// Each offense is counted, only the first one struck the address
	ASSERT_EQ (2, node.stats.count (nano::stat::type::peer_penalties_offense, nano::stat::detail::vote_signature));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::peer_penalties_offense, nano::stat::detail::block_signature));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::peer_penalties, nano::stat::detail::warned));
	ASSERT_EQ (2, node.stats.count (nano::stat::type::peer_penalties, nano::stat::detail::repeated));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::peer_penalties, nano::stat::detail::banned));
	ASSERT_FALSE (node.peer_penalties.banned (address, now));
}

/*
 * A report on a channel that is no connection to a peer penalizes nobody
 */
TEST (peer_penalties, local_channel)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	auto const now = std::chrono::steady_clock::now ();

	// The node's own votes travel on its loopback channel, and some callers have no channel at all
	node.peer_penalties.report (node.loopback_channel, nano::peer_offense::vote_signature, now);
	node.peer_penalties.report (nullptr, nano::peer_offense::block_signature, now);

	// Both are counted as ignored and no address took a strike
	ASSERT_EQ (2, node.stats.count (nano::stat::type::peer_penalties, nano::stat::detail::ignored));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::peer_penalties, nano::stat::detail::warned));
	ASSERT_TRUE (node.loopback_channel->alive ());
}

/*
 * With penalties switched off a report is counted and nothing else: the connection stays open and its address takes no strike
 */
TEST (peer_penalties, disabled)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.peer_penalties->enable = false;
	auto & node = *system.add_node (config);
	auto const now = std::chrono::steady_clock::now ();

	// Two peers at one address, each with a channel
	nano::test::peer first{ node };
	ASSERT_TRUE (first.handshake ());
	auto const first_channel = node.network.find_node_id (first.node_id ());
	ASSERT_NE (nullptr, first_channel);
	nano::test::peer second{ node };
	ASSERT_TRUE (second.handshake ());
	auto const second_channel = node.network.find_node_id (second.node_id ());
	ASSERT_NE (nullptr, second_channel);
	auto const address = first_channel->get_remote_endpoint ().address ();

	// Two reports that would ban the address
	node.peer_penalties.report (first_channel, nano::peer_offense::vote_signature, now);
	node.peer_penalties.report (second_channel, nano::peer_offense::vote_signature, now);

	// The offenses are counted, no strike was taken and nothing was closed
	ASSERT_EQ (2, node.stats.count (nano::stat::type::peer_penalties_offense, nano::stat::detail::vote_signature));
	ASSERT_EQ (2, node.stats.count (nano::stat::type::peer_penalties, nano::stat::detail::disabled));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::peer_penalties, nano::stat::detail::warned));
	ASSERT_FALSE (node.peer_penalties.banned (address, now));
	ASSERT_TRUE (first_channel->alive ());
	ASSERT_TRUE (second_channel->alive ());
	ASSERT_TRUE (first.alive ());
	ASSERT_TRUE (second.alive ());
}
