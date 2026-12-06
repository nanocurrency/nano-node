#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/stats.hpp>
#include <nano/node/active_elections.hpp>
#include <nano/node/election.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/online_reps.hpp>
#include <nano/node/repcrawler.hpp>
#include <nano/node/transport/fake.hpp>
#include <nano/node/vote_context.hpp>
#include <nano/node/vote_processor.hpp>
#include <nano/node/vote_router.hpp>
#include <nano/node/wallet.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/vote.hpp>
#include <nano/test_common/chains.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <thread>

TEST (online_reps, basic)
{
	nano::test::system system;
	auto & node1 = *system.add_node ();
	// 1 sample of minimum weight
	ASSERT_EQ (node1.config.online_weight_minimum, node1.online_reps.trended ());
	ASSERT_EQ (0, node1.online_reps.online ());
	node1.online_reps.observe (nano::dev::genesis_key.pub);
	ASSERT_EQ (nano::dev::constants.genesis_amount, node1.online_reps.online ());
	// 1 minimum, 1 maximum
	node1.online_reps.force_sample ();
	ASSERT_EQ (nano::dev::constants.genesis_amount, node1.online_reps.trended ());
	// Clearing simulates all reps going offline (network error, etc)
	// Should remain at the latest trended weight until enough weight reconnects
	node1.online_reps.clear ();
	node1.online_reps.force_sample ();
	ASSERT_EQ (nano::dev::constants.genesis_amount, node1.online_reps.trended ());
}

TEST (online_reps, rep_crawler)
{
	nano::test::system system;
	nano::node_flags flags;
	flags.disable_rep_crawler = true;
	auto & node1 = *system.add_node (flags);
	auto vote = std::make_shared<nano::vote> (nano::dev::genesis_key.pub, nano::dev::genesis_key.prv, nano::milliseconds_since_epoch (), 0, std::vector<nano::block_hash>{ nano::dev::genesis->hash () });
	ASSERT_EQ (0, node1.online_reps.online ());
	// Without rep crawler
	node1.vote_processor.vote_blocking (vote, std::make_shared<nano::transport::fake::channel> (node1));
	ASSERT_EQ (0, node1.online_reps.online ());
	// After inserting to rep crawler
	auto channel = std::make_shared<nano::transport::fake::channel> (node1);
	node1.rep_crawler.force_query (nano::dev::genesis->hash (), channel);
	node1.vote_processor.vote_blocking (vote, channel);
	ASSERT_EQ (nano::dev::constants.genesis_amount, node1.online_reps.online ());
}

TEST (online_reps, election)
{
	nano::test::system system;
	nano::node_flags flags;
	flags.disable_rep_crawler = true;
	auto & node1 = *system.add_node (flags);
	// Start election
	nano::keypair key;
	nano::state_block_builder builder;
	auto send1 = builder.make_block ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*node1.work_generate_blocking (nano::dev::genesis->hash ()))
				 .build ();
	node1.process_active (send1);
	ASSERT_TIMELY_EQ (5s, 1, node1.active.size ());
	// Process vote for ongoing election
	auto vote = std::make_shared<nano::vote> (nano::dev::genesis_key.pub, nano::dev::genesis_key.prv, nano::milliseconds_since_epoch (), 0, std::vector<nano::block_hash>{ send1->hash () });
	ASSERT_EQ (0, node1.online_reps.online ());
	node1.vote_processor.vote_blocking (vote, std::make_shared<nano::transport::fake::channel> (node1));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, node1.online_reps.online ());
}

/*
 * A vote is observed once whatever the number of its hashes an election holds, and not at all when none does.
 * The representative is observed before the elections get the vote, so their quorum check already counts it.
 */
