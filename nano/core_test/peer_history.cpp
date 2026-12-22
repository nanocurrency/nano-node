#include <nano/lib/stats.hpp>
#include <nano/node/network.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/peer_history.hpp>
#include <nano/node/transport/channel.hpp>
#include <nano/store/ledger_store.hpp>
#include <nano/test_common/common.hpp>
#include <nano/test_common/hooked_backend.hpp>
#include <nano/test_common/scoped_start.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <atomic>

using namespace std::chrono_literals;

namespace
{
// A peer history over a store and stats of its own, apart from the one its node runs
struct history_context
{
	nano::network & network;
	nano::peer_history_config config{ nano::dev::network_params.network };
	nano::test::hooked_store hooked = nano::test::make_hooked_store ();
	nano::stats stats{ nano::test::default_logger () };
	nano::peer_history history{ config, *hooked.store, network, nano::test::default_logger (), stats };
};
}

/*
 * The worker records every peer its node is connected to under the endpoint that peer listens on
 */
TEST (peer_history, store_live)
{
	nano::test::system system;

	// Every node is connected to the other two
	auto & node1 = *system.add_node ();
	auto & node2 = *system.add_node ();
	auto & node3 = *system.add_node ();

	// A pass of each worker records both peers of its node
	ASSERT_TIMELY (5s, node1.peer_history.exists (node2.network.endpoint ()));
	ASSERT_TIMELY (5s, node1.peer_history.exists (node3.network.endpoint ()));

	ASSERT_TIMELY (5s, node2.peer_history.exists (node1.network.endpoint ()));
	ASSERT_TIMELY (5s, node2.peer_history.exists (node3.network.endpoint ()));

	ASSERT_TIMELY (5s, node3.peer_history.exists (node1.network.endpoint ()));
	ASSERT_TIMELY (5s, node3.peer_history.exists (node2.network.endpoint ()));
}

TEST (peer_history, erase_old)
{
	nano::test::system system;

	auto node_config = system.default_config ();
	node_config.peer_history->erase_cutoff = 1s;

	auto & node1 = *system.add_node (node_config);
	auto & node2 = *system.add_node (node_config);

	ASSERT_TIMELY (5s, node1.peer_history.exists (node2.network.endpoint ()));
	ASSERT_TIMELY (5s, node2.peer_history.exists (node1.network.endpoint ()));

	// Endpoint won't be available after node is stopped
	auto node2_endpoint = node2.network.endpoint ();

	system.stop_node (node2);

	auto cached1 = node1.peer_history.peers ();
	ASSERT_EQ (cached1.size (), 1);
	ASSERT_EQ (cached1[0], node2_endpoint);

	ASSERT_TIMELY_EQ (5s, node1.network.size (), 0);
	ASSERT_TIMELY (5s, !node1.peer_history.exists (node2_endpoint));

	auto cached2 = node1.peer_history.peers ();
	ASSERT_EQ (cached2.size (), 0);
}

/*
 * A pass does not record a peer whose channel has closed, even while the network still lists that channel
 */
TEST (peer_history, closed_channel)
{
	// Closed channels are never purged and nothing reconnects the nodes
	nano::node_flags flags;
	flags.disable_connection_purge = true;
	flags.disable_reachout = true;

	// The third node connects to the other two
	nano::test::system system{ 3, nano::transport::transport_type::tcp, flags };
	auto & node = system.node (2);
	auto const open = system.node (0).network.endpoint ();
	auto const closed = system.node (1).network.endpoint ();

	// One of its two channels closes and stays in the list
	auto const channel = node.network.find_node_id (system.node (1).get_node_id ());
	ASSERT_TRUE (channel);
	channel->close ();
	ASSERT_FALSE (channel->alive ());
	ASSERT_EQ (2, node.network.list ().size ());

	// Only a trigger brings a pass
	history_context context{ node.network };
	context.config.check_interval = 1h;
	context.history.trigger ();
	START (context.history);

	// The pass records the peer behind the open channel and not the other one
	ASSERT_TIMELY (5s, context.history.exists (open));
	ASSERT_FALSE (context.history.exists (closed));
}

/*
 * A trigger makes the worker run a single pass right away instead of when the check interval elapses
 */
TEST (peer_history, trigger)
{
	nano::test::system system{ 1 };
	history_context context{ system.node (0).network };

	// No pass comes due on its own during the test
	context.config.check_interval = 1h;
	START (context.history);
	ASSERT_ALWAYS_EQ (250ms, 0, context.stats.count (nano::stat::type::peer_history, nano::stat::detail::loop));

	context.history.trigger ();
	ASSERT_TIMELY_EQ (5s, 1, context.stats.count (nano::stat::type::peer_history, nano::stat::detail::loop));

	// The pass used the trigger up
	ASSERT_ALWAYS_EQ (250ms, 1, context.stats.count (nano::stat::type::peer_history, nano::stat::detail::loop));
}

/*
 * A trigger that arrives while a pass is under way gets a pass of its own after it
 */
TEST (peer_history, trigger_during_pass)
{
	nano::test::system system{ 2 };
	history_context context{ system.node (1).network };

	// No pass comes due on its own during the test
	context.config.check_interval = 1h;

	// The second trigger comes from inside the first pass, as it records the connected peer
	std::atomic<bool> triggered{ false };
	context.hooked.backend.before_access = [&context, &triggered] (nano::store::table table) {
		if (table == nano::store::table::peers && !triggered.exchange (true))
		{
			context.history.trigger ();
		}
	};

	context.history.trigger ();
	START (context.history);

	// Each trigger got one pass
	ASSERT_TIMELY_EQ (5s, 2, context.stats.count (nano::stat::type::peer_history, nano::stat::detail::loop));
	ASSERT_ALWAYS_EQ (250ms, 2, context.stats.count (nano::stat::type::peer_history, nano::stat::detail::loop));
}
