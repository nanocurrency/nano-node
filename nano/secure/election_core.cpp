#include <nano/lib/assert.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/enum_util.hpp>
#include <nano/lib/utility.hpp>
#include <nano/secure/election_core.hpp>
#include <nano/secure/network_params.hpp>

using namespace std::chrono_literals;

/*
 * election_effects
 */

bool nano::election_effects::empty () const
{
	// Compared as a whole, so a field added later cannot be left out
	return *this == nano::election_effects{};
}

/*
 * election_core
 */

nano::election_core::election_core (std::shared_ptr<nano::block> const & block_a, nano::election_behavior behavior_a, nano::election_constants const & constants_a, std::chrono::steady_clock::time_point now) :
	constants{ constants_a },
	root{ block_a->qualified_root () },
	start{ now },
	state_start{ now },
	behavior{ behavior_a },
	pacing{ constants_a },
	ballot{ block_a },
	last_round{ .winner = block_a }
{
}

nano::vote_code nano::election_core::vote (nano::account const & representative, uint64_t timestamp, nano::block_hash const & block_hash, nano::vote_source source, nano::rep_tier tier, nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	// An overdue election ends before it tallies again, so no tally counts votes older than its time to live
	expire_if_overdue (effects, now);

	// A sealed election no longer records votes; answer as the vote router does once the election is erased
	if (sealed ())
	{
		return confirmed () ? nano::vote_code::late : nano::vote_code::indeterminate;
	}

	auto const previous_vote = ballot.find_vote (representative);

	// Only live votes from reps with a prior recorded vote can be throttled, cached votes have already waited in the vote cache
	std::chrono::seconds cooldown{ 0s };
	if (source != nano::vote_source::cache && previous_vote)
	{
		cooldown = nano::calculate_vote_cooldown (tier, constants);
	}

	switch (ballot.vote (representative, timestamp, block_hash, cooldown, now))
	{
		case nano::election_ballot::vote_result::replay:
			return nano::vote_code::replay;
		case nano::election_ballot::vote_result::ignored:
			return nano::vote_code::ignored;
		case nano::election_ballot::vote_result::accepted:
			break;
	}

	// The vote may have been dispatched before an earlier update released the route of its unheld target, so route the target again
	if (!ballot.contains_block (block_hash))
	{
		effects.connect = block_hash;
	}

	// Stop routing an unheld hash once no current vote references it
	if (previous_vote && previous_vote->hash != block_hash && !ballot.contains_block (previous_vote->hash) && !ballot.has_vote_for (previous_vote->hash))
	{
		effects.disconnect = previous_vote->hash;
	}

	return nano::vote_code::vote;
}

auto nano::election_core::publish (std::shared_ptr<nano::block> const & block, nano::election_ballot::weight_fn const & weight_query, nano::uint128_t cached_tally, nano::election_effects & effects, std::chrono::steady_clock::time_point now) -> std::optional<nano::election_ballot::insert_outcome>
{
	// An overdue election ends before it tallies again
	expire_if_overdue (effects, now);

	// A sealed election no longer admits blocks
	if (sealed ())
	{
		return std::nullopt;
	}

	auto const result = ballot.insert (block, weight_query, cached_tally);

	switch (result.outcome)
	{
		case nano::election_ballot::insert_outcome::inserted:
		{
			effects.connect = block->hash ();
		}
		break;
		case nano::election_ballot::insert_outcome::updated:
			break; // Block was already present, only its contents were refreshed
		case nano::election_ballot::insert_outcome::replaced:
		{
			// Keep routing an evicted hash only while a current vote still references it
			if (!ballot.has_vote_for (result.evicted->hash ()))
			{
				effects.disconnect = result.evicted->hash ();
			}

			// Route votes for the admitted replacement
			effects.connect = block->hash ();

			// Erase it from the network filter so the evicted block can be received again
			effects.unfilter = result.evicted;
		}
		break;
		case nano::election_ballot::insert_outcome::rejected:
		{
			// Not backed by enough weight to take part, allow receiving it again
			effects.unfilter = block;
		}
		break;
	}

	return result.outcome;
}

void nano::election_core::tally (nano::election_ballot::weight_fn const & weight_query, nano::uint128_t quorum_delta, nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	// An overdue election ends before it tallies again
	expire_if_overdue (effects, now);

	// The record of a sealed election is final, it decides nothing more and asks for nothing
	if (sealed ())
	{
		return;
	}

	auto const round = evaluate (weight_query, quorum_delta, effects);
	if (round.quorum.normal)
	{
		// The first quorum asks for this node's final vote at once, ahead of the next paced one
		if (!quorum_seen)
		{
			quorum_seen = true;
			effects.vote = voting_for ();
		}
		if (round.quorum.finalized)
		{
			confirm_once (effects, now);
		}
	}
}