TEST (online_reps, vote_observed_once)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.vote_cache_processor->enable = false; // Each election start queues a cache lookup that could deliver the cached vote a second time
	nano::node_flags flags;
	flags.disable_rep_crawler = true;
	auto & node = *system.add_node (config, flags);

	auto blocks = nano::test::setup_independent_blocks (system, node, 3);
	ASSERT_TRUE (nano::test::start_elections (system, node, blocks));
	std::vector<nano::block_hash> hashes;
	for (auto const & block : blocks)
	{
		hashes.push_back (block->hash ());
	}

	// A vote no election holds says nothing about its representative
	auto unmatched = nano::test::make_vote (nano::dev::genesis_key, std::vector<nano::block_hash>{ nano::block_hash{ 1 } }, 1024 * 1024);
	node.vote_router.vote (unmatched);
	ASSERT_EQ (0, node.stats.count (nano::stat::type::online_reps, nano::stat::detail::rep_new));
	ASSERT_EQ (0, node.online_reps.online ());

	nano::test::shared_flag online_before_elections;
	node.vote_router.vote_matched.add ([&node, online_before_elections] (nano::vote_context const &) {
		// Registered after the node's own observer
		if (node.online_reps.online () > 0)
		{
			online_before_elections.set ();
		}
	});

	// One vote for all three blocks adds the representative once, the elections that record it do not observe it again
	auto vote = nano::test::make_vote (nano::dev::genesis_key, hashes, 2 * 1024 * 1024);
	auto const results = node.vote_router.vote (vote);
	ASSERT_EQ (3, results.size ());
	ASSERT_TRUE (online_before_elections.is_set ());
	ASSERT_EQ (1, node.stats.count (nano::stat::type::online_reps, nano::stat::detail::rep_new));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::online_reps, nano::stat::detail::rep_update));
	ASSERT_GT (node.online_reps.online (), 0);
}

// Online reps should be able to observe remote representative
TEST (online_reps, observe)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	ASSERT_EQ (0, node.online_reps.online ());

	// Add genesis representative
	auto & node_rep = *system.add_node ();
	system.wallet (1)->insert_adhoc (nano::dev::genesis_key.prv);

	// The node should see that weight as online
	ASSERT_TIMELY_EQ (10s, node.online_reps.online (), nano::dev::constants.genesis_amount);
	ASSERT_ALWAYS_EQ (1s, node.online_reps.online (), nano::dev::constants.genesis_amount);
}

TEST (online_reps, observe_multiple)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	ASSERT_EQ (0, node.online_reps.online ());

	auto & node_rep1 = *system.add_node (); // key1
	auto & node_rep2 = *system.add_node (); // key2 & key3

	auto const weight_1 = nano::nano_ratio * 1000;
	auto const weight_2 = nano::nano_ratio * 1000000;
	auto const weight_3 = nano::nano_ratio * 10000000;

	nano::keypair key1, key2, key3;

	// Distribute genesis voting weight
	{
		nano::block_builder builder;
		auto send1 = builder.state ()
					 .account (nano::dev::genesis_key.pub)
					 .previous (nano::dev::genesis->hash ())
					 .representative (nano::dev::genesis_key.pub)
					 .balance (nano::dev::constants.genesis_amount - weight_1)
					 .link (key1.pub)
					 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					 .work (*system.work.generate (nano::dev::genesis->hash ()))
					 .build ();
		auto send2 = builder.state ()
					 .account (nano::dev::genesis_key.pub)
					 .previous (send1->hash ())
					 .representative (nano::dev::genesis_key.pub)
					 .balance (nano::dev::constants.genesis_amount - weight_1 - weight_2)
					 .link (key2.pub)
					 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					 .work (*system.work.generate (send1->hash ()))
					 .build ();
		auto send3 = builder.state ()
					 .account (nano::dev::genesis_key.pub)
					 .previous (send2->hash ())
					 .representative (nano::dev::genesis_key.pub)
					 .balance (nano::dev::constants.genesis_amount - weight_1 - weight_2 - weight_3)
					 .link (key3.pub)
					 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					 .work (*system.work.generate (send2->hash ()))
					 .build ();
		auto open1 = builder.state ()
					 .account (key1.pub)
					 .previous (0)
					 .representative (key1.pub)
					 .balance (weight_1)
					 .link (send1->hash ())
					 .sign (key1.prv, key1.pub)
					 .work (*system.work.generate (key1.pub))
					 .build ();
		auto open2 = builder.state ()
					 .account (key2.pub)
					 .previous (0)
					 .representative (key2.pub)
					 .balance (weight_2)
					 .link (send2->hash ())
					 .sign (key2.prv, key2.pub)
					 .work (*system.work.generate (key2.pub))
					 .build ();
		auto open3 = builder.state ()
					 .account (key3.pub)
					 .previous (0)
					 .representative (key3.pub)
					 .balance (weight_3)
					 .link (send3->hash ())
					 .sign (key3.prv, key3.pub)
					 .work (*system.work.generate (key3.pub))
					 .build ();
		ASSERT_TRUE (nano::test::process (node_rep1, { send1, send2, send3, open1, open2, open3 }));
		ASSERT_TRUE (nano::test::process (node_rep2, { send1, send2, send3, open1, open2, open3 }));
	}

	// Add rep keys to nodes
	system.wallet (1)->insert_adhoc (key1.prv);
	system.wallet (2)->insert_adhoc (key2.prv);
	system.wallet (2)->insert_adhoc (key3.prv);

	ASSERT_TIMELY_EQ (10s, node.online_reps.online (), weight_1 + weight_2 + weight_3);
	ASSERT_ALWAYS_EQ (1s, node.online_reps.online (), weight_1 + weight_2 + weight_3);
}

