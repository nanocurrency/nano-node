#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/keypair.hpp>
#include <nano/secure/election_ballot.hpp>
#include <nano/secure/network_params.hpp>
#include <nano/secure/vote.hpp>
#include <nano/test_common/random.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <span>
#include <unordered_map>
#include <vector>

using namespace std::chrono_literals;

namespace
{
std::chrono::steady_clock::time_point constexpr epoch{};

// Representative weights for one test, handed to the ballot's tallies as their weight query
// Records every query so tests can check that a tally reads all its reps with a single call
struct test_reps
{
	nano::rep_weight_map weights;
	size_t queries{ 0 }; // Number of weight queries made so far
	std::vector<nano::account> last_query; // Reps requested by the latest query

	// Reps without a registered weight leave their slot alone, exercising the ballot's missing-rep handling
	nano::election_ballot::weight_fn query ()
	{
		return [this] (std::span<nano::account const> reps, std::span<nano::uint128_t> result) {
			++queries;
			last_query.assign (reps.begin (), reps.end ());
			for (size_t index = 0; index < reps.size (); ++index)
			{
				if (auto existing = weights.find (reps[index]); existing != weights.end ())
				{
					result[index] = existing->second;
				}
			}
		};
	}

	nano::account rep (nano::uint128_t weight)
	{
		nano::keypair key;
		weights[key.pub] = weight;
		return key.pub;
	}
};

std::shared_ptr<nano::block> create_block ()
{
	nano::keypair key;
	nano::block_builder builder;
	return builder.send ()
	.previous (nano::test::random_hash ())
	.destination (key.pub)
	.balance (0)
	.sign (key.prv, key.pub)
	.work (0)
	.build ();
}

// Blocks ordered by ascending hash, so tests can rely on a known hash order
std::vector<std::shared_ptr<nano::block>> create_blocks_hash_ordered (size_t count)
{
	std::vector<std::shared_ptr<nano::block>> blocks;
	blocks.reserve (count);
	for (size_t i = 0; i < count; ++i)
	{
		blocks.push_back (create_block ());
	}
	std::sort (blocks.begin (), blocks.end (), [] (auto const & lhs, auto const & rhs) {
		return lhs->hash () < rhs->hash ();
	});
	return blocks;
}

// Sum of the tallied weight over held blocks
nano::uint128_t total_weight (nano::election_ballot const & ballot, test_reps & reps)
{
	nano::uint128_t result{ 0 };
	for (auto const & [key, block] : ballot.tally (reps.query ()))
	{
		result += key.weight;
	}
	return result;
}
}

/*
 * tally_map
 */

/*
 * The tally order is enforced by the container itself, not by whoever builds it: entries inserted in arbitrary order come out heaviest first, and equal weights come out higher hash first.
 * The ballot selects the winner, the leader and the eviction victim by the same tally position, so a tally lists held blocks in the order an evaluation ranks them.
 */
TEST (tally_map, order)
{
	// Insert in deliberately shuffled order, including two entries tied at weight 5
	nano::tally_map tally;
	tally.emplace (nano::tally_key{ 5, nano::block_hash{ 1 } }, nullptr);
	tally.emplace (nano::tally_key{ 3, nano::block_hash{ 9 } }, nullptr);
	tally.emplace (nano::tally_key{ 7, nano::block_hash{ 1 } }, nullptr);
	tally.emplace (nano::tally_key{ 5, nano::block_hash{ 2 } }, nullptr);

	std::vector<nano::tally_key> keys;
	for (auto const & [key, block] : tally)
	{
		keys.push_back (key);
	}

	// Expected iteration order: (7,1), (5,2), (5,1), (3,9)
	ASSERT_EQ (4, keys.size ());
	ASSERT_EQ (7, keys[0].weight);
	ASSERT_EQ (nano::block_hash{ 1 }, keys[0].hash);
	ASSERT_EQ (5, keys[1].weight);
	ASSERT_EQ (nano::block_hash{ 2 }, keys[1].hash); // Higher hash first among equal weights
	ASSERT_EQ (5, keys[2].weight);
	ASSERT_EQ (nano::block_hash{ 1 }, keys[2].hash);
	ASSERT_EQ (3, keys[3].weight);
	ASSERT_EQ (nano::block_hash{ 9 }, keys[3].hash);
}

/*
 * Two forks with exactly equal weight must both remain visible in the tally, since collapsing them would hide a live fork race from quorum checks.
 * The hash is part of the map key, so equal-weight entries stay distinct and only an exact (weight, hash) duplicate collapses.
 */
TEST (tally_map, equal_weights_distinct)
{
	nano::tally_map tally;
	// Same weight under two different hashes forms two distinct keys
	tally.emplace (nano::tally_key{ 5, nano::block_hash{ 1 } }, nullptr);
	tally.emplace (nano::tally_key{ 5, nano::block_hash{ 2 } }, nullptr);
	tally.emplace (nano::tally_key{ 5, nano::block_hash{ 2 } }, nullptr); // Exact duplicate collapses
	ASSERT_EQ (2, tally.size ());
}

/*
 * vote_info
 */

/*
 * A vote is final exactly when it carries the reserved maximum timestamp.
 * Ordinary timestamps, including the minimum, are not final.
 */
TEST (vote_info, final)
{
	// Default-constructed and ordinary timestamps are not final, only the reserved maximum is
	nano::vote_info info;
	ASSERT_FALSE (info.is_final ());
	info.timestamp = nano::vote::timestamp_min;
	ASSERT_FALSE (info.is_final ());
	info.timestamp = nano::vote::timestamp_final;
	ASSERT_TRUE (info.is_final ());
}

/*
 * vote_with_weight_info
 */

TEST (vote_with_weight_info, defaults)
{
	nano::vote_with_weight_info info;
	ASSERT_TRUE (info.representative.is_zero ());
	ASSERT_EQ (epoch, info.arrival);
	ASSERT_EQ (0, info.timestamp);
	ASSERT_TRUE (info.hash.is_zero ());
	ASSERT_EQ (0, info.weight);
}

/*
 * calculate_vote_cooldown
 */

/*
 * The cooldown between subsequent votes from the same representative scales with the rep's share of the online stake: heavy reps may re-vote quickly since their votes move elections, while light reps are throttled harder to bound the vote traffic they can generate.
 */
TEST (calculate_vote_cooldown, tiers)
{
	// With an online stake of 100 the upper tier boundaries sit at weight 5 (5%) and weight 1 (1%), both exclusive
	nano::uint128_t const online_stake{ 100 };
	nano::election_constants const constants{};
	ASSERT_EQ (1s, nano::calculate_vote_cooldown (6, online_stake, constants)); // More than 5%
	ASSERT_EQ (5s, nano::calculate_vote_cooldown (2, online_stake, constants)); // More than 1%
	ASSERT_EQ (15s, nano::calculate_vote_cooldown (1, online_stake, constants)); // Tier 1
	ASSERT_EQ (15s, nano::calculate_vote_cooldown (0, online_stake, constants)); // No tier
}

/*
 * election_ballot
 */

/*
 * A ballot without an initial block or without room for its initial block could never name a winner or tally a vote.
 * Construction rejects each of them on the spot, in release builds too, instead of failing at the first vote.
 */
TEST (election_ballot_DeathTest, construction_null_initial)
{
	ASSERT_DEATH_IF_SUPPORTED (nano::election_ballot (nullptr), "initial != nullptr");
}

TEST (election_ballot_DeathTest, construction_zero_capacity)
{
	ASSERT_DEATH_IF_SUPPORTED (nano::election_ballot (create_block (), 0), "max_blocks > 0");
}

/*
 * A tally cannot weigh its votes without a weight query, so an empty one is rejected by the tally it was handed to, in release builds too.
 */
TEST (election_ballot_DeathTest, tally_empty_weight_query)
{
	nano::election_ballot ballot{ create_block () };
	ASSERT_DEATH_IF_SUPPORTED (ballot.tally (nullptr), "weight_query != nullptr");
}

TEST (election_ballot_DeathTest, insert_null_block)
{
	test_reps reps;
	nano::election_ballot ballot{ create_block () };
	ASSERT_DEATH_IF_SUPPORTED (ballot.insert (nullptr, reps.query ()), "block != nullptr");
}

/*
 * A fresh ballot starts with the initial block as its winner and sole held block, and with no recorded votes.
 * The winner is defined from the very first moment, so there is never a state in which the election has nothing to broadcast or vote for.
 */
TEST (election_ballot, construction)
{
	test_reps reps;
	auto initial = create_block ();
	nano::election_ballot ballot{ initial };

	// The initial block is immediately the winner and retrievable through the block queries
	ASSERT_EQ (initial, ballot.winner ());
	ASSERT_EQ (initial->hash (), ballot.leader ());
	ASSERT_TRUE (ballot.contains_block (initial->hash ()));
	ASSERT_EQ (initial, ballot.find_block (initial->hash ()));
	ASSERT_EQ (nullptr, ballot.find_block (nano::test::random_hash ()));
	ASSERT_EQ (1, ballot.block_count ());

	// No votes are recorded yet, all vote queries are well-defined and empty
	ASSERT_EQ (0, ballot.voter_count ());
	ASSERT_TRUE (ballot.votes ().empty ());
	ASSERT_TRUE (ballot.tally (reps.query ()).empty ());
	ASSERT_FALSE (ballot.find_vote (nano::keypair ().pub).has_value ());
}

