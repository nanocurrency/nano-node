#include <nano/lib/blocks.hpp>
#include <nano/lib/enum_util.hpp>
#include <nano/lib/logging.hpp>
#include <nano/node/active_elections.hpp>
#include <nano/node/block_processor.hpp>
#include <nano/node/cementing_set.hpp>
#include <nano/node/election.hpp>
#include <nano/node/network.hpp>
#include <nano/node/node.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/online_reps.hpp>
#include <nano/node/rep_tiers.hpp>
#include <nano/node/vote_cache.hpp>
#include <nano/node/vote_generator.hpp>
#include <nano/node/vote_router.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/vote.hpp>

#include <algorithm>

using namespace std::chrono;

/*
 * election
 */

nano::election::election (nano::node & node_a, std::shared_ptr<nano::block> const & block_a, nano::election_behavior election_behavior_a, nano::bucket_index bucket_a, std::function<void (nano::qualified_root const &)> update_action_a) :
	update_action (std::move (update_action_a)),
	node (node_a),
	pacing{ node_a.config.network_params.election },
	ballot (block_a, [this] (std::span<nano::account const> reps, std::span<nano::uint128_t> weights) { node.ledger.weights (reps, weights); }),
	behavior_m (election_behavior_a),
	last_round{ .winner = block_a },
	height (block_a->sideband ().height),
	root (block_a->root ()),
	qualified_root (block_a->qualified_root ()),
	account (block_a->account ()),
	bucket (bucket_a)
{
}

void nano::election::confirm_once (nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	debug_assert (!mutex.try_lock ());

	// The record of a sealed election is final, a repeated or late confirmation attempt is a no-op
	if (!transition (nano::election_state::confirmed, effects, now))
	{
		return;
	}

	election_end = std::chrono::system_clock::now (); // Timestamp as system time
	election_duration = duration (now);

	effects.confirmed = status_locked ();
}

void nano::election::perform (nano::election_effects const & effects, std::chrono::steady_clock::time_point now)
{
	debug_assert (!mutex.try_lock ());

	if (effects.connect)
	{
		node.vote_router.connect (effects.connect.value (), shared_from_this ());
	}

	if (effects.disconnect)
	{
		node.vote_router.disconnect (effects.disconnect.value (), shared_from_this ());
	}

	if (effects.unfilter)
	{
		node.network.filter.erase (*effects.unfilter);
	}

	if (effects.switched)
	{
		auto const & change = effects.switched.value ();

		node.logger.debug (nano::log::type::election, "Winning fork changed from {} to {} for root: {} (behavior: {}, state: {}, voters: {}, blocks: {}, duration: {}ms)",
		change.previous,
		change.winner->hash (),
		qualified_root,
		to_string (behavior_m),
		to_string (state_m),
		ballot.voter_count (),
		ballot.block_count (),
		duration (now).count ());

		// The new winner might be missing from the ledger if its fork was processed first, force reprocessing
		node.block_processor.force (change.winner);
	}

	if (effects.vote)
	{
		auto const & intent = effects.vote.value ();
		bool const is_final = intent.type == nano::vote_type::final;

		node.stats.inc (nano::stat::type::election, nano::stat::detail::broadcast_vote);
		node.stats.inc (nano::stat::type::election, is_final ? nano::stat::detail::broadcast_vote_final : nano::stat::detail::broadcast_vote_normal);

		node.logger.trace (nano::log::type::election, nano::log::detail::broadcast_vote,
		nano::log::arg{ "id", id },
		nano::log::arg{ "qualified_root", qualified_root },
		nano::log::arg{ "hash", intent.hash },
		nano::log::arg{ "type", is_final ? "final" : "normal" });

		node.vote_generator.vote (intent, bucket);
	}

	if (effects.confirmed)
	{
		auto const & status_l = effects.confirmed.value ();

		node.active.recently_confirmed.put (qualified_root, status_l.winner->hash (), status_l);

		node.stats.inc (nano::stat::type::election, nano::stat::detail::confirm_once);

		// The extended status copies the votes and blocks and tallies them, so it is only built when tracing can emit it
		if constexpr (nano::is_tracing_enabled ())
		{
			node.logger.trace (nano::log::type::election, nano::log::detail::election_confirmed,
			nano::log::arg{ "id", id },
			nano::log::arg{ "qualified_root", qualified_root },
			nano::log::arg{ "status", extended_status_locked () });
		}

		node.logger.debug (nano::log::type::election, "Election confirmed with winner: {} (behavior: {}, state: {}, voters: {}, blocks: {}, duration: {}ms, confirmation requests: {})",
		status_l.winner->hash (),
		to_string (behavior_m),
		to_string (state_m),
		status_l.voter_count,
		status_l.block_count,
		status_l.election_duration.count (),
		status_l.confirmation_request_count);

		// The block might get rolled back while the election is confirming, reprocess it to ensure it is present in the ledger
		node.block_processor.add (status_l.winner, nano::block_source::election);

		node.cementing_set.add (status_l.winner->hash (), shared_from_this ());
	}

	if (effects.expired)
	{
		if constexpr (nano::is_tracing_enabled ())
		{
			node.logger.trace (nano::log::type::election, nano::log::detail::election_expired,
			nano::log::arg{ "id", id },
			nano::log::arg{ "qualified_root", qualified_root },
			nano::log::arg{ "status", extended_status_locked () });
		}
	}

	if (effects.changed && update_action)
	{
		node.election_workers.post ([qualified_root_l = qualified_root, update_action_l = update_action] () {
			update_action_l (qualified_root_l);
		});
	}
}