// Online weight calculation should include local representative
TEST (online_reps, observe_local)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	ASSERT_EQ (0, node.online_reps.online ());
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	ASSERT_TIMELY_EQ (10s, node.online_reps.online (), nano::dev::constants.genesis_amount);
	ASSERT_ALWAYS_EQ (1s, node.online_reps.online (), nano::dev::constants.genesis_amount);
}

// Online weight calculation should include slower but active representatives
TEST (online_reps, observe_slow)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	ASSERT_EQ (0, node.online_reps.online ());

	// Enough to reach quorum by a single vote
	auto const weight = nano::nano_ratio * 80000000;

	nano::keypair key1, key2; // Fast and slow reps

	// Distribute genesis voting weight
	nano::block_builder builder;
	auto send1 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - weight)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - weight * 2)
				 .link (key2.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send1->hash ()))
				 .build ();
	auto open1 = builder.state ()
				 .account (key1.pub)
				 .previous (0)
				 .representative (key1.pub)
				 .balance (weight)
				 .link (send1->hash ())
				 .sign (key1.prv, key1.pub)
				 .work (*system.work.generate (key1.pub))
				 .build ();
	auto open2 = builder.state ()
				 .account (key2.pub)
				 .previous (0)
				 .representative (key2.pub)
				 .balance (weight)
				 .link (send2->hash ())
				 .sign (key2.prv, key2.pub)
				 .work (*system.work.generate (key2.pub))
				 .build ();
	ASSERT_TRUE (nano::test::process (node, { send1, send2, open1, open2 }));
	nano::test::confirm (node, { send1, send2, open1, open2 });

	ASSERT_TIMELY_EQ (5s, node.active.size (), 0);

	// Add a block that we can vote on
	auto send_dummy = builder.state ()
					  .account (nano::dev::genesis_key.pub)
					  .previous (send2->hash ())
					  .representative (nano::dev::genesis_key.pub)
					  .balance (nano::dev::constants.genesis_amount - weight * 2 - nano::nano_ratio)
					  .link (nano::keypair{}.pub)
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (*system.work.generate (send2->hash ()))
					  .build ();
	ASSERT_TRUE (nano::test::process (node, { send_dummy }));

	// Wait for election for the block to be activated
	std::shared_ptr<nano::election> election;
	ASSERT_TIMELY (5s, election = node.active.election (send_dummy->qualified_root ()));
	ASSERT_TRUE (election->contains_block (send_dummy->hash ()));

	// Issue vote from a fast rep
	auto vote_fast = nano::test::make_final_vote (key1, { send_dummy });
	node.vote_processor.vote_blocking (vote_fast, nano::test::fake_channel (node));

	ASSERT_TIMELY (5s, election->confirmed ());
	ASSERT_TIMELY (5s, !node.active.active (send_dummy->qualified_root ())); // No longer present in AEC
	ASSERT_TIMELY_EQ (5s, node.online_reps.online (), weight);

	// Issue vote from a slow rep
	auto vote_slow = nano::test::make_final_vote (key2, { send_dummy });
	node.vote_processor.vote_blocking (vote_slow, nano::test::fake_channel (node));

	// The slow rep weight should still be counted as online, even though it arrived slightly after the election already reached quorum
	ASSERT_TIMELY_EQ (5s, node.online_reps.online (), weight * 2);
}

