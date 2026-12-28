#pragma once

#include <nano/wallet/transaction.hpp>
#include <nano/wallet/wallet_result.hpp>
#include <nano/wallet/wallet_value.hpp>
#include <nano/wallet/wallets_backend.hpp>

#include <atomic>
#include <deque>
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
	// Opens the wallet's table, which the store has to hold, and writes nothing. It is pending until the transaction is committed. Throws what the backend throws for a table it does not open
	static std::shared_ptr<wallet_table> open (wallets_backend &, write_transaction &, std::string const & wallet_id_hex);
	// Makes the wallet's table and puts the entries into it. It is pending until the transaction is committed. Throws what the backend throws for a table it does not make, with the store as it was
	static std::shared_ptr<wallet_table> create (wallets_backend &, write_transaction &, std::string const & wallet_id_hex, std::deque<wallet_entry> const & entries);

	// For open () and create (), a table made in any other way stays pending
	wallet_table (wallets_backend &, wallet_handle);
	wallet_table (wallet_table const &) = delete;
	wallet_table & operator= (wallet_table const &) = delete;

	// Begins a transaction on the wallet, refused with wallet_not_found when the table is not open
	[[nodiscard]] auto tx_begin_read () -> wallet_result<read_transaction>;
	[[nodiscard]] auto tx_begin_write () -> wallet_result<write_transaction>;
	// Begins one read transaction on all the given wallets that are open and leaves out the others, holds () tells which it is on
	[[nodiscard]] static auto tx_begin_read (wallets_backend &, std::vector<std::shared_ptr<wallet_table>> const &) -> read_transaction;
	// Begins one write transaction on two wallets, refused when either table is not open. The two may be the same wallet
	[[nodiscard]] static auto tx_begin_write (wallet_table &, wallet_table &) -> wallet_result<write_transaction>;

	// The table's handle for the backend, which only a transaction that holds the wallet gets
	wallet_handle const & handle_for (transaction const &) const;

	// Refuses transactions from here on, for good, while those already open go on. Returns false when the table was not open
	bool close ();
	// Returns once the transactions that were open when the table was closed have ended. The calling thread must have no wallet transaction open
	void wait_closed ();
	// Whether transactions can begin, which may change right after the call
	bool is_open () const;
	// Removes the table from the store. It has to be pending, or closed and no longer in use
	void drop (write_transaction const &);

private:
	friend class write_transaction;

	enum class state
	{
		pending, // In the store only for the transaction it was opened in, until that is committed
		open, // In the store for everyone, transactions can begin
		closed, // No transaction can begin any more
	};

	// Turns a pending table into an open one, called once its transaction is committed. A closed one stays closed
	void publish ();

	// Holds those of the given wallets that are open, without waiting for any
	static transaction::held_tables hold (wallets_backend const &, std::vector<std::shared_ptr<wallet_table>> const &);
	// Lock to hold the wallet with, empty when the table is not open
	std::shared_lock<std::shared_mutex> try_lock ();

private:
	wallets_backend & backend;
	wallet_handle handle;

	// Shared by the transactions that hold the wallet, locked exclusively only to wait for them
	std::shared_mutex mutex;

	std::atomic<state> current{ state::pending };
};
}
