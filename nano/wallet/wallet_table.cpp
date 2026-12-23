#include <nano/lib/assert.hpp>
#include <nano/wallet/wallet_table.hpp>

#include <mutex>
#include <utility>
#include <vector>

namespace nano::wallet
{
std::shared_ptr<wallet_table> wallet_table::open_or_create (wallets_backend & backend, write_transaction & transaction, std::string const & wallet_id_hex)
{
	std::shared_ptr<wallet_table> table{ new wallet_table{ backend, backend.wallet_open_or_create (transaction, wallet_id_hex) } };
	transaction.add_created (table);
	return table;
}

wallet_table::wallet_table (wallets_backend & backend_a, wallet_handle handle_a) :
	backend{ backend_a },
	handle{ handle_a }
{
}

std::shared_lock<std::shared_mutex> wallet_table::hold ()
{
	// A lock that is not free is taken by wait_closed (), which means that the table is closed, so it is not waited for
	while (open)
	{
		std::shared_lock lock{ mutex, std::try_to_lock };
		if (lock && open)
		{
			return lock;
		}
	}
	return {};
}

auto wallet_table::tx_begin_read () -> wallet_result<read_transaction>
{
	nesting_guard guard;
	auto lock = hold ();
	if (!lock)
	{
		return nano::error_wallet::wallet_not_found;
	}

	// Begun once the table is known to be open, a snapshot taken before could be older than the table
	auto txn = backend.tx_begin_read ();

	transaction::held_tables tables;
	tables.emplace (this, transaction::held_table{ shared_from_this (), std::move (lock) });
	return read_transaction{ std::move (guard), std::move (tables), std::move (txn) };
}

auto wallet_table::tx_begin_write () -> wallet_result<write_transaction>
{
	nesting_guard guard;
	auto lock = hold ();
	if (!lock)
	{
		return nano::error_wallet::wallet_not_found;
	}

	// Waits for the store's writer with the lock held, so that the table is not dropped meanwhile
	auto txn = backend.tx_begin_write ();

	// Checked again with the writer in hand, as the table may have been closed during the wait
	if (!open)
	{
		return nano::error_wallet::wallet_not_found;
	}

	transaction::held_tables tables;
	tables.emplace (this, transaction::held_table{ shared_from_this (), std::move (lock) });
	return write_transaction{ std::move (guard), std::move (tables), std::move (txn) };
}

auto wallet_table::tx_begin_read (wallets_backend & backend, std::vector<std::shared_ptr<wallet_table>> const & candidates) -> read_transaction
{
	nesting_guard guard;

	transaction::held_tables tables;
	tables.reserve (candidates.size ());
	for (auto const & table : candidates)
	{
		release_assert (&table->backend == &backend, "wallets of different stores");
		// A thread cannot take the lock of a wallet twice
		debug_assert (!tables.contains (table.get ()));

		if (auto lock = table->hold ())
		{
			tables.emplace (table.get (), transaction::held_table{ table, std::move (lock) });
		}
	}

	// Begun once the tables are known to be open, a snapshot taken before could be older than one of them
	auto txn = backend.tx_begin_read ();
	return read_transaction{ std::move (guard), std::move (tables), std::move (txn) };
}

auto wallet_table::tx_begin_write (wallet_table & first, wallet_table & second) -> wallet_result<write_transaction>
{
	// A wallet is locked once, also when both are the same
	if (&first == &second)
	{
		return first.tx_begin_write ();
	}

	release_assert (&first.backend == &second.backend, "wallets of different stores");

	nesting_guard guard;
	auto first_lock = first.hold ();
	auto second_lock = second.hold ();
	if (!first_lock || !second_lock)
	{
		return nano::error_wallet::wallet_not_found;
	}

	auto txn = first.backend.tx_begin_write ();

	// Checked again with the writer in hand, as either table may have been closed during the wait
	if (!first.open || !second.open)
	{
		return nano::error_wallet::wallet_not_found;
	}

	transaction::held_tables tables;
	tables.emplace (&first, transaction::held_table{ first.shared_from_this (), std::move (first_lock) });
	tables.emplace (&second, transaction::held_table{ second.shared_from_this (), std::move (second_lock) });
	return write_transaction{ std::move (guard), std::move (tables), std::move (txn) };
}

wallet_handle const & wallet_table::handle_for (transaction const & transaction) const
{
	release_assert (transaction.holds (*this), "transaction does not hold the wallet");
	return handle;
}

bool wallet_table::close ()
{
	return open.exchange (false);
}

void wallet_table::wait_closed ()
{
	debug_assert (!open);
	// A transaction of this thread could be the one waited for, or could hold the writer that one is waiting for
	debug_assert (!nesting_guard::in_transaction ());

	// No transaction begins on a closed table, those that began before hold the lock until they end
	std::unique_lock lock{ mutex };
}

bool wallet_table::is_open () const
{
	return open;
}

void wallet_table::drop (write_transaction const & transaction)
{
	release_assert (!open, "wallet dropped while it is open");
	backend.wallet_drop (transaction, handle);
}
}
