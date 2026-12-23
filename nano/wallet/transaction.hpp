#pragma once

#include <nano/store/transaction.hpp>
#include <nano/wallet/fwd.hpp>

#include <memory>
#include <shared_mutex>
#include <unordered_map>

namespace nano::wallet
{
/**
 * Marks a thread as having a wallet transaction open for as long as the guard lasts
 * A thread has at most one, which debug builds check: it cannot take the lock of a wallet twice, and a second write would wait for the store's writer that the first one has
 */
class nesting_guard final
{
public:
	nesting_guard ();
	~nesting_guard ();

	nesting_guard (nesting_guard const &) = delete;
	nesting_guard & operator= (nesting_guard const &) = delete;
	nesting_guard (nesting_guard &&) noexcept;

	void release ();
	bool is_owned () const;

	// Whether the calling thread has a wallet transaction open
	static bool in_transaction ();

private:
	bool owns{ true };
};

/**
 * A store transaction together with the wallets it works on
 * It holds those wallets until it ends, and no wallet is destroyed while a transaction holds it
 */
class transaction
{
public:
	virtual ~transaction () = default;

	transaction (transaction const &) = delete;
	transaction & operator= (transaction const &) = delete;

	// Whether the transaction holds the wallet the table belongs to
	bool holds (wallet_table const &) const;

	// The store transaction itself, for the backend
	virtual operator nano::store::transaction const & () const = 0;

protected:
	friend class wallet_table;

	// A wallet the transaction holds
	struct held_table
	{
		std::shared_ptr<wallet_table> table;
		std::shared_lock<std::shared_mutex> lock; // Empty for a table the transaction created, which nobody else can use yet
	};
	// Held tables by their address
	using held_tables = std::unordered_map<wallet_table const *, held_table>;

protected:
	transaction (nesting_guard, held_tables);
	transaction (transaction &&) noexcept = default;

	nesting_guard guard;
	held_tables tables;
};

// Reads the wallets it was begun on, see wallet_table::tx_begin_read ()
class read_transaction final : public transaction
{
public:
	read_transaction (read_transaction &&) noexcept = default;

	operator nano::store::transaction const & () const override;

private:
	friend class wallet_table;

	read_transaction (nesting_guard, held_tables, nano::store::read_transaction);

	nano::store::read_transaction txn;
};

// Writes to the wallets it was begun on, see wallet_table::tx_begin_write (), and to those it creates
class write_transaction final : public transaction
{
public:
	// Begins a transaction that holds no wallet, for creating wallets or for what the store keeps outside of them
	explicit write_transaction (wallets_backend &);
	write_transaction (write_transaction &&) noexcept = default;
	// Commits the transaction if that was not done before
	~write_transaction () override;

	// Writes the changes to the store and ends the transaction, its wallets are let go and those it created open to others
	void commit ();

	operator nano::store::transaction const & () const override;
	// The same as a write transaction
	operator nano::store::write_transaction const & () const;

private:
	friend class wallet_table;

	write_transaction (nesting_guard, held_tables, nano::store::write_transaction);

	// Holds a table that was created in this transaction
	void add_created (std::shared_ptr<wallet_table>);

	nano::store::write_transaction txn;
};
}
