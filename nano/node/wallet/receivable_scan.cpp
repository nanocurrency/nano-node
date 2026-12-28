#include <nano/lib/blocks.hpp>
#include <nano/lib/container_info.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/thread_roles.hpp>
#include <nano/lib/threading.hpp>
#include <nano/lib/tomlconfig.hpp>
#include <nano/node/cementing_set.hpp>
#include <nano/node/node.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/wallet.hpp>
#include <nano/node/wallet/receivable_batch.hpp>
#include <nano/node/wallet/receivable_scan.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>

#include <algorithm>
#include <optional>

namespace nano::wallet
{
receivable_scan::receivable_scan (receivable_scan_config const & config_a, nano::wallet::wallets & wallets_a, nano::node & node_a, nano::ledger & ledger_a, nano::network_params const & network_params_a, nano::stats & stats_a, nano::logger & logger_a) :
	config{ config_a },
	wallets{ wallets_a },
	node{ node_a },
	ledger{ ledger_a },
	stats{ stats_a },
	logger{ logger_a },
	index{ network_params_a.node.search_pending_interval },
	pacer{ { .rate_limit = config.rate_limit, .duty_limit = config.duty_limit } }
{
}

receivable_scan::~receivable_scan ()
{
	// Thread must be stopped before destruction
	debug_assert (!thread.joinable ());
}

void receivable_scan::start ()
{
	debug_assert (!thread.joinable ());

	thread = std::thread{ [this] () {
		nano::thread_role::set (nano::thread_role::name::wallet_receivable);
		run ();
	} };
}

void receivable_scan::stop ()
{
	{
		nano::lock_guard<nano::mutex> lock{ mutex };
		stopped = true;
	}
	condition.notify_all ();
	nano::join_or_pass (thread);
}

auto receivable_scan::trigger (nano::wallet::wallet const & wallet) -> wallet_result<void>
{
	if (wallet.is_locked ())
	{
		// A destroyed wallet reads as locked too
		return wallet.store.is_open () ? nano::error_wallet::wallet_locked : nano::error_wallet::wallet_not_found;
	}

	{
		nano::lock_guard<nano::mutex> lock{ mutex };
		if (stopped)
		{
			return nano::error_wallet::action_cancelled;
		}
		index.request (wallet.id);
	}
	condition.notify_all ();
	return {};
}

void receivable_scan::trigger_all ()
{
	auto const ids = wallets.wallet_ids ();
	{
		nano::lock_guard<nano::mutex> lock{ mutex };
		if (stopped)
		{
			return;
		}
		for (auto const & id : ids)
		{
			index.request (id);
		}
	}
	condition.notify_all ();
}

void receivable_scan::run ()
{
	using clock = receivable_scan_index::clock;
	using reason = receivable_scan_index::reason;

	nano::unique_lock<nano::mutex> lock{ mutex };
	while (!stopped)
	{
		if (config.enable && index.pass_due (clock::now ()))
		{
			stats.inc (nano::stat::type::wallet, nano::stat::detail::loop_receivable);
			index.begin_pass (wallets.wallet_ids (), clock::now ());
		}

		// One batch of each kind in turn, so that neither requests that keep coming nor a long pass holds up the other
		run_batch (reason::requested, lock);
		run_pass (lock);

		if (index.empty ())
		{
			// Sleep until a search is requested or the next pass is due
			auto const requested = [this] () { return stopped || !index.empty (); };
			if (config.enable)
			{
				condition.wait_until (lock, index.next_pass (), requested);
			}
			else
			{
				condition.wait (lock, requested);
			}
		}
	}
}

void receivable_scan::run_pass (nano::unique_lock<nano::mutex> & lock)
{
	using reason = receivable_scan_index::reason;

	if (stopped || !index.any (reason::pass))
	{
		return;
	}

	auto const demand = [this] () { return batch_size (); };
	auto const interrupted = [this] () { return stopped || index.any (reason::requested); };

	// While a search is requested, the pass only gets a turn that it need not wait for
	auto ticket = index.any (reason::requested) ? pacer.try_enter (demand ()) : pacer.enter (demand, lock, condition, interrupted);
	if (!ticket)
	{
		return;
	}

	// Count the limits that held this batch back
	if (ticket.rate_limited)
	{
		stats.inc (nano::stat::type::receivable_scan, nano::stat::detail::rate_limited);
	}
	if (ticket.duty_limited)
	{
		stats.inc (nano::stat::type::receivable_scan, nano::stat::detail::duty_limited);
	}

	auto const scanned = run_batch (reason::pass, lock);
	ticket.leave (scanned);
}

std::size_t receivable_scan::run_batch (receivable_scan_index::reason reason, nano::unique_lock<nano::mutex> & lock)
{
	auto const search = index.next (reason);
	if (!search)
	{
		return 0;
	}

	lock.unlock ();
	auto const result = search_batch (search->wallet, search->next);
	stats.add (nano::stat::type::receivable_scan, nano::stat::detail::scanned, result.scanned);
	lock.lock ();

	index.advance (search.value (), result.next, receivable_scan_index::clock::now ());
	return result.scanned;
}

auto receivable_scan::search_batch (nano::wallet_id const & id, nano::pending_key const & start) -> batch_result
{
	// Destroyed since its search was requested or the pass began
	auto const wallet = wallets.open (id);
	if (wallet == nullptr)
	{
		return {};
	}

	// Read ahead of the ledger, so that the wallet transaction is over by then
	auto const signing = wallet->signing_accounts (start.account, batch_size ());
	if (!signing)
	{
		if (signing.error () == nano::error_wallet::wallet_locked)
		{
			logger.warn (nano::log::type::wallet, "Unable to search receivable blocks, wallet {} is locked. Blocks won't be auto-received until the wallet is unlocked", id);
		}
		return {};
	}

	if (start == nano::pending_key{})
	{
		logger.debug (nano::log::type::wallet, "Beginning receivable block search in wallet: {}", id);
	}

	auto const ledger_txn = ledger.tx_begin_read ();
	auto const batch = find_receivables (ledger, ledger_txn, signing.value ().accounts, start, wallets.get_receive_minimum ().number (), batch_size ());
	for (auto const & receivable : batch.found)
	{
		logger.info (nano::log::type::wallet, "Found a receivable block: {} ({}) for account: {} from: {}",
		receivable.send_hash,
		receivable.confirmed ? "confirmed" : "unconfirmed",
		receivable.account,
		receivable.source);

		if (receivable.confirmed)
		{
			// Receive confirmed block
			wallet->receive_async ({ .account = receivable.account, .send_hash = receivable.send_hash, .amount = receivable.amount, .representative = signing.value ().representative }, [] (auto const &) {});
		}
		else if (!node.cementing_set.contains (receivable.send_hash))
		{
			auto block = ledger.any.block_get (ledger_txn, receivable.send_hash);
			if (block)
			{
				// Request confirmation for block which is not being processed yet
				node.start_election (block);
			}
		}
	}

	// Goes on within the accounts read here, or with the wallet's entries after them
	auto next = batch.next;
	if (!next && signing.value ().next)
	{
		next = nano::pending_key{ signing.value ().next.value (), 0 };
	}
	if (!next)
	{
		logger.debug (nano::log::type::wallet, "Receivable block search phase complete in wallet: {}", id);
	}
	return { .next = next, .scanned = signing.value ().scanned + batch.receivables };
}

std::size_t receivable_scan::batch_size () const
{
	return std::max<std::size_t> (config.batch_size, 1);
}

nano::container_info receivable_scan::container_info () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };

	nano::container_info info;
	info.add ("index", index.container_info ());
	info.add ("pacer", pacer.container_info ());
	return info;
}

