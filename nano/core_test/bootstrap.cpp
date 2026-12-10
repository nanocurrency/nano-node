#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/tomlconfig.hpp>
#include <nano/messages/asc_pull.hpp>
#include <nano/node/backlog_scan.hpp>
#include <nano/node/block_processor.hpp>
#include <nano/node/block_rebroadcaster.hpp>
#include <nano/node/bootstrap/bootstrap_config.hpp>
#include <nano/node/bootstrap/bootstrap_server.hpp>
#include <nano/node/bootstrap/bootstrap_service.hpp>
#include <nano/node/bootstrap/database_scan_index.hpp>
#include <nano/node/bootstrap/queries.hpp>
#include <nano/node/local_block_broadcaster.hpp>
#include <nano/node/make_store.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/scheduler/hinted.hpp>
#include <nano/node/scheduler/optimistic.hpp>
#include <nano/node/scheduler/priority.hpp>
#include <nano/node/unchecked_map.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/test_common/chains.hpp>
#include <nano/test_common/random.hpp>
#include <nano/test_common/shared_values.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <map>
#include <sstream>

using namespace std::chrono_literals;

/**
 * Tests the base case for returning
 */
TEST (bootstrap, account_base)
{
	nano::node_flags flags;
	nano::test::system system{ 1, nano::transport::transport_type::tcp, flags };
	auto & node0 = *system.nodes[0];
	nano::state_block_builder builder;
	auto send1 = builder.make_block ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .link (0)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, node0.process (send1));
	auto & node1 = *system.add_node (flags);
	ASSERT_TIMELY (5s, node1.block (send1->hash ()) != nullptr);
}

/**
 * Tests that bootstrap will return multiple new blocks in-order
 */
TEST (bootstrap, account_inductive)
{
	nano::node_flags flags;
	nano::test::system system{ 1, nano::transport::transport_type::tcp, flags };
	auto & node0 = *system.nodes[0];
	nano::state_block_builder builder;
	auto send1 = builder.make_block ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .link (0)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder.make_block ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .link (0)
				 .balance (nano::dev::constants.genesis_amount - 2)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send1->hash ()))
				 .build ();

	ASSERT_EQ (nano::block_status::progress, node0.process (send1));
	ASSERT_EQ (nano::block_status::progress, node0.process (send2));

	auto & node1 = *system.add_node (flags);
	ASSERT_TIMELY (50s, node1.block (send2->hash ()) != nullptr);
}

/**
 * Tests that bootstrap will return multiple new blocks in-order
 */
