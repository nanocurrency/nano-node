#pragma once

#include <nano/lib/id_dispenser.hpp>
#include <nano/lib/locks.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/numbers_templ.hpp>
#include <nano/lib/stats_enums.hpp>
#include <nano/node/fwd.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/election_ballot.hpp>
#include <nano/secure/election_pacing.hpp>
#include <nano/secure/election_status.hpp>
#include <nano/secure/voting_policy.hpp>

#include <chrono>
#include <memory>
#include <optional>
#include <unordered_map>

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
	bool directed_broadcast{ false };
	// Solicit votes from representatives
	bool request_votes{ false };
	// Election is finished and should be erased from the active set
	bool cleanup{ false };
};

// What an election asks of the node once an event was applied to it, collected with the election mutex held and performed before it is released
struct election_effects final
{
	// The winner moved to another fork
	struct winner_change final
	{
		nano::block_hash previous; // Winner before the change
		std::shared_ptr<nano::block> winner; // Winner now
	};

	// Route votes for this hash to the election
	std::optional<nano::block_hash> connect;

	// Stop routing votes for this hash to the election
	std::optional<nano::block_hash> disconnect;

	// Erase this block from the network filter so that it can be received again
	std::shared_ptr<nano::block> unfilter;

	// The winner changed, the new one has to be forced into the ledger
	std::optional<winner_change> switched;

	// Cast this vote
	std::optional<nano::vote_intent> vote;

	// The election confirmed with this status: record it, cement the winner and process it again in case it was rolled back meanwhile
	std::optional<nano::election_status> confirmed;

	// The election outlived its time to live without a decision
	bool expired{ false };

	// The state or the behavior changed, tick the election again without waiting for its turn
	bool changed{ false };
};

enum class election_state
{
	passive, // only listening for incoming votes
	active, // actively request confirmations
	confirmed, // decided; the record is sealed, the winner block may still be re-broadcast
	expired_confirmed,
	expired_unconfirmed,
	cancelled,
};

std::string_view to_string (election_state);
nano::stat::detail to_stat_detail (election_state);

class election final : public std::enable_shared_from_this<election>
{
	nano::id_t const id{ nano::next_id () }; // Track individual objects when tracing

private:
	// Callbacks
	std::function<void (nano::qualified_root const &)> update_action;

private: // State management
	nano::election_state state_m{ election_state::passive };

	std::chrono::steady_clock::time_point state_start{ std::chrono::steady_clock::now () };

	// Whether the current state allows a move to the given one
	bool can_transition (nano::election_state) const;
	// Move to the given state if the current one allows it and ask to be ticked, returns whether the election moved
	bool transition (nano::election_state, nano::election_effects &, std::chrono::steady_clock::time_point now);

public: // State transitions
	// Advance the election state machine and return the outbound actions that are due
	nano::election_actions tick (std::chrono::steady_clock::time_point now);

	// Broadcast a vote for the current winner via the vote generator, if one is due
	void broadcast_vote ();

	// Record a successful confirmation request round
	void request_sent ();
	// Record a flood of the given winner block the block rebroadcaster took
	void flood_sent (nano::block_hash const & winner);
	// Record a directed broadcast of the given winner block that reached at least one rep
	void broadcast_sent (nano::block_hash const & winner);

	bool transition_active ();
	bool transition_priority ();

	// Outcome of a requested state change
	struct transition_result final
	{
		nano::election_state previous; // State observed before the request
		nano::election_state current; // State after the request, equal to previous when nothing changed
	};

	// Cancel the election unless it is already sealed
	transition_result cancel ();

public: // Status
	bool confirmed () const;
	bool failed () const;
	std::shared_ptr<nano::block> winner () const;
	std::chrono::milliseconds duration () const;

	// The vote this node casts in the election now, nothing while the node does not vote or once the election ended without a decision
	std::optional<nano::vote_intent> voting_for () const;

	// Copy of the current status, composed under the mutex
	nano::election_status get_status () const;
	// The status joined with copies of the ballot's votes, blocks and tally
	nano::election_extended_status get_extended_status () const;

	nano::tally_map tally () const;

public: // Interface
	election (
	nano::node &,
	std::shared_ptr<nano::block> const & block,
	nano::election_behavior behavior,
	nano::bucket_index bucket = 0,
	std::function<void (nano::qualified_root const &)> update_action = nullptr);

	std::shared_ptr<nano::block> find (nano::block_hash const &) const;

	/*
	 * Process vote. Internally uses cooldown to throttle non-final votes, set by the representative's tier
	 * If the election reaches consensus, it will be confirmed
	 */
	nano::vote_code vote (nano::account const & representative, uint64_t timestamp, nano::block_hash const & block_hash, nano::vote_source, nano::rep_tier = nano::rep_tier::none);

