#pragma once

#include <nano/wallet/transaction.hpp>
#include <nano/wallet/wallet_result.hpp>
#include <nano/wallet/wallets_backend.hpp>

#include <atomic>
#include <memory>
#include <shared_mutex>
#include <string>
#include <vector>

namespace nano::wallet
{
/**
 * A wallet's table in the store and the lock that keeps it there
 * Every transaction on the wallet shares the lock until it ends. Once the table is closed to new ones, taking the lock exclusively waits for the last of them
 */
class wallet_table final : public std::enable_shared_from_this<wallet_table>
{
public:
	// Opens the table of the wallet with the id, creating it when the store has none. Only the given transaction can use it until that is committed
	static std::shared_ptr<wallet_table> open_or_create (wallets_backend &, write_transaction &, std::string const & wallet_id_hex);

	wallet_table (wallet_table const &) = delete;
	wallet_table & operator= (wallet_table const &) = delete;

	// Begins a transaction on the wallet, refused with wallet_not_found when the table is not open. The calling thread must have no other wallet transaction open
	[[nodiscard]] auto tx_begin_read () -> wallet_result<read_transaction>;
	[[nodiscard]] auto tx_begin_write () -> wallet_result<write_transaction>;
	// Begins one read transaction on all the given wallets that are open and leaves out the others, holds () tells which it is on. No wallet may be given twice
	[[nodiscard]] static auto tx_begin_read (wallets_backend &, std::vector<std::shared_ptr<wallet_table>> const &) -> read_transaction;
	// Begins one write transaction on two wallets, refused when either table is not open. The two may be the same wallet
	[[nodiscard]] static auto tx_begin_write (wallet_table &, wallet_table &) -> wallet_result<write_transaction>;

	// The table's handle for the backend, which only a transaction that holds the wallet gets
	wallet_handle const & handle_for (transaction const &) const;

	// Refuses transactions from here on while those already open go on, returns false when the table was not open
	bool close ();
	// Returns once the transactions that were open when the table was closed have ended. The calling thread must have no wallet transaction open
	void wait_closed ();
	// Whether transactions can begin, which may change right after the call
	bool is_open () const;
	// Removes the table from the store. It has to be closed and no longer in use, unless the transaction created it
	void drop (write_transaction const &);

private:
	friend class wallet_store;
	friend class write_transaction;

	wallet_table (wallets_backend &, wallet_handle);

	// Lock for a transaction to hold the wallet with, empty when the table is not open. Never waits
	std::shared_lock<std::shared_mutex> hold ();

private:
	wallets_backend & backend;
	wallet_handle handle;

	// Shared by the transactions that hold the wallet, locked exclusively only to wait for them
	std::shared_mutex mutex;

	// Set once the transaction that created the table is committed, cleared when the table is closed
	std::atomic<bool> open{ false };
};
}
