#include <nano/lib/assert.hpp>
#include <nano/wallet/transaction.hpp>
#include <nano/wallet/wallet_table.hpp>
#include <nano/wallet/wallets_backend.hpp>

#include <utility>

namespace
{
thread_local bool thread_in_transaction{ false };
}

namespace nano::wallet
{
/*
 * nesting_guard
 */

nesting_guard::nesting_guard ()
{
	debug_assert (!thread_in_transaction);
	thread_in_transaction = true;
}

nesting_guard::nesting_guard (nesting_guard && other) noexcept :
	owns{ std::exchange (other.owns, false) }
{
}

nesting_guard::~nesting_guard ()
{
	if (owns)
	{
		release ();
	}
}

void nesting_guard::release ()
{
	debug_assert (owns);
	// A wallet's lock has to be let go by the thread that took it, so a transaction ends on the thread it was begun on
	debug_assert (thread_in_transaction);
	thread_in_transaction = false;
	owns = false;
}

bool nesting_guard::is_owned () const
{
	return owns;
}

bool nesting_guard::in_transaction ()
{
	return thread_in_transaction;
}

/*
 * transaction
 */

transaction::transaction (nesting_guard guard_a, held_tables tables_a) :
	guard{ std::move (guard_a) },
	tables{ std::move (tables_a) }
{
}

bool transaction::holds (wallet_table const & table) const
{
	return tables.contains (&table);
}

/*
 * read_transaction
 */

read_transaction::read_transaction (nesting_guard guard_a, held_tables tables_a, nano::store::read_transaction txn_a) :
	transaction{ std::move (guard_a), std::move (tables_a) },
	txn{ std::move (txn_a) }
{
}

read_transaction::operator nano::store::transaction const & () const
{
	return txn;
}

/*
 * write_transaction
 */

write_transaction::write_transaction (wallets_backend & backend) :
	transaction{ nesting_guard{}, {} },
	txn{ backend.tx_begin_write () }
{
}

write_transaction::write_transaction (nesting_guard guard_a, held_tables tables_a, nano::store::write_transaction txn_a) :
	transaction{ std::move (guard_a), std::move (tables_a) },
	txn{ std::move (txn_a) }
{
}

write_transaction::~write_transaction ()
{
	if (guard.is_owned ())
	{
		commit ();
	}
}

void write_transaction::commit ()
{
	release_assert (guard.is_owned (), "wallet transaction has ended");

	txn.commit ();

	// The tables created here are in the store for everyone now, apart from those that were dropped again
	for (auto const & [address, held] : tables)
	{
		if (!held.lock.owns_lock () && held.table->handle.valid ())
		{
			held.table->open = true;
		}
	}

	tables.clear ();
	guard.release ();
}

write_transaction::operator nano::store::transaction const & () const
{
	return txn;
}

write_transaction::operator nano::store::write_transaction const & () const
{
	return txn;
}

void write_transaction::add_created (std::shared_ptr<wallet_table> table)
{
	auto const address = table.get ();
	tables.emplace (address, held_table{ std::move (table), {} });
}
}
