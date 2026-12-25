#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/stats_enums.hpp>
#include <nano/node/backlog_scan.hpp>
#include <nano/node/block_processor.hpp>
#include <nano/node/bounded_backlog.hpp>
#include <nano/node/ledger_notifications.hpp>
#include <nano/node/network.hpp>
#include <nano/node/node.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/unchecked_map.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/test_common/chains.hpp>
#include <nano/test_common/peer.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <any>
#include <atomic>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace
{
// A block processor on the node's ledger that is never started, so the blocks it takes stay queued
struct idle_block_processor
{
	nano::node & node;
	nano::unchecked_map unchecked{ node.config.max_unchecked_blocks, node.stats, /* disable_delete */ false };
	nano::ledger_notifications notifications{ node.config, node.stats, node.logger };
	nano::block_processor processor{ node.config, node.ledger, notifications, unchecked, node.peer_penalties, node.stats, node.logger };
};
}

// Async add of a single block with callback, verifies processing and callback invocation
TEST (block_processor, add)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	auto latest = nano::dev::genesis->hash ();
	auto balance = nano::dev::constants.genesis_amount;

	nano::keypair key;
	nano::block_builder builder;
	balance -= nano::Knano_ratio;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (latest)
				.representative (nano::dev::genesis_key.pub)
				.balance (balance)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (latest))
				.build ();

	std::atomic<bool> callback_called{ false };
	std::atomic<nano::block_status> callback_status{};
	auto added = node.block_processor.add (send, nano::block_source::live, nullptr, [&] (nano::block_status status) {
		callback_status = status;
		callback_called = true;
	});
	ASSERT_TRUE (added);

	// Callback should fire once the block is processed
	ASSERT_TIMELY (5s, callback_called.load ());
	ASSERT_EQ (callback_status.load (), nano::block_status::progress);
	ASSERT_TRUE (node.block_or_pruned_exists (send->hash ()));
	ASSERT_EQ (node.ledger.block_count (), 2);
}

// Block with invalid work is rejected before queueing
TEST (block_processor, add_insufficient_work)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	nano::keypair key;
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (0)
				.build ();

	// Block should be rejected without entering the queue
	auto added = node.block_processor.add (send, nano::block_source::live);
	ASSERT_FALSE (added);
	ASSERT_EQ (node.stats.count (nano::stat::type::block_processor, nano::stat::detail::insufficient_work), 1);
	ASSERT_EQ (node.ledger.block_count (), 1);
}

// Synchronous add blocks the caller until processing completes, also verifies duplicate block returns old status
TEST (block_processor, add_blocking)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	auto latest = nano::dev::genesis->hash ();
	auto balance = nano::dev::constants.genesis_amount;

	nano::keypair key;
	nano::block_builder builder;
	balance -= nano::Knano_ratio;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (latest)
				.representative (nano::dev::genesis_key.pub)
				.balance (balance)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (latest))
				.build ();

	// Blocks caller until result is available
	auto result = node.block_processor.add_blocking (send, nano::block_source::local);
	ASSERT_TRUE (result.has_value ());
	ASSERT_EQ (result.value (), nano::block_status::progress);
	ASSERT_TRUE (node.block_or_pruned_exists (send->hash ()));

	// Processing the same block again should return old
	auto result2 = node.block_processor.add_blocking (send, nano::block_source::local);
	ASSERT_TRUE (result2.has_value ());
	ASSERT_EQ (result2.value (), nano::block_status::old);
}