bool nano::election::can_transition (nano::election_state desired) const
{
	debug_assert (!mutex.try_lock ());

	switch (state_m)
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
			switch (desired)
			{
				case nano::election_state::expired_confirmed:
					return true; // Valid
				default:
					break;
			}
			break;
		case nano::election_state::expired_unconfirmed:
		case nano::election_state::expired_confirmed:
		case nano::election_state::cancelled:
			// No transitions are valid from these states
			break;
	}
	return false;
}

bool nano::election::transition (nano::election_state desired, nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	debug_assert (!mutex.try_lock ());

	if (!can_transition (desired))
	{
		return false;
	}

	state_m = desired;
	state_start = now;
	effects.changed = true;

	return true;
}

void nano::election::request_sent ()
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	pacing.request_sent (now);

	node.stats.inc (nano::stat::type::election, nano::stat::detail::confirmation_request);
	node.logger.debug (nano::log::type::election, "Sent confirmation request for root: {} (behavior: {}, state: {}, voters: {}, blocks: {}, duration: {}ms, confirmation requests: {})",
	qualified_root,
	to_string (behavior_m),
	to_string (state_m),
	ballot.voter_count (),
	ballot.block_count (),
	duration (now).count (),
	pacing.request_count ());
}

bool nano::election::transition_priority ()
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	if (behavior_m == nano::election_behavior::priority || behavior_m == nano::election_behavior::manual)
	{
		return false;
	}

	auto const previous_behavior = behavior_m;
	behavior_m = nano::election_behavior::priority;
	pacing.reset_vote (); // Allow new outgoing votes immediately

	node.logger.debug (nano::log::type::election, "Transitioned election behavior to priority from {} for root: {} (duration: {}ms)",
	to_string (previous_behavior),
	qualified_root,
	duration (now).count ());

	nano::election_effects effects;
	effects.changed = true;
	perform (effects, now);

	return true;
}

bool nano::election::transition_active ()
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	nano::election_effects effects;
	bool const moved = transition (nano::election_state::active, effects, now);
	perform (effects, now);

	return moved;
}

nano::election::transition_result nano::election::cancel ()
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	nano::election_effects effects;
	auto const previous = state_m;
	transition (nano::election_state::cancelled, effects, now);
	perform (effects, now);

	return { .previous = previous, .current = state_m };
}

