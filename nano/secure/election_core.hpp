#pragma once

#include <nano/lib/numbers.hpp>
#include <nano/lib/numbers_templ.hpp>
#include <nano/lib/stats_enums.hpp>
#include <nano/secure/election_ballot.hpp>
#include <nano/secure/election_behavior.hpp>
#include <nano/secure/election_pacing.hpp>
#include <nano/secure/election_status.hpp>
#include <nano/secure/fwd.hpp>
#include <nano/secure/vote.hpp>
#include <nano/secure/voting_policy.hpp>

#include <chrono>
#include <memory>
#include <optional>
#include <string_view>

namespace nano
{
/** Point-in-time view of election state needed to solicit votes and broadcast the winner */
struct election_snapshot final
{
	nano::qualified_root qualified_root;
	std::shared_ptr<nano::block> winner;
	bool quorum; // Vote quorum was reached, only final votes are of interest
	nano::election_ballot::vote_map votes;
};

/** Outbound actions requested by an election when ticked, performed by the active elections loop */
struct election_actions final
{
	// Snapshot of the election state, present whenever a flood, directed broadcast or vote request is due
	std::optional<nano::election_snapshot> snapshot;
	// Flood the current winner block to random peers
	bool flood_block{ false };
	// Send the current winner block to the reps that still lack a vote, once its flood had time to spread
	bool broadcast_block{ false };
	// Solicit votes from representatives
	bool request_votes{ false };
	// Election is finished and should be erased from the active set
	bool cleanup{ false };
};

// What an election asks of its owner once an event was applied to it; the election has only changed its own state
struct election_effects final
{
	// The winner moved to another fork
	struct winner_change final
	{
		nano::block_hash previous; // Winner before the change
		std::shared_ptr<nano::block> winner; // Winner now

		bool operator== (winner_change const &) const = default;
	};

	// Route votes for this hash to the election
	std::optional<nano::block_hash> connect;

	// Stop routing votes for this hash to the election
	std::optional<nano::block_hash> disconnect;

	// Erase this block from the network filter so that it can be received again
	std::shared_ptr<nano::block> unfilter;

	// The winner changed, the new one has to be forced into the ledger
	std::optional<winner_change> switched;

	// The winner reached quorum for the first time: cast this vote if the node votes, ahead of its next paced one
	std::optional<nano::vote_intent> vote;

	// The election confirmed with this status: record it, cement the winner and process it again in case it was rolled back meanwhile
	// It is the status as the confirming event left it: without the wall-clock end, and without the first quorum's vote of that same event, which its owner has yet to cast
	std::optional<nano::election_status> confirmed;

	// The election outlived its time to live without a decision
	bool expired{ false };

	// The state or the behavior changed, tick the election again without waiting for its turn
	bool changed{ false };

	// Whether the election asks for nothing
	bool empty () const;

	bool operator== (nano::election_effects const &) const = default;
};

enum class election_state
{
	passive, // only listening for incoming votes
	active, // actively request confirmations
	confirmed, // decided; the record is sealed, the winner block may still be re-broadcast
	expired_unconfirmed, // outlived its time to live without a decision; the record is sealed
	cancelled, // stopped by its owner without a decision; the record is sealed
};

std::string_view to_string (election_state);
nano::stat::detail to_stat_detail (election_state);

/**
 * The state machine of a single election: its lifecycle, its ballot and the pacing of what is sent for it.
 * Holds no lock, reads no clock and reaches no other component: time, representative weights and the quorum delta are passed in with the events that need them, and every event reports what the election asks for instead of acting on it.
 * A sequence of events is therefore fully determined by its inputs, so votes, blocks, tallies, ticks and transitions can be played against it in any order and at any time.
 * Whether this node votes is not the election's concern: it says which vote it stands for and when one is due, and its owner casts the vote or does not.
 * Locking and carrying out the effects are the responsibility of the owner.
 *
 * Invariants:
 * - A sealed election, one that confirmed, expired or was cancelled, never changes its ballot, its winner or its last round again.
 * - An election confirms at most once, and reports the confirmation in the effects of the event that caused it.
 * - An election sealed without a decision stands for no vote from then on.
 * - An election past its time to live expires in the first event that finds it so, before that event records or tallies anything, so no tally counts votes older than that.
 */
class election_core final
{
public:
	// The block becomes the first winner; the constants have to outlive the election
	election_core (std::shared_ptr<nano::block> const & block, nano::election_behavior, nano::election_constants const &, std::chrono::steady_clock::time_point now);

public: // Events
	// Record a representative's vote, the tally that counts it is a separate event; the cooldown that throttles non-final votes is set by the representative's tier
	// A sealed election records nothing and answers late once confirmed, indeterminate otherwise
	nano::vote_code vote (nano::account const & representative, uint64_t timestamp, nano::block_hash const &, nano::vote_source, nano::rep_tier, nano::election_effects &, std::chrono::steady_clock::time_point now);

	// Submit a competing fork block, the tally that weighs it is a separate event; returns what became of the block, nothing if the election is sealed
	// A full ballot tallies with the weight query to find the block it would evict, and weighs `cached_tally`, vote weight observed for the block outside the election
	auto publish (std::shared_ptr<nano::block> const &, nano::election_ballot::weight_fn const & weight_query, nano::uint128_t cached_tally, nano::election_effects &, std::chrono::steady_clock::time_point now) -> std::optional<nano::election_ballot::insert_outcome>;