nano::election_actions nano::election_core::tick (nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	nano::election_actions actions;

	// An election past its time to live expires
	expire_if_overdue (effects, now);

	switch (state)
	{
		case nano::election_state::passive:
		{
			if (constants.passive_duration < now - state_start)
			{
				transition (nano::election_state::active, effects, now);
			}
		}
		break;
		case nano::election_state::active:
		{
			actions.flood_block = pacing.due_flood (ballot.winner ()->hash (), now);
			actions.broadcast_block = pacing.due_broadcast (ballot.winner ()->hash (), now);
			actions.request_votes = pacing.due_request (now);
		}
		break;
		case nano::election_state::confirmed:
		{
			// Ensure the election winner is broadcast
			actions.flood_block = pacing.due_flood (ballot.winner ()->hash (), now);
			actions.broadcast_block = pacing.due_broadcast (ballot.winner ()->hash (), now);
		}
		break;
		case nano::election_state::expired_unconfirmed:
		case nano::election_state::cancelled:
			break; // Nothing is left to do but the cleanup
	}

	if (actions.flood_block || actions.broadcast_block || actions.request_votes)
	{
		actions.snapshot = snapshot ();
	}

	// A sealed election is finished and should be cleaned up
	actions.cleanup = sealed ();

	return actions;
}

auto nano::election_core::broadcast_vote (nano::election_ballot::weight_fn const & weight_query, nano::uint128_t quorum_delta, nano::election_effects & effects, std::chrono::steady_clock::time_point now) -> std::optional<nano::vote_intent>
{
	// An overdue election ends before it tallies again
	expire_if_overdue (effects, now);

	if (!due_vote (now))
	{
		return std::nullopt;
	}

	// Re-tally a live election so the outgoing vote references the current winner
	evaluate (weight_query, quorum_delta, effects);

	pacing.vote_sent (now);

	return voting_for ();
}

bool nano::election_core::transition_active (nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	return transition (nano::election_state::active, effects, now);
}

bool nano::election_core::transition_priority (nano::election_effects & effects)
{
	if (behavior == nano::election_behavior::priority || behavior == nano::election_behavior::manual)
	{
		return false;
	}

	behavior = nano::election_behavior::priority;
	pacing.reset_vote (); // Allow new outgoing votes immediately

	effects.changed = true;

	return true;
}

void nano::election_core::cancel (nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	transition (nano::election_state::cancelled, effects, now);
}

void nano::election_core::confirm (nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	confirm_once (effects, now);
}

void nano::election_core::early_vote_sent ()
{
	pacing.early_vote_sent ();
}

void nano::election_core::request_sent (std::chrono::steady_clock::time_point now)
{
	pacing.request_sent (now);
}

void nano::election_core::flood_sent (nano::block_hash const & winner, std::chrono::steady_clock::time_point now)
{
	pacing.flood_sent (winner, now);
}

void nano::election_core::broadcast_sent (nano::block_hash const & winner, std::chrono::steady_clock::time_point now)
{
	pacing.broadcast_sent (winner, now);
}

nano::election_state nano::election_core::get_state () const
{
	return state;
}

nano::election_behavior nano::election_core::get_behavior () const
{
	return behavior;
}

bool nano::election_core::confirmed () const
{
	return state == nano::election_state::confirmed;
}

bool nano::election_core::failed () const
{
	return state == nano::election_state::expired_unconfirmed;
}

bool nano::election_core::sealed () const
{
	return state != nano::election_state::passive && state != nano::election_state::active;
}

std::optional<nano::vote_intent> nano::election_core::voting_for () const
{
	// A cancelled or expired election is sealed without a decision and must not vote
	if (sealed () && !confirmed ())
	{
		return std::nullopt;
	}

	// Final once the winner reached quorum at the last tally or the election confirmed, normal before
	bool const is_final = confirmed () || last_round.quorum.normal;
	return nano::vote_intent{ root, ballot.winner ()->hash (), is_final ? nano::vote_type::final : nano::vote_type::normal };
}

bool nano::election_core::due_vote (std::chrono::steady_clock::time_point now) const
{
	// Nothing to cast once the election ended without a decision
	return pacing.due_vote (now) && voting_for ().has_value ();
}