// Test that online weight recalculates when existing representative weights change
TEST (online_reps, weight_change_recalculation)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	ASSERT_EQ (0, node.online_reps.online ());

	nano::keypair key1, key2;
	auto const initial_weight = nano::nano_ratio * 1000;
	auto const additional_weight = nano::nano_ratio * 2000;

	// Create initial distribution
	nano::block_builder builder;
	auto send1 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - initial_weight)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto open1 = builder.state ()
				 .account (key1.pub)
				 .previous (0)
				 .representative (key1.pub)
				 .balance (initial_weight)
				 .link (send1->hash ())
				 .sign (key1.prv, key1.pub)
				 .work (*system.work.generate (key1.pub))
				 .build ();
	ASSERT_TRUE (nano::test::process (node, { send1, open1 }));

	// Observe the representative - should register initial weight
	node.online_reps.observe (key1.pub);
	ASSERT_EQ (initial_weight, node.online_reps.online ());

	// Create additional weight delegation to the same representative
	auto send2 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - initial_weight - additional_weight)
				 .link (key2.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send1->hash ()))
				 .build ();
	auto open2 = builder.state ()
				 .account (key2.pub)
				 .previous (0)
				 .representative (key1.pub) // Delegate to key1
				 .balance (additional_weight)
				 .link (send2->hash ())
				 .sign (key2.prv, key2.pub)
				 .work (*system.work.generate (key2.pub))
				 .build ();
	ASSERT_TRUE (nano::test::process (node, { send2, open2 }));

	// Observe the same representative again (simulating a vote from existing rep)
	// This should trigger recalculation and pick up the new weight
	node.online_reps.observe (key1.pub);

	// The bug was that online weight would not recalculate for existing representatives
	// With the fix, it should now reflect the updated weight
	ASSERT_TIMELY_EQ (5s, node.online_reps.online (), initial_weight + additional_weight);
}

/*
 * The online weight is one consistent snapshot of the observed reps: a weight moving between two of them is never counted twice or dropped.
 * Since the quorum threshold is derived from this total, a torn read would skew it for a whole sampling period.
 * A writer shuffles weight between two reps while a reader keeps re-observing both and checking the total.
 */
TEST (online_reps, weight_snapshot)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	nano::keypair rep1, rep2;
	auto const weight1 = nano::nano_ratio * 1000;
	auto const weight2 = nano::nano_ratio * 500;
	auto const amount = nano::nano_ratio * 100; // Both reps stay above the vote weight minimum throughout
	auto const total = weight1 + weight2;

	{
		auto transaction = node.ledger.tx_begin_write ();
		node.ledger.rep_weights.add (transaction, rep1.pub, weight1);
		node.ledger.rep_weights.add (transaction, rep2.pub, weight2);
	}

	size_t const rounds{ 100 };
	std::atomic<bool> done{ false };
	std::atomic<size_t> reads{ 0 };
	std::atomic<size_t> inconsistent{ 0 };

	// Each update is followed by at least one snapshot before the next, so the reader keeps pace with the writer and cannot miss the run
	auto await_read = [&] {
		auto const target = reads.load () + 1;
		while (reads.load () < target)
		{
			std::this_thread::yield ();
		}
	};

	// The write transaction is opened on the writer thread, as the store requires
	std::thread writer ([&] {
		auto transaction = node.ledger.tx_begin_write ();
		for (size_t i = 0; i < rounds; ++i)
		{
			node.ledger.rep_weights.move (transaction, rep1.pub, rep2.pub, amount);
			await_read ();
			node.ledger.rep_weights.move (transaction, rep2.pub, rep1.pub, amount);
			await_read ();
		}
		done = true;
	});

	// Observing a new rep recalculates the online total, so clearing and re-observing both reps recomputes it from scratch each time
	std::thread reader ([&] {
		while (!done)
		{
			node.online_reps.clear ();
			node.online_reps.observe (rep1.pub);
			node.online_reps.observe (rep2.pub);
			++reads;
			if (node.online_reps.online () != total)
			{
				++inconsistent;
			}
		}
	});

	writer.join ();
	reader.join ();

	ASSERT_EQ (0, inconsistent.load ());
	ASSERT_GE (reads.load (), 2 * rounds);
	ASSERT_EQ (total, node.online_reps.online ());
}

