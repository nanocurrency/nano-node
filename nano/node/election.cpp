#include <nano/lib/blocks.hpp>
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
	weight_query{ [this] (std::span<nano::account const> reps, std::span<nano::uint128_t> weights) { node.ledger.weights (reps, weights); } },
	height (block_a->sideband ().height),
	root (block_a->root ()),
	qualified_root (block_a->qualified_root ()),
	account (block_a->account ()),
	bucket (bucket_a),
	core{ block_a, election_behavior_a, node_a.network_params.election, election_start }
{
}

void nano::election::perform (nano::election_effects const & effects, std::chrono::steady_clock::time_point now)
{
	debug_assert (!mutex.try_lock ());

	// Most events ask for nothing
	if (effects.empty ())
	{
		return;
	}

	// The core keeps to the steady clock, so the wall-clock end of the election is read here, before any effect is carried out
	if (effects.confirmed)
	{
		election_end = std::chrono::system_clock::now ();
	}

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
		to_string (core.get_behavior ()),
		to_string (core.get_state ()),
		core.get_ballot ().voter_count (),
		core.get_ballot ().block_count (),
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
		// The election's own status adds the wall-clock end, and the first quorum's vote if this event cast it, to the one the core confirmed with
		auto const status_l = status_locked ();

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
		to_string (core.get_behavior ()),
		to_string (core.get_state ()),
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

void nano::election::request_sent ()
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	core.request_sent (now);

	node.stats.inc (nano::stat::type::election, nano::stat::detail::confirmation_request);
	node.logger.debug (nano::log::type::election, "Sent confirmation request for root: {} (behavior: {}, state: {}, voters: {}, blocks: {}, duration: {}ms, confirmation requests: {})",
	qualified_root,
	to_string (core.get_behavior ()),
	to_string (core.get_state ()),
	core.get_ballot ().voter_count (),
	core.get_ballot ().block_count (),
	duration (now).count (),
	core.status ().confirmation_request_count);
}

bool nano::election::transition_priority ()
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	auto const previous_behavior = core.get_behavior ();

	nano::election_effects effects;
	if (!core.transition_priority (effects))
	{
		return false;
	}

	node.logger.debug (nano::log::type::election, "Transitioned election behavior to priority from {} for root: {} (duration: {}ms)",
	to_string (previous_behavior),
	qualified_root,
	duration (now).count ());

	perform (effects, now);

	return true;
}

bool nano::election::transition_active ()
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	nano::election_effects effects;
	bool const moved = core.transition_active (effects, now);
	perform (effects, now);

	return moved;
}

nano::election::transition_result nano::election::cancel ()
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	nano::election_effects effects;
	auto const previous = core.get_state ();
	core.cancel (effects, now);
	perform (effects, now);

	return { .previous = previous, .current = core.get_state () };
}

bool nano::election::confirmed () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return core.confirmed ();
}

bool nano::election::failed () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return core.failed ();
}

void nano::election::flood_sent (nano::block_hash const & winner)
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	bool const initial = core.first_flood ();
	core.flood_sent (winner, now);

	node.stats.inc (nano::stat::type::election, initial ? nano::stat::detail::broadcast_block_initial : nano::stat::detail::broadcast_block_repeat);

	node.logger.debug (nano::log::type::election, "Flooded current winner: {} for root: {} (behavior: {}, state: {}, voters: {}, blocks: {}, duration: {}ms)",
	winner,
	qualified_root,
	to_string (core.get_behavior ()),
	to_string (core.get_state ()),
	core.get_ballot ().voter_count (),
	core.get_ballot ().block_count (),
	duration (now).count ());
}

void nano::election::broadcast_sent (nano::block_hash const & winner)
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	core.broadcast_sent (winner, now);

	node.logger.debug (nano::log::type::election, "Sent current winner to reps: {} for root: {} (behavior: {}, state: {}, voters: {}, blocks: {}, duration: {}ms)",
	winner,
	qualified_root,
	to_string (core.get_behavior ()),
	to_string (core.get_state ()),
	core.get_ballot ().voter_count (),
	core.get_ballot ().block_count (),
	duration (now).count ());
}

nano::election_status nano::election::status_locked () const
{
	debug_assert (!mutex.try_lock ());

	auto status = core.status ();
	status.election_end = election_end;
	return status;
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

	// An active election casts its paced vote ahead of the tick, so the outbound actions follow the winner that vote was cast for
	if (core.get_state () == nano::election_state::active)
	{
		broadcast_vote_locked (effects, now);
	}

	auto const actions = core.tick (effects, now);
	perform (effects, now);

	return actions;
}

nano::tally_map nano::election::tally () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return core.get_ballot ().tally (weight_query);
}

std::shared_ptr<nano::block> nano::election::find (nano::block_hash const & hash_a) const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return core.get_ballot ().find_block (hash_a);
}