bool nano::election::confirmed_locked () const
{
	debug_assert (!mutex.try_lock ());
	return state_m == nano::election_state::confirmed || state_m == nano::election_state::expired_confirmed;
}

bool nano::election::confirmed () const
{
	nano::unique_lock<nano::mutex> lock{ mutex };
	return confirmed_locked ();
}

bool nano::election::sealed_locked () const
{
	debug_assert (!mutex.try_lock ());
	return state_m != nano::election_state::passive && state_m != nano::election_state::active;
}

bool nano::election::failed () const
{
	nano::unique_lock<nano::mutex> lock{ mutex };
	return state_m == nano::election_state::expired_unconfirmed;
}

void nano::election::flood_sent (nano::block_hash const & winner)
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	bool const initial = pacing.is_first_flood ();
	pacing.flood_sent (winner, now);

	node.stats.inc (nano::stat::type::election, initial ? nano::stat::detail::broadcast_block_initial : nano::stat::detail::broadcast_block_repeat);

	node.logger.debug (nano::log::type::election, "Flooded current winner: {} for root: {} (behavior: {}, state: {}, voters: {}, blocks: {}, duration: {}ms)",
	winner,
	qualified_root,
	to_string (behavior_m),
	to_string (state_m),
	ballot.voter_count (),
	ballot.block_count (),
	duration (now).count ());
}

void nano::election::broadcast_sent (nano::block_hash const & winner)
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	pacing.directed_sent (winner, now);

	node.logger.debug (nano::log::type::election, "Sent current winner to reps: {} for root: {} (behavior: {}, state: {}, voters: {}, blocks: {}, duration: {}ms)",
	winner,
	qualified_root,
	to_string (behavior_m),
	to_string (state_m),
	ballot.voter_count (),
	ballot.block_count (),
	duration (now).count ());
}

nano::election_status nano::election::status_locked () const
{
	debug_assert (!mutex.try_lock ());
	return {
		.winner = ballot.winner (),
		.tally = last_round.winner_weight,
		.final_tally = last_round.final_winner_weight,
		.election_end = election_end,
		.election_duration = election_duration,
		.confirmation_request_count = pacing.request_count (),
		.vote_broadcast_count = pacing.vote_count (),
		.block_count = nano::narrow_cast<unsigned> (ballot.block_count ()),
		.voter_count = nano::narrow_cast<unsigned> (ballot.voter_count ()),
	};
}

nano::election_status nano::election::get_status () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return status_locked ();
}

nano::election_actions nano::election::tick (std::chrono::steady_clock::time_point now)
{
	nano::lock_guard<nano::mutex> guard{ mutex };

	nano::election_effects effects;
	auto const actions = tick_locked (effects, now);
	perform (effects, now);

	return actions;
}

nano::election_actions nano::election::tick_locked (nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	debug_assert (!mutex.try_lock ());

	nano::election_actions actions;

	// An election past its time to live expires, unless it confirmed while the mutex was being acquired
	if (expire_if_overdue_locked (effects, now))
	{
		actions.cleanup = true; // Election expired and should be cleaned up
		return actions;
	}

	switch (state_m)
	{
		case nano::election_state::passive:
		{
			if (node.network_params.election.passive_duration < now - state_start)
			{
				transition (nano::election_state::active, effects, now);
			}
		}
		break;
		case nano::election_state::active:
		{
			broadcast_vote_locked (effects, now);
			actions.flood_block = pacing.due_flood (ballot.winner ()->hash (), now);
			actions.directed_broadcast = pacing.due_directed (ballot.winner ()->hash (), now);
			actions.request_votes = pacing.due_request (now);
		}
		break;
		case nano::election_state::confirmed:
		{
			actions.cleanup = true; // Election is done and should be cleaned up
			// Ensure the election winner is broadcast
			actions.flood_block = pacing.due_flood (ballot.winner ()->hash (), now);
			actions.directed_broadcast = pacing.due_directed (ballot.winner ()->hash (), now);
			transition (nano::election_state::expired_confirmed, effects, now);
		}
		break;
		case nano::election_state::expired_unconfirmed:
		{
			actions.cleanup = true; // A vote or a block found the election overdue before this tick did
			return actions;
		}
		case nano::election_state::expired_confirmed:
		{
			debug_assert (false);
		}
		break;
		case nano::election_state::cancelled:
		{
			actions.cleanup = true; // Clean up cancelled elections immediately
			return actions;
		}
	}
	if (actions.flood_block || actions.directed_broadcast || actions.request_votes)
	{
		actions.snapshot = snapshot_locked ();
	}

	return actions;
}