// The principal minimum is the trended online stake divided by the principal weight factor, both from the same reading
TEST (online_reps, online_stake)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// Nothing votes, so the trended stake is the configured floor
	auto const stake = node.online_reps.online_stake ();
	ASSERT_EQ (node.config.online_weight_minimum.number (), stake.trended);

	// The principal minimum is derived from that same trended stake
	ASSERT_EQ (stake.trended / node.network_params.network.principal_weight_factor, stake.principal_minimum);

	// The node reports the same principal minimum
	ASSERT_EQ (stake.principal_minimum, node.minimum_principal_weight ());
}

// A weight is principal exactly when it earns a tier, and every tier is measured against the trended stake
TEST (online_reps, online_stake_classifies_weight)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	auto const stake = node.online_reps.online_stake ();

	// No weight is neither principal nor tiered
	ASSERT_FALSE (stake.principal (0));
	ASSERT_EQ (nano::rep_tier::none, stake.tier (0));

	// Exactly the principal minimum is still below the line for both
	ASSERT_FALSE (stake.principal (stake.principal_minimum));
	ASSERT_EQ (nano::rep_tier::none, stake.tier (stake.principal_minimum));

	// One raw above the minimum is principal and in the lowest tier at once
	ASSERT_TRUE (stake.principal (stake.principal_minimum + 1));
	ASSERT_EQ (nano::rep_tier::tier_1, stake.tier (stake.principal_minimum + 1));

	// The higher tiers start just above 1% and just above 5% of the same trended stake
	ASSERT_EQ (nano::rep_tier::tier_1, stake.tier (stake.trended / 100));
	ASSERT_EQ (nano::rep_tier::tier_2, stake.tier (stake.trended / 100 + 1));
	ASSERT_EQ (nano::rep_tier::tier_2, stake.tier (stake.trended / 20));
	ASSERT_EQ (nano::rep_tier::tier_3, stake.tier (stake.trended / 20 + 1));
}

/*
 * A representative stays online for as long as an election holds its vote.
 * The election weighs that vote until it ends, so the quorum delta has to count the representative for just as long.
 */
TEST (online_reps, election_vote_stays_online)
{
	nano::test::system system;
	nano::node_flags flags;
	flags.disable_rep_crawler = true; // Only a vote that reaches an election marks its representative as online
	auto & node = *system.add_node (flags);

	// An election that a single non-final vote cannot confirm
	auto blocks = nano::test::setup_independent_blocks (system, node, 1);
	ASSERT_TRUE (nano::test::start_elections (system, node, blocks));
	auto const block = blocks.front ();

	// The vote reaches the election and marks its representative as online
	auto vote = nano::test::make_vote (nano::dev::genesis_key, blocks, /* timestamp */ 1024 * 1024);
	node.vote_router.vote (vote);
	auto const online = node.online_reps.online ();
	ASSERT_GT (online, 0);

	// Several sampling periods pass, each one dropping the representatives that were quiet for too long
	ASSERT_ALWAYS_EQ (node.network_params.node.weight_interval * 4, online, node.online_reps.online ());

	// The election ran throughout
	ASSERT_TRUE (node.active.active (block->qualified_root ()));
}

/*
 * A node whose elections could outlive the online status of a representative does not start.
 * The cutoff has to stay at least twice the longest election, or a vote would count in a tally after its representative left the quorum delta.
 */
TEST (online_reps_DeathTest, election_outlives_online_rep_cutoff)
{
	testing::FLAGS_gtest_death_test_style = "threadsafe";

	nano::test::system system;
	auto config = system.default_config ();

	// An election lifetime raised on its own leaves the cutoff behind
	config.network_params.election.time_to_live = config.network_params.election.online_rep_cutoff;
	ASSERT_DEATH (system.add_node (config), "online_rep_cutoff >= ");
}