TEST (block_processor, tags)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	std::mutex mutex;
	std::vector<std::pair<nano::block_hash, std::string>> observed;
	node.ledger_notifications.blocks_processed.add ([&] (auto const & batch) {
		std::lock_guard<std::mutex> lock{ mutex };
		for (auto const & entry : batch)
		{
			auto const & context = entry.second;
			if (context.block != nullptr)
			{
				if (auto tag = std::any_cast<std::string> (&context.tag))
				{
					observed.emplace_back (context.block->hash (), *tag);
				}
			}
		}
	});

	auto latest = nano::dev::genesis->hash ();
	auto balance = nano::dev::constants.genesis_amount;
	auto make_send = [&] (nano::account const & destination) {
		nano::block_builder builder;
		balance -= nano::Knano_ratio;
		auto send = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (latest)
					.representative (nano::dev::genesis_key.pub)
					.balance (balance)
					.link (destination)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (latest))
					.build ();
		latest = send->hash ();
		return send;
	};

	nano::keypair key1;
	auto send1 = make_send (key1.pub);
	ASSERT_TRUE (node.block_processor.add (send1, nano::block_source::live, nullptr, nullptr, std::string{ "single" }));
	ASSERT_TIMELY (5s, node.block_or_pruned_exists (send1->hash ()));

	nano::keypair key2;
	auto send2 = make_send (key2.pub);
	nano::keypair key3;
	auto send3 = make_send (key3.pub);
	nano::keypair key4;
	auto send4 = make_send (key4.pub);
	std::deque<std::shared_ptr<nano::block>> batch{ send2, send3, send4 };
	ASSERT_EQ (node.block_processor.add_many (batch, nano::block_source::live, nullptr, nullptr, std::string{ "batch" }).added, batch.size ());
	for (auto const & block : batch)
	{
		ASSERT_TIMELY (5s, node.block_or_pruned_exists (block->hash ()));
	}

	nano::keypair key5;
	auto send5 = make_send (key5.pub);
	auto result = node.block_processor.add_blocking (send5, nano::block_source::local, std::string{ "blocking" });
	ASSERT_TRUE (result.has_value ());
	ASSERT_EQ (result.value (), nano::block_status::progress);

	auto has_observed = [&] (nano::block_hash const & hash, std::string const & tag) {
		std::lock_guard<std::mutex> lock{ mutex };
		return std::any_of (observed.begin (), observed.end (), [&] (auto const & entry) {
			return entry.first == hash && entry.second == tag;
		});
	};

	ASSERT_TIMELY (5s, has_observed (send1->hash (), "single"));
	for (auto const & block : batch)
	{
		ASSERT_TIMELY (5s, has_observed (block->hash (), "batch"));
	}
	ASSERT_TIMELY (5s, has_observed (send5->hash (), "blocking"));
}

// When queue is full, add_blocking returns nullopt because the promise is destroyed unfulfilled
TEST (block_processor, add_blocking_overfill)
{
	nano::test::system system;

	nano::node_config node_config;
	// Queue size 0 guarantees immediate rejection
	node_config.block_processor->max_system_queue = 0;
	auto & node = *system.add_node (node_config);

	nano::keypair key;
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();

	// Block is dropped due to queue being full, promise is destroyed unfulfilled, add_blocking returns nullopt
	auto result = node.block_processor.add_blocking (send, nano::block_source::local);
	ASSERT_FALSE (result.has_value ());
	ASSERT_EQ (node.stats.count (nano::stat::type::block_processor, nano::stat::detail::overfill), 1);
}

// Batch add of a block chain with callback on the last block
TEST (block_processor, add_many)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	auto latest = nano::dev::genesis->hash ();
	auto balance = nano::dev::constants.genesis_amount;

	std::deque<std::shared_ptr<nano::block>> blocks;
	for (int n = 0; n < 5; ++n)
	{
		nano::keypair key;
		nano::block_builder builder;
		balance -= nano::Knano_ratio;
		auto send = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (latest)
					.representative (nano::dev::genesis_key.pub)
					.balance (balance)
					.link (key.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (latest))
					.build ();
		latest = send->hash ();
		blocks.push_back (send);
	}

	std::atomic<bool> callback_called{ false };
	std::atomic<nano::block_status> callback_status{};

	// All blocks queued under a single lock, callback attached to the last block
	auto result = node.block_processor.add_many (blocks, nano::block_source::live, nullptr, [&] (nano::block_status status) {
		callback_status = status;
		callback_called = true;
	});
	ASSERT_EQ (result.added, 5);
	ASSERT_EQ (result.overfill, 0);
	ASSERT_EQ (result.insufficient_work, 0);

	// Callback fires when the last block in the batch is processed
	ASSERT_TIMELY (5s, callback_called.load ());
	ASSERT_EQ (callback_status.load (), nano::block_status::progress);
	ASSERT_EQ (node.ledger.block_count (), 6);
	for (auto const & block : blocks)
	{
		ASSERT_TRUE (node.block_or_pruned_exists (block->hash ()));
	}
}