/*
 * Evaluating a ballot that has received no votes is a well-defined no-op round: the winner remains the initial block, all weights are zero and no form of quorum is reached.
 * Callers do not need to special-case the empty election.
 */
TEST (election_ballot, evaluate_no_votes)
{
	test_reps reps;
	auto initial = create_block ();
	nano::election_ballot ballot{ initial };

	// The threshold value is irrelevant, without votes nothing can reach it
	auto round = ballot.evaluate (reps.query (), 10);
	ASSERT_TRUE (ballot.tally (reps.query ()).empty ());
	ASSERT_EQ (initial, round.winner);
	ASSERT_EQ (0, round.winner_weight);
	ASSERT_EQ (0, round.final_winner_weight);
	ASSERT_EQ (0, total_weight (ballot, reps));
	ASSERT_FALSE (round.quorum.normal);
	ASSERT_FALSE (round.quorum.finalized);
}

/*
 * An accepted vote is recorded verbatim under the representative's account: arrival time, vote timestamp and voted-for hash are all retrievable exactly as submitted.
 * This recorded state is what all later replay and cooldown decisions for the rep are measured against.
 */
TEST (election_ballot, vote_recorded)
{
	test_reps reps;
	auto initial = create_block ();
	nano::election_ballot ballot{ initial };
	auto rep = reps.rep (10);

	// A vote with the minimum timestamp arrives at epoch + 1s
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep, nano::vote::timestamp_min, initial->hash (), 0s, epoch + 1s));
	ASSERT_EQ (1, ballot.voter_count ());

	// The recorded vote reproduces every submitted field
	auto info = ballot.find_vote (rep);
	ASSERT_TRUE (info.has_value ());
	ASSERT_EQ (epoch + 1s, info->arrival);
	ASSERT_EQ (nano::vote::timestamp_min, info->timestamp);
	ASSERT_EQ (initial->hash (), info->hash);
}

/*
 * A vote with a lower timestamp than the rep's recorded vote is a replay of stale information and must be rejected without modifying the recorded vote.
 * This is the basic protection that stops rebroadcasted old votes from rolling a representative's stance backwards.
 */
TEST (election_ballot, vote_replay_lower_timestamp)
{
	test_reps reps;
	auto initial = create_block ();
	nano::election_ballot ballot{ initial };
	auto rep = reps.rep (10);

	// Record timestamp 2 first, then replay the older timestamp 1
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep, nano::vote::timestamp_min * 2, initial->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::replay, ballot.vote (rep, nano::vote::timestamp_min * 1, initial->hash (), 0s, epoch));

	// The recorded vote is unchanged
	ASSERT_EQ (nano::vote::timestamp_min * 2, ballot.find_vote (rep)->timestamp);
}

/*
 * Votes carrying the same timestamp are ordered by hash: only a strictly higher hash may replace the recorded vote, the same or a lower hash is a replay.
 * Together with the timestamp ordering this makes a rep's vote sequence a strict total order, so any two conflicting votes from one rep always resolve the same way on every node.
 */
TEST (election_ballot, vote_equal_timestamp_tiebreak_by_hash)
{
	test_reps reps;

	// Start from the middle block so both a lower and a higher hash exist to vote for
	auto blocks = create_blocks_hash_ordered (3);
	auto & low = blocks[0];
	auto & mid = blocks[1];
	auto & high = blocks[2];
	nano::election_ballot ballot{ mid };
	auto rep = reps.rep (10);

	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep, nano::vote::timestamp_min, mid->hash (), 0s, epoch));

	// Same timestamp: the same or a lower hash replays, only a higher hash advances
	ASSERT_EQ (nano::election_ballot::vote_result::replay, ballot.vote (rep, nano::vote::timestamp_min, mid->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::replay, ballot.vote (rep, nano::vote::timestamp_min, low->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep, nano::vote::timestamp_min, high->hash (), 0s, epoch));
	ASSERT_EQ (high->hash (), ballot.find_vote (rep)->hash);
}

/*
 * A newer vote arriving within the rep's cooldown window is ignored: it is valid but throttled, and the recorded vote stays untouched, so an ignored vote can be resubmitted later.
 * Once the full cooldown has elapsed since the recorded vote arrived, the newer vote is accepted.
 */
TEST (election_ballot, vote_cooldown_window)
{
	test_reps reps;
	auto initial = create_block ();
	nano::election_ballot ballot{ initial };
	auto rep = reps.rep (10);

	// The first vote at epoch opens a 10s cooldown window
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep, nano::vote::timestamp_min * 1, initial->hash (), 10s, epoch));

	// A newer vote within the cooldown window is ignored and leaves the recorded vote unchanged
	ASSERT_EQ (nano::election_ballot::vote_result::ignored, ballot.vote (rep, nano::vote::timestamp_min * 2, initial->hash (), 10s, epoch + 5s));
	ASSERT_EQ (nano::vote::timestamp_min * 1, ballot.find_vote (rep)->timestamp);

	// The window boundary is inclusive: exactly at cooldown expiry the newer vote is accepted
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep, nano::vote::timestamp_min * 2, initial->hash (), 10s, epoch + 10s));
	ASSERT_EQ (nano::vote::timestamp_min * 2, ballot.find_vote (rep)->timestamp);
}

/*
 * A cooldown of zero disables throttling entirely: consecutive votes from the same rep are all accepted as long as they advance the (timestamp, hash) order.
 * Callers use this for votes that were already delayed elsewhere, such as votes replayed from the vote cache.
 */
TEST (election_ballot, vote_cooldown_zero_disables_throttling)
{
	test_reps reps;
	auto initial = create_block ();
	nano::election_ballot ballot{ initial };
	auto rep = reps.rep (10);

	// Three votes at the same instant, each advancing only the timestamp
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep, nano::vote::timestamp_min * 1, initial->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep, nano::vote::timestamp_min * 2, initial->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep, nano::vote::timestamp_min * 3, initial->hash (), 0s, epoch));
}

/*
 * A representative's first final vote is accepted immediately even inside the cooldown window.
 * Final votes are the terminal step of consensus, and delaying them would delay confirmation without any spam-protection benefit, since a rep can only make this transition once.
 */
TEST (election_ballot, vote_first_final_bypasses_cooldown)
{
	test_reps reps;
	auto initial = create_block ();
	nano::election_ballot ballot{ initial };
	auto rep = reps.rep (10);

	// A normal vote opens a 10s cooldown window
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep, nano::vote::timestamp_min, initial->hash (), 10s, epoch));

	// The rep's first final vote is accepted immediately, despite the cooldown window
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep, nano::vote::timestamp_final, initial->hash (), 10s, epoch + 1s));
	ASSERT_TRUE (ballot.find_vote (rep)->is_final ());
}

/*
 * A final vote replacing another final vote gets no cooldown bypass.
 * All final votes share the same timestamp, so such a switch is only possible towards a higher hash, and it is throttled like any ordinary re-vote: switching finals is not a step towards confirmation and must not be cheaper than switching normal votes.
 * A final vote for a lower hash can never be accepted at all.
 */
TEST (election_ballot, vote_final_replacing_final_respects_cooldown)
{
	test_reps reps;
	auto blocks = create_blocks_hash_ordered (2);
	auto & low = blocks[0];
	auto & high = blocks[1];
	nano::election_ballot ballot{ low };
	auto rep = reps.rep (10);

	// The rep final-votes the lower-hash block first, opening a 10s cooldown window
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep, nano::vote::timestamp_final, low->hash (), 10s, epoch));

	// A final vote for a lower or equal hash can never advance
	ASSERT_EQ (nano::election_ballot::vote_result::replay, ballot.vote (rep, nano::vote::timestamp_final, low->hash (), 10s, epoch + 20s));

	// A final vote replacing another final vote gets no cooldown bypass
	ASSERT_EQ (nano::election_ballot::vote_result::ignored, ballot.vote (rep, nano::vote::timestamp_final, high->hash (), 10s, epoch + 5s));

	// After the cooldown the switch towards the higher hash passes the tie-break
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep, nano::vote::timestamp_final, high->hash (), 10s, epoch + 10s));
}

/*
 * A vote for a hash the ballot does not hold is still recorded: it occupies the rep's single vote slot, anchors replay protection and counts towards the total recorded vote weight that controls winner and leader updates, but it never enters the tally, so it cannot make a block win.
 * Recording it means a replayed older vote cannot sneak in just because the rep's preferred block is unknown here.
 */