TEST (bootstrap, trace_base)
{
	nano::node_flags flags;
	nano::test::system system{ 1, nano::transport::transport_type::tcp, flags };
	auto & node0 = *system.nodes[0];
	nano::keypair key;
	nano::state_block_builder builder;
	auto send1 = builder.make_block ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .link (key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto receive1 = builder.make_block ()
					.account (key.pub)
					.previous (0)
					.representative (nano::dev::genesis_key.pub)
					.link (send1->hash ())
					.balance (1)
					.sign (key.prv, key.pub)
					.work (*system.work.generate (key.pub))
					.build ();
	auto & node1 = *system.add_node ();

	ASSERT_EQ (nano::block_status::progress, node0.process (send1));
	ASSERT_EQ (nano::block_status::progress, node0.process (receive1));

	ASSERT_TIMELY (10s, node1.ledger.any.receivable_upper_bound (node1.ledger.tx_begin_read (), key.pub, 0) != node1.ledger.any.receivable_end ());
	ASSERT_TIMELY (10s, node1.block (receive1->hash ()) != nullptr);
}

/*
 * Tests that the priority strategy drops blocks already present in the ledger with a read
 * transaction before submitting them to the (more expensive) block processor.
 */
TEST (bootstrap, priority_filters_known_blocks)
{
	nano::test::system system;

	nano::node_flags flags;

	nano::node_config config;
	// Isolate the priority strategy from the other block-producing strategies
	config.bootstrap->enable_database_scan = false;
	config.bootstrap->enable_dependency_walker = false;
	config.bootstrap->enable_frontier_scan = false;
	config.bootstrap->enable_topo_scan = false;
	// Force safe requests (start from the confirmed frontier) so responses include blocks we
	// already hold above the confirmed frontier
	config.bootstrap->optimistic_request_percentage = 0;
	// Re-sample the account without cooldown, so the test's pace doesn't depend on the
	// (worker-deferred) post-response timestamp reset
	config.bootstrap->account_sets.cooldown = std::chrono::milliseconds{ 0 };
	// No elections, so the seeded block stays present-but-unconfirmed
	config.backlog_scan->enable = false;
	config.priority_scheduler->enable = false;
	config.optimistic_scheduler->enable = false;
	config.hinted_scheduler->enable = false;

	nano::state_block_builder builder;
	auto send1 = builder.make_block ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .link (0)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();

	// Seed both nodes with send1 (present but unconfirmed) before they start. node1's confirmed
	// frontier therefore stays at genesis while its head advances to send1.
	system.set_initialization_blocks ({ send1 });

	auto & node0 = *system.add_node (config, flags);
	auto & node1 = *system.add_node (config, flags);

	// The priority strategy repeatedly safe-requests the genesis account from its confirmed
	// frontier. The response is [genesis, send1]: genesis is the echoed cursor and send1 is
	// already in node1's ledger, so the early filter drops it instead of submitting it.
	ASSERT_TIMELY (10s, node1.stats.count (nano::stat::type::bootstrap, nano::stat::detail::filtered_blocks) >= 3);
}

/*
 * Tests that bootstrap will prioritize existing accounts with outdated frontiers
 */
TEST (bootstrap, frontier_scan)
{
	nano::test::system system;

	nano::node_flags flags;
	flags.disable_elections = true; // Disable election schedulers
	nano::node_config config;
	// Disable other bootstrap strategies
	config.bootstrap->enable_priorities = false;
	config.bootstrap->enable_dependency_walker = false;
	config.bootstrap->enable_topo_scan = false;
	// Disable election activation
	config.backlog_scan->enable = false;

	// Prepare blocks for frontier scan (genesis 10 sends -> 10 opens -> 10 updates)
	std::vector<std::shared_ptr<nano::block>> sends;
	std::vector<std::shared_ptr<nano::block>> opens;
	std::vector<std::shared_ptr<nano::block>> updates;
	{
		auto source = nano::dev::genesis_key;
		auto latest = nano::dev::genesis->hash ();
		auto balance = nano::dev::genesis->balance ().number ();

		size_t const count = 10;

		for (int n = 0; n < count; ++n)
		{
			nano::keypair key;
			nano::block_builder builder;

			balance -= 1;
			auto send = builder
						.state ()
						.account (source.pub)
						.previous (latest)
						.representative (source.pub)
						.balance (balance)
						.link (key.pub)
						.sign (source.prv, source.pub)
						.work (*system.work.generate (latest))
						.build ();

			latest = send->hash ();

			auto open = builder
						.state ()
						.account (key.pub)
						.previous (0)
						.representative (key.pub)
						.balance (1)
						.link (send->hash ())
						.sign (key.prv, key.pub)
						.work (*system.work.generate (key.pub))
						.build ();

			auto update = builder
						  .state ()
						  .account (key.pub)
						  .previous (open->hash ())
						  .representative (0)
						  .balance (1)
						  .link (0)
						  .sign (key.prv, key.pub)
						  .work (*system.work.generate (open->hash ()))
						  .build ();

			sends.push_back (send);
			opens.push_back (open);
			updates.push_back (update);
		}
	}

	// Initialize nodes with blocks without the `updates` frontiers
	std::vector<std::shared_ptr<nano::block>> blocks;
	blocks.insert (blocks.end (), sends.begin (), sends.end ());
	blocks.insert (blocks.end (), opens.begin (), opens.end ());
	system.set_initialization_blocks ({ blocks.begin (), blocks.end () });

	auto & node0 = *system.add_node (config, flags);
	ASSERT_TRUE (nano::test::process (node0, updates));

	// No blocks should be broadcast to the other node
	auto & node1 = *system.add_node (config, flags);
	ASSERT_ALWAYS_EQ (100ms, node1.ledger.block_count (), blocks.size () + 1);

	// Frontier scan should detect all the accounts with missing blocks
	ASSERT_TIMELY (10s, std::all_of (updates.begin (), updates.end (), [&node1] (auto const & block) {
		return node1.bootstrap.prioritized (block->account ());
	}));
}

/*
 * Tests that bootstrap will prioritize not yet existing accounts with pending blocks
 */
TEST (bootstrap, frontier_scan_pending)
{
	nano::test::system system;

	nano::node_flags flags;
	flags.disable_elections = true; // Disable election schedulers
	nano::node_config config;
	// Disable other bootstrap strategies
	config.bootstrap->enable_priorities = false;
	config.bootstrap->enable_dependency_walker = false;
	config.bootstrap->enable_topo_scan = false;
	// Disable election activation
	config.backlog_scan->enable = false;

	// Prepare blocks for frontier scan (genesis 10 sends -> 10 opens)
	std::vector<std::shared_ptr<nano::block>> sends;
	std::vector<std::shared_ptr<nano::block>> opens;
	{
		auto source = nano::dev::genesis_key;
		auto latest = nano::dev::genesis->hash ();
		auto balance = nano::dev::genesis->balance ().number ();

		size_t const count = 10;

		for (int n = 0; n < count; ++n)
		{
			nano::keypair key;
			nano::block_builder builder;

			balance -= 1;
			auto send = builder
						.state ()
						.account (source.pub)
						.previous (latest)
						.representative (source.pub)
						.balance (balance)
						.link (key.pub)
						.sign (source.prv, source.pub)
						.work (*system.work.generate (latest))
						.build ();

			latest = send->hash ();

			auto open = builder
						.state ()
						.account (key.pub)
						.previous (0)
						.representative (key.pub)
						.balance (1)
						.link (send->hash ())
						.sign (key.prv, key.pub)
						.work (*system.work.generate (key.pub))
						.build ();

			sends.push_back (send);
			opens.push_back (open);
		}
	}

	// Initialize nodes with blocks without the `updates` frontiers
	std::vector<std::shared_ptr<nano::block>> blocks;
	blocks.insert (blocks.end (), sends.begin (), sends.end ());
	system.set_initialization_blocks ({ blocks.begin (), blocks.end () });

	auto & node0 = *system.add_node (config, flags);
	ASSERT_TRUE (nano::test::process (node0, opens));

	// No blocks should be broadcast to the other node
	auto & node1 = *system.add_node (config, flags);
	ASSERT_ALWAYS_EQ (100ms, node1.ledger.block_count (), blocks.size () + 1);

	// Frontier scan should detect all the accounts with missing blocks
	ASSERT_TIMELY (10s, std::all_of (opens.begin (), opens.end (), [&node1] (auto const & block) {
		return node1.bootstrap.prioritized (block->account ());
	}));
}

/*
 * Bootstrap should not attempt to prioritize accounts that can't be immediately connected to the ledger (no pending blocks, no existing frontier)
 */
TEST (bootstrap, frontier_scan_cannot_prioritize)
{
	nano::test::system system;

	nano::node_flags flags;
	flags.disable_elections = true; // Disable election schedulers
	nano::node_config config;
	// Disable other bootstrap strategies
	config.bootstrap->enable_priorities = false;
	config.bootstrap->enable_dependency_walker = false;
	config.bootstrap->enable_topo_scan = false;
	// Disable election activation
	config.backlog_scan->enable = false;

	// Prepare blocks for frontier scan (genesis 10 sends -> 10 opens -> 10 sends -> 10 opens)
	std::vector<std::shared_ptr<nano::block>> sends;
	std::vector<std::shared_ptr<nano::block>> opens;
	std::vector<std::shared_ptr<nano::block>> sends2;
	std::vector<std::shared_ptr<nano::block>> opens2;
	{
		auto source = nano::dev::genesis_key;
		auto latest = nano::dev::genesis->hash ();
		auto balance = nano::dev::genesis->balance ().number ();

		size_t const count = 10;

		for (int n = 0; n < count; ++n)
		{
			nano::keypair key, key2;
			nano::block_builder builder;

			balance -= 1;
			auto send = builder
						.state ()
						.account (source.pub)
						.previous (latest)
						.representative (source.pub)
						.balance (balance)
						.link (key.pub)
						.sign (source.prv, source.pub)
						.work (*system.work.generate (latest))
						.build ();

			latest = send->hash ();

			auto open = builder
						.state ()
						.account (key.pub)
						.previous (0)
						.representative (key.pub)
						.balance (1)
						.link (send->hash ())
						.sign (key.prv, key.pub)
						.work (*system.work.generate (key.pub))
						.build ();

			auto send2 = builder
						 .state ()
						 .account (key.pub)
						 .previous (open->hash ())
						 .representative (key.pub)
						 .balance (0)
						 .link (key2.pub)
						 .sign (key.prv, key.pub)
						 .work (*system.work.generate (open->hash ()))
						 .build ();

			auto open2 = builder
						 .state ()
						 .account (key2.pub)
						 .previous (0)
						 .representative (key2.pub)
						 .balance (1)
						 .link (send2->hash ())
						 .sign (key2.prv, key2.pub)
						 .work (*system.work.generate (key2.pub))
						 .build ();

			sends.push_back (send);
			opens.push_back (open);
			sends2.push_back (send2);
			opens2.push_back (open2);
		}
	}

	// Initialize nodes with blocks without the `updates` frontiers
	std::vector<std::shared_ptr<nano::block>> blocks;
	blocks.insert (blocks.end (), sends.begin (), sends.end ());
	blocks.insert (blocks.end (), opens.begin (), opens.end ());
	system.set_initialization_blocks ({ blocks.begin (), blocks.end () });

	auto & node0 = *system.add_node (config, flags);
	ASSERT_TRUE (nano::test::process (node0, sends2));
	ASSERT_TRUE (nano::test::process (node0, opens2));

	// No blocks should be broadcast to the other node
	auto & node1 = *system.add_node (config, flags);
	ASSERT_ALWAYS_EQ (100ms, node1.ledger.block_count (), blocks.size () + 1);

	// Frontier scan should not detect the accounts
	ASSERT_ALWAYS (1s, std::none_of (opens2.begin (), opens2.end (), [&node1] (auto const & block) {
		return node1.bootstrap.prioritized (block->account ());
	}));
}

/*
 * Tests that bootstrap.reset() properly recovers when called during an ongoing bootstrap
 * This mimics node restart behaviour so this also ensures that the bootstrap is able to recover from a node restart
 */
TEST (bootstrap, reset)
{
	nano::test::system system;

	// Test configuration
	int const chain_count = 10;
	int const blocks_per_chain = 5;

	nano::node_flags flags;
	flags.disable_elections = true; // Disable election schedulers
	nano::node_config config;
	// Disable election activation
	config.backlog_scan->enable = false;
	// Add request limits to slow down bootstrap
	config.bootstrap->priority_rate_limit = 30;
	config.bootstrap->topo_rate_limit = 30;
	config.bootstrap->topo_scan.fetch_batch = 1;

	// Start server node
	auto & node_server = *system.add_node (config, flags);

	// Create multiple chains of blocks
	auto chains = nano::test::setup_chains (system, node_server, chain_count, blocks_per_chain);

	int const total_blocks = node_server.block_count ();
	int const halfway_blocks = total_blocks / 2;

	// Start client node and begin bootstrap
	auto & node_client = *system.add_node (config, flags);
	ASSERT_LE (node_client.block_count (), halfway_blocks); // Should not be synced yet

	// Wait until bootstrap has started and processed some blocks but not all
	// Target approximately halfway through
	ASSERT_TIMELY (15s, node_client.block_count () >= halfway_blocks);
	ASSERT_LT (node_client.block_count (), total_blocks);

	// Reset bootstrap halfway through the process
	node_client.bootstrap.reset ();

	// Bootstrap should automatically restart and eventually sync all blocks
	ASSERT_TIMELY_EQ (30s, node_client.block_count (), total_blocks);
}

/*
 * Tests that the database scan always produces safe pull queries:
 * - for accounts with a confirmation height, the pull starts from the confirmed frontier (not the unconfirmed head)
 * - for accounts without a confirmation height, the pull starts from the account root
 */
TEST (bootstrap, database_scan_safe_queries)
{
	nano::node_flags flags;
	flags.disable_elections = true; // Disable election schedulers
	nano::node_config config;
	// Keep confirmation under manual control so the head can differ from the confirmed frontier
	config.backlog_scan->enable = false;

	nano::test::system system;
	auto & node = *system.add_node (config, flags);

	nano::keypair key;
	nano::state_block_builder builder;

	// Genesis chain: send1 -> send2 -> send3, where send3 funds a new account `key`
	auto send1 = builder.make_block ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .link (0)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder.make_block ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .link (0)
				 .balance (nano::dev::constants.genesis_amount - 2)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send1->hash ()))
				 .build ();
	auto send3 = builder.make_block ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send2->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .link (key.pub)
				 .balance (nano::dev::constants.genesis_amount - 3)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send2->hash ()))
				 .build ();
	auto open = builder.make_block ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.link (send3->hash ())
				.balance (1)
				.sign (key.prv, key.pub)
				.work (*system.work.generate (key.pub))
				.build ();

	ASSERT_EQ (nano::block_status::progress, node.process (send1));
	ASSERT_EQ (nano::block_status::progress, node.process (send2));
	ASSERT_EQ (nano::block_status::progress, node.process (send3));
	ASSERT_EQ (nano::block_status::progress, node.process (open));

	// Confirm the genesis chain only up to send1, leaving send2/send3 unconfirmed (head != confirmed frontier)
	// The `key` account is left entirely unconfirmed (no confirmation height)
	nano::test::confirm (node.ledger, send1);

	nano::bootstrap::database_scan_index db_scan{ config.bootstrap->database_scan, node.ledger };

	// Sweep the ledger and collect one query per account
	std::map<nano::account, nano::bootstrap::blocks_query> queries;
	for (int i = 0; i < 100 && queries.size () < 2; ++i)
	{
		auto query = db_scan.next ([] (nano::account const &) { return true; });
		if (!query)
		{
			break;
		}
		queries[query->account] = *query;
	}

	// Genesis: safe request starts from the confirmed frontier (send1), NOT the unconfirmed head (send3)
	ASSERT_TRUE (queries.contains (nano::dev::genesis_key.pub));
	auto const & genesis_query = queries.at (nano::dev::genesis_key.pub);
	ASSERT_EQ (genesis_query.type, nano::bootstrap::query_type::blocks_by_hash);
	ASSERT_EQ (genesis_query.start.as_block_hash (), send1->hash ());
	ASSERT_NE (genesis_query.start.as_block_hash (), send3->hash ());
	ASSERT_EQ (genesis_query.count, 2);

	// Unconfirmed account: pull starts from the account root
	ASSERT_TRUE (queries.contains (key.pub));
	auto const & key_query = queries.at (key.pub);
	ASSERT_EQ (key_query.type, nano::bootstrap::query_type::blocks_by_account);
	ASSERT_EQ (key_query.start.as_account (), key.pub);
	ASSERT_EQ (key_query.count, 2);
}