// Batch add with limited queue size, some blocks are dropped due to overfill
TEST (block_processor, add_many_overfill)
{
	nano::test::system system;

	nano::node_config node_config;
	// Only 4 blocks fit in the system queue, remaining will be dropped
	node_config.block_processor->max_system_queue = 4;
	auto & node = *system.add_node (node_config);

	auto latest = nano::dev::genesis->hash ();
	auto balance = nano::dev::constants.genesis_amount;

	std::deque<std::shared_ptr<nano::block>> blocks;
	for (int n = 0; n < 8; ++n)
	{
		nano::keypair key;
		nano::block_builder builder;
		balance -= nano::Knano_ratio;
		auto send = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (latest)
					.representative (nano::dev::genesis_key.pub)
					.balance (balance)
					.link (key.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (latest))
					.build ();
		latest = send->hash ();
		blocks.push_back (send);
	}

	// Not all blocks should fit, overfill stat tracks the dropped ones
	auto result = node.block_processor.add_many (blocks, nano::block_source::local);
	ASSERT_LT (result.added, 8);
	ASSERT_EQ (result.overfill, 8 - result.added);
	ASSERT_EQ (result.insufficient_work, 0);
	ASSERT_GT (node.stats.count (nano::stat::type::block_processor, nano::stat::detail::overfill), 0);
}

// Batch add with a mix of valid and invalid work blocks, only valid ones are queued
TEST (block_processor, add_many_mixed_work)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	auto latest = nano::dev::genesis->hash ();
	auto balance = nano::dev::constants.genesis_amount;

	// Use deterministic keys so block hashes (and therefore roots) are fixed across runs
	nano::keypair key1{ "1" };
	nano::keypair key2{ "2" };
	nano::keypair key3{ "3" };
	nano::block_builder builder;

	// Block 1: valid work
	balance -= nano::Knano_ratio;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (latest)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (balance)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (latest))
				 .build ();

	// Block 2: invalid work (will be skipped)
	balance -= nano::Knano_ratio;
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (balance)
				 .link (key2.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();

	// Block 3: valid work (will hit gap_previous since block 2 was skipped)
	balance -= nano::Knano_ratio;
	auto send3 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send2->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (balance)
				 .link (key3.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send2->hash ()))
				 .build ();

	auto result = node.block_processor.add_many ({ send1, send2, send3 }, nano::block_source::live);

	// Only 2 blocks should be queued (send2 has invalid work)
	ASSERT_EQ (result.added, 2);
	ASSERT_EQ (result.insufficient_work, 1);
	ASSERT_EQ (result.overfill, 0);
	ASSERT_EQ (node.stats.count (nano::stat::type::block_processor, nano::stat::detail::insufficient_work), 1);

	// Block 1 should be processed, block 2 was never queued
	ASSERT_TIMELY (5s, node.block_or_pruned_exists (send1->hash ()));
	ASSERT_FALSE (node.block_or_pruned_exists (send2->hash ()));
}

// Batch add with empty deque is a no-op
TEST (block_processor, add_many_empty)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	std::deque<std::shared_ptr<nano::block>> empty;
	auto result = node.block_processor.add_many (empty, nano::block_source::live);
	ASSERT_EQ (result.added, 0);
	ASSERT_EQ (result.overfill, 0);
	ASSERT_EQ (result.insufficient_work, 0);
	ASSERT_EQ (node.ledger.block_count (), 1);
}

/*
 * Tests that blocks are queued in separate fair queue buckets per (source, channel) origin and
 * that the size overloads read a single bucket, not an aggregate.
 */