/*
 * A vote that came too late for its election makes its representative online only if the representative is principal.
 * The votes of anyone else never reach an election, so their weight must not count in the quorum delta either.
 */
TEST (online_reps, late_vote_non_principal)
{
	nano::test::system system;
	nano::node_flags flags;
	flags.all_reps_principal = false;
	flags.disable_rep_crawler = true; // Leaves the late vote as the only way to become online
	auto & node = *system.add_node (flags);

	// A representative holding exactly the principal minimum, which counts as principal only above it
	auto const minimum = node.online_reps.online_stake ().principal_minimum;
	auto const minor = nano::test::setup_rep (system, node, minimum);
	ASSERT_EQ (minimum, node.ledger.weight (minor.pub));
	ASSERT_GT (node.ledger.weight (minor.pub), node.config.representative_vote_weight_minimum.number ());

	// A block whose election is over
	auto const hash = nano::dev::genesis->hash ();
	node.active.recently_confirmed.put (nano::dev::genesis->qualified_root (), hash, nano::election_status{});
	auto const online = node.online_reps.online ();
	ASSERT_FALSE (node.online_reps.contains (nano::dev::genesis_key.pub));

	// The late vote of the non-principal representative leaves it offline
	auto channel = nano::test::fake_channel (node);
	ASSERT_EQ (nano::vote_code::late, node.vote_processor.vote_blocking (nano::test::make_vote (minor, std::vector<nano::block_hash>{ hash }, 1), channel));
	ASSERT_FALSE (node.online_reps.contains (minor.pub));
	ASSERT_EQ (online, node.online_reps.online ());

	// The late vote of a principal representative makes it online
	ASSERT_EQ (nano::vote_code::late, node.vote_processor.vote_blocking (nano::test::make_vote (nano::dev::genesis_key, std::vector<nano::block_hash>{ hash }, 1), channel));
	ASSERT_TRUE (node.online_reps.contains (nano::dev::genesis_key.pub));
}

/*
 * A reply to a rep crawler query makes its representative online only if the representative is principal.
 * The crawler takes a reply from anyone, so the check that keeps a vote out of elections has to keep its weight out of the quorum delta too.
 */
TEST (online_reps, rep_crawler_non_principal)
{
	nano::test::system system;
	nano::node_flags flags;
	flags.all_reps_principal = false;
	flags.disable_rep_crawler = true; // Leaves the forced query as the only one
	auto & node = *system.add_node (flags);

	// A representative holding exactly the principal minimum, which counts as principal only above it
	auto const minimum = node.online_reps.online_stake ().principal_minimum;
	auto const minor = nano::test::setup_rep (system, node, minimum);
	ASSERT_EQ (minimum, node.ledger.weight (minor.pub));
	ASSERT_GT (node.ledger.weight (minor.pub), node.config.representative_vote_weight_minimum.number ());

	// A query that any vote for the hash over this channel answers
	nano::block_hash const hash{ 1 };
	auto channel = nano::test::fake_channel (node);
	node.rep_crawler.force_query (hash, channel);
	auto const online = node.online_reps.online ();
	ASSERT_FALSE (node.online_reps.contains (nano::dev::genesis_key.pub));

	// The crawler takes the reply of the non-principal representative, which leaves it offline
	ASSERT_EQ (nano::vote_code::indeterminate, node.vote_processor.vote_blocking (nano::test::make_vote (minor, std::vector<nano::block_hash>{ hash }, 1), channel));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::rep_crawler, nano::stat::detail::response));
	ASSERT_FALSE (node.online_reps.contains (minor.pub));
	ASSERT_EQ (online, node.online_reps.online ());

	// The reply of a principal representative makes it online
	ASSERT_EQ (nano::vote_code::indeterminate, node.vote_processor.vote_blocking (nano::test::make_vote (nano::dev::genesis_key, std::vector<nano::block_hash>{ hash }, 1), channel));
	ASSERT_EQ (2, node.stats.count (nano::stat::type::rep_crawler, nano::stat::detail::response));
	ASSERT_TRUE (node.online_reps.contains (nano::dev::genesis_key.pub));
}
