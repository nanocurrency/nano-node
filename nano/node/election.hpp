#pragma once

#include <nano/lib/id_dispenser.hpp>
#include <nano/lib/locks.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/numbers_templ.hpp>
#include <nano/lib/stats_enums.hpp>
#include <nano/node/fwd.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/election_ballot.hpp>
#include <nano/secure/election_core.hpp>
#include <nano/secure/election_status.hpp>
#include <nano/secure/voting_policy.hpp>

#include <chrono>
#include <memory>
#include <optional>
#include <unordered_map>

namespace nano
{
/**
 * An election as the rest of the node sees it: a nano::election_core behind a mutex.
 * Every call reads the clock, the representative weights and the quorum delta the event needs, applies the event to the core, and carries out, counts and logs what the core asked for before the mutex is released.
 * Whether this node votes is decided here, the core only says which vote the election stands for and when one is due.
 */
class election final : public std::enable_shared_from_this<election>
{
	nano::id_t const id{ nano::next_id () }; // Track individual objects when tracing

private:
	// Callbacks
	std::function<void (nano::qualified_root const &)> update_action;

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
	// When the election entered its current state
	std::chrono::steady_clock::time_point get_state_start () const;

private: // Dependencies
	nano::node & node;

	// Reads representative weights from the ledger, handed to every tally
	nano::election_ballot::weight_fn const weight_query;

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
	// The core's status with the wall-clock end of the election, the single place where the public status copy is derived
	nano::election_status status_locked () const;
	// Extend the composed status with copies of the ballot's votes, blocks and tally
	nano::election_extended_status extended_status_locked () const;
	// Time the election has run for as of the given time
	std::chrono::milliseconds duration (std::chrono::steady_clock::time_point now) const;
	// Whether every recorded voter counts as online, as the quorum delta assumes of the votes a tally weighs
	bool voters_online () const;

	// Tally the core against the ledger's weights and the current quorum delta
	void tally_locked (nano::election_effects &, std::chrono::steady_clock::time_point now);
	// Hand the core's paced vote to the vote generator if the node votes and one is due
	void broadcast_vote_locked (nano::election_effects &, std::chrono::steady_clock::time_point now);

	// Carry out, count and log what an event asked for, with the mutex held
	void perform (nano::election_effects const &, std::chrono::steady_clock::time_point now);

private:
	std::chrono::steady_clock::time_point const election_start{ std::chrono::steady_clock::now () };

	// The election itself, every access holds the mutex
	nano::election_core core;

	// Wall-clock time the election reached confirmation, unset while unconfirmed
	std::chrono::system_clock::time_point election_end{};

	mutable nano::mutex mutex;

public: // Logging
	void operator() (nano::object_stream &) const;

public: // Only used in tests
	void force_confirm ();
};
}
