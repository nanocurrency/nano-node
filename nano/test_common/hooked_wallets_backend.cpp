#include <nano/test_common/hooked_wallets_backend.hpp>

#include <optional>

namespace
{
// Read transaction of the wrapped backend that tells the hooked one when it is over
class hooked_read_transaction_impl final : public nano::store::read_transaction_impl
{
public:
	hooked_read_transaction_impl (nano::test::hooked_wallets_backend const &, nano::store::read_transaction inner);
	~hooked_read_transaction_impl () override;

	void * get_handle () const override;
	void const * issuer () const override;
	void reset () override;
	void renew () override;

private:
	nano::test::hooked_wallets_backend const & backend;
	std::optional<nano::store::read_transaction> inner;
};

// Write transaction of the wrapped backend that tells the hooked one when it is committed
class hooked_write_transaction_impl final : public nano::store::write_transaction_impl
{
public:
	hooked_write_transaction_impl (nano::test::hooked_wallets_backend const &, nano::store::write_transaction inner);
	~hooked_write_transaction_impl () override;

	void * get_handle () const override;
	void const * issuer () const override;
	void commit () override;
	void renew () override;
	bool contains (nano::store::table) const override;

private:
	nano::test::hooked_wallets_backend const & backend;
	nano::store::write_transaction inner;
	bool active{ true }; // Whether there is something to commit
};
}

/*
 * hooked_read_transaction_impl
 */

hooked_read_transaction_impl::hooked_read_transaction_impl (nano::test::hooked_wallets_backend const & backend_a, nano::store::read_transaction inner_a) :
	backend{ backend_a },
	inner{ std::move (inner_a) }
{
}

hooked_read_transaction_impl::~hooked_read_transaction_impl ()
{
	// The hook runs once the wrapped transaction is gone
	inner.reset ();

	if (backend.after_read_transaction)
	{
		backend.after_read_transaction ();
	}
}

void * hooked_read_transaction_impl::get_handle () const
{
	return inner->get_handle ();
}

void const * hooked_read_transaction_impl::issuer () const
{
	return inner->issuer ();
}

void hooked_read_transaction_impl::reset ()
{
	inner->reset ();
}

void hooked_read_transaction_impl::renew ()
{
	inner->renew ();
}

/*
 * hooked_write_transaction_impl
 */

hooked_write_transaction_impl::hooked_write_transaction_impl (nano::test::hooked_wallets_backend const & backend_a, nano::store::write_transaction inner_a) :
	backend{ backend_a },
	inner{ std::move (inner_a) }
{
}

hooked_write_transaction_impl::~hooked_write_transaction_impl ()
{
	commit ();
}

void * hooked_write_transaction_impl::get_handle () const
{
	return inner.get_handle ();
}

void const * hooked_write_transaction_impl::issuer () const
{
	return inner.issuer ();
}

void hooked_write_transaction_impl::commit ()
{
	if (active)
	{
		inner.commit ();
		active = false;

		if (backend.after_commit)
		{
			backend.after_commit ();
		}
	}
}

void hooked_write_transaction_impl::renew ()
{
	inner.renew ();
	active = true;
}

bool hooked_write_transaction_impl::contains (nano::store::table table) const
{
	return inner.contains (table);
}

/*
 * hooked_wallets_backend
 */

nano::test::hooked_wallets_backend::hooked_wallets_backend (nano::wallet::wallets_backend & inner_a) :
	inner{ inner_a }
{
}

void nano::test::hooked_wallets_backend::notify () const
{
	if (before_read)
	{
		before_read ();
	}
}

nano::store::read_transaction nano::test::hooked_wallets_backend::tx_begin_read () const
{
	nano::store::read_transaction transaction{ std::make_unique<hooked_read_transaction_impl> (*this, inner.tx_begin_read ()) };
	if (after_begin_read)
	{
		after_begin_read ();
	}
	return transaction;
}

nano::store::write_transaction nano::test::hooked_wallets_backend::tx_begin_write ()
{
	if (before_begin_write)
	{
		before_begin_write ();
	}
	return nano::store::write_transaction{ std::make_unique<hooked_write_transaction_impl> (*this, inner.tx_begin_write ()) };
}

