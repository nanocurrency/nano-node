#include <nano/node/election.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/online_reps.hpp>
#include <nano/node/vote_cache.hpp>
#include <nano/node/vote_router.hpp>
#include <nano/secure/election_behavior.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/vote.hpp>
#include <nano/test_common/chains.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <thread>

using namespace std::chrono_literals;

/*
 * Disconnecting an election removes every route that currently refers to it.
 * Reassigning a hash changes that ownership, so the route must survive when its former election is disconnected.
 */
TEST (vote_router, disconnect_election)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto election1 = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 0);
	auto election2 = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 0);
	nano::block_hash const hash1{ 1 };
	nano::block_hash const hash2{ 2 };
	nano::block_hash const hash3{ 3 };

	node.vote_router.connect (hash1, election1);
	node.vote_router.connect (hash2, election1);
	node.vote_router.connect (hash3, election2);

	// Reassign hash2 before disconnecting its original election
	node.vote_router.connect (hash2, election2);
	node.vote_router.disconnect (election1);
	ASSERT_FALSE (node.vote_router.contains (hash1));
	ASSERT_TRUE (node.vote_router.contains (hash2));
	ASSERT_TRUE (node.vote_router.contains (hash3));

	node.vote_router.disconnect (election2);
	ASSERT_FALSE (node.vote_router.contains (hash2));
	ASSERT_FALSE (node.vote_router.contains (hash3));
}

/*
 * A hash-scoped disconnect removes the route only when it points to the given election.
 */
TEST (vote_router, disconnect_hash_checks_owner)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto election1 = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 0);
	auto election2 = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 0);
	nano::block_hash const hash{ 1 };

	ASSERT_TRUE (node.vote_router.connect (hash, election1));

	// Another election cannot remove a route it does not own
	ASSERT_FALSE (node.vote_router.disconnect (hash, election2));
	ASSERT_EQ (election1, node.vote_router.election (hash));

	// The owner removes it, a repeated attempt finds nothing
	ASSERT_TRUE (node.vote_router.disconnect (hash, election1));
	ASSERT_FALSE (node.vote_router.contains (hash));
	ASSERT_FALSE (node.vote_router.disconnect (hash, election1));
}

/*
 * A hash belongs to a single election, so two elections claiming it is a conflict.
 * It resolves to the election started later regardless of the order in which they connect.
 */
TEST (vote_router, connect_prefers_later_election)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto older = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 0);
	std::this_thread::sleep_for (1ms);
	auto newer = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 0);
	ASSERT_LT (older->get_election_start (), newer->get_election_start ());
	nano::block_hash const hash{ 1 };

	// The later election takes over a route held by the earlier one
	ASSERT_TRUE (node.vote_router.connect (hash, older));
	ASSERT_TRUE (node.vote_router.connect (hash, newer));
	ASSERT_EQ (newer, node.vote_router.election (hash));

	// The earlier election cannot take it back
	ASSERT_FALSE (node.vote_router.connect (hash, older));
	ASSERT_EQ (newer, node.vote_router.election (hash));

	// Reconnecting the current election keeps the route
	ASSERT_TRUE (node.vote_router.connect (hash, newer));
	ASSERT_EQ (newer, node.vote_router.election (hash));
}

/*
 * A route whose election no longer exists yields to any election, however early it started.
 */
TEST (vote_router, connect_replaces_expired_route)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto older = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 0);
	nano::block_hash const hash{ 1 };
	{
		std::this_thread::sleep_for (1ms);
		auto newer = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 0);
		ASSERT_TRUE (node.vote_router.connect (hash, newer));
	}
	ASSERT_EQ (nullptr, node.vote_router.election (hash));

	ASSERT_TRUE (node.vote_router.connect (hash, older));
	ASSERT_EQ (older, node.vote_router.election (hash));
}

/*
 * A vote for a hash that no election claims is cached and reported as undetermined.
 */
TEST (vote_router, vote_unmatched_is_cached)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	nano::block_hash const hash{ 1 };

	auto vote = nano::test::make_vote (nano::dev::genesis_key, std::vector<nano::block_hash>{ hash }, 1);
	auto results = node.vote_router.vote (vote);
	ASSERT_EQ (nano::vote_code::indeterminate, results.at (hash));
	ASSERT_EQ (1, node.vote_cache.find (hash).size ());
	ASSERT_FALSE (node.vote_router.contains (hash));
}

/*
 * A vote of a representative without a tier is never cached, the genesis representative's is.
 */
TEST (vote_router, untiered_vote_not_cached)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	nano::block_hash const hash{ 1 };

	nano::keypair untiered;
	auto results = node.vote_router.vote (nano::test::make_vote (untiered, std::vector<nano::block_hash>{ hash }, 1));
	ASSERT_EQ (nano::vote_code::indeterminate, results.at (hash));
	ASSERT_TRUE (node.vote_cache.find (hash).empty ());

	node.vote_router.vote (nano::test::make_vote (nano::dev::genesis_key, std::vector<nano::block_hash>{ hash }, 1));
	ASSERT_EQ (1, node.vote_cache.find (hash).size ());
}