TEST (election_ballot, vote_unheld_hash_recorded_not_tallied)
{
	test_reps reps;
	auto initial = create_block ();
	nano::election_ballot ballot{ initial };
	auto rep = reps.rep (10);
	auto unheld = nano::test::random_hash ();

	// The vote references a hash this ballot has never seen, it is recorded but carries no tally weight
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep, nano::vote::timestamp_min * 2, unheld, 0s, epoch));
	ASSERT_EQ (1, ballot.voter_count ());
	ASSERT_TRUE (ballot.tally (reps.query ()).empty ());

	// Total recorded vote weight 10 is below threshold 15, so neither slot moves
	auto round_gated = ballot.evaluate (reps.query (), 15);
	ASSERT_EQ (initial, round_gated.winner);
	ASSERT_EQ (initial->hash (), ballot.leader ());

	// Lowering the threshold to 5 lets the unheld weight take the leader slot, while the winner has no held rival to move to
	auto round = ballot.evaluate (reps.query (), 5);
	ASSERT_EQ (0, total_weight (ballot, reps));
	ASSERT_EQ (initial, round.winner);
	ASSERT_EQ (unheld, ballot.leader ());

	// A replayed older vote is still rejected, the unheld vote anchors the rep's ordering
	ASSERT_EQ (nano::election_ballot::vote_result::replay, ballot.vote (rep, nano::vote::timestamp_min * 1, initial->hash (), 0s, epoch));
}

/*
 * A vote may arrive before the block it refers to.
 * The vote is kept while its hash is unheld, and the moment the block is inserted the recorded weight starts counting, without the rep having to vote again.
 * Here the parked weight is enough to immediately flip the winner to the late block.
 */
TEST (election_ballot, vote_before_block)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial };
	auto rep = reps.rep (10);

	// The vote arrives before its block, while the hash is unheld the weight stays out of the tally
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep, nano::vote::timestamp_min, fork->hash (), 0s, epoch));
	ASSERT_EQ (0, total_weight (ballot, reps));

	// Inserting the block makes the parked weight count: 10 passes the threshold of 5 and flips the winner
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);
	auto round = ballot.evaluate (reps.query (), 5);
	ASSERT_EQ (10, total_weight (ballot, reps));
	ASSERT_EQ (fork, round.winner);
}

/*
 * Inserting a block whose hash is already held refreshes the stored block object, e.g. when the same block arrives again with a higher work value.
 * The winner is resolved through the held blocks by hash, so a refresh of the winning block is immediately visible through winner () without any separate synchronization.
 */
TEST (election_ballot, insert_updates_existing_block)
{
	test_reps reps;
	nano::keypair key;
	nano::block_builder builder;

	// Building the same fields twice yields the same hash but two distinct block objects
	auto build = [&] () {
		return builder.send ()
		.previous (123)
		.destination (key.pub)
		.balance (0)
		.sign (key.prv, key.pub)
		.work (0)
		.build ();
	};
	auto initial = build ();
	auto duplicate = build ();
	ASSERT_EQ (initial->hash (), duplicate->hash ());
	ASSERT_NE (initial, duplicate);

	nano::election_ballot ballot{ initial };
	auto result = ballot.insert (duplicate, reps.query ());
	ASSERT_EQ (nano::election_ballot::insert_outcome::updated, result.outcome);
	ASSERT_EQ (nullptr, result.evicted);
	ASSERT_EQ (1, ballot.block_count ());

	// The stored block and the winner both reflect the refreshed contents
	ASSERT_EQ (duplicate, ballot.find_block (initial->hash ()));
	ASSERT_EQ (duplicate, ballot.winner ());
}

/*
 * The block limit is enforced by the ballot itself: once full, a fork without backing weight is rejected and the block count never exceeds the maximum.
 * There is no way for callers to bypass the capacity check, since insertion is the only way blocks enter.
 */
TEST (election_ballot, insert_rejected_when_full)
{
	test_reps reps;
	auto initial = create_block ();
	nano::election_ballot ballot{ initial, 3 };

	// Capacity 3: the initial block plus two forks fill the ballot
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (create_block (), reps.query ()).outcome);
	ASSERT_FALSE (ballot.full ());
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (create_block (), reps.query ()).outcome);
	ASSERT_TRUE (ballot.full ());
	ASSERT_EQ (3, ballot.block_count ());

	// Without backing weight the new fork cannot displace anything
	auto fork = create_block ();
	ASSERT_EQ (nano::election_ballot::insert_outcome::rejected, ballot.insert (fork, reps.query ()).outcome);
	ASSERT_EQ (3, ballot.block_count ());
	ASSERT_FALSE (ballot.contains_block (fork->hash ()));
}

/*
 * When the ballot is full, a new fork backed by more externally observed weight than the weakest held non-winner evicts exactly that weakest block, in a single atomic step.
 * The evicted block is returned so the caller can undo its external registrations (vote routing, network filters).
 */
TEST (election_ballot, insert_replaces_weakest)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork_strong = create_block ();
	auto fork_weak = create_block ();
	nano::election_ballot ballot{ initial, 3 };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork_strong, reps.query ()).outcome);
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork_weak, reps.query ()).outcome);

	// Tallied weights: fork_strong 5, fork_weak 3, the winner remains unvoted
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (5), nano::vote::timestamp_min, fork_strong->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (3), nano::vote::timestamp_min, fork_weak->hash (), 0s, epoch));

	// Cached weight 4 beats the weakest fork (3) and takes exactly its place, the stronger fork (5) is untouched
	auto incoming = create_block ();
	auto result = ballot.insert (incoming, reps.query (), 4);
	ASSERT_EQ (nano::election_ballot::insert_outcome::replaced, result.outcome);
	ASSERT_EQ (fork_weak, result.evicted);
	ASSERT_EQ (3, ballot.block_count ());
	ASSERT_TRUE (ballot.contains_block (incoming->hash ()));
	ASSERT_FALSE (ballot.contains_block (fork_weak->hash ()));
}

/*
 * Eviction requires strictly more backing weight than the weakest block holds.
 * On equal weight the incumbent wins, so two equally backed forks cannot evict each other back and forth and a fork needs a real weight advantage to enter a full ballot.
 */
TEST (election_ballot, insert_replace_requires_strictly_more_weight)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial, 2 };

	// The sole non-winner fork holds 5 tallied weight
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (5), nano::vote::timestamp_min, fork->hash (), 0s, epoch));

	// Equal backing weight is not enough, only strictly more evicts
	ASSERT_EQ (nano::election_ballot::insert_outcome::rejected, ballot.insert (create_block (), reps.query (), 5).outcome);
	auto result = ballot.insert (create_block (), reps.query (), 6);
	ASSERT_EQ (nano::election_ballot::insert_outcome::replaced, result.outcome);
	ASSERT_EQ (fork, result.evicted);
}

/*
 * The current winner can never be evicted, no matter how much weight backs the incoming fork and even when the winner itself has no votes at all.
 * Losing the winner would leave the election broadcasting and voting for a block it no longer holds; a stronger fork displaces the winner only through the tally, never through eviction.
 */
TEST (election_ballot, insert_never_evicts_winner)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial, 2 };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (5), nano::vote::timestamp_min, fork->hash (), 0s, epoch));

	// Cached weight 100 dwarfs everything held, yet the unvoted winner survives and the 5-weight fork goes
	auto result = ballot.insert (create_block (), reps.query (), 100);
	ASSERT_EQ (nano::election_ballot::insert_outcome::replaced, result.outcome);
	ASSERT_EQ (fork, result.evicted);
	ASSERT_TRUE (ballot.contains_block (initial->hash ()));
	ASSERT_EQ (initial, ballot.winner ());
}

/*
 * With a capacity of one the winner is the only held block, so a full ballot has nothing that may be evicted and every new fork is rejected regardless of its backing weight.
 * Degenerate limits fail safe instead of touching the winner.
 */
TEST (election_ballot, insert_rejected_when_only_winner_held)
{
	test_reps reps;
	auto initial = create_block ();
	nano::election_ballot ballot{ initial, 1 };

	// With the winner as the only held block there is nothing that may be evicted
	ASSERT_EQ (nano::election_ballot::insert_outcome::rejected, ballot.insert (create_block (), reps.query (), 100).outcome);
	ASSERT_EQ (1, ballot.block_count ());
}

/*
 * When several eviction candidates have equal (here: zero) tallied weight, the one with the lowest hash is evicted.
 * The choice is deterministic, so every node holding the same votes and blocks evicts the same fork.
 */
TEST (election_ballot, insert_eviction_tie_broken_by_lower_hash)
{
	test_reps reps;
	auto initial = create_block ();
	auto forks = create_blocks_hash_ordered (2);

	// Capacity 3 fills up with the winner and two unvoted forks of known hash order
	nano::election_ballot ballot{ initial, 3 };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (forks[0], reps.query ()).outcome);
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (forks[1], reps.query ()).outcome);

	// Both forks are unvoted, the lower hash is evicted first
	auto result = ballot.insert (create_block (), reps.query (), 1);
	ASSERT_EQ (nano::election_ballot::insert_outcome::replaced, result.outcome);
	ASSERT_EQ (forks[0], result.evicted);
}