/*
 * A response whose payload type does not match the query it answers is discarded and the query concluded as failed.
 * A second node serves the first one's requests; its server reports each response before sending it, and at that moment the test hands the client a mismatched payload under the same id.
 * The client counts the forgery as an invalid response type, and the genuine response that follows finds no tag left for it.
 */
TEST (bootstrap, response_type_mismatch)
{
	// Declared ahead of the system so the server's observer never outlives them
	std::atomic<bool> hijacked{ false };

	nano::test::system system;
	auto & node_server = *system.add_node ();
	auto & node_client = *system.add_node ();

	// Hijack the first response the server prepares: hand the client a payload of the wrong type under its id, before the real one is sent
	node_server.bootstrap_server.on_response.add ([&] (nano::messages::asc_pull_ack const & response, auto const &) {
		if (hijacked.exchange (true))
		{
			return;
		}
		nano::messages::asc_pull_ack forged{ node_client.network_params.network };
		forged.id = response.id;
		if (response.type == nano::messages::asc_pull_type::account_info)
		{
			forged.type = nano::messages::asc_pull_type::frontiers;
			forged.payload = nano::messages::asc_pull_ack::frontiers_payload{};
		}
		else
		{
			forged.type = nano::messages::asc_pull_type::account_info;
			forged.payload = nano::messages::asc_pull_ack::account_info_payload{};
		}
		node_client.bootstrap.process (forged, nano::test::fake_channel (node_client));
	});

	// The client's scans ask the server on their own; the forgery is rejected and the genuine answer then has no tag to land on
	ASSERT_TIMELY (10s, hijacked.load ());
	ASSERT_TIMELY_EQ (10s, node_client.stats.count (nano::stat::type::bootstrap, nano::stat::detail::invalid_response_type), 1);
	ASSERT_TIMELY (10s, node_client.stats.count (nano::stat::type::bootstrap, nano::stat::detail::missing_tag) >= 1);
}

