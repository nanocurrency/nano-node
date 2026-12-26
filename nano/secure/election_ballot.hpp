#pragma once

#include <nano/lib/fwd.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/numbers_templ.hpp>
#include <nano/secure/fwd.hpp>
#include <nano/secure/rep_tiers.hpp>
#include <nano/secure/rep_weights.hpp>

#include <boost/container/flat_map.hpp>
#include <boost/container/small_vector.hpp>
#include <boost/unordered/unordered_flat_map.hpp>

#include <chrono>
#include <compare>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace nano
{
// Position of one vote in a representative's (timestamp, hash) order: equal timestamps resolve to the higher hash
struct vote_key final
{
	uint64_t timestamp;
	nano::block_hash hash;

	std::strong_ordering operator<=> (nano::vote_key const &) const = default;
};

// A representative's most recent vote observed by one election
struct vote_info final
{
	std::chrono::steady_clock::time_point arrival{}; // When this node received the vote, anchors the cooldown window
	uint64_t timestamp{ 0 }; // Timestamp carried by the vote itself, higher supersedes lower
	nano::block_hash hash{ 0 }; // Block the representative voted for

	// Position in the representative's (timestamp, hash) order
	nano::vote_key key () const;

	// Whether the timestamp marks a final vote
	bool is_final () const;
};

// A recorded vote joined with the representative's current weight
struct vote_with_weight_info final
{
	nano::account representative{ 0 }; // Representative that cast the vote
	std::chrono::steady_clock::time_point arrival{}; // When this node received the vote
	uint64_t timestamp{ 0 }; // Timestamp carried by the vote
	nano::block_hash hash{ 0 }; // Block the representative voted for
	nano::uint128_t weight{ 0 }; // Representative weight when the report was created

	// Whether the timestamp marks a final vote
	bool is_final () const;
};

// Vote weight behind one block
struct block_weight final
{
	nano::uint128_t weight{ 0 }; // Normal + final votes
	nano::uint128_t final_weight{ 0 }; // Final votes only
};

// Tally position of one block: weight first, then hash, so equal weights resolve to the higher hash
struct tally_key final
{
	nano::uint128_t weight;
	nano::block_hash hash;

	std::strong_ordering operator<=> (nano::tally_key const &) const = default;
};

// Blocks ordered by tally position; hashes are unique, so equal-weight forks remain distinct entries
using tally_map = std::map<nano::tally_key, std::shared_ptr<nano::block>, std::greater<nano::tally_key>>;

// Which quorums a tally shows for the winner
struct election_quorum final
{
	bool normal{ false }; // The winner leads every rival by the threshold: safe to issue a final vote for it
	bool finalized{ false }; // The winner's final votes reach the threshold, which confirms only together with the lead
};

// Minimum time between subsequent non-final votes from a representative of the given tier
std::chrono::seconds calculate_vote_cooldown (nano::rep_tier tier, nano::election_constants const &);

// The same cooldown for a representative of the given weight, classified against the online stake
std::chrono::seconds calculate_vote_cooldown (nano::uint128_t weight, nano::uint128_t online_stake, nano::election_constants const &);

/**
 * Consensus bookkeeping for a single election: records one vote per representative, holds the competing blocks (forks of a single root) and selects a winner and leader from those votes.
 * The entire state is { votes, blocks, winner, leader }; vote () writes the votes, insert () the blocks, evaluate () the winner and the leader, and every tally is computed fresh from the recorded votes.
 * Representative weight and time are supplied by the caller with each call, making the class deterministic and self-contained; locking is the responsibility of the owning election.
 * Every tally reads the weights of all voting reps with a single call of the weight query it is given, so one tally never mixes weights from before and after a concurrent ledger update.
 *
 * Invariants:
 * - One vote per representative, so a rep can never back two blocks at once.
 * - A rep's vote only advances in (timestamp, hash) order and is never erased, so a replayed older vote can never overwrite a newer one, regardless of which blocks come and go.
 * - The number of held blocks never exceeds the maximum.
 * - The winner and leader start at the initial block and are updated together only when the total weight of all recorded votes reaches the threshold supplied to evaluate ().
 * - The winner is the heaviest held block at that evaluation; it is never evicted and is the only block the owning election broadcasts or votes for.
 * - The leader is the heaviest voted-for hash at that evaluation; it may be unheld and its block bypasses the normal admission weight check if received later.
 * - Equal weights and equal vote timestamps both resolve to the higher hash, so a winner picked by a tie is a fork every rep may still move its final vote to.
 */
class election_ballot final
{
public:
	static size_t constexpr default_max_blocks{ 10 };

private:
	static size_t constexpr inline_hashes{ 4 }; // Voted-for hashes weighed and blocks held without allocating, an election rarely sees more
	static size_t constexpr inline_reps{ 256 }; // Voters tallied without allocating, with room to spare over the live network's principal representatives

public:
	// Writes the weight of `reps[i]` to `weights[i]`, all read from one consistent snapshot; a slot that is left alone counts as zero
	using weight_fn = std::function<void (std::span<nano::account const> reps, std::span<nano::uint128_t> weights)>;

	// Latest vote per representative, kept flat so a copy is one allocation
	using vote_map = boost::unordered_flat_map<nano::account, nano::vote_info>;

	// Hashes of held blocks, with inline room for the default limit
	using hash_list = boost::container::small_vector<nano::block_hash, default_max_blocks>;

	// Held blocks by hash, sorted flat with inline room for the few blocks an election usually holds, so a copy is at most one allocation
	using block_map = boost::container::small_flat_map<nano::block_hash, std::shared_ptr<nano::block>, inline_hashes>;

	// A sorted vector of hash and weight pairs that keeps its first `inline_hashes` entries inside the object and moves to the heap only past that
	// An election rarely weighs more than a few hashes, so the map fits inline and a lookup is a few comparisons
	using weight_map = boost::container::small_flat_map<nano::block_hash, nano::block_weight, inline_hashes>;

	// The initial block becomes both the first winner and the first leader
	// Requires a non-null initial block and room for at least one block
	explicit election_ballot (std::shared_ptr<nano::block> const & initial, size_t max_blocks = default_max_blocks);

public: // Votes
	enum class vote_result
	{
		accepted, // Vote recorded as the rep's current vote
		replay, // Does not rank above the rep's recorded vote, ordered by timestamp then hash
		ignored, // Valid but arrived within the rep's cooldown window
	};

	// Record a representative's vote
	// The hash may refer to a block this ballot does not hold: the vote is still recorded and anchors the rep's replay and cooldown checks, but carries no tally weight while unheld
	// A cooldown of 0 disables throttling; a rep's first final vote always bypasses it
	vote_result vote (nano::account const & rep, uint64_t timestamp, nano::block_hash const & hash, std::chrono::seconds cooldown, std::chrono::steady_clock::time_point now);

	// The representative's recorded vote, if any
	std::optional<nano::vote_info> find_vote (nano::account const &) const;

	// Whether any representative's current vote references the hash
	bool has_vote_for (nano::block_hash const &) const;

public: // Blocks
	enum class insert_outcome
	{
		inserted, // Newly added
		updated, // Hash already present, the stored block was refreshed (e.g. with higher work)
		replaced, // Ballot was full, the weakest non-winner block was evicted to make room
		rejected, // Ballot is full and the block's backing weight does not outweigh any non-winner block
	};

	struct insert_result final
	{
		insert_outcome outcome;
		std::shared_ptr<nano::block> evicted{}; // The evicted block, set when replaced
	};

	// The only way blocks enter or leave, keeping the ballot within its block limit
	// A full ballot tallies its votes with the weight query to find the weakest non-winner, a ballot with room does not call it
	// `cached_tally` is externally observed weight backing the incoming block (e.g. from the vote cache); when the ballot is full, the stronger of it and the block's retained tallied weight must exceed the weakest non-winner's tallied weight to evict it
	// The stored leader bypasses the weight comparison so a full ballot makes room for its block
	// Eviction does not touch recorded votes: votes for an evicted block keep anchoring their reps, back its readmission and count again once it is re-inserted
	insert_result insert (std::shared_ptr<nano::block> const &, weight_fn const & weight_query, nano::uint128_t cached_tally = 0);

public: // Tally
	struct round final
	{
		std::shared_ptr<nano::block> winner; // Current winner after this round, never null
		nano::uint128_t winner_weight{ 0 }; // Vote weight behind the winner, normal + final votes
		nano::uint128_t final_winner_weight{ 0 }; // Vote weight behind the winner, final votes only
		nano::election_quorum quorum; // Which quorums this round shows for the winner
	};

	// Recompute the tally with the given weight query and advance the winner and the leader; the only state change besides vote/insert
	// Both slots move only once the total voted weight reaches `quorum_threshold`, so a lead among the first few votes cannot move them while participation is still low
	// When total recorded vote weight reaches `quorum_threshold`, the winner becomes the heaviest held block and the leader becomes the heaviest voted-for hash overall, which may be unheld
	[[nodiscard]] round evaluate (weight_fn const & weight_query, nano::uint128_t quorum_threshold);

public: // Queries
	// Held winner selected by the latest evaluation that reached its threshold, or the initial block before one; never null
	std::shared_ptr<nano::block> winner () const;

	// Leader selected by the latest evaluation that reached its threshold, or the initial block before one; may be unheld
	nano::block_hash leader () const;

	// The held block with the given hash, or null
	std::shared_ptr<nano::block> find_block (nano::block_hash const &) const;

	// Whether a block with the given hash is held
	bool contains_block (nano::block_hash const &) const;

	// Current tally without advancing the winner
	nano::tally_map tally (weight_fn const & weight_query) const;

	// Weight behind every held block and every voted-for hash, zero for held blocks without votes, without advancing the winner
	weight_map weights (weight_fn const & weight_query) const;

	// The same, summed from votes already weighed by votes_with_weight (), so both views share one weight query
	weight_map weights (std::span<nano::vote_with_weight_info const> votes) const;

	// All held blocks by hash
	block_map blocks () const;

	// All recorded votes by representative
	vote_map votes () const;

	// All recorded votes with the reps' current weights, heaviest rep first
	std::vector<nano::vote_with_weight_info> votes_with_weight (weight_fn const & weight_query) const;

	// Number of representatives with a recorded vote
	size_t voter_count () const;

	// Number of held blocks
	size_t block_count () const;

	// Whether the block limit is reached, so that a new block has to outweigh a held one to get in
	bool full () const;

	// Hashes of the held blocks, winner included
	hash_list block_hashes () const;

private:
	// Vote weight per voted-for block hash, including unheld hashes
	struct block_weights final
	{
		weight_map weights;

		// Weight behind the hash (normal + final votes), zero when nothing is tallied for it
		nano::uint128_t weight (nano::block_hash const &) const;

		// Weight behind the hash from final votes only, zero when nothing is tallied for it
		nano::uint128_t final_weight (nano::block_hash const &) const;
	};

	// Calls `visit (rep, vote_info, weight)` for every recorded vote, with all weights fetched by a single call of the weight query
	template <typename Visitor>
	void for_each_weighted_vote (weight_fn const & weight_query, Visitor && visit) const;

	// Sums the weight behind every voted-for hash, read with one call of the weight query
	block_weights compute_weights (weight_fn const & weight_query) const;

	// Order the weights of held blocks into a tally, dropping weight behind unheld hashes
	nano::tally_map make_tally (block_weights const &) const;

private: // Dependencies
	size_t const max_blocks;

private: // The entire mutable state
	vote_map votes_m; // vote (): latest vote per rep, may reference unheld hashes
	block_map blocks_m; // insert (): competing blocks, always includes the winner
	nano::block_hash winner_m; // evaluate (): held winner, updated only when total recorded vote weight reaches the supplied threshold
	nano::block_hash leader_m; // evaluate (): leader, updated only when total recorded vote weight reaches the supplied threshold and may be unheld
};
}
