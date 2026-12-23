#include <nano/lib/assert.hpp>
#include <nano/wallet/transaction.hpp>
#include <nano/wallet/wallet_table.hpp>
#include <nano/wallet/wallets_backend.hpp>

#include <utility>

namespace nano::wallet
{
/*
 * transaction
 */

transaction::transaction (held_tables tables_a) :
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

read_transaction::read_transaction (held_tables tables_a, nano::store::read_transaction txn_a) :
	transaction{ std::move (tables_a) },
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
	transaction{ {} },
	txn{ backend.tx_begin_write () }
{
}

write_transaction::write_transaction (held_tables tables_a, nano::store::write_transaction txn_a) :
	transaction{ std::move (tables_a) },
	txn{ std::move (txn_a) }
{
}

write_transaction::write_transaction (write_transaction && other) noexcept :
	transaction{ std::move (other) },
	txn{ std::move (other.txn) },
	active{ std::exchange (other.active, false) }
{
}

write_transaction::~write_transaction ()
{
	if (active)
	{
		commit ();
	}
}

void write_transaction::commit ()
{
	release_assert (active, "wallet transaction has ended");

	txn.commit ();

	// The pending tables are in the store for everyone now
	for (auto const & [address, held] : tables)
	{
		held.table->publish ();
	}

	tables.clear ();
	active = false;
}

write_transaction::operator nano::store::transaction const & () const
{
	return txn;
}

write_transaction::operator nano::store::write_transaction const & () const
{
	return txn;
}

void write_transaction::add_pending (std::shared_ptr<wallet_table> table)
{
	auto const address = table.get ();
	tables.emplace (address, held_table{ std::move (table), {} });
}
}
