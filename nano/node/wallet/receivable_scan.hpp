#pragma once

#include <nano/lib/locks.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/node/fwd.hpp>
#include <nano/node/wallet/receivable_scan_index.hpp>
#include <nano/wallet/wallet_result.hpp>

#include <cstddef>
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
};

/**
 * Searches the ledger for sends that the accounts of the wallets have not received yet
 * A confirmed send is queued to be received, an unconfirmed one gets an election, so that it can be received once that confirms it
 * All searches run on one thread: those of a periodic pass over all wallets, and ahead of them the ones requested for a wallet
 */
class receivable_scan final
{
private:
	// Accounts and receivables read in one ledger transaction, which is renewed after that many also within an account
	static std::size_t constexpr batch_size{ 1000 };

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
	void run ();
	// Searches the accounts the wallet can sign for, unless it is locked or destroyed by now
	void search (nano::wallet_id const &);

private:
	nano::wallet::receivable_scan_index index;

	bool stopped{ false };
	nano::condition_variable condition;
	mutable nano::mutex mutex;
	std::thread thread; // Also runs when the periodic pass is turned off, for the searches that are requested
};
}