TEST (block_processor, size_per_channel)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// A processor that never runs keeps queued blocks in place for deterministic size checks
	idle_block_processor idle{ node };

	auto channel1 = node.create_null_channel ();
	auto channel2 = node.create_null_channel ();

	auto latest = nano::dev::genesis->hash ();
	auto balance = nano::dev::constants.genesis_amount;
	auto make_send = [&] () {
		nano::keypair key;
		nano::block_builder builder;
		balance -= nano::Knano_ratio;
		auto send = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (latest)
					.representative (nano::dev::genesis_key.pub)
					.balance (balance)
					.link (key.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (latest))
					.build ();
		latest = send->hash ();
		return send;
	};

	// Same source split across two channel keys plus the null channel: three distinct buckets
	ASSERT_TRUE (idle.processor.add (make_send (), nano::block_source::bootstrap, channel1));
	ASSERT_TRUE (idle.processor.add (make_send (), nano::block_source::bootstrap, channel1));
	ASSERT_TRUE (idle.processor.add (make_send (), nano::block_source::bootstrap, channel1));
	ASSERT_TRUE (idle.processor.add (make_send (), nano::block_source::bootstrap, channel2));
	ASSERT_TRUE (idle.processor.add (make_send (), nano::block_source::bootstrap, channel2));
	ASSERT_TRUE (idle.processor.add (make_send (), nano::block_source::bootstrap));

	ASSERT_EQ (idle.processor.size (nano::block_source::bootstrap, channel1), 3);
	ASSERT_EQ (idle.processor.size (nano::block_source::bootstrap, channel2), 2);
	// The single argument overload reads the null channel bucket, not the sum across channels
	ASSERT_EQ (idle.processor.size (nano::block_source::bootstrap), 1);
	ASSERT_EQ (idle.processor.size (), 6);

	// Same channel under a different source is yet another bucket
	ASSERT_EQ (idle.processor.size (nano::block_source::live, channel1), 0);
}

TEST (block_processor, backlog_throttling)
{
	nano::test::system system;

	nano::node_config node_config;
	// Backlog won't be rolled back, as we want to test the throttling works when backlog is exceeded
	node_config.max_backlog = 5;
	node_config.backlog_scan->enable = false;
	node_config.bounded_backlog->enable = false; // Disable rollbacks
	// Allow at most 4 blocks per second when throttling
	node_config.block_processor->batch_size = 1;
	node_config.block_processor->backlog_throttle = 500ms;
	auto & node = *system.add_node (node_config);

	const int howmany_blocks = 2;
	const int howmany_chains = 5;

	auto chains = nano::test::setup_chains (system, node, howmany_chains, howmany_blocks, nano::dev::genesis_key, /* do not confirm */ false);

	ASSERT_TIMELY_EQ (20s, node.ledger.block_count (), 21);

	// Prepare live spam blocks
	int const spam_count = 20;

	auto latest = node.latest (nano::dev::genesis_key.pub);
	auto balance = node.balance (nano::dev::genesis_key.pub);

	std::vector<std::shared_ptr<nano::block>> blocks;
	for (int n = 0; n < spam_count; ++n)
	{
		nano::keypair throwaway;
		nano::block_builder builder;

		balance -= 1;
		auto send = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (latest)
					.representative (nano::dev::genesis_key.pub)
					.balance (balance)
					.link (throwaway.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (latest))
					.build ();

		latest = send->hash ();

		blocks.push_back (send);
	}

	// Send them to the node as live blocks
	nano::test::process_live (node, blocks);

	// Ensure no more than 10 blocks are processed in 5 seconds
	ASSERT_NEVER (5s, node.ledger.block_count () > 21 + 10);
}

/*
 * Tests that a stopped processor refuses a block instead of queueing work nobody will process,
 * so a blocking add returns nullopt at once rather than waiting for a result that never comes.
 */