/*
 * Only a principal representative's vote reaches an election, anyone else's is answered as unknown, never matched, never cached and never makes its representative online.
 * The non-principal representative holds weight, just not more than the principal minimum, so the principal check alone keeps its vote out.
 */
TEST (vote_router, non_principal_vote_never_reaches_election)
{
	nano::test::system system;
	nano::node_flags flags;
	flags.all_reps_principal = false;
	auto & node = *system.add_node (flags);

	// A representative holding exactly the principal minimum, which counts as principal only above it
	auto const minimum = node.online_reps.online_stake ().principal_minimum;
	auto const minor = nano::test::setup_rep (system, node, minimum);
	ASSERT_EQ (minimum, node.ledger.weight (minor.pub));

	nano::block_hash const hash{ 1 };
	auto election = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 0);
	ASSERT_TRUE (node.vote_router.connect (hash, election));
	std::size_t matched{ 0 };
	node.vote_router.vote_matched.add ([&] (auto const &) {
		++matched;
	});

	// The vote of the non-principal representative reaches neither the election nor the vote cache
	auto results = node.vote_router.vote (nano::test::make_vote (minor, std::vector<nano::block_hash>{ hash }, 1));
	ASSERT_EQ (nano::vote_code::indeterminate, results.at (hash));
	ASSERT_EQ (0, matched);
	ASSERT_TRUE (election->votes ().empty ());
	ASSERT_TRUE (node.vote_cache.find (hash).empty ());
	ASSERT_FALSE (node.online_reps.contains (minor.pub));

	// A principal representative's vote reaches the election, which makes its representative online
	results = node.vote_router.vote (nano::test::make_vote (nano::dev::genesis_key, std::vector<nano::block_hash>{ hash }, 1));
	ASSERT_EQ (nano::vote_code::vote, results.at (hash));
	ASSERT_EQ (1, matched);
	ASSERT_TRUE (election->votes ().contains (nano::dev::genesis_key.pub));
	ASSERT_TRUE (node.online_reps.contains (nano::dev::genesis_key.pub));
}

/*
 * A vote reaches an election that starts while the vote is being routed.
 * A starting election connects its route and then reads the vote cache, so a vote that found no route must not be cached too late for that read and then left there.
 */
TEST (vote_router, vote_during_election_start)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	std::size_t matched{ 0 };
	node.vote_router.vote_matched.add ([&] (auto const &) {
		++matched;
	});
	nano::block_hash const routed{ 1 };
	nano::block_hash const starting{ 2 };
	auto started = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 0);

	// Runs after the router found no route for the starting hash and before it caches the vote
	node.vote_cache.insert_action = [&] () {
		ASSERT_TRUE (node.vote_router.connect (starting, started));
		ASSERT_TRUE (node.vote_cache.find (starting).empty ());
	};
	auto voting = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 0);
	ASSERT_TRUE (node.vote_router.connect (routed, voting));

	auto vote = nano::test::make_vote (nano::dev::genesis_key, std::vector<nano::block_hash>{ routed, starting }, 1);
	auto results = node.vote_router.vote (vote);
	node.vote_cache.insert_action = nullptr;
	ASSERT_EQ (nano::vote_code::vote, results.at (routed));
	ASSERT_EQ (nano::vote_code::vote, results.at (starting));
	ASSERT_EQ (1, matched);

	auto votes = started->votes ();
	ASSERT_TRUE (votes.contains (nano::dev::genesis_key.pub));
	ASSERT_EQ (starting, votes.at (nano::dev::genesis_key.pub).hash);

	// The vote stays cached for an election that starts later
	ASSERT_EQ (1, node.vote_cache.find (starting).size ());
}

/*
 * A vote matched only by the second lookup observes its representative once, before the election checks quorum.
 */
TEST (vote_router, vote_during_election_start_observes_representative)
{
	nano::test::system system;
	nano::node_flags flags;
	flags.disable_rep_crawler = true;
	auto & node = *system.add_node (flags);
	nano::block_hash const starting{ 1 };
	auto started = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 0);

	// The node observes the representative on the same announcement and registered first, so its weight is online before the election gets the vote
	std::size_t matched{ 0 };
	node.vote_router.vote_matched.add ([&] (auto const &) {
		++matched;
		EXPECT_GT (node.online_reps.online (), 0);
		EXPECT_TRUE (started->votes ().empty ());
	});

	// The cache runs the action after the first lookup, before the vote is stored
	node.vote_cache.insert_action = [&] () {
		EXPECT_EQ (0, matched);
		EXPECT_TRUE (node.vote_router.connect (starting, started));
		EXPECT_TRUE (node.vote_cache.find (starting).empty ());
	};
	ASSERT_EQ (0, node.online_reps.online ());
	ASSERT_FALSE (node.vote_router.contains (starting));
	auto vote = nano::test::make_vote (nano::dev::genesis_key, std::vector<nano::block_hash>{ starting }, 1);
	auto results = node.vote_router.vote (vote);
	node.vote_cache.insert_action = nullptr;

	ASSERT_EQ (nano::vote_code::vote, results.at (starting));
	ASSERT_EQ (1, matched);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::election, nano::stat::detail::vote));
	ASSERT_EQ (starting, started->votes ().at (nano::dev::genesis_key.pub).hash);
}