/*
 * Evicting a block does not erase the votes recorded for it.
 * The votes become unheld-hash votes: they stop counting in the tally but keep anchoring their reps' replay protection, so a stale older vote cannot be re-recorded just because the block it lost to was evicted.
 * If the evicted fork later re-enters the ballot, the retained votes count again immediately, making eviction fully reversible.
 */
TEST (election_ballot, eviction_keeps_votes)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial, 2 };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);

	// The rep backs the only non-winner fork with weight 5 at timestamp 2
	auto rep = reps.rep (5);
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep, nano::vote::timestamp_min * 2, fork->hash (), 0s, epoch));

	// Cached weight 6 outweighs the fork's 5 and evicts it
	auto result = ballot.insert (create_block (), reps.query (), 6);
	ASSERT_EQ (nano::election_ballot::insert_outcome::replaced, result.outcome);
	ASSERT_EQ (fork, result.evicted);

	// The vote for the evicted fork is retained: it keeps its replay protection and stays out of the tally
	ASSERT_EQ (1, ballot.voter_count ());
	ASSERT_EQ (fork->hash (), ballot.find_vote (rep)->hash);
	ASSERT_TRUE (ballot.has_vote_for (fork->hash ()));
	ASSERT_EQ (nano::election_ballot::vote_result::replay, ballot.vote (rep, nano::vote::timestamp_min * 1, initial->hash (), 0s, epoch));
	ASSERT_EQ (0, total_weight (ballot, reps));

	// Re-inserting the evicted fork restores its recorded weight
	ASSERT_EQ (nano::election_ballot::insert_outcome::replaced, ballot.insert (fork, reps.query (), 6).outcome);
	ASSERT_EQ (5, total_weight (ballot, reps));
}

/*
 * A returning evicted fork is backed by the votes retained for it, with no externally observed weight supplied at all.
 * The admission check measures the incoming block by the stronger of the caller-supplied weight and its retained tallied weight, so eviction is reversible even when every vote for the fork already lives in this ballot.
 */
TEST (election_ballot, insert_readmission_backed_by_retained_votes)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial, 2 };

	// The rep backs the only non-winner fork with weight 5
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (5), nano::vote::timestamp_min, fork->hash (), 0s, epoch));

	// Cached weight 6 evicts the fork; the eviction leaves the newcomer held without a single recorded vote
	auto newcomer = create_block ();
	auto evicted_result = ballot.insert (newcomer, reps.query (), 6);
	ASSERT_EQ (nano::election_ballot::insert_outcome::replaced, evicted_result.outcome);
	ASSERT_EQ (fork, evicted_result.evicted);

	// The fork returns with no cached weight at all: its retained 5 outweighs the unvoted newcomer
	auto result = ballot.insert (fork, reps.query ());
	ASSERT_EQ (nano::election_ballot::insert_outcome::replaced, result.outcome);
	ASSERT_EQ (newcomer, result.evicted);
	ASSERT_EQ (5, total_weight (ballot, reps));
}

/*
 * Retained weight follows the same admission rule as externally observed weight: equal backing does not evict, the incumbent wins the tie.
 * Two equally backed forks therefore cannot swap places through eviction and readmission.
 */
TEST (election_ballot, insert_readmission_requires_strictly_more_weight)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial, 2 };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (5), nano::vote::timestamp_min, fork->hash (), 0s, epoch));

	// The newcomer evicts the fork, then gathers the same 5 tallied weight the fork retains
	auto newcomer = create_block ();
	ASSERT_EQ (nano::election_ballot::insert_outcome::replaced, ballot.insert (newcomer, reps.query (), 6).outcome);
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (5), nano::vote::timestamp_min, newcomer->hash (), 0s, epoch));

	// Retained 5 against held 5: equal weight favors the incumbent
	ASSERT_EQ (nano::election_ballot::insert_outcome::rejected, ballot.insert (fork, reps.query ()).outcome);
	ASSERT_FALSE (ballot.contains_block (fork->hash ()));
}

/*
 * The caller-supplied weight and the retained weight may describe the same votes, e.g. a rep whose vote was both cached externally and recorded here before the eviction.
 * The admission check therefore takes the stronger source instead of their sum, accepting a weaker measure of the block over double-counting a rep.
 */
TEST (election_ballot, insert_backing_sources_do_not_add)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial, 2 };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (5), nano::vote::timestamp_min, fork->hash (), 0s, epoch));

	// The newcomer evicts the fork and then gathers 9 tallied weight of its own
	auto newcomer = create_block ();
	ASSERT_EQ (nano::election_ballot::insert_outcome::replaced, ballot.insert (newcomer, reps.query (), 6).outcome);
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (9), nano::vote::timestamp_min, newcomer->hash (), 0s, epoch));

	// Cached 5 plus retained 5 would sum past the 9, but the stronger single source is 5 and the readmission is rejected
	ASSERT_EQ (nano::election_ballot::insert_outcome::rejected, ballot.insert (fork, reps.query (), 5).outcome);
}

/*
 * The stored leader selected by the preceding evaluation bypasses the strictly-more-weight admission check, so its block can replace the weakest non-winner when it becomes available.
 * Other blocks must still outweigh the weakest non-winner.
 */
TEST (election_ballot, insert_leader_admitted_on_equal_weight)
{
	test_reps reps;
	auto blocks = create_blocks_hash_ordered (3);
	auto & low = blocks[0];
	auto & mid = blocks[1];
	auto & high = blocks[2];
	nano::election_ballot ballot{ low, 2 };

	// The highest-hash fork gathers 5 weight and is evicted by a 6-backed newcomer
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (high, reps.query ()).outcome);
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (5), nano::vote::timestamp_min, high->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::insert_outcome::replaced, ballot.insert (mid, reps.query (), 6).outcome);

	// Every candidate carries 5: the evicted fork leads by the hash tie-break, mid takes the winner slot among the held
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (5), nano::vote::timestamp_min, mid->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (5), nano::vote::timestamp_min, low->hash (), 0s, epoch));
	auto round = ballot.evaluate (reps.query (), 15);
	ASSERT_EQ (high->hash (), ballot.leader ());
	ASSERT_EQ (mid, round.winner);

	// A non-leader with equal backing cannot displace the equally backed incumbent
	ASSERT_EQ (nano::election_ballot::insert_outcome::rejected, ballot.insert (create_block (), reps.query (), 5).outcome);

	// The hash selected as leader in the preceding evaluation is admitted despite the equal weights
	auto result = ballot.insert (high, reps.query ());
	ASSERT_EQ (nano::election_ballot::insert_outcome::replaced, result.outcome);
	ASSERT_EQ (low, result.evicted);
	ASSERT_TRUE (ballot.contains_block (high->hash ()));
}

/*
 * has_vote_for checks each representative's current vote rather than their vote history.
 * Moving one of two representatives preserves the old hash; moving the other clears it.
 * Only votes count: an unheld hash is referenced once voted for, while a held block without a vote is not.
 */
TEST (election_ballot, has_vote_for)
{
	test_reps reps;
	auto initial = create_block ();
	auto hash1 = create_block ()->hash ();
	auto hash2 = create_block ()->hash ();
	auto rep1 = reps.rep (5);
	auto rep2 = reps.rep (3);
	nano::election_ballot ballot{ initial };

	ASSERT_FALSE (ballot.has_vote_for (hash1));

	// Both representatives make hash1 a current vote target
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep1, nano::vote::timestamp_min, hash1, 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep2, nano::vote::timestamp_min, hash1, 0s, epoch));
	ASSERT_TRUE (ballot.has_vote_for (hash1));

	// Holding a block is not a vote for it
	ASSERT_FALSE (ballot.has_vote_for (initial->hash ()));

	// Moving one representative leaves both hashes referenced
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep1, nano::vote::timestamp_min + 1, hash2, 0s, epoch));
	ASSERT_TRUE (ballot.has_vote_for (hash1));
	ASSERT_TRUE (ballot.has_vote_for (hash2));

	// Moving the last representative away clears hash1
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep2, nano::vote::timestamp_min + 1, hash2, 0s, epoch));
	ASSERT_FALSE (ballot.has_vote_for (hash1));
	ASSERT_TRUE (ballot.has_vote_for (hash2));
}

/*
 * The winner only follows the front of the tally once the total recorded vote weight reaches the quorum threshold.
 * A fork may lead the tally, but with too little overall participation the winner does not move: this keeps the winner stable while only a few early votes are in, instead of flapping after every vote.
 * Once participation is sufficient the fork at the front of the tally becomes both the stored leader and the winner.
 */
