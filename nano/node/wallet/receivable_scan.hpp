#pragma once

#include <nano/lib/locks.hpp>
#include <nano/node/fwd.hpp>
#include <nano/wallet/wallet_result.hpp>

#include <cstddef>
#include <thread>

namespace nano::wallet
{
/**
 * Searches the ledger for sends that the accounts of the wallets have not received yet
 * A confirmed send is queued to be received, an unconfirmed one gets an election, so that it can be received once that confirms it
 */
class receivable_scan final
{
private:
	// Accounts and receivables read in one ledger transaction, which is renewed after that many also within an account
	static std::size_t constexpr batch_size{ 1000 };

public:
	receivable_scan (nano::wallet::wallets &, nano::node &, nano::ledger &, nano::network_params const &, nano::stats &, nano::logger &);
	~receivable_scan ();

	void start ();
	void stop ();

	// Searches the accounts the wallet can sign for in the caller's thread, which a locked wallet refuses
	[[nodiscard]] wallet_result<void> search (nano::wallet::wallet &);
	// Searches every wallet that is unlocked in the caller's thread
	void search_all ();

private: // Dependencies
	nano::wallet::wallets & wallets;
	nano::node & node;
	nano::ledger & ledger;
	nano::network_params const & network_params;
	nano::stats & stats;
	nano::logger & logger;

private:
	void run ();

private:
	bool stopped{ false };
	nano::condition_variable condition;
	mutable nano::mutex mutex;
	std::thread thread;
};
}