	// Weigh the recorded votes and decide: move the winner, ask for the first quorum's vote and confirm on final vote quorum; a sealed election decides nothing more
	void tally (nano::election_ballot::weight_fn const & weight_query, nano::uint128_t quorum_delta, nano::election_effects &, std::chrono::steady_clock::time_point now);

	// Advance the state machine: expire, leave the passive state and pace the outbound actions
	nano::election_actions tick (nano::election_effects &, std::chrono::steady_clock::time_point now);

	// The paced vote for the current winner if one is due, recorded as sent; its owner casts it
	// Weighs the votes again first so that the vote names the current winner, which never confirms
	auto broadcast_vote (nano::election_ballot::weight_fn const & weight_query, nano::uint128_t quorum_delta, nano::election_effects &, std::chrono::steady_clock::time_point now) -> std::optional<nano::vote_intent>;

	// Leave the passive state ahead of its time, returns whether it did
	bool transition_active (nano::election_effects &, std::chrono::steady_clock::time_point now);
	// Take the priority behavior unless the election is priority or manual already, returns whether it did
	bool transition_priority (nano::election_effects &);
	// Cancel the election unless it is sealed already
	void cancel (nano::election_effects &, std::chrono::steady_clock::time_point now);
	// Confirm the current winner whatever its quorum, a sealed election stays as it is
	void confirm (nano::election_effects &, std::chrono::steady_clock::time_point now);

	// Expire a live election that outlived its time to live, which the events that record, tally or tick it all do first
	void expire_if_overdue (nano::election_effects &, std::chrono::steady_clock::time_point now);

	// Record the first quorum's vote that went out
	void early_vote_sent ();
	// Record a vote request that went out
	void request_sent (std::chrono::steady_clock::time_point now);
	// Record a flood of the given winner block
	void flood_sent (nano::block_hash const & winner, std::chrono::steady_clock::time_point now);
	// Record a directed broadcast of the given winner block
	void broadcast_sent (nano::block_hash const & winner, std::chrono::steady_clock::time_point now);

public: // Queries
	nano::election_state get_state () const;
	nano::election_behavior get_behavior () const;

	// Whether the election reached confirmation
	bool confirmed () const;
	// Whether the election expired without confirming
	bool failed () const;
	// Whether the election reached a terminal state: the record is sealed and the ballot no longer changes
	bool sealed () const;

	// The vote the election stands for now: its winner, final once it reached quorum or confirmed; nothing once the election ended without a decision
	std::optional<nano::vote_intent> voting_for () const;
	// Whether the paced vote is due: the vote interval has passed and the election still stands for a vote
	bool due_vote (std::chrono::steady_clock::time_point now) const;

	// Summary of the election, the wall-clock time of its end is left for the owner to stamp
	nano::election_status status () const;
	// The status joined with copies of the ballot's votes, blocks and their weights, all read with one call of the weight query
	nano::election_extended_status extended_status (nano::election_ballot::weight_fn const & weight_query) const;

	// Votes and blocks of the election
	nano::election_ballot const & get_ballot () const;

	// When the election entered its current state
	std::chrono::steady_clock::time_point get_state_start () const;
	// Whether no flood of a winner was recorded yet
	bool first_flood () const;

private:
	// Whether the current state allows a move to the given one
	bool can_transition (nano::election_state) const;
	// Move to the given state if the current one allows it and ask to be ticked, returns whether the election moved
	bool transition (nano::election_state, nano::election_effects &, std::chrono::steady_clock::time_point now);

	// Retally the ballot against the given quorum threshold and report a winner switch
	nano::election_ballot::round evaluate (nano::election_ballot::weight_fn const & weight_query, nano::uint128_t quorum_delta, nano::election_effects &);
	// Transition into the confirmed state and report the confirmation, a sealed election stays as it is
	void confirm_once (nano::election_effects &, std::chrono::steady_clock::time_point now);

	// Snapshot for vote solicitation and winner broadcasts
	nano::election_snapshot snapshot () const;
	// Maximum lifetime by election behavior before the election expires
	std::chrono::milliseconds time_to_live () const;
	// Time the election had run for at the given time
	std::chrono::milliseconds duration (std::chrono::steady_clock::time_point) const;

private: // Dependencies
	nano::election_constants const & constants;

private:
	nano::qualified_root const root;
	std::chrono::steady_clock::time_point const start;

	nano::election_state state{ nano::election_state::passive };
	std::chrono::steady_clock::time_point state_start;
	nano::election_behavior behavior;

	// Paces outbound votes, winner block broadcasts and confirmation requests
	nano::election_pacing pacing;

	// Vote and block bookkeeping, owns the current winner
	nano::election_ballot ballot;

	// Result of the last ballot evaluation; the tallies keep status reads cheap, and it becomes the frozen round of a sealed election
	nano::election_ballot::round last_round;

	// Set once a tally shows quorum for the winner, never cleared
	bool quorum_seen{ false };
};
}