TEST (block_processor, add_after_stop)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// Two distinct sends from genesis, one for the async add and one for the blocking add
	auto const work = *system.work.generate (nano::dev::genesis->hash ());
	auto make_send = [&] () {
		nano::keypair key;
		nano::block_builder builder;
		return builder
		.state ()
		.account (nano::dev::genesis_key.pub)
		.previous (nano::dev::genesis->hash ())
		.representative (nano::dev::genesis_key.pub)
		.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
		.link (key.pub)
		.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
		.work (work)
		.build ();
	};

	node.block_processor.stop ();

	// An async add reports the drop
	ASSERT_FALSE (node.block_processor.add (make_send (), nano::block_source::local));

	// A blocking add returns without a result
	ASSERT_FALSE (node.block_processor.add_blocking (make_send (), nano::block_source::local).has_value ());

	// Nothing was queued, and both refusals are counted as stopped rather than as overfill
	ASSERT_EQ (0, node.block_processor.size ());
	ASSERT_EQ (2, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::stopped));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::overfill));
}

/*
 * Tests that a blocking add whose block is still queued when the processor stops returns nullopt,
 * instead of waiting forever on a result promise the stopped processor would never set.
 */
TEST (block_processor, add_blocking_released_on_stop)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// A processor that never runs keeps the block queued until it stops
	idle_block_processor idle{ node };

	nano::keypair key;
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();

	// The blocking add waits on another thread, it returns only once the block's result promise is set or broken
	std::atomic<bool> returned{ false };
	std::optional<nano::block_status> result;
	std::thread waiter{ [&] () {
		result = idle.processor.add_blocking (send, nano::block_source::local);
		returned = true;
	} };

	// Once the block is queued, only stop () can release the waiter
	ASSERT_TIMELY_EQ (5s, idle.processor.size (), 1);
	ASSERT_FALSE (returned);

	// Stopping drops the queued block, which releases the waiter without a result
	idle.processor.stop ();
	ASSERT_TIMELY (5s, returned);
	waiter.join ();
	ASSERT_FALSE (result.has_value ());
	ASSERT_EQ (0, idle.processor.size ());
	ASSERT_EQ (1, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::stopped));
}

/*
 * Signatures are verified ahead of the ledger write for legacy and state blocks alike, a bad one only affects its own chain
 */
TEST (block_processor, bad_signature_in_batch)
{
	nano::test::system system;

	nano::node_config node_config;
	node_config.block_processor->verification_threads = 2;
	auto & node = *system.add_node (node_config);

	nano::block_builder builder;
	std::deque<std::shared_ptr<nano::block>> blocks;

	// A legacy block first, its signer is only known through the ledger
	auto change = builder
				  .change ()
				  .previous (nano::dev::genesis->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*system.work.generate (nano::dev::genesis->hash ()))
				  .build ();
	blocks.push_back (change);

	auto latest = change->hash ();
	auto balance = nano::dev::constants.genesis_amount;
	for (int n = 0; n < 11; ++n)
	{
		nano::keypair key;
		balance -= 1;
		auto send = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (latest)
					.representative (nano::dev::genesis_key.pub)
					.balance (balance)
					.link (key.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (latest))
					.build ();
		latest = send->hash ();
		// Corrupt one signature in the middle, everything after it gaps on its predecessor
		if (n == 6)
		{
			send->signature.bytes[0] ^= 1;
		}
		blocks.push_back (send);
	}

	auto result = node.block_processor.add_many (blocks, nano::block_source::live);
	ASSERT_EQ (result.added, 12);

	ASSERT_TIMELY_EQ (5s, 7, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::progress));
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::bad_signature));
	ASSERT_TIMELY_EQ (5s, 4, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::gap_previous));
	ASSERT_EQ (node.ledger.block_count (), 8);
	// The result counters move inside the write transaction, the store shows the blocks only once it commits
	ASSERT_TIMELY (5s, node.block_or_pruned_exists (blocks[6]->hash ()));
	ASSERT_FALSE (node.block_or_pruned_exists (blocks[7]->hash ()));

	// Every signer was resolved ahead of the write, the legacy block through its predecessor and the state blocks through their account
	ASSERT_EQ (12, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::signature_checked));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::signer_unresolved));
}

/*
 * Signers that need a predecessor still inside the batch are left to the ledger, every block must land and the counters must say which path each took
 */
