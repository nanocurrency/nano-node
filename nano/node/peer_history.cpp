#include <nano/lib/logging.hpp>
#include <nano/lib/network_formatting.hpp>
#include <nano/lib/thread_roles.hpp>
#include <nano/lib/tomlconfig.hpp>
#include <nano/node/network.hpp>
#include <nano/node/peer_history.hpp>
#include <nano/node/transport/channel.hpp>
#include <nano/store/ledger/peer.hpp>
#include <nano/store/ledger_store.hpp>

nano::peer_history::peer_history (nano::peer_history_config const & config_a, nano::store::ledger_store & store_a, nano::network & network_a, nano::logger & logger_a, nano::stats & stats_a) :
	config{ config_a },
	store{ store_a },
	network{ network_a },
	logger{ logger_a },
	stats{ stats_a }
{
}

nano::peer_history::~peer_history ()
{
	debug_assert (!thread.joinable ());
}

void nano::peer_history::start ()
{
	debug_assert (!thread.joinable ());

	thread = std::thread ([this] {
		nano::thread_role::set (nano::thread_role::name::peer_history);
		run ();
	});
}

void nano::peer_history::stop ()
{
	{
		nano::lock_guard<nano::mutex> guard{ mutex };
		stopped = true;
	}
	condition.notify_all ();
	if (thread.joinable ())
	{
		thread.join ();
	}
}

bool nano::peer_history::exists (nano::endpoint const & endpoint) const
{
	auto transaction = store.tx_begin_read ();
	return store.peer.exists (transaction, endpoint);
}

size_t nano::peer_history::size () const
{
	auto transaction = store.tx_begin_read ();
	return store.peer.count (transaction);
}

void nano::peer_history::trigger ()
{
	{
		nano::lock_guard<nano::mutex> guard{ mutex };
		triggered = true;
	}
	condition.notify_all ();
}

void nano::peer_history::run ()
{
	auto const start = std::chrono::steady_clock::now ();

	nano::unique_lock<nano::mutex> lock{ mutex };
	while (!stopped)
	{
		condition.wait_for (lock, config.check_interval, [this] { return stopped || triggered; });
		if (!stopped)
		{
			triggered = false;

			stats.inc (nano::stat::type::peer_history, nano::stat::detail::loop);

			lock.unlock ();

			auto const uptime = std::chrono::steady_clock::now () - start;
			run_one (uptime);

			lock.lock ();
		}
	}
}

void nano::peer_history::run_one (std::chrono::steady_clock::duration uptime)
{
	auto const now = std::chrono::system_clock::now ();

	// The network lists closed channels until its next purge
	auto live_peers = network.list (/* max_count */ 0, [] (auto const & channel) { return channel->alive (); });
	auto transaction = store.tx_begin_write ();

	// Add or update live peers
	for (auto const & peer : live_peers)
	{
		auto const endpoint = peer->get_peering_endpoint ();
		bool const exists = store.peer.exists (transaction, endpoint);
		store.peer.put (transaction, endpoint, nano::milliseconds_since_epoch (now));
		if (!exists)
		{
			stats.inc (nano::stat::type::peer_history, nano::stat::detail::inserted);
			logger.debug (nano::log::type::peer_history, "Saved new peer: {}", endpoint);
		}
		else
		{
			stats.inc (nano::stat::type::peer_history, nano::stat::detail::updated);
		}
	}

	// A peer cannot have been seen while the node was down, so nothing expires until the history has run for the whole cutoff
	if (uptime < config.erase_cutoff)
	{
		return;
	}

	// Erase old peers
	auto const from = nano::milliseconds_since_epoch (now - config.erase_cutoff);
	auto const to = nano::milliseconds_since_epoch (now);
	for (auto const & endpoint : store.peer.find_outside (transaction, from, to))
	{
		auto const timestamp = nano::from_milliseconds_since_epoch (store.peer.get (transaction, endpoint));

		store.peer.del (transaction, endpoint);

		stats.inc (nano::stat::type::peer_history, nano::stat::detail::erased);
		logger.debug (nano::log::type::peer_history, "Erased peer: {} (not seen for {}s)",
		endpoint.endpoint (),
		nano::log::seconds_delta (timestamp, now));
	}
}

std::vector<nano::endpoint> nano::peer_history::peers () const
{
	auto transaction = store.tx_begin_read ();
	std::vector<nano::endpoint> peers;
	for (auto it = store.peer.begin (transaction); it != store.peer.end (transaction); ++it)
	{
		peers.push_back (it->first.endpoint ());
	}
	return peers;
}

/*
 * peer_history_config
 */

nano::peer_history_config::peer_history_config (nano::network_constants const & network)
{
	if (network.is_dev_network ())
	{
		check_interval = 1s;
		erase_cutoff = 10s;
	}
}

nano::error nano::peer_history_config::serialize (nano::tomlconfig & toml) const
{
	toml.put ("erase_cutoff", erase_cutoff.count (), "Time a peer stays in the history without being connected, in seconds. Only time since the node started counts. \ntype:seconds");
	toml.put ("check_interval", check_interval.count (), "Interval between updates of the peer history in seconds. \ntype:seconds");

	return toml.get_error ();
}

nano::error nano::peer_history_config::deserialize (nano::tomlconfig & toml)
{
	toml.get_duration ("erase_cutoff", erase_cutoff);
	toml.get_duration ("check_interval", check_interval);

	return toml.get_error ();
}