TEST (election_ballot, evaluate_winner_gate)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);

	// At threshold 15 one 10-weight vote cannot update either slot, while two such votes can
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (10), nano::vote::timestamp_min, fork->hash (), 0s, epoch));

	// The fork leads the tally, but with too little participation the winner does not move
	auto round1 = ballot.evaluate (reps.query (), 15);
	ASSERT_EQ (initial, round1.winner);
	ASSERT_EQ (initial, ballot.winner ());
	ASSERT_EQ (0, round1.winner_weight); // The winner itself has no votes
	ASSERT_EQ (10, total_weight (ballot, reps));
	ASSERT_FALSE (round1.quorum.normal);

	// Enough participation lets the front of the tally take over as winner
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (10), nano::vote::timestamp_min, fork->hash (), 0s, epoch));
	auto round2 = ballot.evaluate (reps.query (), 15);
	ASSERT_EQ (fork, round2.winner);
	ASSERT_EQ (fork, ballot.winner ());
	ASSERT_EQ (20, round2.winner_weight);

	// The winner stays with the front of the tally on subsequent evaluations
	auto round3 = ballot.evaluate (reps.query (), 15);
	ASSERT_EQ (fork, round3.winner);
}

/*
 * Weight parked on unheld hashes counts towards the total recorded vote weight used to decide whether the winner and leader may update.
 * Here the held fork alone is below the threshold, but together with the unheld weight it reaches the threshold and the fork takes the winner slot.
 */
TEST (election_ballot, evaluate_gate_counts_all_votes)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);

	// 10 weight backs the held fork and another 10 backs an unknown hash, both participate
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (10), nano::vote::timestamp_min, fork->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (10), nano::vote::timestamp_min, nano::test::random_hash (), 0s, epoch));

	// The combined participation of 20 passes the threshold of 15 and the held fork takes over as winner
	auto round = ballot.evaluate (reps.query (), 15);
	ASSERT_EQ (10, total_weight (ballot, reps)); // Only the held weight is tallied
	ASSERT_EQ (fork, round.winner);
}

/*
 * Quorum requires the winner to lead the runner-up by at least the quorum threshold.
 * The runner-up is the heaviest rival across every voted-for hash, held or not, so quorum reflects the full known opposition.
 * An unopposed winner above the threshold has quorum; a close race does not.
 */
TEST (election_ballot, evaluate_quorum_margin)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);

	// A single 30-weight vote reaches the threshold of 10 and leads unopposed by its full weight
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (30), nano::vote::timestamp_min, fork->hash (), 0s, epoch));
	auto round1 = ballot.evaluate (reps.query (), 10);
	ASSERT_EQ (fork, round1.winner);
	ASSERT_TRUE (round1.quorum.normal); // Unopposed winner with weight above the threshold

	// A 25-weight runner-up shrinks the lead to 5, below the threshold of 10, cancelling quorum
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (25), nano::vote::timestamp_min, initial->hash (), 0s, epoch));
	auto round2 = ballot.evaluate (reps.query (), 10);
	ASSERT_EQ (30, round2.winner_weight);
	ASSERT_EQ (55, total_weight (ballot, reps));
	ASSERT_FALSE (round2.quorum.normal);
}

/*
 * Weight behind an unheld hash counts against quorum like any held rival: reps known to back something else make the race undecided whether or not this ballot holds their block.
 * The held winner leads the held tally outright here, yet the unheld rival's weight erases the margin and quorum must not be declared.
 */
TEST (election_ballot, evaluate_quorum_blocked_by_unheld_rival)
{
	test_reps reps;
	auto initial = create_block ();
	nano::election_ballot ballot{ initial };

	// 30 weight backs the held winner, 25 backs a hash this ballot does not hold
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (30), nano::vote::timestamp_min, initial->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (25), nano::vote::timestamp_min, nano::test::random_hash (), 0s, epoch));

	// The winner's lead over the unheld rival is 5, below the threshold of 10
	auto round = ballot.evaluate (reps.query (), 10);
	ASSERT_EQ (initial, round.winner);
	ASSERT_EQ (30, round.winner_weight);
	ASSERT_FALSE (round.quorum.normal);
}

/*
 * Once total recorded vote weight reaches the evaluation threshold, the leader records the heaviest voted-for hash regardless of holding: when an unheld hash outweighs every held block the leader diverges from the winner, and it converges back after the leading block is held and evaluated again.
 * The winner never follows the leader onto an unheld hash, so everything the election broadcasts or votes for stays backed by a block it can produce.
 */
TEST (election_ballot, evaluate_leader_follows_unheld_weight)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial, 2 };
	ASSERT_EQ (initial->hash (), ballot.leader ()); // Seeded with the initial block, like the winner

	// The fork gathers 5 weight, is evicted by a 6-backed newcomer, then gathers 20 more on top of its retained 5
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (5), nano::vote::timestamp_min, fork->hash (), 0s, epoch));
	auto newcomer = create_block ();
	ASSERT_EQ (nano::election_ballot::insert_outcome::replaced, ballot.insert (newcomer, reps.query (), 6).outcome);
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (20), nano::vote::timestamp_min, fork->hash (), 0s, epoch));

	// The evicted fork's 25 leads everything held: the leader diverges to it while the winner stays held
	auto round1 = ballot.evaluate (reps.query (), 10);
	ASSERT_EQ (fork->hash (), ballot.leader ());
	ASSERT_NE (fork->hash (), round1.winner->hash ());
	ASSERT_FALSE (round1.quorum.normal); // The unheld leader is the heaviest rival, so the held winner cannot have quorum

	// Readmitting the leading block converges winner and leader on it
	ASSERT_EQ (nano::election_ballot::insert_outcome::replaced, ballot.insert (fork, reps.query ()).outcome);
	auto round2 = ballot.evaluate (reps.query (), 10);
	ASSERT_EQ (fork, round2.winner);
	ASSERT_EQ (fork->hash (), ballot.leader ());
	ASSERT_EQ (25, round2.winner_weight);
	ASSERT_TRUE (round2.quorum.normal); // The lead over the now-empty field passes the threshold
}

/*
 * Two forks with exactly equal weight remain distinct tally entries and their tie permanently blocks quorum, since neither leads the other.
 * The winner slot still resolves deterministically to the higher hash, mirroring the vote tie-break rule, so all nodes agree on which fork they are backing while the tie lasts.
 */
TEST (election_ballot, evaluate_equal_forks_block_quorum)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);

	// 20 vs 20: the total of 40 reaches the threshold, but the lead between the forks is zero
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (20), nano::vote::timestamp_min, initial->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (20), nano::vote::timestamp_min, fork->hash (), 0s, epoch));

	// Both forks stay distinct in the tally and a tie can never reach quorum
	auto round = ballot.evaluate (reps.query (), 10);
	auto tally = ballot.tally (reps.query ());
	ASSERT_EQ (2, tally.size ());
	ASSERT_EQ (40, total_weight (ballot, reps));
	ASSERT_EQ (20, round.winner_weight);
	ASSERT_FALSE (round.quorum.normal);

	// The higher hash leads the tally on equal weights
	auto const higher = std::max (initial->hash (), fork->hash ());
	ASSERT_EQ (higher, tally.begin ()->first.hash);
	ASSERT_EQ (higher, round.winner->hash ());
}

/*
 * Final quorum is reached only by final-vote weight: normal votes count towards regular quorum but never towards final quorum, no matter how much weight they carry.
 * Regular quorum triggering the node's own final vote and final quorum confirming the election are separate thresholds, and this test pins that separation.
 */
TEST (election_ballot, evaluate_final_quorum)
{
	test_reps reps;
	auto initial = create_block ();
	nano::election_ballot ballot{ initial };

	// 8 normal plus 7 final weight back the winner
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (8), nano::vote::timestamp_min, initial->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (7), nano::vote::timestamp_final, initial->hash (), 0s, epoch));

	// Winner weight 15 reaches quorum, but the final weight of 7 alone misses the threshold of 10
	auto round1 = ballot.evaluate (reps.query (), 10);
	ASSERT_EQ (15, round1.winner_weight);
	ASSERT_EQ (7, round1.final_winner_weight);
	ASSERT_TRUE (round1.quorum.normal);
	ASSERT_FALSE (round1.quorum.finalized);

	// 5 more final weight brings the final total to 12, above the threshold
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (5), nano::vote::timestamp_final, initial->hash (), 0s, epoch));
	auto round2 = ballot.evaluate (reps.query (), 10);
	ASSERT_EQ (12, round2.final_winner_weight);
	ASSERT_TRUE (round2.quorum.finalized);
}

/*
 * The reported final weight is the final-vote weight behind the current winner, not behind any block.
 * Final votes cast for a losing fork must not count towards confirming the winner, or an election could confirm a block the finalizing reps never committed to.
 */
TEST (election_ballot, evaluate_final_weight_follows_winner)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);

	// 20 normal weight keeps the initial block winning while 5 final weight sits on the losing fork
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (20), nano::vote::timestamp_min, initial->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (5), nano::vote::timestamp_final, fork->hash (), 0s, epoch));

	// Final votes behind a losing fork do not count towards the winner's final weight
	auto round = ballot.evaluate (reps.query (), 10);
	ASSERT_EQ (initial, round.winner);
	ASSERT_EQ (20, round.winner_weight);
	ASSERT_EQ (0, round.final_winner_weight);
	ASSERT_FALSE (round.quorum.finalized);
}