/*
 * A response carrying an id the node never issued is dropped without touching any state.
 * The node has no peers and nothing in flight, so the id can match nothing; it counts a missing tag and processes no reply.
 */
TEST (bootstrap, response_unknown_id)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// A well formed blocks response under an id this node never handed out
	nano::messages::asc_pull_ack response{ node.network_params.network };
	response.id = 12345;
	response.type = nano::messages::asc_pull_type::blocks;
	response.payload = nano::messages::asc_pull_ack::blocks_payload{};

	ASSERT_FALSE (node.bootstrap.process (response, nano::test::fake_channel (node)));

	ASSERT_EQ (node.stats.count (nano::stat::type::bootstrap, nano::stat::detail::missing_tag), 1);
	ASSERT_EQ (node.stats.count (nano::stat::type::bootstrap, nano::stat::detail::reply), 0);
}

/*
 * Resetting bootstrap leaves the genesis account prioritized, as on a new node, and forgets every other account.
 * The node has no peers, so nothing but the reset changes its priority set.
 */
TEST (bootstrap, reset_keeps_genesis_seed)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// A new node starts from the genesis account
	ASSERT_TRUE (node.bootstrap.prioritized (nano::dev::genesis_key.pub));

	// Another account is prioritized along the way
	nano::keypair key;
	node.bootstrap.prioritize (key.pub);
	ASSERT_TRUE (node.bootstrap.prioritized (key.pub));

	node.bootstrap.reset ();

	// The other account is gone, the genesis account is back
	ASSERT_FALSE (node.bootstrap.prioritized (key.pub));
	ASSERT_TRUE (node.bootstrap.prioritized (nano::dev::genesis_key.pub));
}

/*
 * A pulled block whose work is below the threshold is refused by the block processor and counted, and the node carries on.
 * The serving node's first blocks response reaches the client forged under the same id: the genesis block followed by a send that carries no work.
 */
TEST (bootstrap, pulled_block_insufficient_work)
{
	nano::test::system system;

	// Only the priority strategy runs on the client, which pulls the genesis account from its frontier
	auto config = system.default_config ();
	config.bootstrap->enable_database_scan = false;
	config.bootstrap->enable_dependency_walker = false;
	config.bootstrap->enable_frontier_scan = false;
	config.bootstrap->enable_topo_scan = false;
	// Pull the account again soon after an answer that brought nothing
	config.bootstrap->account_sets.cooldown = 500ms;

	auto & node_server = *system.add_node ();
	auto & node_client = *system.add_node (config);

	// A send that follows the genesis block and would be valid if it carried enough work
	nano::state_block_builder builder;
	auto const send = builder.make_block ()
					  .account (nano::dev::genesis_key.pub)
					  .previous (nano::dev::genesis->hash ())
					  .representative (nano::dev::genesis_key.pub)
					  .link (nano::keypair{}.pub)
					  .balance (nano::dev::constants.genesis_amount - 1)
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (0)
					  .build ();

	// Hand the client a forged answer to its pull, ahead of the genuine one: a well formed chain whose second block lacks work
	nano::test::shared_flag forged;
	node_server.bootstrap_server.on_response.add ([&node_client, forged, send] (nano::messages::asc_pull_ack const & response, auto const &) {
		if (response.type != nano::messages::asc_pull_type::blocks)
		{
			return;
		}
		if (forged.is_set ())
		{
			return;
		}
		forged.set ();

		nano::messages::asc_pull_ack::blocks_payload payload;
		payload.blocks = { nano::dev::genesis, send };
		nano::messages::asc_pull_ack message{ node_client.network_params.network };
		message.id = response.id;
		message.type = nano::messages::asc_pull_type::blocks;
		message.payload = payload;
		node_client.bootstrap.process (message, nano::test::fake_channel (node_client));
	});

	// The block is counted as refused for its work, not as an overfill, and never enters the ledger
	ASSERT_TIMELY (10s, node_client.stats.count (nano::stat::type::bootstrap, nano::stat::detail::insufficient_work) >= 1);
	ASSERT_EQ (0, node_client.stats.count (nano::stat::type::bootstrap, nano::stat::detail::overfill));
	ASSERT_EQ (nullptr, node_client.block (send->hash ()));

	// The client keeps pulling afterwards
	auto const replies = node_client.stats.count (nano::stat::type::bootstrap, nano::stat::detail::reply);
	ASSERT_TIMELY (10s, node_client.stats.count (nano::stat::type::bootstrap, nano::stat::detail::reply) > replies);
}

/*
 * The repair sweep is held to its rate limit where its pages are verified against the ledger: at one page per second every page after the first waits a second for the budget the one before it used, and that wait is counted against the rate limit and none against the duty limit that is off
 */
