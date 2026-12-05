#include <nano/lib/config.hpp>
#include <nano/lib/formatting.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/thread_roles.hpp>
#include <nano/lib/timer.hpp>
#include <nano/node/node.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/online_reps.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/store/ledger/online_weight.hpp>

#include <algorithm>
#include <vector>

nano::online_reps::online_reps (nano::node_config const & config_a, nano::node & node_a, nano::ledger & ledger_a, nano::stats & stats_a, nano::logger & logger_a) :
	config{ config_a },
	node{ node_a },
	ledger{ ledger_a },
	stats{ stats_a },
	logger{ logger_a }
{
	// An election must end before a representative it holds a vote of stops counting as online
	auto const & constants = config.network_params.election;
	release_assert (constants.online_rep_cutoff >= std::max (constants.time_to_live, constants.time_to_live_hinted) * 2);
}

nano::online_reps::~online_reps ()
{
	debug_assert (!thread.joinable ());
}

void nano::online_reps::start ()
{
	debug_assert (!thread.joinable ());

	{
		auto transaction = ledger.tx_begin_write (nano::store::writer::online_weight);

		sanitize_trended (transaction);
		auto trended_result = calculate_trended (transaction);

		nano::lock_guard<nano::mutex> lock{ mutex };
		cached_trended = trended_result.trended;

		logger.info (nano::log::type::online_reps, "Initial trended weight: {} (samples: {})",
		nano::log::as_nano (trended_result.trended),
		trended_result.samples);
	}

	thread = std::thread ([this] () {
		nano::thread_role::set (nano::thread_role::name::online_reps);
		run ();
	});
}

void nano::online_reps::stop ()
{
	{
		nano::lock_guard<nano::mutex> lock{ mutex };
		stopped = true;
	}
	condition.notify_all ();
	if (thread.joinable ())
	{
		thread.join ();
	}
}

void nano::online_reps::observe (nano::account const & rep)
{
	nano::lock_guard<nano::mutex> lock{ mutex };

	auto const now = std::chrono::steady_clock::now ();
	auto & by_account = reps.get<tag_account> ();
	// Refreshing an existing entry only moves it within the time index, erasing and reinserting would allocate
	if (auto const existing = by_account.find (rep); existing != by_account.end ())
	{
		by_account.modify (existing, [&now] (rep_info & info) {
			info.time = now;
		});
		stats.inc (nano::stat::type::online_reps, nano::stat::detail::rep_update);
	}
	else
	{
		reps.insert ({ now, rep });
		stats.inc (nano::stat::type::online_reps, nano::stat::detail::rep_new);
		logger.debug (nano::log::type::online_reps, "Observed new representative: {}", rep);
		update_online ();
	}
}

void nano::online_reps::trim ()
{
	debug_assert (!mutex.try_lock ());

	auto const now = std::chrono::steady_clock::now ();
	// Outlasts every election that holds a vote of the representative
	auto const cutoff = now - config.network_params.election.online_rep_cutoff;

	while (reps.get<tag_time> ().begin () != reps.get<tag_time> ().end ())
	{
		auto oldest = reps.get<tag_time> ().begin ();
		if (oldest->time < cutoff)
		{
			stats.inc (nano::stat::type::online_reps, nano::stat::detail::rep_trim);
			logger.debug (nano::log::type::online_reps, "Removing representative: {}, last observed: {}s ago",
			oldest->account,
			nano::log::seconds_delta (oldest->time, now));

			reps.get<tag_time> ().erase (oldest);
		}
		else
		{
			break; // Entries are ordered by timestamp, break early
		}
	}
}

void nano::online_reps::update_online ()
{
	stats.inc (nano::stat::type::online_reps, nano::stat::detail::update_online);
	cached_online = calculate_online ();
}

void nano::online_reps::run ()
{
	nano::unique_lock<nano::mutex> lock{ mutex };
	last_sample = std::chrono::steady_clock::now ();
	bool sampled = true; // Use full interval before first sample
	while (!stopped)
	{
		condition.wait_for (lock, nano::is_dev_run () ? 100ms : 1s, [this] () {
			return stopped;
		});

		if (stopped)
		{
			return;
		}

		// Always recalculate online weight
		update_online ();

		// Sample trended weight if the next sample time has been reached
		auto const now = std::chrono::steady_clock::now ();
		// Reduce interval if the last sample was skipped
		auto const interval = sampled ? config.network_params.node.weight_interval : config.network_params.node.weight_interval / 2;
		auto const next_sample = last_sample + interval;
		if (now >= next_sample)
		{
			trim ();
			lock.unlock ();

			sampled = sample ();

			lock.lock ();
			last_sample = now;
		}
	}
}