nano::wallet::wallet_handle nano::test::hooked_wallets_backend::wallet_open (nano::store::write_transaction const & txn, std::string const & wallet_id_hex)
{
	if (before_open)
	{
		before_open ();
	}
	return inner.wallet_open (txn, wallet_id_hex);
}

nano::wallet::wallet_handle nano::test::hooked_wallets_backend::wallet_create (nano::store::write_transaction const & txn, std::string const & wallet_id_hex)
{
	if (before_open)
	{
		before_open ();
	}
	return inner.wallet_create (txn, wallet_id_hex);
}

void nano::test::hooked_wallets_backend::wallet_drop (nano::store::write_transaction const & txn, nano::wallet::wallet_handle & handle)
{
	inner.wallet_drop (txn, handle);
}

std::optional<nano::store::db_val> nano::test::hooked_wallets_backend::entry_get (nano::store::transaction const & txn, nano::wallet::wallet_handle const & handle, nano::store::db_val const & key) const
{
	notify ();
	return inner.entry_get (txn, handle, key);
}

void nano::test::hooked_wallets_backend::entry_put (nano::store::write_transaction const & txn, nano::wallet::wallet_handle const & handle, nano::store::db_val const & key, nano::store::db_val const & value)
{
	inner.entry_put (txn, handle, key, value);
}

bool nano::test::hooked_wallets_backend::entry_del (nano::store::write_transaction const & txn, nano::wallet::wallet_handle const & handle, nano::store::db_val const & key)
{
	return inner.entry_del (txn, handle, key);
}

bool nano::test::hooked_wallets_backend::entry_exists (nano::store::transaction const & txn, nano::wallet::wallet_handle const & handle, nano::store::db_val const & key) const
{
	notify ();
	return inner.entry_exists (txn, handle, key);
}

nano::store::iterator nano::test::hooked_wallets_backend::entries_begin (nano::store::transaction const & txn, nano::wallet::wallet_handle const & handle) const
{
	notify ();
	return inner.entries_begin (txn, handle);
}

nano::store::iterator nano::test::hooked_wallets_backend::entries_begin (nano::store::transaction const & txn, nano::wallet::wallet_handle const & handle, nano::store::db_val const & key) const
{
	notify ();
	return inner.entries_begin (txn, handle, key);
}

nano::store::iterator nano::test::hooked_wallets_backend::entries_end (nano::store::transaction const & txn, nano::wallet::wallet_handle const & handle) const
{
	notify ();
	return inner.entries_end (txn, handle);
}

uint64_t nano::test::hooked_wallets_backend::entry_count (nano::store::transaction const & txn, nano::wallet::wallet_handle const & handle) const
{
	notify ();
	return inner.entry_count (txn, handle);
}

nano::store::iterator nano::test::hooked_wallets_backend::index_begin (nano::store::transaction const & txn) const
{
	return inner.index_begin (txn);
}

nano::store::iterator nano::test::hooked_wallets_backend::index_begin (nano::store::transaction const & txn, nano::store::db_val const & key) const
{
	return inner.index_begin (txn, key);
}

nano::store::iterator nano::test::hooked_wallets_backend::index_end (nano::store::transaction const & txn) const
{
	return inner.index_end (txn);
}

std::optional<nano::store::db_val> nano::test::hooked_wallets_backend::send_action_id_get (nano::store::transaction const & txn, nano::store::db_val const & id) const
{
	return inner.send_action_id_get (txn, id);
}

bool nano::test::hooked_wallets_backend::send_action_id_put (nano::store::write_transaction const & txn, nano::store::db_val const & id, nano::store::db_val const & value)
{
	return inner.send_action_id_put (txn, id, value);
}

void nano::test::hooked_wallets_backend::send_action_ids_clear (nano::store::write_transaction const & txn)
{
	inner.send_action_ids_clear (txn);
}

std::filesystem::path nano::test::hooked_wallets_backend::database_path () const
{
	return inner.database_path ();
}

void nano::test::hooked_wallets_backend::backup (nano::logger & logger) const
{
	inner.backup (logger);
}
