#include <nano/lib/stats.hpp>
#include <nano/lib/timer.hpp>
#include <nano/lib/tomlconfig.hpp>
#include <nano/node/network.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/peer_history.hpp>
#include <nano/node/transport/channel.hpp>
#include <nano/store/ledger/peer.hpp>
#include <nano/store/ledger_store.hpp>
#include <nano/test_common/common.hpp>
#include <nano/test_common/hooked_backend.hpp>
#include <nano/test_common/scoped_start.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <sstream>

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

/*
 * A pass renews the record of a connected peer, however old it is, and erases the expired record of a peer that is not connected
 */
TEST (peer_history, erase_old)
{
	// The second node connects to the first one, so it knows the endpoint its peer listens on from the start
	nano::test::system system{ 2 };
	auto const connected = system.node (0).network.endpoint ();
	nano::endpoint const absent{ boost::asio::ip::address_v6::loopback (), 1001 };
	history_context context{ system.node (1).network };
	auto & store = *context.hooked.store;

	// With no cutoff a record expires as soon as its peer is gone, and only a trigger brings a pass
	context.config.erase_cutoff = 0s;
	context.config.check_interval = 1h;

	// Both records are equally old
	{
		auto transaction = store.tx_begin_write ();
		store.peer.put (transaction, connected, /* timestamp */ 37);
		store.peer.put (transaction, absent, /* timestamp */ 37);
	}

	auto const before = nano::milliseconds_since_epoch ();
	context.history.trigger ();
	START (context.history);

	// The peer that is not connected goes
	ASSERT_TIMELY (5s, !context.history.exists (absent));
	ASSERT_EQ (1, context.stats.count (nano::stat::type::peer_history, nano::stat::detail::erased));

	// The same pass gave the connected one a current time
	ASSERT_TRUE (context.history.exists (connected));
	ASSERT_LE (before, store.peer.get (store.tx_begin_read (), connected));
	ASSERT_EQ (1, context.stats.count (nano::stat::type::peer_history, nano::stat::detail::updated));
}

/*
 * Time the node was down does not count toward the cutoff, so a history that has just started keeps even the oldest record
 */
TEST (peer_history, keep_after_start)
{
	nano::test::system system{ 2 };
	auto const connected = system.node (0).network.endpoint ();
	nano::endpoint const absent{ boost::asio::ip::address_v6::loopback (), 1001 };
	history_context context{ system.node (1).network };
	auto & store = *context.hooked.store;

	// The history never runs for as long as the cutoff, and only a trigger brings a pass
	context.config.erase_cutoff = 1h;
	context.config.check_interval = 1h;

	// A record left from long ago
	{
		auto transaction = store.tx_begin_write ();
		store.peer.put (transaction, absent, /* timestamp */ 37);
	}

	context.history.trigger ();
	START (context.history);

	// The pass that records the connected peer leaves the old record in place
	ASSERT_TIMELY (5s, context.history.exists (connected));
	ASSERT_TRUE (context.history.exists (absent));
	ASSERT_EQ (0, context.stats.count (nano::stat::type::peer_history, nano::stat::detail::erased));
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

/*
 * Settings written to a config file are the ones read back from it
 */
TEST (peer_history, config_round_trip)
{
	// Neither value is a default
	nano::peer_history_config written{ nano::dev::network_params.network };
	written.erase_cutoff = 123s;
	written.check_interval = 45s;

	nano::tomlconfig written_toml;
	ASSERT_FALSE (written.serialize (written_toml));

	// The settings pass through the text of a config file, the only form they are read from
	std::stringstream file;
	written_toml.write (file);
	nano::tomlconfig read_toml;
	ASSERT_FALSE (read_toml.read (file));

	// Both settings replace the defaults
	nano::peer_history_config read{ nano::dev::network_params.network };
	ASSERT_FALSE (read.deserialize (read_toml));
	ASSERT_EQ (123s, read.erase_cutoff);
	ASSERT_EQ (45s, read.check_interval);
}