bool nano::election::expire_if_overdue_locked (nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	debug_assert (!mutex.try_lock ());

	if (confirmed_locked () || now - election_start <= time_to_live ())
	{
		return false;
	}

	// A cancelled or already expired election stays as it is
	if (!transition (nano::election_state::expired_unconfirmed, effects, now))
	{
		return false;
	}

	effects.expired = true;

	return true;
}

std::chrono::milliseconds nano::election::time_to_live () const
{
	switch (behavior_m)
	{
		case election_behavior::manual:
		case election_behavior::priority:
			return node.network_params.election.time_to_live;
		case election_behavior::hinted:
		case election_behavior::optimistic:
			return node.network_params.election.time_to_live_hinted;
	}
	debug_assert (false);
	return {};
}

nano::tally_map nano::election::tally () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return ballot.tally ();
}

nano::election_ballot::round nano::election::evaluate_locked (nano::election_effects & effects)
{
	debug_assert (!mutex.try_lock ());

	// The record of a sealed election is final: report the last evaluated round without re-tallying, the winner never moves once sealed
	if (sealed_locked ())
	{
		return last_round;
	}

	// The switch detection below relies on last_round.winner mirroring the ballot winner between evaluations
	release_assert (last_round.winner != nullptr);
	release_assert (last_round.winner->hash () == ballot.winner ()->hash ());

	// Every voter counts in the online weight too, which the quorum delta derives from; a voter is marked online before its vote reaches the election
	debug_assert (std::ranges::all_of (ballot.votes (), [this] (auto const & vote) {
		return node.online_reps.contains (vote.first);
	}),
	"voter outside the online set");

	auto const round = ballot.evaluate (node.online_reps.delta ());

	if (round.winner->hash () != last_round.winner->hash ())
	{
		effects.switched = { .previous = last_round.winner->hash (), .winner = round.winner };
	}

	last_round = round;

	return round;
}

void nano::election::confirm_if_quorum (nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	debug_assert (!mutex.try_lock ());

	auto const round = evaluate_locked (effects);
	if (round.quorum)
	{
		// The first quorum casts this node's final vote at once, ahead of the next paced broadcast
		if (!is_quorum)
		{
			is_quorum = true;
			if (auto const intent = voting_for_locked ())
			{
				pacing.early_vote_sent ();
				effects.vote = intent;
			}
		}
		if (round.final_quorum)
		{
			confirm_once (effects, now);
		}
	}
}

std::shared_ptr<nano::block> nano::election::find (nano::block_hash const & hash_a) const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return ballot.find_block (hash_a);
}

nano::vote_code nano::election::vote (nano::account const & representative, uint64_t timestamp, nano::block_hash const & block_hash, nano::vote_source source, nano::rep_tier tier)
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	nano::election_effects effects;
	auto const code = vote_locked (representative, timestamp, block_hash, source, tier, effects, now);

	if (code == nano::vote_code::vote)
	{
		node.stats.inc (nano::stat::type::election, nano::stat::detail::vote);
		node.stats.inc (nano::stat::type::election_vote, to_stat_detail (source));

		node.logger.trace (nano::log::type::election, nano::log::detail::vote_processed,
		nano::log::arg{ "id", id },
		nano::log::arg{ "qualified_root", qualified_root },
		nano::log::arg{ "representative", representative },
		nano::log::arg{ "hash", block_hash },
		nano::log::arg{ "final", nano::vote::is_final_timestamp (timestamp) },
		nano::log::arg{ "timestamp", timestamp },
		nano::log::arg{ "vote_source", source },
		nano::log::arg{ "tier", tier });

		node.logger.debug (nano::log::type::election, "Vote received for hash: {} from: {} for root: {} (final: {}, tier: {}, source: {})",
		block_hash,
		representative,
		qualified_root,
		nano::vote::is_final_timestamp (timestamp),
		to_string (tier),
		to_string (source));
	}

	perform (effects, now);

	return code;
}

