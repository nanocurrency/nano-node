#pragma once

#include <nano/lib/background_pacer.hpp>
#include <nano/lib/locks.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/node/fwd.hpp>
#include <nano/node/wallet/receivable_scan_index.hpp>
#include <nano/secure/pending_info.hpp>
#include <nano/wallet/wallet_result.hpp>

#include <cstddef>
#include <optional>
#include <thread>

namespace nano::wallet
{
class receivable_scan_config final
{
public:
	nano::error deserialize (nano::tomlconfig &);
	nano::error serialize (nano::tomlconfig &) const;

public:
	bool enable{ true }; // Search all wallets periodically, a search that is requested runs either way
	std::size_t batch_size{ 1000 }; // Accounts and receivables a search reads at a time, each batch in transactions of its own
	std::size_t rate_limit{ 10000 }; // Accounts and receivables the periodic pass may read per second, 0 for no limit
	std::size_t duty_limit{ 10 }; // Share of wall time in percent that the periodic pass may take, 0 for no limit
};

/**
 * Searches the ledger for sends that the accounts of the wallets have not received yet
 * A confirmed send is queued to be received, an unconfirmed one gets an election, so that it can be received once that confirms it
 * All searches run on one thread in batches, where those that were requested and those of the periodic pass over all wallets take turns
 * The pass is held to a rate and a share of wall time, a requested search neither waits for these limits nor counts against them
 */
class receivable_scan final
{
public:
	receivable_scan (receivable_scan_config const &, nano::wallet::wallets &, nano::node &, nano::ledger &, nano::network_params const &, nano::stats &, nano::logger &);
	~receivable_scan ();

	void start ();
	void stop ();

	// Requests a search of the wallet, refused when that is locked or destroyed or when the scan has stopped. It runs later, on the scan's thread
	[[nodiscard]] wallet_result<void> trigger (nano::wallet::wallet const &);
	// Requests a search of every wallet, which skips those that are locked by then
	void trigger_all ();

	nano::container_info container_info () const;

private: // Dependencies
	receivable_scan_config const & config;
	nano::wallet::wallets & wallets;
	nano::node & node;
	nano::ledger & ledger;
	nano::stats & stats;
	nano::logger & logger;

private:
	// What a batch of a search did
	struct batch_result
	{
		std::optional<nano::pending_key> next; // Where the next batch starts, none when the search is over, as it is for a wallet that is locked or destroyed by now
		std::size_t scanned{ 0 }; // Accounts and receivables read
	};

private:
	void run ();
	// Runs one batch of the pass once its limits allow, unless a search is requested before that
	void run_pass (nano::unique_lock<nano::mutex> &);
	// Runs one batch of the searches with the reason if there are any, letting go of the lock meanwhile, and returns how much it read
	std::size_t run_batch (receivable_scan_index::reason, nano::unique_lock<nano::mutex> &);
	// Reads one batch of the wallet's search from start on and has what it finds received or confirmed
	batch_result search_batch (nano::wallet_id const &, nano::pending_key const & start);
	// The configured size, but at least one, so that every batch gets further
	std::size_t batch_size () const;

private:
	nano::wallet::receivable_scan_index index;

	// Holds the periodic pass to its limits
	nano::background_pacer pacer;

	bool stopped{ false };
	nano::condition_variable condition;
	mutable nano::mutex mutex;
	std::thread thread; // Also runs when the periodic pass is turned off, for the searches that are requested
};
}