TEST (block_processor, unresolved_signers_in_batch)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	nano::keypair key;
	nano::block_builder builder;
	auto const epoch_link = node.ledger.epoch_link (nano::epoch::epoch_1);

	// A legacy chain on the genesis account followed by an epoch block, only the first block's predecessor is in the ledger
	auto send = builder
				.send ()
				.previous (nano::dev::genesis->hash ())
				.destination (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();
	auto receive = builder
				   .receive ()
				   .previous (send->hash ())
				   .source (send->hash ())
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*system.work.generate (send->hash ()))
				   .build ();
	auto change = builder
				  .change ()
				  .previous (receive->hash ())
				  .representative (key.pub)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*system.work.generate (receive->hash ()))
				  .build ();
	auto epoch = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (change->hash ())
				 .representative (key.pub)
				 .balance (nano::dev::constants.genesis_amount)
				 .link (epoch_link)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (change->hash ()))
				 .build ();

	std::deque<std::shared_ptr<nano::block>> blocks{ send, receive, change, epoch };
	auto result = node.block_processor.add_many (blocks, nano::block_source::live);
	ASSERT_EQ (result.added, 4);

	ASSERT_TIMELY_EQ (5s, 4, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::progress));
	ASSERT_EQ (node.ledger.block_count (), 5);

	// All four were pushed under one lock and formed one batch, so only the send's signer was known ahead of the write
	ASSERT_EQ (1, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::signature_checked));
	ASSERT_EQ (3, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::signer_unresolved));
}

/*
 * The same block queued twice in one batch is checked twice but enters the ledger once, the second copy is old
 */
TEST (block_processor, duplicate_in_batch)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	nano::keypair key;
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();

	std::deque<std::shared_ptr<nano::block>> blocks{ send, send };
	auto result = node.block_processor.add_many (blocks, nano::block_source::live);
	ASSERT_EQ (result.added, 2);

	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::progress));
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::old));
	ASSERT_EQ (node.ledger.block_count (), 2);

	// Each copy carried its own context and was checked on its own
	ASSERT_EQ (2, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::signature_checked));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::signer_unresolved));
}

/*
 * An epoch block arriving before its predecessor gaps with its signer unresolved, and is checked ahead of the write once unchecked requeues it
 */
TEST (block_processor, unchecked_requeue_epoch)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	nano::keypair key;
	nano::block_builder builder;
	auto const epoch_link = node.ledger.epoch_link (nano::epoch::epoch_1);
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();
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
	auto epoch = builder
				 .state ()
				 .account (key.pub)
				 .previous (open->hash ())
				 .representative (key.pub)
				 .balance (1)
				 .link (epoch_link)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (open->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, node.process (send));

	// The epoch block gaps and waits in unchecked, its signer could not be resolved
	node.block_processor.add (epoch, nano::block_source::live);
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::gap_previous));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::signature_checked));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::signer_unresolved));

	// Its predecessor lands and the requeued epoch block is checked ahead of the write this time
	node.block_processor.add (open, nano::block_source::live);
	ASSERT_TIMELY (5s, node.block_or_pruned_exists (epoch->hash ()));
	ASSERT_TIMELY_EQ (5s, 2, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::progress));
	ASSERT_EQ (2, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::signature_checked));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::signer_unresolved));
}

/*
 * A forced fork rolls back the predecessor of a queued epoch block, whichever is processed first the epoch block must end up outside the ledger without a bad signature
 */
