#include <nano/lib/assert.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/secure/election_ballot.hpp>
#include <nano/secure/network_params.hpp>
#include <nano/secure/rep_tiers.hpp>
#include <nano/secure/vote.hpp>

#include <algorithm>

/*
 * vote_info
 */

nano::vote_key nano::vote_info::key () const
{
	return { timestamp, hash };
}

bool nano::vote_info::is_final () const
{
	return nano::vote::is_final_timestamp (timestamp);
}

/*
 * vote_with_weight_info
 */

bool nano::vote_with_weight_info::is_final () const
{
	return nano::vote::is_final_timestamp (timestamp);
}

/*
 * calculate_vote_cooldown
 */

std::chrono::seconds nano::calculate_vote_cooldown (nano::uint128_t weight, nano::uint128_t online_stake, nano::election_constants const & constants)
{
	// The throttling levels follow the shared rep tier boundaries
	return calculate_vote_cooldown (nano::calculate_rep_tier (weight, online_stake), constants);
}

std::chrono::seconds nano::calculate_vote_cooldown (nano::rep_tier tier, nano::election_constants const & constants)
{
	switch (tier)
	{
		case nano::rep_tier::tier_3:
			return constants.vote_cooldown_tier_3;
		case nano::rep_tier::tier_2:
			return constants.vote_cooldown_tier_2;
		case nano::rep_tier::tier_1:
		case nano::rep_tier::none:
			return constants.vote_cooldown;
	}
	debug_assert (false);
	return constants.vote_cooldown;
}

/*
 * election_ballot
 */

nano::election_ballot::election_ballot (std::shared_ptr<nano::block> const & initial, size_t max_blocks_a) :
	max_blocks{ max_blocks_a }
{
	release_assert (initial != nullptr);
	release_assert (max_blocks > 0);

	// The initial block seeds both slots; the winner always exists and is always held
	winner_m = initial->hash ();
	leader_m = winner_m;
	blocks_m.emplace (winner_m, initial);
}

/*
 * Votes
 */

nano::election_ballot::vote_result nano::election_ballot::vote (nano::account const & rep, uint64_t timestamp, nano::block_hash const & hash, std::chrono::seconds cooldown, std::chrono::steady_clock::time_point now)
{
	// A rep's first vote is admitted unconditionally; later votes are checked against the recorded one
	if (auto existing = votes_m.find (rep); existing != votes_m.end ())
	{
		auto const & last_vote = existing->second;

		// Replay checks come before throttling, so a stale vote is rejected even inside the cooldown window
		// Equal timestamps only advance towards the higher hash, the direction tally position breaks ties too, so a rep's final vote can always follow a tie-broken winner
		if (nano::vote_key{ timestamp, hash } <= last_vote.key ())
		{
			return vote_result::replay;
		}

		// A rep's first final vote passes immediately, a final vote replacing another final does not
		bool const first_final = nano::vote::is_final_timestamp (timestamp) && !last_vote.is_final ();
		bool const past_cooldown = last_vote.arrival <= now - cooldown;
		if (!first_final && !past_cooldown)
		{
			return vote_result::ignored;
		}
	}

	// The vote replaces the rep's recorded vote entirely and becomes the anchor for future admission checks
	votes_m[rep] = { now, timestamp, hash };
	return vote_result::accepted;
}

std::optional<nano::vote_info> nano::election_ballot::find_vote (nano::account const & rep) const
{
	if (auto existing = votes_m.find (rep); existing != votes_m.end ())
	{
		return existing->second;
	}
	return std::nullopt;
}

bool nano::election_ballot::has_vote_for (nano::block_hash const & hash) const
{
	return std::any_of (votes_m.begin (), votes_m.end (), [&hash] (auto const & entry) {
		return entry.second.hash == hash;
	});
}

/*
 * Blocks
 */