TEST (bootstrap, topo_repair_rate_limit)
{
	nano::test::system system;

	// One page per second and no duty limit, so that the rate limit alone decides when the next page is verified
	auto config = system.default_config ();
	config.bootstrap->topo_scan.repair_rate_limit = 1;
	config.bootstrap->topo_scan.repair_duty_limit = 0;

	// The server holds blocks past genesis for the client's repair heads to page through, over and over
	auto & node_server = *system.add_node ();
	auto chains = nano::test::setup_chains (system, node_server, /* chain count */ 1, /* block count */ 5);

	auto & node_client = *system.add_node (config);

	auto const held_back = [&node_client] () {
		return node_client.stats.count (nano::stat::type::bootstrap_topo_repair, nano::stat::detail::rate_limited);
	};

	// The first page is verified on the budget the limit starts with, the second is the first one held back; note the last moment before it was let in
	std::chrono::steady_clock::time_point before_second;
	ASSERT_TIMELY (10s, [&] () {
		auto const now = std::chrono::steady_clock::now ();
		if (held_back () >= 1)
		{
			return true;
		}
		before_second = now;
		return false;
	}());

	// The third page could only be let in a second after the second, however slowly the test noticed either
	ASSERT_TIMELY (10s, held_back () >= 2);
	auto const third = std::chrono::steady_clock::now ();
	ASSERT_GE (third - before_second, 900ms);
	ASSERT_EQ (0, node_client.stats.count (nano::stat::type::bootstrap_topo_repair, nano::stat::detail::duty_limited));
}

/*
 * A send that reaches the node live unblocks the account that was waiting for it, whether its creator pushed it or a peer relayed it.
 * The unchecked cache keeps nothing, so the blocked receive is not replayed when its source arrives and only the send itself can unblock the account.
 */
TEST (bootstrap, live_send_unblocks_destination)
{
	for (auto const source : { nano::block_source::live, nano::block_source::live_originator })
	{
		SCOPED_TRACE (nano::to_string (source));

		nano::test::system system;

		// No strategy runs, so only processed blocks change the account sets, and the unchecked cache drops every block put into it
		auto config = system.default_config ();
		config.bootstrap->enable_priorities = false;
		config.bootstrap->enable_database_scan = false;
		config.bootstrap->enable_dependency_walker = false;
		config.bootstrap->enable_frontier_scan = false;
		config.bootstrap->enable_topo_scan = false;
		config.max_unchecked_blocks = 0;
		auto & node = *system.add_node (config);

		// A send from the genesis account and the open block that receives it
		nano::keypair key;
		nano::state_block_builder builder;
		auto const send = builder.make_block ()
						  .account (nano::dev::genesis_key.pub)
						  .previous (nano::dev::genesis->hash ())
						  .representative (nano::dev::genesis_key.pub)
						  .link (key.pub)
						  .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
						  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
						  .work (*system.work.generate (nano::dev::genesis->hash ()))
						  .build ();
		auto const open = builder.make_block ()
						  .account (key.pub)
						  .previous (0)
						  .representative (key.pub)
						  .link (send->hash ())
						  .balance (nano::Knano_ratio)
						  .sign (key.prv, key.pub)
						  .work (*system.work.generate (key.pub))
						  .build ();

		// Bootstrap delivers the open block before the send, which blocks the account on the send
		node.bootstrap.prioritize (key.pub);
		node.block_processor.add (open, nano::block_source::bootstrap);
		ASSERT_TIMELY (5s, node.bootstrap.blocked (key.pub));

		// The open block did not stay in the unchecked cache, so nothing will replay it
		ASSERT_EQ (0, node.unchecked.count ());

		// The send arrives live
		node.block_processor.add (send, source);
		ASSERT_TIMELY (5s, node.block (send->hash ()) != nullptr);

		// The account is no longer blocked and is back in the priority set, so bootstrap pulls its open block again
		ASSERT_TIMELY (5s, !node.bootstrap.blocked (key.pub));
		ASSERT_TRUE (node.bootstrap.prioritized (key.pub));
		ASSERT_EQ (nullptr, node.block (open->hash ()));
	}
}

/*
 * A send that reaches the node live unblocks no destination but one blocked on that very send.
 * One destination is blocked on another block and stays blocked, the other is not tracked and stays out of the priority set.
 * A send from a local wallet, which does prioritize its destination, marks the point by which the live sends have been looked at.
 */
TEST (bootstrap, live_send_unblocks_only_its_dependents)
{
	for (auto const source : { nano::block_source::live, nano::block_source::live_originator })
	{
		SCOPED_TRACE (nano::to_string (source));

		nano::test::system system;

		// No strategy runs, so only processed blocks change the account sets
		auto config = system.default_config ();
		config.bootstrap->enable_priorities = false;
		config.bootstrap->enable_database_scan = false;
		config.bootstrap->enable_dependency_walker = false;
		config.bootstrap->enable_frontier_scan = false;
		config.bootstrap->enable_topo_scan = false;
		auto & node = *system.add_node (config);

		nano::keypair blocked_key;
		nano::keypair untracked_key;
		nano::keypair marker_key;

		// The first account is blocked on a block that exists nowhere
		nano::state_block_builder builder;
		auto const blocked_open = builder.make_block ()
								  .account (blocked_key.pub)
								  .previous (0)
								  .representative (blocked_key.pub)
								  .link (nano::test::random_hash ())
								  .balance (1)
								  .sign (blocked_key.prv, blocked_key.pub)
								  .work (*system.work.generate (blocked_key.pub))
								  .build ();
		node.bootstrap.prioritize (blocked_key.pub);
		node.block_processor.add (blocked_open, nano::block_source::bootstrap);
		ASSERT_TIMELY (5s, node.bootstrap.blocked (blocked_key.pub));

		// Live sends to the blocked account and to an account bootstrap does not track
		auto const send_blocked = builder.make_block ()
								  .account (nano::dev::genesis_key.pub)
								  .previous (nano::dev::genesis->hash ())
								  .representative (nano::dev::genesis_key.pub)
								  .link (blocked_key.pub)
								  .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
								  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
								  .work (*system.work.generate (nano::dev::genesis->hash ()))
								  .build ();
		auto const send_untracked = builder.make_block ()
									.account (nano::dev::genesis_key.pub)
									.previous (send_blocked->hash ())
									.representative (nano::dev::genesis_key.pub)
									.link (untracked_key.pub)
									.balance (nano::dev::constants.genesis_amount - 2 * nano::Knano_ratio)
									.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
									.work (*system.work.generate (send_blocked->hash ()))
									.build ();
		node.block_processor.add (send_blocked, source);
		node.block_processor.add (send_untracked, source);
		ASSERT_TIMELY (5s, node.block (send_untracked->hash ()) != nullptr);

		// A local send queued after both live sends are in the ledger, whose destination becomes prioritized once it is looked at
		auto const send_marker = builder.make_block ()
								 .account (nano::dev::genesis_key.pub)
								 .previous (send_untracked->hash ())
								 .representative (nano::dev::genesis_key.pub)
								 .link (marker_key.pub)
								 .balance (nano::dev::constants.genesis_amount - 3 * nano::Knano_ratio)
								 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
								 .work (*system.work.generate (send_untracked->hash ()))
								 .build ();
		node.block_processor.add (send_marker, nano::block_source::local);
		ASSERT_TIMELY (5s, node.bootstrap.prioritized (marker_key.pub));

		// Neither live send touched its destination
		ASSERT_TRUE (node.bootstrap.blocked (blocked_key.pub));
		ASSERT_FALSE (node.bootstrap.prioritized (untracked_key.pub));
	}
}