nano::vote_code nano::election::vote_locked (nano::account const & representative, uint64_t timestamp, nano::block_hash const & block_hash, nano::vote_source source, nano::rep_tier tier, nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	debug_assert (!mutex.try_lock ());

	// An overdue election ends before it tallies again, so no tally counts votes older than its time to live
	expire_if_overdue_locked (effects, now);

	// A sealed election no longer records votes; answer as the vote router does once the election is erased
	if (sealed_locked ())
	{
		return confirmed_locked () ? vote_code::late : vote_code::indeterminate;
	}

	auto const previous_vote = ballot.find_vote (representative);

	// Only live votes from reps with a prior recorded vote can be throttled, cached votes have already waited in the vote cache
	std::chrono::seconds cooldown{ 0s };
	if (source != nano::vote_source::cache && previous_vote)
	{
		cooldown = nano::calculate_vote_cooldown (tier, node.network_params.election);
	}

	switch (ballot.vote (representative, timestamp, block_hash, cooldown, now))
	{
		case nano::election_ballot::vote_result::replay:
			return vote_code::replay;
		case nano::election_ballot::vote_result::ignored:
			return vote_code::ignored;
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

	// Re-evaluate quorum with the newly recorded vote
	confirm_if_quorum (effects, now);

	return vote_code::vote;
}

bool nano::election::publish (std::shared_ptr<nano::block> const & block)
{
	nano::unique_lock<nano::mutex> lock{ mutex };
	auto now = std::chrono::steady_clock::now ();

	nano::election_effects effects;

	// An overdue election ends before it tallies again
	expire_if_overdue_locked (effects, now);

	// Only the full ballot of a live election weighs a new block, so the cached votes behind it are looked up only then, without holding the election mutex
	nano::uint128_t cached_tally{ 0 };
	if (!sealed_locked () && ballot.full () && !ballot.contains_block (block->hash ()))
	{
		lock.unlock ();

		std::vector<nano::account> reps;
		for (auto const & vote : node.vote_cache.find (block->hash ()))
		{
			reps.push_back (vote->account);
		}

		// One batched read, so a weight moving between two of these reps while they are summed is counted once
		for (auto const & [rep, weight] : node.ledger.weights (reps))
		{
			cached_tally += weight;
		}

		lock.lock ();
		now = std::chrono::steady_clock::now ();
	}

	bool const admitted = publish_locked (block, cached_tally, effects, now);
	perform (effects, now);

	return admitted;
}

bool nano::election::publish_locked (std::shared_ptr<nano::block> const & block, nano::uint128_t cached_tally, nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	debug_assert (!mutex.try_lock ());

	// A sealed election no longer admits blocks
	if (sealed_locked ())
	{
		return false;
	}

	auto const result = ballot.insert (block, cached_tally);

	switch (result.outcome)
	{
		case nano::election_ballot::insert_outcome::inserted:
		{
			effects.connect = block->hash ();
		}
		break;
		case nano::election_ballot::insert_outcome::updated:
		{
			return false; // Block was already present, only its contents were refreshed
		}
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
			return false;
		}
	}

	// The block may be admitted with retained weight already behind it, enough to decide the election, so re-evaluate immediately
	confirm_if_quorum (effects, now);

	return true;
}

nano::election_snapshot nano::election::snapshot_locked () const
{
	debug_assert (!mutex.try_lock ());
	return {
		.qualified_root = qualified_root,
		.winner = ballot.winner (),
		.quorum = is_quorum,
		.votes = ballot.votes (),
	};
}