	// Submit a competing fork block; returns whether it was newly admitted to the ballot
	bool publish (std::shared_ptr<nano::block> const & block);

	std::chrono::steady_clock::time_point get_election_start () const
	{
		return election_start;
	}
	std::chrono::steady_clock::time_point get_state_start () const
	{
		nano::lock_guard<nano::mutex> guard{ mutex };
		return state_start;
	}

private: // Dependencies
	nano::node & node;

private:
	// Paces outbound votes, winner block broadcasts and confirmation requests
	nano::election_pacing pacing;
	// Vote and block bookkeeping, owns the current winner
	nano::election_ballot ballot;

public: // Information
	uint64_t const height;
	nano::root const root;
	nano::qualified_root const qualified_root;
	nano::account const account;
	nano::bucket_index const bucket;

	std::vector<nano::vote_with_weight_info> votes_with_weight () const;
	nano::election_behavior behavior () const;
	nano::election_state state () const;

	// All recorded votes by representative
	std::unordered_map<nano::account, nano::vote_info> votes () const;
	// All held blocks by hash
	nano::election_ballot::block_map blocks () const;
	// Hashes of the held blocks
	nano::election_ballot::hash_list blocks_hashes () const;
	// Whether a block with the given hash is held
	bool contains_block (nano::block_hash const &) const;

	size_t voter_count () const;
	size_t block_count () const;

private:
	// Retally the ballot against the current quorum threshold and report a winner switch
	nano::election_ballot::round evaluate_locked (nano::election_effects &);
	// Confirm the current winner once final vote quorum is met
	void confirm_if_quorum (nano::election_effects &, std::chrono::steady_clock::time_point now);
	// Snapshot for vote solicitation and winner broadcasts
	nano::election_snapshot snapshot_locked () const;
	// Whether the election reached confirmation, including the expired-confirmed end state
	bool confirmed_locked () const;
	// Whether the election reached a terminal state: the record is sealed and the ballot no longer changes
	bool sealed_locked () const;
	// Compose the current status from the ballot, the single place where the public status copy is derived
	nano::election_status status_locked () const;
	// Extend the composed status with copies of the ballot's votes, blocks and tally
	nano::election_extended_status extended_status_locked () const;
	// Transition into the confirmed state and report the confirmation, a sealed election stays as it is
	void confirm_once (nano::election_effects &, std::chrono::steady_clock::time_point now);
	// The vote voting_for () reports, read with the mutex held
	std::optional<nano::vote_intent> voting_for_locked () const;
	// Ask for a vote for the current winner if one is due, final if reached quorum or already confirmed
	void broadcast_vote_locked (nano::election_effects &, std::chrono::steady_clock::time_point now);
	// Maximum lifetime by election behavior before the election expires
	std::chrono::milliseconds time_to_live () const;
	// Expire an unconfirmed election that outlived its time to live, returns whether this call expired it
	bool expire_if_overdue_locked (nano::election_effects &, std::chrono::steady_clock::time_point now);
	// Time the election has run for as of the given time
	std::chrono::milliseconds duration (std::chrono::steady_clock::time_point now) const;

	// Record the vote and re-tally
	nano::vote_code vote_locked (nano::account const & representative, uint64_t timestamp, nano::block_hash const & block_hash, nano::vote_source, nano::rep_tier, nano::election_effects &, std::chrono::steady_clock::time_point now);
	// Offer the block to the ballot and re-tally if it got in, returns whether it did; a full ballot weighs the cached tally
	bool publish_locked (std::shared_ptr<nano::block> const & block, nano::uint128_t cached_tally, nano::election_effects &, std::chrono::steady_clock::time_point now);
	// Advance the state machine and return the outbound actions that are due
	nano::election_actions tick_locked (nano::election_effects &, std::chrono::steady_clock::time_point now);

	// Carry out, count and log what an event asked for, with the mutex held
	void perform (nano::election_effects const &, std::chrono::steady_clock::time_point now);

private:
	// Set once a tally shows quorum for the winner, never cleared
	bool is_quorum{ false };

	nano::election_behavior behavior_m;
	std::chrono::steady_clock::time_point const election_start{ std::chrono::steady_clock::now () };

	// Result of the last ballot evaluation; the winner anchors switch detection, the tallies keep status reads cheap, and it becomes the frozen round of a sealed election
	nano::election_ballot::round last_round;

	// Wall-clock time the election reached confirmation, unset while unconfirmed
	std::chrono::system_clock::time_point election_end{};

	// Time from election start to confirmation, unset while unconfirmed
	std::chrono::milliseconds election_duration{};

	mutable nano::mutex mutex;

public: // Logging
	void operator() (nano::object_stream &) const;

public: // Only used in tests
	void force_confirm ();
};
}