TEST (block_processor, forced_rollback_in_batch)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	nano::keypair key1;
	nano::keypair key2;
	nano::block_builder builder;
	auto const epoch_link = node.ledger.epoch_link (nano::epoch::epoch_1);
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.link (key1.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();
	auto open = builder
				.state ()
				.account (key1.pub)
				.previous (0)
				.representative (key1.pub)
				.balance (1)
				.link (send->hash ())
				.sign (key1.prv, key1.pub)
				.work (*system.work.generate (key1.pub))
				.build ();
	auto fork = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 2)
				.link (key2.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();
	auto epoch = builder
				 .state ()
				 .account (key1.pub)
				 .previous (open->hash ())
				 .representative (key1.pub)
				 .balance (1)
				 .link (epoch_link)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (open->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, node.process (send));
	ASSERT_EQ (nano::block_status::progress, node.process (open));

	// Force the fork and queue the epoch block right behind it, the queue decides which of the two is processed first
	node.block_processor.force (fork);
	node.block_processor.add (epoch, nano::block_source::live);

	// Either the epoch block gaps on the vanished predecessor, or it lands first and is rolled back together with it
	ASSERT_TIMELY (5s, node.block_or_pruned_exists (fork->hash ()));
	ASSERT_TIMELY_EQ (5s, 2, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::progress) + node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::gap_previous));
	ASSERT_FALSE (node.block_or_pruned_exists (send->hash ()));
	ASSERT_FALSE (node.block_or_pruned_exists (open->hash ()));
	ASSERT_FALSE (node.block_or_pruned_exists (epoch->hash ()));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::bad_signature));
	ASSERT_EQ (node.ledger.block_count (), 2);

	// The replacement is one ledger rollback, counted as a forced one too, and its notification once the observers saw it
	ASSERT_EQ (1, node.stats.count (nano::stat::type::ledger, nano::stat::detail::rollback));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::forced_rollback));
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::notify_rolled_back));
}

/*
 * A state block of an account that is not open yet, on top of another account's block, has nothing to wait for: its previous block is in the ledger already
 * It is refused over its position instead of being kept in unchecked, while a block whose previous block has not arrived is kept there and lands once it does
 * The block processor counts a batch as notified after its results were handled, so unchecked is looked at once the block's batch is counted
 */
TEST (block_processor, predecessor_other_account_not_kept)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// Two sends to an account that is not open yet
	nano::keypair key;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 3)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, node.process (send1));
	ASSERT_EQ (nano::block_status::progress, node.process (send2));

	// A block of that account on top of the other account's head is refused over its position, and unchecked does not keep it
	auto misplaced = builder
					 .state ()
					 .account (key.pub)
					 .previous (send2->hash ())
					 .representative (key.pub)
					 .balance (2)
					 .link (send2->hash ())
					 .sign (key.prv, key.pub)
					 .work (*system.work.generate (send2->hash ()))
					 .build ();
	node.block_processor.add (misplaced, nano::block_source::live);
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::notify_processed));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::block_position));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::gap_previous));
	ASSERT_EQ (0, node.unchecked.count ());

	// The account's own second block, whose first has not arrived, is kept
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (1)
				.link (send1->hash ())
				.sign (key.prv, key.pub)
				.work (*system.work.generate (key.pub))
				.build ();
	auto receive = builder
				   .state ()
				   .account (key.pub)
				   .previous (open->hash ())
				   .representative (key.pub)
				   .balance (3)
				   .link (send2->hash ())
				   .sign (key.prv, key.pub)
				   .work (*system.work.generate (open->hash ()))
				   .build ();
	node.block_processor.add (receive, nano::block_source::live);
	ASSERT_TIMELY_EQ (5s, 2, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::notify_processed));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::gap_previous));
	ASSERT_TRUE (node.unchecked.exists (nano::unchecked_key{ open->hash (), receive->hash () }));

	// Once the first block arrives the second lands after it
	node.block_processor.add (open, nano::block_source::live);
	ASSERT_TIMELY (5s, node.block_or_pruned_exists (receive->hash ()));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::block_position));
}

/*
 * A block of any type whose signature does not verify costs the peer that delivered it its connection, and the same block from no peer penalizes nobody
 */