/*
 * An election that starts while a vote is being routed may have received that vote from the vote cache by the time the router looks again.
 * The second delivery is not a replay by the representative, so the hash is still reported as unmatched.
 */
TEST (vote_router, vote_during_election_start_already_delivered)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	nano::block_hash const routed{ 1 };
	nano::block_hash const starting{ 2 };
	auto started = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 0);
	auto vote = nano::test::make_vote (nano::dev::genesis_key, std::vector<nano::block_hash>{ routed, starting }, 1);

	// Runs before the router looks again, the starting election gets the vote the way a vote cache read delivers it
	node.vote_cache.insert_action = [&] () {
		ASSERT_TRUE (node.vote_router.connect (starting, started));
		ASSERT_EQ (nano::vote_code::vote, started->vote (vote->account, vote->timestamp (), starting, nano::vote_source::cache));
	};
	auto voting = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 0);
	ASSERT_TRUE (node.vote_router.connect (routed, voting));

	auto results = node.vote_router.vote (vote);
	node.vote_cache.insert_action = nullptr;
	ASSERT_EQ (nano::vote_code::vote, results.at (routed));
	ASSERT_EQ (nano::vote_code::indeterminate, results.at (starting));
	ASSERT_EQ (1, started->votes ().count (nano::dev::genesis_key.pub));
}

/*
 * A hash that repeats within a vote is routed once, the repeat must not reach the election as a replay.
 */
TEST (vote_router, vote_repeated_hash)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	nano::block_hash const routed{ 1 };
	nano::block_hash const unmatched{ 2 };
	auto election = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 0);
	ASSERT_TRUE (node.vote_router.connect (routed, election));

	auto vote = nano::test::make_vote (nano::dev::genesis_key, std::vector<nano::block_hash>{ routed, unmatched, routed, unmatched }, 1);
	auto results = node.vote_router.vote (vote);
	ASSERT_EQ (2, results.size ());
	ASSERT_EQ (nano::vote_code::vote, results.at (routed));
	ASSERT_EQ (nano::vote_code::indeterminate, results.at (unmatched));
}

/*
 * With a filter only the named hash of a vote is routed.
 */
TEST (vote_router, vote_filter)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	nano::block_hash const first{ 1 };
	nano::block_hash const second{ 2 };
	auto election = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 0);
	ASSERT_TRUE (node.vote_router.connect (first, election));
	ASSERT_TRUE (node.vote_router.connect (second, election));

	auto vote = nano::test::make_vote (nano::dev::genesis_key, std::vector<nano::block_hash>{ first, second }, 1);
	auto results = node.vote_router.vote (vote, nano::vote_source::cache, second);
	ASSERT_EQ (1, results.size ());
	ASSERT_EQ (nano::vote_code::vote, results.at (second));
	ASSERT_THROW (results.at (first), std::out_of_range);
	ASSERT_EQ (second, election->votes ().at (nano::dev::genesis_key.pub).hash);
}

/*
 * A vote with the maximum number of hashes is routed completely, with matched and unmatched hashes interleaved.
 */
TEST (vote_router, vote_max_hashes)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	std::vector<nano::block_hash> hashes;
	std::vector<std::shared_ptr<nano::election>> elections;
	for (uint64_t i = 1; i <= nano::vote::max_hashes; ++i)
	{
		hashes.emplace_back (i);
		// Every other hash has an election of its own
		if (i % 2 == 0)
		{
			elections.push_back (std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 0));
			ASSERT_TRUE (node.vote_router.connect (hashes.back (), elections.back ()));
		}
	}

	auto vote = nano::test::make_vote (nano::dev::genesis_key, hashes, 1);
	auto results = node.vote_router.vote (vote);
	ASSERT_EQ (nano::vote::max_hashes, results.size ());
	for (uint64_t i = 1; i <= nano::vote::max_hashes; ++i)
	{
		ASSERT_EQ (i % 2 == 0 ? nano::vote_code::vote : nano::vote_code::indeterminate, results.at (nano::block_hash{ i }));
	}
	for (auto const & election : elections)
	{
		ASSERT_EQ (1, election->votes ().count (nano::dev::genesis_key.pub));
	}
}