bool nano::online_reps::sample ()
{
	auto current_online = online ();

	if (current_online < config.online_weight_minimum.number ())
	{
		stats.inc (nano::stat::type::online_reps, nano::stat::detail::sample_skipped);

		// Only warn after warmup period to allow node to discover peers
		if (node.warmed_up () && low_weight_warning_interval.elapse (1min))
		{
			logger.warn (nano::log::type::online_reps, "Current online weight {} is below minimum threshold {}. This often occurs when the node cannot reach enough peers; check network connectivity and peer count.",
			nano::log::as_nano (current_online),
			nano::log::as_nano (config.online_weight_minimum));
		}

		return false; // Skipped
	}

	stats.inc (nano::stat::type::online_reps, nano::stat::detail::sample);

	auto transaction = ledger.tx_begin_write (nano::store::writer::online_weight);

	// Remove old records from the database
	trim_trended (transaction);

	// Put current online weight sample into the database
	ledger.store.online_weight.put (transaction, nano::seconds_since_epoch (), current_online);

	// Update current trended weight
	auto trended_result = calculate_trended (transaction);
	{
		nano::lock_guard<nano::mutex> lock{ mutex };
		cached_trended = trended_result.trended;
	}

	logger.info (nano::log::type::online_reps, "Updated trended weight: {} (samples: {})",
	nano::log::as_nano (trended_result.trended),
	trended_result.samples);

	return true; // Sampled
}

nano::uint128_t nano::online_reps::calculate_online () const
{
	debug_assert (!mutex.try_lock ());

	std::vector<nano::account> accounts;
	accounts.reserve (reps.size ());
	for (auto const & info : reps)
	{
		accounts.push_back (info.account);
	}

	// One consistent snapshot of all online reps: a weight moving between two of them is never counted twice or dropped, which would skew the quorum threshold derived from this total
	auto const weights = ledger.weights (accounts);
	return std::accumulate (weights.begin (), weights.end (), nano::uint128_t{ 0 }, [] (nano::uint128_t current, auto const & entry) {
		return current + entry.second;
	});
}

void nano::online_reps::trim_trended (nano::store::write_transaction const & transaction)
{
	auto const now = std::chrono::system_clock::now ();
	auto const cutoff = now - config.network_params.node.weight_cutoff;

	std::deque<nano::store::ledger::online_weight_view::iterator::value_type> to_remove;

	for (auto it = ledger.store.online_weight.begin (transaction); it != ledger.store.online_weight.end (transaction); ++it)
	{
		auto tstamp = nano::from_seconds_since_epoch (it->first);
		if (tstamp < cutoff)
		{
			stats.inc (nano::stat::type::online_reps, nano::stat::detail::trim_trend);
			to_remove.push_back (*it);
		}
		else
		{
			break; // Entries are ordered by timestamp, so break early
		}
	}

	// Remove entries after iterating to avoid iterator invalidation
	for (auto const & entry : to_remove)
	{
		ledger.store.online_weight.del (transaction, entry.first);
	}

	// Ensure that all remaining entries are within the expected range
	debug_assert (verify_consistency (transaction, now, cutoff));
}

void nano::online_reps::sanitize_trended (nano::store::write_transaction const & transaction)
{
	auto const now = std::chrono::system_clock::now ();
	auto const cutoff = now - config.network_params.node.weight_cutoff;

	size_t removed_old = 0, removed_future = 0;
	std::deque<nano::store::ledger::online_weight_view::iterator::value_type> to_remove;

	for (auto it = ledger.store.online_weight.begin (transaction); it != ledger.store.online_weight.end (transaction); ++it)
	{
		auto tstamp = nano::from_seconds_since_epoch (it->first);
		if (tstamp < cutoff)
		{
			stats.inc (nano::stat::type::online_reps, nano::stat::detail::sanitize_old);
			to_remove.push_back (*it);
			++removed_old;
		}
		else if (tstamp > now)
		{
			stats.inc (nano::stat::type::online_reps, nano::stat::detail::sanitize_future);
			to_remove.push_back (*it);
			++removed_future;
		}
	}

	// Remove entries after iterating to avoid iterator invalidation
	for (auto const & entry : to_remove)
	{
		ledger.store.online_weight.del (transaction, entry.first);
	}

	logger.log ((removed_old + removed_future) > 0 ? nano::log::level::info : nano::log::level::debug,
	nano::log::type::online_reps, "Sanitized online weight trend, remaining samples: {}, removed: {} (old: {}, future: {})",
	ledger.store.online_weight.count (transaction),
	removed_old + removed_future,
	removed_old,
	removed_future);

	// Ensure that all remaining entries are within the expected range
	debug_assert (verify_consistency (transaction, now, cutoff));
}