auto nano::election_ballot::insert (std::shared_ptr<nano::block> const & block, weight_fn const & weight_query, nano::uint128_t cached_tally) -> insert_result
{
	release_assert (block != nullptr);

	auto const hash = block->hash ();

	// A block already held is refreshed in place, e.g. the same block republished with a higher work value
	if (auto existing = blocks_m.find (hash); existing != blocks_m.end ())
	{
		existing->second = block;
		return { insert_outcome::updated };
	}

	// A new block is admitted without a weight comparison while there is room
	if (blocks_m.size () < max_blocks)
	{
		blocks_m.emplace (hash, block);
		return { insert_outcome::inserted };
	}

	// Find the weakest non-winner using a fresh tally of the recorded votes
	auto const block_weights = compute_weights (weight_query);
	std::optional<nano::tally_key> weakest;

	for (auto const & [held_hash, held_block] : blocks_m)
	{
		// The winner is never an eviction candidate, regardless of its weight
		if (held_hash == winner_m)
		{
			continue;
		}

		// Blocks without votes have zero weight; prefer lower weight, then lower hash to keep eviction deterministic
		nano::uint128_t const held_weight = block_weights.weight (held_hash);
		nano::tally_key const entry{ held_weight, held_hash };

		if (!weakest || entry < *weakest)
		{
			weakest = entry;
		}
	}

	if (!weakest)
	{
		return { insert_outcome::rejected };
	}

	// The stored leader bypasses the weight comparison when its block becomes available
	if (hash != leader_m)
	{
		// The incoming block is also backed by any votes retained for it here; a rep may be counted by both sources, so they must not add
		auto const incoming_weight = std::max (cached_tally, block_weights.weight (hash));

		// Evict only if the incoming block is backed by strictly more weight than the weakest, equal weight favors the incumbent
		if (incoming_weight <= weakest->weight)
		{
			return { insert_outcome::rejected };
		}
	}

	// The winner is what the election broadcasts and votes for, no eviction may ever take it
	release_assert (weakest->hash != winner_m);

	// Only the block is removed, its recorded votes are deliberately retained
	auto const victim = blocks_m.find (weakest->hash);
	release_assert (victim != blocks_m.end ());
	auto evicted = victim->second;
	blocks_m.erase (victim);
	blocks_m.emplace (hash, block);

	release_assert (blocks_m.size () <= max_blocks);

	return { insert_outcome::replaced, evicted };
}

/*
 * Tally
 */

nano::uint128_t nano::election_ballot::block_weights::weight (nano::block_hash const & hash) const
{
	auto existing = weights.find (hash);
	return existing != weights.end () ? existing->second.weight : 0;
}

nano::uint128_t nano::election_ballot::block_weights::final_weight (nano::block_hash const & hash) const
{
	auto existing = weights.find (hash);
	return existing != weights.end () ? existing->second.final_weight : 0;
}

template <typename Visitor>
void nano::election_ballot::for_each_weighted_vote (weight_fn const & weight_query, Visitor && visit) const
{
	release_assert (weight_query != nullptr);

	// Reps and their weights side by side
	boost::container::small_vector<nano::account, inline_reps> reps;
	reps.reserve (votes_m.size ());
	for (auto const & [rep, info] : votes_m)
	{
		reps.push_back (rep);
	}

	// A rep the query knows nothing about keeps its zero
	boost::container::small_vector<nano::uint128_t, inline_reps> weights (reps.size (), nano::uint128_t{ 0 });
	weight_query (reps, weights);

	// Weights are matched to votes by position, so every vote must still be where it was when the reps were collected
	size_t index{ 0 };
	for (auto const & [rep, info] : votes_m)
	{
		release_assert (index < reps.size () && reps[index] == rep, "votes changed during the weight query");
		visit (rep, info, weights[index]);
		++index;
	}
	release_assert (index == reps.size (), "votes changed during the weight query");
}

auto nano::election_ballot::compute_weights (weight_fn const & weight_query) const -> block_weights
{
	// Accumulate the weight behind every voted-for hash, including hashes not held; make_tally filters those out
	block_weights result;
	for_each_weighted_vote (weight_query, [&result] (nano::account const &, nano::vote_info const & info, nano::uint128_t const & rep_weight) {
		auto & entry = result.weights[info.hash];
		entry.weight += rep_weight;
		// All weight in existence fits the type and every rep counts once, so a sum that wraps means the weights are not one snapshot
		release_assert (entry.weight >= rep_weight, "vote weight behind a block overflowed");
		// A final vote counts into both totals, so the final weight is always a subset of the block weight
		if (info.is_final ())
		{
			entry.final_weight += rep_weight;
			release_assert (entry.final_weight <= entry.weight);
		}
	});
	return result;
}

nano::tally_map nano::election_ballot::make_tally (block_weights const & block_weights) const
{
	// Only held blocks enter the tally, weight behind unheld hashes is dropped here; the map comparator orders the entries
	nano::tally_map result;
	for (auto const & [hash, entry] : block_weights.weights)
	{
		if (auto held = blocks_m.find (hash); held != blocks_m.end ())
		{
			result.emplace (nano::tally_key{ entry.weight, hash }, held->second);
		}
	}
	return result;
}