/*
 * The dependency walker asks which account holds a blocked account's missing source once, then waits out a cooldown before it asks again.
 * The source belongs to no block anywhere, so the only peer keeps answering that it does not know it.
 * Without the cooldown the walker would ask again as soon as each answer came back.
 */
TEST (bootstrap, dependency_request_cooldown)
{
	nano::test::system system;

	// A peer to ask, which pulls nothing itself
	auto server_config = system.default_config ();
	server_config.bootstrap->enable = false;
	system.add_node (server_config);

	// On the node under test only the dependency walker runs, with a cooldown far longer than the test
	auto config = system.default_config ();
	config.bootstrap->enable_priorities = false;
	config.bootstrap->enable_database_scan = false;
	config.bootstrap->enable_frontier_scan = false;
	config.bootstrap->enable_topo_scan = false;
	config.bootstrap->account_sets.dependency_cooldown = 1h;
	auto & node = *system.add_node (config);

	// The first block of an account, receiving from a block that exists nowhere
	nano::keypair key;
	nano::state_block_builder builder;
	auto const open = builder.make_block ()
					  .account (key.pub)
					  .previous (0)
					  .representative (key.pub)
					  .link (nano::test::random_hash ())
					  .balance (1)
					  .sign (key.prv, key.pub)
					  .work (*system.work.generate (key.pub))
					  .build ();

	// The account is prioritized, then bootstrap delivers its open block, which blocks the account on the missing source
	node.bootstrap.prioritize (key.pub);
	node.block_processor.add (open, nano::block_source::bootstrap);
	ASSERT_TIMELY (5s, node.bootstrap.blocked (key.pub));

	// The walker asks once and the peer answers that it does not know the block
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::bootstrap_process, nano::stat::detail::account_info_empty));

	// No further request goes out while the cooldown runs
	ASSERT_ALWAYS_EQ (1s, 1, node.stats.count (nano::stat::type::bootstrap_request, nano::stat::detail::account_info_by_hash));
}

/*
 * A dependency walker with nothing to ask about looks for no peer.
 * The node has no peers at all, so a walker that reserved a peer before it had work would be counted waiting for one.
 */
TEST (bootstrap, dependency_walker_idle_without_peer)
{
	nano::test::system system;

	// Only the dependency walker runs, and no account is blocked
	auto config = system.default_config ();
	config.bootstrap->enable_priorities = false;
	config.bootstrap->enable_database_scan = false;
	config.bootstrap->enable_frontier_scan = false;
	config.bootstrap->enable_topo_scan = false;
	auto & node = *system.add_node (config);

	// The walker runs but never waits for a peer
	ASSERT_TIMELY (5s, node.stats.count (nano::stat::type::bootstrap, nano::stat::detail::loop_dependencies) >= 1);
	ASSERT_ALWAYS_EQ (1s, 0, node.stats.count (nano::stat::type::bootstrap_wait_channel, nano::stat::detail::dependency));
}

/*
 * A block that reaches the node live and lands on an account bootstrap had blocked unblocks it, whether its creator pushed it or a peer relayed it.
 * The account waits for the source of an open block, then a different open block of the account lands, so the waiting block is a fork and its source would never end the wait.
 */
TEST (bootstrap, live_block_unblocks_its_account)
{
	for (auto const source : { nano::block_source::live, nano::block_source::live_originator })
	{
		SCOPED_TRACE (nano::to_string (source));

		nano::test::system system;

		// No strategy runs, so only processed blocks change the account sets
		auto config = system.default_config ();
		config.bootstrap->enable_priorities = false;
		config.bootstrap->enable_database_scan = false;
		config.bootstrap->enable_dependency_walker = false;
		config.bootstrap->enable_frontier_scan = false;
		config.bootstrap->enable_topo_scan = false;
		auto & node = *system.add_node (config);

		// A send to the account lands first, while bootstrap does not track the account yet
		nano::keypair key;
		nano::state_block_builder builder;
		auto const send = builder.make_block ()
						  .account (nano::dev::genesis_key.pub)
						  .previous (nano::dev::genesis->hash ())
						  .representative (nano::dev::genesis_key.pub)
						  .link (key.pub)
						  .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
						  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
						  .work (*system.work.generate (nano::dev::genesis->hash ()))
						  .build ();
		node.block_processor.add (send, source);
		ASSERT_TIMELY (5s, node.block (send->hash ()) != nullptr);

		// Bootstrap delivers an open block receiving from a block that exists nowhere, which blocks the account
		auto const waiting_open = builder.make_block ()
								  .account (key.pub)
								  .previous (0)
								  .representative (key.pub)
								  .link (nano::test::random_hash ())
								  .balance (1)
								  .sign (key.prv, key.pub)
								  .work (*system.work.generate (key.pub))
								  .build ();
		node.bootstrap.prioritize (key.pub);
		node.block_processor.add (waiting_open, nano::block_source::bootstrap);
		ASSERT_TIMELY (5s, node.bootstrap.blocked (key.pub));

		// A different open block, receiving the send, arrives live and lands in place of the waiting one
		auto const open = builder.make_block ()
						  .account (key.pub)
						  .previous (0)
						  .representative (key.pub)
						  .link (send->hash ())
						  .balance (nano::Knano_ratio)
						  .sign (key.prv, key.pub)
						  .work (*system.work.generate (key.pub))
						  .build ();
		node.block_processor.add (open, source);
		ASSERT_TIMELY (5s, node.block (open->hash ()) != nullptr);

		// The account is no longer blocked and is back in the priority set
		ASSERT_TIMELY (5s, !node.bootstrap.blocked (key.pub));
		ASSERT_TRUE (node.bootstrap.prioritized (key.pub));
	}
}

/*
 * A block that reaches the node live and lands on an account bootstrap does not track leaves the account out of the priority set, whether its creator pushed it or a peer relayed it.
 * A send from a local wallet, which does prioritize its destination, marks the point by which the live blocks have been looked at.
 */