/*
 * The final weight is re-read for whichever block holds the winner slot after each evaluation, it is never carried over from a previous winner.
 * When the winner moves to a fork without final votes the final weight must drop to zero rather than keep the old winner's total, and final votes the new winner then collects must not be pooled with the old winner's: a stale or pooled value would misreport confirmation progress and, at the threshold, confirm a block its finalizing reps never voted for.
 */
TEST (election_ballot, evaluate_final_weight_resets_on_winner_switch)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);

	// 7 final weight backs the initial winner, short of the threshold of 10
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (7), nano::vote::timestamp_final, initial->hash (), 0s, epoch));
	auto round1 = ballot.evaluate (reps.query (), 10);
	ASSERT_EQ (initial, round1.winner);
	ASSERT_EQ (7, round1.final_winner_weight);
	ASSERT_FALSE (round1.quorum.finalized);

	// 20 normal weight moves the winner to the fork, which has no final votes of its own
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (20), nano::vote::timestamp_min, fork->hash (), 0s, epoch));
	auto round2 = ballot.evaluate (reps.query (), 10);
	ASSERT_EQ (fork, round2.winner);
	ASSERT_EQ (20, round2.winner_weight);
	ASSERT_EQ (0, round2.final_winner_weight); // Not the 7 left behind on the initial block
	ASSERT_FALSE (round2.quorum.finalized);

	// Final weight the fork collects is counted on its own, not pooled with the 7 behind the initial block
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (5), nano::vote::timestamp_final, fork->hash (), 0s, epoch));
	auto round3 = ballot.evaluate (reps.query (), 10);
	ASSERT_EQ (fork, round3.winner);
	ASSERT_EQ (5, round3.final_winner_weight);
	ASSERT_FALSE (round3.quorum.finalized); // 5 alone is below the threshold, while 5 + 7 would reach it

	// Only the fork's own final weight reaching the threshold confirms it
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (6), nano::vote::timestamp_final, fork->hash (), 0s, epoch));
	auto round4 = ballot.evaluate (reps.query (), 10);
	ASSERT_EQ (fork, round4.winner);
	ASSERT_EQ (11, round4.final_winner_weight);
	ASSERT_TRUE (round4.quorum.finalized);
}

/*
 * Final quorum is a property of the current winner and is re-derived on every evaluation, so a winner switch revokes it until the new winner earns it with final votes of its own, and restores it if the old winner regains the slot with its retained final votes.
 * Election confirmation is gated on this flag: were it to survive a switch, an election could confirm the new winner on the strength of final votes cast for the block it displaced.
 */
TEST (election_ballot, evaluate_final_quorum_follows_winner_switch)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);

	// 12 final weight gives the initial block final quorum at a threshold of 10
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (12), nano::vote::timestamp_final, initial->hash (), 0s, epoch));
	auto round1 = ballot.evaluate (reps.query (), 10);
	ASSERT_EQ (initial, round1.winner);
	ASSERT_EQ (12, round1.final_winner_weight);
	ASSERT_TRUE (round1.quorum.finalized);

	// 20 normal weight moves the winner to the fork; final quorum stays with the displaced block, not with the slot
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (20), nano::vote::timestamp_min, fork->hash (), 0s, epoch));
	auto round2 = ballot.evaluate (reps.query (), 10);
	ASSERT_EQ (fork, round2.winner);
	ASSERT_EQ (20, round2.winner_weight);
	ASSERT_EQ (0, round2.final_winner_weight);
	ASSERT_FALSE (round2.quorum.finalized);

	// 10 more normal weight brings the initial block to 22 and the winner slot back with it, so its retained final votes count again
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (10), nano::vote::timestamp_min, initial->hash (), 0s, epoch));
	auto round3 = ballot.evaluate (reps.query (), 10);
	ASSERT_EQ (initial, round3.winner);
	ASSERT_EQ (22, round3.winner_weight);
	ASSERT_EQ (12, round3.final_winner_weight);
	ASSERT_TRUE (round3.quorum.finalized);
}

/*
 * The tally query is a pure report: it shows the current standings without advancing the winner.
 * Only evaluate may move the winner, so status displays and RPC endpoints can inspect the tally freely without side effects on consensus state.
 */
TEST (election_ballot, tally_does_not_advance_winner)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);

	// The fork gathers enough weight to win, but no evaluation has run yet
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (30), nano::vote::timestamp_min, fork->hash (), 0s, epoch));

	// The tally query reports the fork in the lead, but only evaluate may move the winner
	auto tally = ballot.tally (reps.query ());
	ASSERT_EQ (1, tally.size ());
	ASSERT_EQ (fork->hash (), tally.begin ()->first.hash);
	ASSERT_EQ (initial, ballot.winner ());

	// The pending switch happens on the next evaluation
	ASSERT_EQ (fork, ballot.evaluate (reps.query (), 10).winner);
	ASSERT_EQ (fork, ballot.winner ());
}

/*
 * The votes_with_weight report lists every recorded vote joined with the rep's current weight, ordered heaviest rep first.
 * Reps with equal weight are ordered by account, so the report is fully deterministic.
 * This is the presentation used by RPC to show who is backing what.
 */
TEST (election_ballot, votes_with_weight_ordering)
{
	test_reps reps;
	auto initial = create_block ();
	nano::election_ballot ballot{ initial };

	// Weights 1, 10, 5 and 5 registered and voted in shuffled order
	auto rep_small = reps.rep (1);
	auto rep_large = reps.rep (10);
	auto rep_medium = reps.rep (5);
	auto rep_equal1 = reps.rep (5);

	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep_small, nano::vote::timestamp_min, initial->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep_large, nano::vote::timestamp_min, initial->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep_medium, nano::vote::timestamp_min, initial->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep_equal1, nano::vote::timestamp_min, initial->hash (), 0s, epoch));

	// Expected order: weight 10 first, the two 5-weight reps by account, weight 1 last
	auto votes = ballot.votes_with_weight (reps.query ());
	ASSERT_EQ (4, votes.size ());
	ASSERT_EQ (rep_large, votes[0].representative);
	ASSERT_EQ (10, votes[0].weight);

	// The two equal-weight reps are ordered by ascending account
	ASSERT_EQ (std::min (rep_medium, rep_equal1), votes[1].representative);
	ASSERT_EQ (std::max (rep_medium, rep_equal1), votes[2].representative);
	ASSERT_EQ (rep_small, votes[3].representative);
	ASSERT_EQ (initial->hash (), votes[0].hash);
}

/*
 * Every tally reads the weights of all voting reps with exactly one weight query, so a tally is one consistent snapshot of the rep weights.
 * Vote recording and insertion into a ballot with room do not consult weights at all; only a full ballot's eviction decision needs a tally.
 */
TEST (election_ballot, weight_query_single_call_per_tally)
{
	test_reps reps;
	auto blocks = create_blocks_hash_ordered (2);
	auto initial = blocks[0];
	auto fork = blocks[1];
	nano::election_ballot ballot{ initial, 1 };

	auto rep1 = reps.rep (1);
	auto rep2 = reps.rep (2);
	auto rep3 = reps.rep (3);

	// Recording votes never queries weights
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep1, nano::vote::timestamp_min, initial->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep2, nano::vote::timestamp_min, fork->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep3, nano::vote::timestamp_min, fork->hash (), 0s, epoch));
	ASSERT_EQ (0, reps.queries);

	// One evaluation is one query naming every voting rep exactly once
	auto round = ballot.evaluate (reps.query (), 100);
	ASSERT_EQ (1, reps.queries);
	ASSERT_EQ (3, reps.last_query.size ());
	std::vector<nano::account> expected{ rep1, rep2, rep3 };
	std::sort (expected.begin (), expected.end ());
	std::sort (reps.last_query.begin (), reps.last_query.end ());
	ASSERT_EQ (expected, reps.last_query);
	ASSERT_EQ (1, round.winner_weight);

	// The other tally entry points behave the same
	ASSERT_EQ (1, ballot.tally (reps.query ()).size ());
	ASSERT_EQ (2, reps.queries);
	ASSERT_EQ (3, ballot.votes_with_weight (reps.query ()).size ());
	ASSERT_EQ (3, reps.queries);

	// A full ballot tallies once to pick the eviction candidate and compare the incoming block against it
	ASSERT_EQ (nano::election_ballot::insert_outcome::rejected, ballot.insert (fork, reps.query ()).outcome);
	ASSERT_EQ (4, reps.queries);

	// Inserting into a ballot with room does not tally
	nano::election_ballot roomy{ initial };
	reps.queries = 0;
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, roomy.insert (fork, reps.query ()).outcome);
	ASSERT_EQ (0, reps.queries);
}

/*
 * A tally handles more voters and more voted-for hashes than its scratch space holds on the stack.
 * Every rep votes on one of several forks, still with a single weight query and with every vote counted once.
 */
