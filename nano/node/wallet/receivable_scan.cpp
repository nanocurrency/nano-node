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
	index{ network_params_a.node.search_pending_interval }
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
	nano::unique_lock<nano::mutex> lock{ mutex };
	while (!stopped)
	{
		if (config.enable && index.pass_due (receivable_scan_index::clock::now ()))
		{
			stats.inc (nano::stat::type::wallet, nano::stat::detail::loop_receivable);
			index.begin_pass (wallets.wallet_ids ());
		}

		if (auto const id = index.pop (receivable_scan_index::clock::now ()))
		{
			lock.unlock ();
			search (id.value ());
			lock.lock ();
		}
		else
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

void receivable_scan::search (nano::wallet_id const & id)
{
	// Destroyed since its search was requested or the pass began
	auto const wallet = wallets.open (id);
	if (wallet == nullptr)
	{
		return;
	}

	// Snapshot what to search, so that the ledger walk below holds no wallet transaction
	auto const signing = wallet->signing_accounts ();
	if (!signing)
	{
		if (signing.error () == nano::error_wallet::wallet_locked)
		{
			logger.warn (nano::log::type::wallet, "Unable to search receivable blocks, wallet {} is locked. Blocks won't be auto-received until the wallet is unlocked", id);
		}
		return;
	}
	auto const & [accounts, representative] = signing.value ();

	logger.debug (nano::log::type::wallet, "Beginning receivable block search in wallet: {}", id);

	std::optional<nano::pending_key> next = nano::pending_key{};
	while (next)
	{
		auto const ledger_txn = ledger.tx_begin_read ();
		auto const batch = find_receivables (ledger, ledger_txn, accounts, next.value (), wallets.get_receive_minimum ().number (), batch_size);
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
				wallet->receive_async ({ .account = receivable.account, .send_hash = receivable.send_hash, .amount = receivable.amount, .representative = representative }, [] (auto const &) {});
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
		next = batch.next;
	}

	logger.debug (nano::log::type::wallet, "Receivable block search phase complete in wallet: {}", id);
}

nano::container_info receivable_scan::container_info () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return index.container_info ();
}

/*
 * receivable_scan_config
 */

nano::error receivable_scan_config::serialize (nano::tomlconfig & toml) const
{
	toml.put ("enable", enable, "Search all wallets periodically for sends they have not received yet. When this is off, a wallet is still searched when it is unlocked and when an RPC or the Qt wallet requests it. The --disable_search_pending flag turns this off for a run.\ntype:bool");

	return toml.get_error ();
}

nano::error receivable_scan_config::deserialize (nano::tomlconfig & toml)
{
	toml.get ("enable", enable);

	return toml.get_error ();
}
}