TEST (bootstrap, live_block_ignores_untracked_account)
{
	for (auto const source : { nano::block_source::live, nano::block_source::live_originator })
	{
		SCOPED_TRACE (nano::to_string (source));

		nano::test::system system;

		// No strategy runs, so only processed blocks change the account sets
		auto config = system.default_config ();
		config.bootstrap->enable_priorities = false;
		config.bootstrap->enable_database_scan = false;
		config.bootstrap->enable_dependency_walker = false;
		config.bootstrap->enable_frontier_scan = false;
		config.bootstrap->enable_topo_scan = false;
		auto & node = *system.add_node (config);

		nano::keypair key;
		nano::keypair marker_key;

		// A send to an account bootstrap does not track lands live
		nano::state_block_builder builder;
		auto const send = builder.make_block ()
						  .account (nano::dev::genesis_key.pub)
						  .previous (nano::dev::genesis->hash ())
						  .representative (nano::dev::genesis_key.pub)
						  .link (key.pub)
						  .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
						  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
						  .work (*system.work.generate (nano::dev::genesis->hash ()))
						  .build ();
		node.block_processor.add (send, source);
		ASSERT_TIMELY (5s, node.block (send->hash ()) != nullptr);

		// The account's open block, receiving the send, lands live after it, so it is never replayed from the unchecked cache
		auto const open = builder.make_block ()
						  .account (key.pub)
						  .previous (0)
						  .representative (key.pub)
						  .link (send->hash ())
						  .balance (nano::Knano_ratio)
						  .sign (key.prv, key.pub)
						  .work (*system.work.generate (key.pub))
						  .build ();
		node.block_processor.add (open, source);
		ASSERT_TIMELY (5s, node.block (open->hash ()) != nullptr);

		// A local send queued after both live blocks are in the ledger, whose destination becomes prioritized once it is looked at
		auto const send_marker = builder.make_block ()
								 .account (nano::dev::genesis_key.pub)
								 .previous (send->hash ())
								 .representative (nano::dev::genesis_key.pub)
								 .link (marker_key.pub)
								 .balance (nano::dev::constants.genesis_amount - 2 * nano::Knano_ratio)
								 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
								 .work (*system.work.generate (send->hash ()))
								 .build ();
		node.block_processor.add (send_marker, nano::block_source::local);
		ASSERT_TIMELY (5s, node.bootstrap.prioritized (marker_key.pub));

		// The account's own live block did not prioritize it
		ASSERT_FALSE (node.bootstrap.prioritized (key.pub));
	}
}

/*
 * A send pulled by bootstrap raises its sender before it restores the destination that waited for it, so a full priority set keeps the sender.
 * The dependency walker adds the sender at the lowest priority; restoring the destination first would evict it, and it would come back as the newest entry at the lowest priority left, the first to go again.
 */
TEST (bootstrap, pulled_send_keeps_sender_in_full_priority_set)
{
	nano::test::system system;

	// A peer that holds the sender's chain and answers which account holds a block, pulling nothing itself and publishing none of its blocks
	auto server_config = system.default_config ();
	server_config.bootstrap->enable = false;
	server_config.backlog_scan->enable = false;
	server_config.block_rebroadcaster->enable = false;
	server_config.local_block_broadcaster->enable = false;
	auto & server = *system.add_node (server_config);

	// Only the dependency walker runs on the node under test, its priority set holds four accounts, and its unchecked cache keeps no block to replay
	auto config = system.default_config ();
	config.bootstrap->enable_priorities = false;
	config.bootstrap->enable_database_scan = false;
	config.bootstrap->enable_frontier_scan = false;
	config.bootstrap->enable_topo_scan = false;
	config.bootstrap->account_sets.priorities_max = 4;
	config.max_unchecked_blocks = 0;
	auto & node = *system.add_node (config);

	// The genesis account funds the sender, which opens and sends everything to the destination
	nano::keypair sender;
	nano::keypair destination;
	nano::state_block_builder builder;
	auto const fund = builder.make_block ()
					  .account (nano::dev::genesis_key.pub)
					  .previous (nano::dev::genesis->hash ())
					  .representative (nano::dev::genesis_key.pub)
					  .link (sender.pub)
					  .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (*system.work.generate (nano::dev::genesis->hash ()))
					  .build ();
	auto const sender_open = builder.make_block ()
							 .account (sender.pub)
							 .previous (0)
							 .representative (sender.pub)
							 .link (fund->hash ())
							 .balance (nano::Knano_ratio)
							 .sign (sender.prv, sender.pub)
							 .work (*system.work.generate (sender.pub))
							 .build ();
	auto const send = builder.make_block ()
					  .account (sender.pub)
					  .previous (sender_open->hash ())
					  .representative (sender.pub)
					  .link (destination.pub)
					  .balance (0)
					  .sign (sender.prv, sender.pub)
					  .work (*system.work.generate (sender_open->hash ()))
					  .build ();
	auto const destination_open = builder.make_block ()
								  .account (destination.pub)
								  .previous (0)
								  .representative (destination.pub)
								  .link (send->hash ())
								  .balance (nano::Knano_ratio)
								  .sign (destination.prv, destination.pub)
								  .work (*system.work.generate (destination.pub))
								  .build ();
	ASSERT_TRUE (nano::test::process (server, { fund, sender_open, send }));

	// The destination is prioritized, then bootstrap delivers its open block, which blocks it on the send the node lacks
	node.bootstrap.prioritize (destination.pub);
	node.block_processor.add (destination_open, nano::block_source::bootstrap);
	ASSERT_TIMELY (5s, node.bootstrap.blocked (destination.pub));

	// The walker learns the sender from the peer and adds it at the lowest priority
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::bootstrap_process, nano::stat::detail::account_info));
	ASSERT_TRUE (node.bootstrap.prioritized (sender.pub));

	// Two more accounts fill the priority set next to the genesis account and the sender
	node.bootstrap.prioritize (nano::test::random_account ());
	node.bootstrap.prioritize (nano::test::random_account ());
	ASSERT_EQ (4, node.bootstrap.priority_size ());

	// The sender's chain lands live up to the send, which bootstrap then delivers
	node.block_processor.add (fund, nano::block_source::live);
	node.block_processor.add (sender_open, nano::block_source::live);
	ASSERT_TIMELY (5s, node.block (sender_open->hash ()) != nullptr);
	node.block_processor.add (send, nano::block_source::bootstrap);

	// The destination's wait ends in the same step that raises the sender, and the sender is still in the priority set
	ASSERT_TIMELY (5s, !node.bootstrap.blocked (destination.pub));
	ASSERT_TRUE (node.bootstrap.prioritized (sender.pub));
}