TEST (block_processor, bad_signature_penalizes_peer)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	nano::keypair key;
	nano::block_builder builder;

	// A state send and a legacy send from genesis, each with one bit of its signature flipped
	auto state = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();
	state->signature.bytes[0] ^= 1;
	auto legacy = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (key.pub)
				  .balance (nano::dev::constants.genesis_amount - 1)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*system.work.generate (nano::dev::genesis->hash ()))
				  .build ();
	legacy->signature.bytes[0] ^= 1;

	// Queued without a channel, the state block is refused and nobody is penalized
	ASSERT_TRUE (node.block_processor.add (state, nano::block_source::live));
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::peer_penalties, nano::stat::detail::ignored));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::bad_signature));

	// Delivered by a peer, it is held against the peer, whose connection is closed
	nano::test::peer first{ node };
	ASSERT_TRUE (first.handshake ());
	ASSERT_TRUE (node.block_processor.add (state, nano::block_source::live, node.network.find_node_id (first.node_id ())));
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::peer_penalties, nano::stat::detail::warned));
	ASSERT_EQ (2, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::bad_signature));
	ASSERT_TIMELY (5s, !first.alive ());

	// The legacy block from a second peer at the same address is the second strike, which bans the address
	nano::test::peer second{ node };
	ASSERT_TRUE (second.handshake ());
	ASSERT_TRUE (node.block_processor.add (legacy, nano::block_source::live, node.network.find_node_id (second.node_id ())));
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::peer_penalties, nano::stat::detail::banned));
	ASSERT_EQ (3, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::bad_signature));
	ASSERT_EQ (3, node.stats.count (nano::stat::type::peer_penalties_offense, nano::stat::detail::block_signature));
	ASSERT_TIMELY (5s, !second.alive ());
}

/*
 * A badly signed state block whose link reads like an epoch link could be a block of an epoch this node does not know, so it is refused without a penalty for the peer that delivered it
 * With any other link it is held against the peer, even when the node lacks the block before it
 */
TEST (block_processor, bad_signature_could_be_epoch)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	nano::keypair key;
	nano::keypair other;
	nano::block_builder builder;

	// A peer the node holds a channel to
	nano::test::peer peer{ node };
	ASSERT_TRUE (peer.handshake ());
	auto const channel = node.network.find_node_id (peer.node_id ());
	ASSERT_NE (nullptr, channel);

	// The genesis account's balance kept under the link of an epoch the node does not know, signed by a key it does not know either
	auto unknown_epoch = builder
						 .state ()
						 .account (nano::dev::genesis_key.pub)
						 .previous (nano::dev::genesis->hash ())
						 .representative (nano::dev::genesis_key.pub)
						 .balance (nano::dev::constants.genesis_amount)
						 .link (nano::link{ "epoch v99 block" })
						 .sign (key.prv, key.pub)
						 .work (*system.work.generate (nano::dev::genesis->hash ()))
						 .build ();
	// The same under the link of an epoch the node knows, signed by a key that is not the epoch signer's
	auto known_epoch = builder
					   .state ()
					   .account (nano::dev::genesis_key.pub)
					   .previous (nano::dev::genesis->hash ())
					   .representative (nano::dev::genesis_key.pub)
					   .balance (nano::dev::constants.genesis_amount)
					   .link (node.ledger.epoch_link (nano::epoch::epoch_1))
					   .sign (key.prv, key.pub)
					   .work (*system.work.generate (nano::dev::genesis->hash ()))
					   .build ();

	// Both fail on their signature, and neither is held against the peer
	auto const result = node.block_processor.add_many ({ unknown_epoch, known_epoch }, nano::block_source::live, channel);
	ASSERT_EQ (2, result.added);
	ASSERT_TIMELY_EQ (5s, 2, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::could_be_epoch));
	ASSERT_EQ (2, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::bad_signature));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::peer_penalties_offense, nano::stat::detail::block_signature));
	ASSERT_TRUE (channel->alive ());
	ASSERT_TRUE (peer.alive ());

	// A send names the account that has to sign it, so without the block before it a bad signature still closes the peer's connection
	auto const missing = nano::block_hash{ 1 };
	auto send = builder
				.state ()
				.account (key.pub)
				.previous (missing)
				.representative (key.pub)
				.balance (1)
				.link (other.pub)
				.sign (other.prv, other.pub)
				.work (*system.work.generate (missing))
				.build ();
	ASSERT_TRUE (node.block_processor.add (send, nano::block_source::live, channel));
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::peer_penalties, nano::stat::detail::warned));
	ASSERT_EQ (3, node.stats.count (nano::stat::type::block_processor_result, nano::stat::detail::bad_signature));
	ASSERT_EQ (2, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::could_be_epoch));
	ASSERT_TIMELY (5s, !peer.alive ());
}