/*
 * receivable_scan_config
 */

nano::error receivable_scan_config::serialize (nano::tomlconfig & toml) const
{
	toml.put ("enable", enable, "Search all wallets periodically for sends they have not received yet. When this is off, a wallet is still searched when it is unlocked and when an RPC or the Qt wallet requests it. The --disable_search_pending flag turns this off for a run.\ntype:bool");
	toml.put ("batch_size", batch_size, "Number of accounts and receivables a search reads at a time, each batch in transactions of its own.\ntype:uint64");
	toml.put ("rate_limit", rate_limit, "Number of accounts and receivables per second that the periodic pass over all wallets may read. A search that is requested neither waits for this limit nor counts against it. Use 0 for no limit.\ntype:uint64");
	toml.put ("duty_limit", duty_limit, "Share of wall time in percent that the periodic pass over all wallets may take. A batch that takes longer is followed by a rest in proportion. A search that is requested neither waits for this limit nor counts against it. Use 0 for no limit.\ntype:uint64");

	return toml.get_error ();
}

nano::error receivable_scan_config::deserialize (nano::tomlconfig & toml)
{
	toml.get ("enable", enable);
	toml.get ("batch_size", batch_size);
	toml.get ("rate_limit", rate_limit);
	toml.get ("duty_limit", duty_limit);

	return toml.get_error ();
}
}