bool nano::online_reps::verify_consistency (nano::store::write_transaction const & transaction, std::chrono::system_clock::time_point now, std::chrono::system_clock::time_point cutoff) const
{
	for (auto it = ledger.store.online_weight.begin (transaction); it != ledger.store.online_weight.end (transaction); ++it)
	{
		auto tstamp = nano::from_seconds_since_epoch (it->first);
		if (tstamp < cutoff || tstamp > now)
		{
			return false;
		}
	}
	return true;
}

auto nano::online_reps::calculate_trended (nano::store::transaction const & transaction) const -> trended_result
{
	std::deque<nano::uint128_t> items;
	for (auto it = ledger.store.online_weight.begin (transaction); it != ledger.store.online_weight.end (transaction); ++it)
	{
		items.push_back (it->second.number ());
	}
	if (!items.empty ())
	{
		// Pick median value for our target vote weight
		auto median_idx = items.size () / 2;
		std::nth_element (items.begin (), items.begin () + median_idx, items.end ());
		auto median_value = items[median_idx];
		return {
			.trended = median_value,
			.samples = items.size ()
		};
	}
	return { 0, 0 };
}

nano::uint128_t nano::online_reps::trended () const
{
	nano::lock_guard<nano::mutex> lock{ mutex };
	return std::max (cached_trended, config.online_weight_minimum.number ());
}

nano::online_stake nano::online_reps::online_stake () const
{
	// The minimum derives from the same reading, so the pair never mixes two samples
	auto const stake = trended ();
	return { .trended = stake, .principal_minimum = stake / config.network_params.network.principal_weight_factor };
}

nano::uint128_t nano::online_reps::online () const
{
	nano::lock_guard<nano::mutex> lock{ mutex };
	return cached_online;
}

nano::uint128_t nano::online_reps::delta () const
{
	nano::lock_guard<nano::mutex> lock{ mutex };

	// Using a larger container to ensure maximum precision
	auto weight = static_cast<nano::uint256_t> (std::max ({ cached_online, cached_trended, config.online_weight_minimum.number () }));
	auto const quorum = config.network_params.election.quorum_percent;
	auto delta = ((weight * quorum) / 100).convert_to<nano::uint128_t> ();
	release_assert (delta >= config.online_weight_minimum.number () / 100 * quorum);
	return delta;
}

std::vector<nano::account> nano::online_reps::list ()
{
	std::vector<nano::account> result;
	nano::lock_guard<nano::mutex> lock{ mutex };
	std::for_each (reps.begin (), reps.end (), [&result] (rep_info const & info_a) { result.push_back (info_a.account); });
	return result;
}

bool nano::online_reps::contains (nano::account const & rep) const
{
	nano::lock_guard<nano::mutex> lock{ mutex };
	return reps.get<tag_account> ().contains (rep);
}

void nano::online_reps::clear ()
{
	nano::lock_guard<nano::mutex> lock{ mutex };
	reps.clear ();
	cached_online = 0;
}

void nano::online_reps::force_online_weight (nano::uint128_t const & online_weight)
{
	release_assert (nano::is_dev_run ());
	nano::lock_guard<nano::mutex> lock{ mutex };
	cached_online = online_weight;
	logger.debug (nano::log::type::online_reps, "Forced online weight: {}", online_weight);
}

void nano::online_reps::force_sample ()
{
	release_assert (nano::is_dev_run ());
	sample ();
	logger.debug (nano::log::type::online_reps, "Forced sample call");
}

nano::container_info nano::online_reps::container_info () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };

	nano::container_info info;
	info.put ("reps", reps);
	return info;
}

/*
 * online_stake
 */

bool nano::online_stake::principal (nano::uint128_t const & weight) const
{
	return weight > principal_minimum;
}

nano::rep_tier nano::online_stake::tier (nano::uint128_t const & weight) const
{
	return nano::calculate_rep_tier (weight, trended);
}