nano::election_extended_status nano::election::get_extended_status () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return extended_status_locked ();
}

nano::election_extended_status nano::election::extended_status_locked () const
{
	debug_assert (!mutex.try_lock ());

	// Vote and block weights come from one weight query, so a voter breakdown always adds up to its block's weight
	auto votes = ballot.votes_with_weight ();
	auto weights = ballot.weights (votes);

	return {
		.behavior = behavior_m,
		.status = status_locked (),
		.votes = std::move (votes),
		.blocks = ballot.blocks (),
		.weights = std::move (weights),
	};
}

std::shared_ptr<nano::block> nano::election::winner () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return ballot.winner ();
}

std::chrono::milliseconds nano::election::duration () const
{
	return duration (std::chrono::steady_clock::now ());
}

std::chrono::milliseconds nano::election::duration (std::chrono::steady_clock::time_point now) const
{
	return std::chrono::duration_cast<std::chrono::milliseconds> (now - election_start);
}

std::optional<nano::vote_intent> nano::election::voting_for () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return voting_for_locked ();
}

std::optional<nano::vote_intent> nano::election::voting_for_locked () const
{
	debug_assert (!mutex.try_lock ());

	// Without a voting representative the node casts no vote
	if (!node.is_voting ())
	{
		return std::nullopt;
	}
	// A cancelled or expired election is sealed without a decision and must not vote
	if (sealed_locked () && !confirmed_locked ())
	{
		return std::nullopt;
	}

	// Final once the winner reached quorum at the last tally or the election confirmed, normal before
	bool const is_final = confirmed_locked () || last_round.quorum;
	return nano::vote_intent{ qualified_root, ballot.winner ()->hash (), is_final ? nano::vote_type::final : nano::vote_type::normal };
}

void nano::election::broadcast_vote ()
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	nano::election_effects effects;
	broadcast_vote_locked (effects, now);
	perform (effects, now);
}

void nano::election::broadcast_vote_locked (nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	debug_assert (!mutex.try_lock ());

	// An overdue election ends before it tallies again
	expire_if_overdue_locked (effects, now);

	// Nothing to broadcast while the node does not vote or once the election ended without a decision
	if (!voting_for_locked ())
	{
		return;
	}
	if (!pacing.due_vote (now))
	{
		return;
	}

	// Re-tally a live election so the outgoing vote references the current winner
	evaluate_locked (effects);

	// The wallets refresh their representatives on their own thread, so the node may have stopped voting since the check above
	auto const intent = voting_for_locked ();
	if (!intent)
	{
		return;
	}

	// Pacing counts only the votes that go out
	pacing.vote_sent (now);
	effects.vote = intent;
}

void nano::election::force_confirm ()
{
	release_assert (node.network_params.network.is_dev_network ());
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	nano::election_effects effects;
	confirm_once (effects, now);
	perform (effects, now);
}

nano::election_ballot::hash_list nano::election::blocks_hashes () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return ballot.block_hashes ();
}

nano::election_ballot::block_map nano::election::blocks () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return ballot.blocks ();
}

std::unordered_map<nano::account, nano::vote_info> nano::election::votes () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const votes = ballot.votes ();
	return { votes.begin (), votes.end () };
}

std::vector<nano::vote_with_weight_info> nano::election::votes_with_weight () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return ballot.votes_with_weight ();
}

nano::election_behavior nano::election::behavior () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return behavior_m;
}

nano::election_state nano::election::state () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return state_m;
}

bool nano::election::contains_block (nano::block_hash const & hash) const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return ballot.contains_block (hash);
}

size_t nano::election::voter_count () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return ballot.voter_count ();
}

size_t nano::election::block_count () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return ballot.block_count ();
}

void nano::election::operator() (nano::object_stream & obs) const
{
	obs.write ("id", id);
	obs.write ("qualified_root", qualified_root);
	obs.write ("height", height);
	obs.write ("status", get_extended_status ());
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