nano::election_status nano::election_core::status () const
{
	// A confirmed election never leaves that state, so its state start is the time it confirmed
	auto const election_duration = confirmed () ? duration (state_start) : std::chrono::milliseconds{};

	return {
		.winner = ballot.winner (),
		.tally = last_round.winner_weight,
		.final_tally = last_round.final_winner_weight,
		.election_duration = election_duration,
		.confirmation_request_count = pacing.request_count (),
		.vote_broadcast_count = pacing.vote_count (),
		.block_count = nano::narrow_cast<unsigned> (ballot.block_count ()),
		.voter_count = nano::narrow_cast<unsigned> (ballot.voter_count ()),
	};
}

nano::election_extended_status nano::election_core::extended_status (nano::election_ballot::weight_fn const & weight_query) const
{
	// Vote and block weights come from one weight query, so a voter breakdown always adds up to its block's weight
	auto votes = ballot.votes_with_weight (weight_query);
	auto weights = ballot.weights (votes);

	return {
		.behavior = behavior,
		.status = status (),
		.votes = std::move (votes),
		.blocks = ballot.blocks (),
		.weights = std::move (weights),
	};
}

nano::election_ballot const & nano::election_core::get_ballot () const
{
	return ballot;
}

std::chrono::steady_clock::time_point nano::election_core::get_state_start () const
{
	return state_start;
}

bool nano::election_core::first_flood () const
{
	return pacing.is_first_flood ();
}

bool nano::election_core::can_transition (nano::election_state desired) const
{
	switch (state)
	{
		case nano::election_state::passive:
			switch (desired)
			{
				case nano::election_state::active:
				case nano::election_state::confirmed:
				case nano::election_state::expired_unconfirmed:
				case nano::election_state::cancelled:
					return true; // Valid
				default:
					break;
			}
			break;
		case nano::election_state::active:
			switch (desired)
			{
				case nano::election_state::confirmed:
				case nano::election_state::expired_unconfirmed:
				case nano::election_state::cancelled:
					return true; // Valid
				default:
					break;
			}
			break;
		case nano::election_state::confirmed:
		case nano::election_state::expired_unconfirmed:
		case nano::election_state::cancelled:
			// No transitions are valid from these states
			break;
	}
	return false;
}

bool nano::election_core::transition (nano::election_state desired, nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	if (!can_transition (desired))
	{
		return false;
	}

	state = desired;
	state_start = now;
	effects.changed = true;

	return true;
}

void nano::election_core::expire_if_overdue (nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	if (confirmed () || now - start <= time_to_live ())
	{
		return;
	}

	// A cancelled or already expired election stays as it is
	if (transition (nano::election_state::expired_unconfirmed, effects, now))
	{
		effects.expired = true;
	}
}

nano::election_ballot::round nano::election_core::evaluate (nano::election_ballot::weight_fn const & weight_query, nano::uint128_t quorum_delta, nano::election_effects & effects)
{
	// The record of a sealed election is final: report the last evaluated round without re-tallying, the winner never moves once sealed
	if (sealed ())
	{
		return last_round;
	}

	auto const previous = ballot.winner ()->hash ();

	last_round = ballot.evaluate (weight_query, quorum_delta);

	if (last_round.winner->hash () != previous)
	{
		effects.switched = { .previous = previous, .winner = last_round.winner };
	}

	return last_round;
}

void nano::election_core::confirm_once (nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	// The record of a sealed election is final, a repeated or late confirmation attempt is a no-op
	if (!transition (nano::election_state::confirmed, effects, now))
	{
		return;
	}

	effects.confirmed = status ();
}

nano::election_snapshot nano::election_core::snapshot () const
{
	return {
		.qualified_root = root,
		.winner = ballot.winner (),
		.quorum = quorum_seen,
		.votes = ballot.votes (),
	};
}

std::chrono::milliseconds nano::election_core::time_to_live () const
{
	switch (behavior)
	{
		case nano::election_behavior::manual:
		case nano::election_behavior::priority:
			return constants.time_to_live;
		case nano::election_behavior::hinted:
		case nano::election_behavior::optimistic:
			return constants.time_to_live_hinted;
	}
	debug_assert (false);
	return {};
}

std::chrono::milliseconds nano::election_core::duration (std::chrono::steady_clock::time_point time) const
{
	return std::chrono::duration_cast<std::chrono::milliseconds> (time - start);
}

/*
 *
 */

std::string_view nano::to_string (nano::election_state state)
{
	return nano::enum_to_string (state);
}

nano::stat::detail nano::to_stat_detail (nano::election_state state)
{
	return nano::enum_convert<nano::stat::detail> (state);
}
