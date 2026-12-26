#include <nano/lib/blocks.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/thread_roles.hpp>
#include <nano/lib/threading.hpp>
#include <nano/node/cementing_set.hpp>
#include <nano/node/node.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/wallet.hpp>
#include <nano/node/wallet/receivable_scan.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/secure/ledger_set_cemented.hpp>
#include <nano/store/ledger/pending.hpp>

#include <tuple>

namespace nano::wallet
{
receivable_scan::receivable_scan (nano::wallet::wallets & wallets_a, nano::node & node_a, nano::ledger & ledger_a, nano::network_params const & network_params_a, nano::stats & stats_a, nano::logger & logger_a) :
	wallets{ wallets_a },
	node{ node_a },
	ledger{ ledger_a },
	network_params{ network_params_a },
	stats{ stats_a },
	logger{ logger_a }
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

void receivable_scan::run ()
{
	nano::unique_lock<nano::mutex> lock{ mutex };
	while (!stopped)
	{
		lock.unlock ();

		stats.inc (nano::stat::type::wallet, nano::stat::detail::loop_receivable);

		// Reload wallets from disk
		wallets.reload ();

		// Search pending
		search_all ();

		lock.lock ();

		condition.wait_for (lock, network_params.node.search_pending_interval, [this] () {
			return stopped;
		});
	}
}

auto receivable_scan::search (nano::wallet::wallet & wallet) -> wallet_result<void>
{
	// Snapshot what to search, so that the ledger walk below holds no wallet transaction
	auto const signing = wallet.signing_accounts ();
	if (!signing)
	{
		if (signing.error () == nano::error_wallet::wallet_locked)
		{
			logger.warn (nano::log::type::wallet, "Unable to search receivable blocks, wallet is locked. Blocks won't be auto-received until the wallet is unlocked");
		}
		return signing.error ();
	}
	auto const & [accounts, representative] = signing.value ();

	logger.debug (nano::log::type::wallet, "Beginning receivable block search");

	auto ledger_txn = ledger.tx_begin_read ();
	for (auto const & account : accounts)
	{
		// Replaces a transaction that has grown old, between accounts no iterator into it is open
		ledger_txn.refresh_if_needed ();

		for (auto j (ledger.store.pending.begin (ledger_txn, nano::pending_key (account, 0))), k (ledger.store.pending.end (ledger_txn)); j != k && nano::pending_key (j->first).account == account; ++j)
		{
			nano::pending_key key (j->first);
			auto hash (key.hash);
			nano::pending_info pending (j->second);
			auto amount (pending.amount.number ());
			if (wallets.get_receive_minimum ().number () <= amount)
			{
				bool const confirmed = ledger.cemented.block_exists_or_pruned (ledger_txn, hash);

				logger.info (nano::log::type::wallet, "Found a receivable block: {} ({}) for account: {} from: {}",
				hash,
				confirmed ? "confirmed" : "unconfirmed",
				key.account,
				pending.source);

				if (confirmed)
				{
					// Receive confirmed block
					wallet.receive_async ({ .account = account, .send_hash = hash, .amount = amount, .representative = representative }, [] (auto const &) {});
				}
				else if (!node.cementing_set.contains (hash))
				{
					auto block = ledger.any.block_get (ledger_txn, hash);
					if (block)
					{
						// Request confirmation for block which is not being processed yet
						node.start_election (block);
					}
				}
			}
		}
	}

	logger.debug (nano::log::type::wallet, "Receivable block search phase complete");

	return {};
}

void receivable_scan::search_all ()
{
	for (auto const & [id, wallet] : wallets.all_wallets ())
	{
		// A locked wallet is left out, it searches when it is unlocked
		std::ignore = search (*wallet);
	}
}
}