/*
 * The walker picks a dependency, which is what starts its cooldown, only once it has a peer to send the request to.
 * Picked while the walker still waited for a peer, the cooldown could run out before the request left, and an answer that the peer does not know the block would be followed by another request at once.
 * The test checks the order directly, so it needs no timing: nothing is picked while the walker waits, and the pick comes with the request.
 */
TEST (bootstrap, dependency_cooldown_starts_with_request)
{
	nano::test::system system;

	// On the node under test only the dependency walker runs, and it has no peer to ask yet
	auto config = system.default_config ();
	config.bootstrap->enable_priorities = false;
	config.bootstrap->enable_database_scan = false;
	config.bootstrap->enable_frontier_scan = false;
	config.bootstrap->enable_topo_scan = false;
	config.bootstrap->account_sets.dependency_cooldown = 1h;
	auto & node = *system.add_node (config);

	// The first block of an account, receiving from a block that exists nowhere
	nano::keypair key;
	nano::state_block_builder builder;
	auto const open = builder.make_block ()
					  .account (key.pub)
					  .previous (0)
					  .representative (key.pub)
					  .link (nano::test::random_hash ())
					  .balance (1)
					  .sign (key.prv, key.pub)
					  .work (*system.work.generate (key.pub))
					  .build ();

	// The account is prioritized, then bootstrap delivers its open block, which blocks the account on the missing source
	node.bootstrap.prioritize (key.pub);
	node.block_processor.add (open, nano::block_source::bootstrap);
	ASSERT_TIMELY (5s, node.bootstrap.blocked (key.pub));

	// The walker sees the dependency and waits for a peer, without having picked it
	ASSERT_TIMELY (5s, node.stats.count (nano::stat::type::bootstrap_wait_channel, nano::stat::detail::dependency) >= 1);
	ASSERT_EQ (0, node.stats.count (nano::stat::type::bootstrap_next, nano::stat::detail::next_blocking));

	// A peer that pulls nothing itself joins, and the walker picks the dependency for the one request that goes out
	auto server_config = system.default_config ();
	server_config.bootstrap->enable = false;
	system.add_node (server_config);
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::bootstrap_request, nano::stat::detail::account_info_by_hash));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::bootstrap_next, nano::stat::detail::next_blocking));
}

/*
 * A dependency whose waiting account is released while the walker waits for a peer is not asked about once a peer is there.
 * The walker picks what to ask only once it has a peer, and gives the peer back when nothing is due any more.
 */
TEST (bootstrap, dependency_released_during_peer_wait)
{
	nano::test::system system;

	// On the node under test only the dependency walker runs, and it has no peer to ask yet
	auto config = system.default_config ();
	config.bootstrap->enable_priorities = false;
	config.bootstrap->enable_database_scan = false;
	config.bootstrap->enable_frontier_scan = false;
	config.bootstrap->enable_topo_scan = false;
	auto & node = *system.add_node (config);

	// A send from the genesis account and the open block that receives it
	nano::keypair key;
	nano::state_block_builder builder;
	auto const send = builder.make_block ()
					  .account (nano::dev::genesis_key.pub)
					  .previous (nano::dev::genesis->hash ())
					  .representative (nano::dev::genesis_key.pub)
					  .link (key.pub)
					  .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (*system.work.generate (nano::dev::genesis->hash ()))
					  .build ();
	auto const open = builder.make_block ()
					  .account (key.pub)
					  .previous (0)
					  .representative (key.pub)
					  .link (send->hash ())
					  .balance (nano::Knano_ratio)
					  .sign (key.prv, key.pub)
					  .work (*system.work.generate (key.pub))
					  .build ();

	// Bootstrap delivers the open block before the send, which blocks the account on the send
	node.bootstrap.prioritize (key.pub);
	node.block_processor.add (open, nano::block_source::bootstrap);
	ASSERT_TIMELY (5s, node.bootstrap.blocked (key.pub));

	// The walker sees the dependency and waits for a peer to ask
	ASSERT_TIMELY (5s, node.stats.count (nano::stat::type::bootstrap_wait_channel, nano::stat::detail::dependency) >= 1);

	// The send arrives while the walker waits for a peer, which releases the account
	node.block_processor.add (send, nano::block_source::live);
	ASSERT_TIMELY (5s, !node.bootstrap.blocked (key.pub));

	// A peer that pulls nothing itself joins, and the walker has nothing left to ask it
	auto server_config = system.default_config ();
	server_config.bootstrap->enable = false;
	system.add_node (server_config);
	ASSERT_ALWAYS_EQ (1s, 0, node.stats.count (nano::stat::type::bootstrap_request, nano::stat::detail::account_info_by_hash));
}

/*
 * The frontier scan hands out a head, which is what starts the head's cooldown, only once it has a peer to send the request to.
 * Handed out while the scan still waited for a peer, the cooldown could run out before the request left, and the head would be asked again at once.
 * The test checks the order directly, so it needs no timing: nothing is handed out while the scan waits, and the head is handed out with the request.
 * The peer drops every request, so no answer moves the head on and the long cooldown keeps it to one request.
 */
TEST (bootstrap, frontier_cooldown_starts_with_request)
{
	nano::test::system system;

	// On the node under test only the frontier scan runs, over one head that waits an hour after its request, and it has no peer to ask yet
	auto config = system.default_config ();
	config.bootstrap->enable_priorities = false;
	config.bootstrap->enable_database_scan = false;
	config.bootstrap->enable_dependency_walker = false;
	config.bootstrap->enable_topo_scan = false;
	config.bootstrap->frontier_scan.head_parallelism = 1;
	config.bootstrap->frontier_scan.consideration_count = 1;
	config.bootstrap->frontier_scan.cooldown = 1h;
	auto & node = *system.add_node (config);

	// The scan sees a head that is due and waits for a peer, without having handed it out
	ASSERT_TIMELY (5s, node.stats.count (nano::stat::type::bootstrap_wait_channel, nano::stat::detail::frontier) >= 1);
	ASSERT_EQ (0, node.stats.count (nano::stat::type::bootstrap_next, nano::stat::detail::next_frontier));

	// A peer joins that drops every bootstrap request, and the scan hands the head out for the one request that goes out
	auto server_config = system.default_config ();
	server_config.bootstrap->enable = false;
	server_config.bootstrap_server->enable = false;
	system.add_node (server_config);
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::bootstrap_request, nano::stat::detail::frontiers));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::bootstrap_next, nano::stat::detail::next_frontier));
}