TEST (election_ballot, tally_many_voters_and_hashes)
{
	size_t const voter_count{ 300 };
	size_t const fork_count{ 8 };

	test_reps reps;
	auto blocks = create_blocks_hash_ordered (fork_count);
	nano::election_ballot ballot{ blocks[0] };
	for (size_t i = 1; i < fork_count; ++i)
	{
		ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (blocks[i], reps.query ()).outcome);
	}

	// Rep number n weighs n + 1 and votes for fork n % fork_count
	std::vector<nano::uint128_t> expected (fork_count, 0);
	for (size_t n = 0; n < voter_count; ++n)
	{
		auto const weight = nano::uint128_t{ n + 1 };
		ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (weight), nano::vote::timestamp_min, blocks[n % fork_count]->hash (), 0s, epoch));
		expected[n % fork_count] += weight;
	}

	reps.queries = 0;
	auto const tally = ballot.tally (reps.query ());
	ASSERT_EQ (1, reps.queries);
	ASSERT_EQ (voter_count, reps.last_query.size ());
	ASSERT_EQ (fork_count, tally.size ());
	for (auto const & [key, block] : tally)
	{
		auto const fork = std::find (blocks.begin (), blocks.end (), block) - blocks.begin ();
		ASSERT_EQ (expected[fork], key.weight);
	}

	// The heaviest fork wins once enough weight took part
	auto const heaviest = std::max_element (expected.begin (), expected.end ()) - expected.begin ();
	auto const round = ballot.evaluate (reps.query (), 1);
	ASSERT_EQ (blocks[heaviest], round.winner);
	ASSERT_EQ (expected[heaviest], round.winner_weight);
	ASSERT_EQ (voter_count, ballot.votes ().size ());
}

/*
 * A tally is a snapshot: weights read for one tally all come from the same query, so a concurrent weight change is seen fully or not at all.
 * The query below moves the whole weight from one rep to another after every call, simulating a change of representative racing with the tally.
 * Whichever side of the change a tally lands on, the total weight it sees is the same, whereas reading each rep separately could count the moved weight twice or not at all.
 */
TEST (election_ballot, weight_query_snapshot)
{
	nano::keypair rep_source;
	nano::keypair rep_destination;
	nano::uint128_t const amount{ 100 };

	bool moved{ false };
	size_t queries{ 0 };
	auto query = [&] (std::span<nano::account const> reps, std::span<nano::uint128_t> result) {
		++queries;
		for (size_t index = 0; index < reps.size (); ++index)
		{
			if (reps[index] == rep_source.pub)
			{
				result[index] = moved ? 0 : amount;
			}
			if (reps[index] == rep_destination.pub)
			{
				result[index] = moved ? amount : 0;
			}
		}
		moved = !moved;
	};

	auto blocks = create_blocks_hash_ordered (2);
	auto initial = blocks[0];
	auto fork = blocks[1];
	nano::election_ballot ballot{ initial };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, query).outcome);

	// The two reps back different forks, so a mixed read would show up as a change in the total or in the winner margin
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep_source.pub, nano::vote::timestamp_min, initial->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep_destination.pub, nano::vote::timestamp_min, fork->hash (), 0s, epoch));

	// Every tally sees the whole weight exactly once, on one side of the move or the other, and the backed fork alternates with it
	for (size_t i = 0; i < 4; ++i)
	{
		auto tally = ballot.tally (query);
		ASSERT_EQ (2, tally.size ());
		ASSERT_EQ (amount, tally.begin ()->first.weight);
		ASSERT_EQ (0, std::next (tally.begin ())->first.weight);
		auto const expected_hash = i % 2 == 0 ? initial->hash () : fork->hash ();
		ASSERT_EQ (expected_hash, tally.begin ()->first.hash);
	}

	// The quorum margin reflects one side of the move, never both: the leading fork has the full weight and its rival none
	auto round = ballot.evaluate (query, amount);
	ASSERT_EQ (initial->hash (), round.winner->hash ());
	ASSERT_EQ (amount, round.winner_weight);
	ASSERT_TRUE (round.quorum.normal);

	// A per-rep read would have taken two queries per tally; the ballot issued exactly one per tally and one for the evaluation
	ASSERT_EQ (5, queries);
}

/*
 * A rep missing from the weight query result counts as zero weight, the same as a rep the ledger does not know.
 * Its vote is still recorded and still anchors replay and cooldown checks; it just carries no tally weight.
 */
TEST (election_ballot, weight_query_missing_rep_is_zero)
{
	test_reps reps;
	auto initial = create_block ();
	nano::election_ballot ballot{ initial };

	nano::keypair unknown;
	auto known = reps.rep (5);

	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (unknown.pub, nano::vote::timestamp_min, initial->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (known, nano::vote::timestamp_min, initial->hash (), 0s, epoch));

	// The unknown rep was asked for but not answered, and contributes nothing
	auto round = ballot.evaluate (reps.query (), 0);
	ASSERT_EQ (2, reps.last_query.size ());
	ASSERT_EQ (5, round.winner_weight);
	ASSERT_EQ (5, total_weight (ballot, reps));

	auto votes = ballot.votes_with_weight (reps.query ());
	ASSERT_EQ (2, votes.size ());
	ASSERT_EQ (known, votes[0].representative);
	ASSERT_EQ (5, votes[0].weight);
	ASSERT_EQ (unknown.pub, votes[1].representative);
	ASSERT_EQ (0, votes[1].weight);

	// The vote is recorded despite carrying no weight
	ASSERT_TRUE (ballot.find_vote (unknown.pub));
	ASSERT_EQ (nano::election_ballot::vote_result::replay, ballot.vote (unknown.pub, nano::vote::timestamp_min, initial->hash (), 0s, epoch));
}

/*
 * Weights are matched to votes by position, which is only sound while the recorded votes stay exactly as they were when the weight query was issued.
 * A query that records a vote on the ballot it is answering breaks that, and the tally must abort rather than count a rep with another rep's weight or read past the weights it asked for.
 */
TEST (election_ballot_DeathTest, weight_query_records_vote)
{
	auto initial = create_block ();
	nano::keypair voter;
	nano::keypair intruder;

	nano::election_ballot * target{ nullptr };
	auto query = [&] (std::span<nano::account const>, std::span<nano::uint128_t>) {
		target->vote (intruder.pub, nano::vote::timestamp_min, initial->hash (), 0s, epoch);
	};

	nano::election_ballot ballot{ initial };
	target = &ballot;
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (voter.pub, nano::vote::timestamp_min, initial->hash (), 0s, epoch));

	ASSERT_DEATH_IF_SUPPORTED (ballot.tally (query), "votes changed during the weight query");
}

/*
 * Tally sums are unsigned and would wrap silently, turning the heaviest block into a weightless one.
 * All reps together can never weigh more than the supply, which fits the weight type, so a sum that wraps means the weights are not one snapshot and the ballot aborts instead of deciding on them.
 */
TEST (election_ballot_DeathTest, tally_block_weight_overflow)
{
	test_reps reps;
	auto initial = create_block ();
	nano::election_ballot ballot{ initial };

	// Two reps of half the weight range each wrap the weight behind the block to exactly zero
	auto const half = nano::uint128_t{ 1 } << 127;
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (half), nano::vote::timestamp_min, initial->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (half), nano::vote::timestamp_min, initial->hash (), 0s, epoch));

	ASSERT_DEATH_IF_SUPPORTED (ballot.tally (reps.query ()), "vote weight behind a block overflowed");
}

/*
 * The participation total spans every voted-for hash, so it can wrap while each block on its own stays in range.
 * A wrapped total would hold the winner and the leader in place although all weight has voted, so it aborts like a wrapped block weight.
 */
TEST (election_ballot_DeathTest, evaluate_total_weight_overflow)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);

	// Half the weight range behind each fork: both block weights are valid, only their sum wraps
	auto const half = nano::uint128_t{ 1 } << 127;
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (half), nano::vote::timestamp_min, initial->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (half), nano::vote::timestamp_min, fork->hash (), 0s, epoch));
	ASSERT_EQ (2, ballot.tally (reps.query ()).size ());

	ASSERT_DEATH_IF_SUPPORTED ((void)ballot.evaluate (reps.query (), 1), "total vote weight overflowed");
}

/*
 * The block and vote queries expose the held state faithfully: blocks () returns every held block by hash, find/contains resolve individual hashes, and votes () returns the recorded votes by representative account.
 */
TEST (election_ballot, block_queries)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);

	// Both held blocks are visible through every block query
	ASSERT_EQ (2, ballot.block_count ());
	auto blocks = ballot.blocks ();
	ASSERT_EQ (2, blocks.size ());
	ASSERT_EQ (initial, blocks.at (initial->hash ()));
	ASSERT_EQ (fork, blocks.at (fork->hash ()));
	ASSERT_TRUE (ballot.contains_block (fork->hash ()));
	ASSERT_EQ (fork, ballot.find_block (fork->hash ()));

	// A recorded vote is visible through the votes query under the rep's account
	auto rep = reps.rep (3);
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (rep, nano::vote::timestamp_min, fork->hash (), 0s, epoch));
	auto votes = ballot.votes ();
	ASSERT_EQ (1, votes.size ());
	ASSERT_EQ (fork->hash (), votes.at (rep).hash);
}

/*
 * Both orders break ties towards the higher hash, and the ballot depends on that agreement.
 * Final votes all share one timestamp, so a rep can only ever move its final vote to a higher hash: the winner of a tie must be that higher hash, or it would be a fork that no rep already committed elsewhere could still follow.
 */