auto nano::election_ballot::evaluate (weight_fn const & weight_query, nano::uint128_t quorum_threshold) -> round
{
	auto const block_weights = compute_weights (weight_query);

	// Participation is all recorded vote weight, held or unheld: it measures how much weight has spoken, not what it backs
	nano::uint128_t total_weight{ 0 };
	for (auto const & [hash, entry] : block_weights.weights)
	{
		total_weight += entry.weight;
		release_assert (total_weight >= entry.weight, "total vote weight overflowed");
	}

	// Both slots advance only once enough weight participates, so a lead among the first few votes cannot move them
	if (total_weight >= quorum_threshold)
	{
		// The heaviest voted-for hash takes the leader slot, held or not, and the heaviest held one the winner slot; ties resolve to the higher hash
		std::optional<nano::tally_key> heaviest;
		std::optional<nano::tally_key> heaviest_held;
		for (auto const & [hash, entry] : block_weights.weights)
		{
			nano::tally_key const candidate{ entry.weight, hash };
			if (!heaviest || candidate > *heaviest)
			{
				heaviest = candidate;
			}
			if (blocks_m.contains (hash) && (!heaviest_held || candidate > *heaviest_held))
			{
				heaviest_held = candidate;
			}
		}

		if (heaviest_held)
		{
			winner_m = heaviest_held->hash;
		}
		if (heaviest)
		{
			leader_m = heaviest->hash;
		}
	}

	round result;

	// The winner may have no votes at all, e.g. the initial block before any vote arrived, so both weights may be zero
	result.winner = winner ();
	result.winner_weight = block_weights.weight (winner_m);
	result.final_winner_weight = block_weights.final_weight (winner_m);

	// The runner-up is the heaviest rival across every voted-for hash
	nano::uint128_t runner_up{ 0 };
	for (auto const & [hash, entry] : block_weights.weights)
	{
		if (hash != winner_m)
		{
			runner_up = std::max (runner_up, entry.weight);
		}
	}

	// Quorum requires the winner to lead the runner-up by the full threshold, not merely reach it in absolute weight, so a close race between heavy forks does not count as a decided election
	// Below the evaluation threshold the stored winner can trail the runner-up; the first comparison rejects that case and guards the unsigned subtraction
	result.quorum.normal = result.winner_weight >= runner_up && result.winner_weight - runner_up >= quorum_threshold;
	result.quorum.finalized = result.final_winner_weight >= quorum_threshold;

	return result;
}

/*
 * Queries
 */

std::shared_ptr<nano::block> nano::election_ballot::winner () const
{
	// The winner hash always resolves to a held block: insert never evicts it and evaluate only assigns held hashes
	auto existing = blocks_m.find (winner_m);
	release_assert (existing != blocks_m.end ());
	return existing->second;
}

nano::block_hash nano::election_ballot::leader () const
{
	return leader_m;
}

std::shared_ptr<nano::block> nano::election_ballot::find_block (nano::block_hash const & hash) const
{
	if (auto existing = blocks_m.find (hash); existing != blocks_m.end ())
	{
		return existing->second;
	}
	return nullptr;
}

bool nano::election_ballot::contains_block (nano::block_hash const & hash) const
{
	return blocks_m.contains (hash);
}

nano::tally_map nano::election_ballot::tally (weight_fn const & weight_query) const
{
	return make_tally (compute_weights (weight_query));
}

nano::election_ballot::weight_map nano::election_ballot::weights (weight_fn const & weight_query) const
{
	return weights (votes_with_weight (weight_query));
}

nano::election_ballot::weight_map nano::election_ballot::weights (std::span<nano::vote_with_weight_info const> votes) const
{
	// Every held block gets an entry, so blocks without votes report zero
	weight_map result;
	for (auto const & [hash, block] : blocks_m)
	{
		result.emplace (hash, nano::block_weight{});
	}

	// Add each vote's weight to its hash, held or not
	for (auto const & vote : votes)
	{
		auto & entry = result[vote.hash];
		entry.weight += vote.weight;
		release_assert (entry.weight >= vote.weight, "vote weight behind a block overflowed");
		if (vote.is_final ())
		{
			entry.final_weight += vote.weight;
		}
	}
	return result;
}

nano::election_ballot::block_map nano::election_ballot::blocks () const
{
	return blocks_m;
}

nano::election_ballot::vote_map nano::election_ballot::votes () const
{
	return votes_m;
}

std::vector<nano::vote_with_weight_info> nano::election_ballot::votes_with_weight (weight_fn const & weight_query) const
{
	std::vector<nano::vote_with_weight_info> result;
	result.reserve (votes_m.size ());
	for_each_weighted_vote (weight_query, [&result] (nano::account const & rep, nano::vote_info const & info, nano::uint128_t const & rep_weight) {
		result.push_back ({ rep, info.arrival, info.timestamp, info.hash, rep_weight });
	});

	// Heaviest reps first, ties ordered by account so the report is deterministic
	std::sort (result.begin (), result.end (), [] (auto const & lhs, auto const & rhs) {
		if (lhs.weight != rhs.weight)
		{
			return lhs.weight > rhs.weight;
		}
		return lhs.representative < rhs.representative;
	});

	return result;
}

size_t nano::election_ballot::voter_count () const
{
	return votes_m.size ();
}

size_t nano::election_ballot::block_count () const
{
	return blocks_m.size ();
}

bool nano::election_ballot::full () const
{
	return blocks_m.size () >= max_blocks;
}

nano::election_ballot::hash_list nano::election_ballot::block_hashes () const
{
	hash_list result;
	for (auto const & [hash, block] : blocks_m)
	{
		result.push_back (hash);
	}
	return result;
}