nano::vote_code nano::election::vote (nano::account const & representative, uint64_t timestamp, nano::block_hash const & block_hash, nano::vote_source source, nano::rep_tier tier)
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	nano::election_effects effects;
	auto const code = core.vote (representative, timestamp, block_hash, source, tier, effects, now);

	if (code == nano::vote_code::vote)
	{
		// Re-evaluate quorum with the newly recorded vote
		tally_locked (effects, now);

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

bool nano::election::publish (std::shared_ptr<nano::block> const & block)
{
	nano::unique_lock<nano::mutex> lock{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	nano::election_effects effects;

	// An overdue election ends before it tallies again, and before the mutex is released for the lookup
	core.expire_if_overdue (effects, now);

	// Only the full ballot of a live election weighs a new block, so the cached votes behind it are looked up only then, without holding the election mutex
	nano::uint128_t cached_tally{ 0 };
	if (!core.sealed () && core.get_ballot ().full () && !core.get_ballot ().contains_block (block->hash ()))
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
	}

	// The time read before the lookup serves the whole call, so the expiry is checked once, as of that time
	auto const outcome = core.publish (block, weight_query, cached_tally, effects, now);

	bool const admitted = outcome == nano::election_ballot::insert_outcome::inserted || outcome == nano::election_ballot::insert_outcome::replaced;
	if (admitted)
	{
		// The block may be admitted with retained weight already behind it, enough to decide the election, so re-evaluate immediately
		tally_locked (effects, now);
	}

	perform (effects, now);

	return admitted;
}

nano::election_extended_status nano::election::get_extended_status () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return extended_status_locked ();
}

nano::election_extended_status nano::election::extended_status_locked () const
{
	debug_assert (!mutex.try_lock ());

	auto result = core.extended_status (weight_query);
	result.status.election_end = election_end;
	return result;
}

std::shared_ptr<nano::block> nano::election::winner () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return core.get_ballot ().winner ();
}

std::chrono::milliseconds nano::election::duration () const
{
	return duration (std::chrono::steady_clock::now ());
}

std::chrono::milliseconds nano::election::duration (std::chrono::steady_clock::time_point now) const
{
	return std::chrono::duration_cast<std::chrono::milliseconds> (now - election_start);
}

std::chrono::steady_clock::time_point nano::election::get_state_start () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return core.get_state_start ();
}

std::optional<nano::vote_intent> nano::election::voting_for () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };

	// Without a voting representative the node casts no vote
	if (!node.is_voting ())
	{
		return std::nullopt;
	}

	return core.voting_for ();
}

bool nano::election::voters_online () const
{
	debug_assert (!mutex.try_lock ());

	return std::ranges::all_of (core.get_ballot ().votes (), [this] (auto const & vote) {
		return node.online_reps.contains (vote.first);
	});
}

void nano::election::tally_locked (nano::election_effects & effects, std::chrono::steady_clock::time_point now)
{
	debug_assert (!mutex.try_lock ());

	// Every voter counts in the online weight too, which the quorum delta derives from; a voter is marked online before its vote reaches the election
	debug_assert (core.sealed () || voters_online (), "voter outside the online set");

	core.tally (weight_query, node.online_reps.delta (), effects, now);

	// The core asks for the first quorum's vote whether or not this node votes
	if (effects.vote)
	{
		if (node.is_voting ())
		{
			// Counted without restarting the paced interval, so the paced vote still follows as the retry of this one
			core.early_vote_sent ();
		}
		else
		{
			effects.vote.reset ();
		}
	}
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
	core.expire_if_overdue (effects, now);

	// Nothing to broadcast while the node does not vote or no vote is due
	if (!node.is_voting () || !core.due_vote (now))
	{
		return;
	}

	// Every voter counts in the online weight too, which the quorum delta derives from
	debug_assert (core.sealed () || voters_online (), "voter outside the online set");

	// The core weighs the votes again first, so that the vote names the current winner
	effects.vote = core.broadcast_vote (weight_query, node.online_reps.delta (), effects, now);
}

void nano::election::force_confirm ()
{
	release_assert (node.network_params.network.is_dev_network ());
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const now = std::chrono::steady_clock::now ();

	nano::election_effects effects;
	core.confirm (effects, now);
	perform (effects, now);
}

nano::election_ballot::hash_list nano::election::blocks_hashes () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return core.get_ballot ().block_hashes ();
}

nano::election_ballot::block_map nano::election::blocks () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return core.get_ballot ().blocks ();
}

std::unordered_map<nano::account, nano::vote_info> nano::election::votes () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	auto const votes = core.get_ballot ().votes ();
	return { votes.begin (), votes.end () };
}

std::vector<nano::vote_with_weight_info> nano::election::votes_with_weight () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return core.get_ballot ().votes_with_weight (weight_query);
}

nano::election_behavior nano::election::behavior () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return core.get_behavior ();
}

nano::election_state nano::election::state () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return core.get_state ();
}

bool nano::election::contains_block (nano::block_hash const & hash) const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return core.get_ballot ().contains_block (hash);
}

size_t nano::election::voter_count () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return core.get_ballot ().voter_count ();
}

size_t nano::election::block_count () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return core.get_ballot ().block_count ();
}

void nano::election::operator() (nano::object_stream & obs) const
{
	obs.write ("id", id);
	obs.write ("qualified_root", qualified_root);
	obs.write ("height", height);
	obs.write ("status", get_extended_status ());
}