TEST (election_ballot, final_votes_follow_tie_broken_winner)
{
	test_reps reps;
	auto blocks = create_blocks_hash_ordered (2);
	auto & low = blocks[0];
	auto & high = blocks[1];
	nano::election_ballot ballot{ low };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (high, reps.query ()).outcome);

	// Two equal reps commit final votes to opposite forks
	auto const on_low = reps.rep (20);
	auto const on_high = reps.rep (20);
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (on_low, nano::vote::timestamp_final, low->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (on_high, nano::vote::timestamp_final, high->hash (), 0s, epoch));

	// The tie resolves to the higher hash and neither quorum is reached
	auto round1 = ballot.evaluate (reps.query (), 30);
	ASSERT_EQ (high, round1.winner);
	ASSERT_FALSE (round1.quorum.normal);
	ASSERT_FALSE (round1.quorum.finalized);

	// The rep on the losing fork can still follow the winner with a final vote, the rep on the winner cannot be pulled back
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (on_low, nano::vote::timestamp_final, high->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::replay, ballot.vote (on_high, nano::vote::timestamp_final, low->hash (), 0s, epoch));

	// With both reps on the winner the election can confirm
	auto round2 = ballot.evaluate (reps.query (), 30);
	ASSERT_EQ (high, round2.winner);
	ASSERT_EQ (40, round2.final_winner_weight);
	ASSERT_TRUE (round2.quorum.finalized);
}

/*
 * weights () reports every held block and every voted-for hash with the total and the final-only weight behind it, all read in one weight query.
 * A final vote counts into both, a normal vote only into the total, a held block without votes reports zero, and a hash the ballot does not hold is listed with the weight of its votes.
 */
TEST (election_ballot, weights_per_hash)
{
	test_reps reps;
	auto lighter = create_block ();
	auto heavier = create_block ();
	auto idle = create_block ();
	auto unheld = create_block ();
	nano::election_ballot ballot{ lighter };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (heavier, reps.query ()).outcome);
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (idle, reps.query ()).outcome);

	// Two forks are each backed by one normal and one final vote, the idle fork by none
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (10), nano::vote::timestamp_min, lighter->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (20), nano::vote::timestamp_final, lighter->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (5), nano::vote::timestamp_min, heavier->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (30), nano::vote::timestamp_final, heavier->hash (), 0s, epoch));

	// A final vote for a block the ballot does not hold
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (reps.rep (50), nano::vote::timestamp_final, unheld->hash (), 0s, epoch));

	// One weight query fills both weights of the three held blocks and the unheld hash
	reps.queries = 0;
	auto const weights = ballot.weights (reps.query ());
	ASSERT_EQ (1, reps.queries);
	ASSERT_EQ (4, weights.size ());

	// The total counts both kinds of vote, the final weight only the final ones
	ASSERT_EQ (30, weights.at (lighter->hash ()).weight);
	ASSERT_EQ (20, weights.at (lighter->hash ()).final_weight);
	ASSERT_EQ (35, weights.at (heavier->hash ()).weight);
	ASSERT_EQ (30, weights.at (heavier->hash ()).final_weight);

	// A held block without votes is listed with zero weight
	ASSERT_EQ (0, weights.at (idle->hash ()).weight);
	ASSERT_EQ (0, weights.at (idle->hash ()).final_weight);

	// The unheld hash is listed with the weight of its vote
	ASSERT_EQ (50, weights.at (unheld->hash ()).weight);
	ASSERT_EQ (50, weights.at (unheld->hash ()).final_weight);

	// The winner is the heaviest held block, despite the heavier unheld hash, with the final weight an evaluation reports
	auto const round = ballot.evaluate (reps.query (), 1);
	ASSERT_EQ (heavier, round.winner);
	ASSERT_EQ (weights.at (heavier->hash ()).final_weight, round.final_winner_weight);
}

/*
 * weights (votes) sums votes that votes_with_weight () already weighed, without another weight query, so a voter breakdown and the block weights built from it always agree.
 * A rep's weight changing after the votes were weighed, as a delegation would, shows up in a fresh weights () but not in the sum of the earlier votes.
 */
TEST (election_ballot, weights_from_weighed_votes)
{
	test_reps reps;
	auto initial = create_block ();
	auto fork = create_block ();
	nano::election_ballot ballot{ initial };
	ASSERT_EQ (nano::election_ballot::insert_outcome::inserted, ballot.insert (fork, reps.query ()).outcome);

	// A final vote on the initial block and a normal one on the fork
	auto const final_rep = reps.rep (10);
	auto const normal_rep = reps.rep (20);
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (final_rep, nano::vote::timestamp_final, initial->hash (), 0s, epoch));
	ASSERT_EQ (nano::election_ballot::vote_result::accepted, ballot.vote (normal_rep, nano::vote::timestamp_min, fork->hash (), 0s, epoch));

	// Weigh the votes once, heaviest rep first, each marked final or not
	auto const votes = ballot.votes_with_weight (reps.query ());
	ASSERT_EQ (2, votes.size ());
	ASSERT_EQ (normal_rep, votes[0].representative);
	ASSERT_EQ (20, votes[0].weight);
	ASSERT_FALSE (votes[0].is_final ());
	ASSERT_EQ (final_rep, votes[1].representative);
	ASSERT_EQ (10, votes[1].weight);
	ASSERT_TRUE (votes[1].is_final ());

	// Weight moves to the final voter after the votes were weighed
	reps.weights[final_rep] = 100;

	// Summing the weighed votes needs no weight query and keeps the weights they were read with
	reps.queries = 0;
	auto const summed = ballot.weights (votes);
	ASSERT_EQ (0, reps.queries);
	ASSERT_EQ (10, summed.at (initial->hash ()).weight);
	ASSERT_EQ (10, summed.at (initial->hash ()).final_weight);
	ASSERT_EQ (20, summed.at (fork->hash ()).weight);
	ASSERT_EQ (0, summed.at (fork->hash ()).final_weight);

	// A fresh read sees the moved weight
	auto const fresh = ballot.weights (reps.query ());
	ASSERT_EQ (100, fresh.at (initial->hash ()).weight);
	ASSERT_EQ (100, fresh.at (initial->hash ()).final_weight);
}

/*
 * tally_key
 */

/*
 * Tally position is weight first, then hash: a heavier block ranks above whatever the hashes, and equal weights resolve to the higher hash.
 * Only an identical (weight, hash) pair compares equal, so two forks never share a position.
 */
TEST (tally_key, order)
{
	nano::tally_key const heavy_low{ 7, nano::block_hash{ 1 } };
	nano::tally_key const light_high{ 5, nano::block_hash{ 9 } };
	nano::tally_key const light_low{ 5, nano::block_hash{ 1 } };
	nano::tally_key const light_low_again{ 5, nano::block_hash{ 1 } };

	// Weight decides first, whatever the hashes
	ASSERT_GT (heavy_low, light_high);
	ASSERT_LT (light_high, heavy_low);

	// Equal weights resolve to the higher hash
	ASSERT_GT (light_high, light_low);
	ASSERT_LT (light_low, light_high);

	// Only the identical pair compares equal
	ASSERT_EQ (light_low, light_low_again);
	ASSERT_NE (light_low, light_high);
}

/*
 * vote_key
 */

/*
 * A representative's vote order is timestamp first, then hash: a newer vote ranks above whatever the hashes, and equal timestamps resolve to the higher hash.
 * The final marker is the highest timestamp, so a final vote ranks above every ordinary vote and can only be followed by a final vote for a higher hash.
 */
TEST (vote_key, order)
{
	nano::vote_key const newer_low{ 2 * nano::vote::timestamp_min, nano::block_hash{ 1 } };
	nano::vote_key const older_high{ nano::vote::timestamp_min, nano::block_hash{ 9 } };
	nano::vote_key const older_low{ nano::vote::timestamp_min, nano::block_hash{ 1 } };
	nano::vote_key const older_low_again{ nano::vote::timestamp_min, nano::block_hash{ 1 } };

	// Timestamp decides first, whatever the hashes
	ASSERT_GT (newer_low, older_high);
	ASSERT_LT (older_high, newer_low);

	// Equal timestamps resolve to the higher hash
	ASSERT_GT (older_high, older_low);
	ASSERT_LT (older_low, older_high);

	// Only the identical pair compares equal
	ASSERT_EQ (older_low, older_low_again);
	ASSERT_NE (older_low, older_high);

	// The final marker ranks above the latest ordinary timestamp, and among finals only a higher hash ranks above
	nano::vote_key const final_low{ nano::vote::timestamp_final, nano::block_hash{ 1 } };
	nano::vote_key const final_high{ nano::vote::timestamp_final, nano::block_hash{ 9 } };
	nano::vote_key const latest_ordinary{ nano::vote::timestamp_max, nano::block_hash{ 9 } };
	ASSERT_GT (final_low, latest_ordinary);
	ASSERT_GT (final_high, final_low);
}
