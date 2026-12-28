#include <nano/lib/assert.hpp>
#include <nano/store/db_val_templ.hpp>
#include <nano/wallet/wallet_table.hpp>

#include <mutex>
#include <utility>
#include <vector>

namespace nano::wallet
{
std::shared_ptr<wallet_table> wallet_table::open (wallets_backend & backend, write_transaction & transaction, std::string const & wallet_id_hex)
{
	auto table = std::make_shared<wallet_table> (backend, backend.wallet_open (transaction, wallet_id_hex));
	transaction.add_pending (table);
	return table;
}

std::shared_ptr<wallet_table> wallet_table::create (wallets_backend & backend, write_transaction & transaction, std::string const & wallet_id_hex, std::deque<wallet_entry> const & entries)
{
	auto table = std::make_shared<wallet_table> (backend, backend.wallet_create (transaction, wallet_id_hex));
	transaction.add_pending (table);
	for (auto const & [key, value] : entries)
	{
		backend.entry_put (transaction, table->handle, key, value);
	}
	return table;
}

wallet_table::wallet_table (wallets_backend & backend_a, wallet_handle handle_a) :
	backend{ backend_a },
	handle{ handle_a }
{
}

auto wallet_table::tx_begin_read () -> wallet_result<read_transaction>
{
	auto transaction = tx_begin_read (backend, { shared_from_this () });
	if (!transaction.holds (*this))
	{
		return nano::error_wallet::wallet_not_found;
	}
	return transaction;
}

auto wallet_table::tx_begin_write () -> wallet_result<write_transaction>
{
	return tx_begin_write (*this, *this);
}

auto wallet_table::tx_begin_read (wallets_backend & backend, std::vector<std::shared_ptr<wallet_table>> const & candidates) -> read_transaction
{
	auto tables = hold (backend, candidates);

	// Begun once the tables are known to be open, a snapshot taken before could be older than one of them
	auto txn = backend.tx_begin_read ();

	// Those closed meanwhile are let go again, as they may be missing from the snapshot
	std::erase_if (tables, [] (auto const & item) { return !item.first->is_open (); });
	return read_transaction{ std::move (tables), std::move (txn) };
}

auto wallet_table::tx_begin_write (wallet_table & first, wallet_table & second) -> wallet_result<write_transaction>
{
	auto tables = hold (first.backend, { first.shared_from_this (), second.shared_from_this () });
	if (!tables.contains (&first) || !tables.contains (&second))
	{
		return nano::error_wallet::wallet_not_found;
	}

	// Waits for the store's writer with the wallets held, so that neither table is dropped meanwhile
	auto txn = first.backend.tx_begin_write ();

	// Checked again with the writer in hand, as either table may have been closed during the wait
	if (!first.is_open () || !second.is_open ())
	{
		return nano::error_wallet::wallet_not_found;
	}
	return write_transaction{ std::move (tables), std::move (txn) };
}

transaction::held_tables wallet_table::hold (wallets_backend const & backend, std::vector<std::shared_ptr<wallet_table>> const & candidates)
{
	transaction::held_tables tables;
	tables.reserve (candidates.size ());
	for (auto const & table : candidates)
	{
		release_assert (&table->backend == &backend, "wallets of different stores");

		// A wallet that is given twice is held once, as a thread cannot lock a std::shared_mutex twice
		if (tables.contains (table.get ()))
		{
			continue;
		}
		if (auto lock = table->try_lock ())
		{
			tables.emplace (table.get (), transaction::held_table{ table, std::move (lock) });
		}
	}
	return tables;
}

std::shared_lock<std::shared_mutex> wallet_table::try_lock ()
{
	// A lock that is not free is taken by wait_closed (), which means that the table is closed, so it is not waited for
	while (is_open ())
	{
		std::shared_lock lock{ mutex, std::try_to_lock };
		if (lock && is_open ())
		{
			return lock;
		}
	}
	return {};
}

wallet_handle const & wallet_table::handle_for (transaction const & transaction) const
{
	release_assert (transaction.holds (*this), "transaction does not hold the wallet");
	return handle;
}

void wallet_table::publish ()
{
	auto expected = state::pending;
	current.compare_exchange_strong (expected, state::open);
}

bool wallet_table::close ()
{
	return current.exchange (state::closed) == state::open;
}

void wallet_table::wait_closed ()
{
	debug_assert (current == state::closed);

	// No transaction begins on a closed table, those that began before hold the lock until they end
	std::unique_lock lock{ mutex };
}

bool wallet_table::is_open () const
{
	return current == state::open;
}

void wallet_table::drop (write_transaction const & transaction)
{
	release_assert (!is_open (), "wallet dropped while it is open");
	// Closed, so that the commit does not open a pending table that was dropped again
	current = state::closed;
	backend.wallet_drop (transaction, handle);
}
}
