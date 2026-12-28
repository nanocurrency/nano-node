#pragma once

#include <nano/store/transaction.hpp>
#include <nano/wallet/fwd.hpp>

#include <memory>
#include <shared_mutex>
#include <unordered_map>

namespace nano::wallet
{
/**
 * A store transaction together with the wallets it works on
 * It holds those wallets until it ends, and no wallet is destroyed while a transaction holds it
 * A thread can have several open, but not two writes, as the second would wait for the store's writer that the first one has
 * Nor two on the same wallet, as a thread cannot lock a std::shared_mutex twice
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
		std::shared_lock<std::shared_mutex> lock; // Empty for a pending table, which nobody else can use yet
	};
	// Held tables by their address
	using held_tables = std::unordered_map<wallet_table const *, held_table>;

protected:
	explicit transaction (held_tables);
	transaction (transaction &&) noexcept = default;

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

	read_transaction (held_tables, nano::store::read_transaction);

	nano::store::read_transaction txn;
};

// Writes to the wallets it was begun on, see wallet_table::tx_begin_write (), and to pending ones, see wallet_table::open () and wallet_table::create ()
class write_transaction final : public transaction
{
public:
	// Begins a transaction that holds no wallet, for opening wallets or for what the store keeps outside of them
	explicit write_transaction (wallets_backend &);
	write_transaction (write_transaction &&) noexcept;
	// Commits the transaction if that was not done before
	~write_transaction () override;

	// Writes the changes to the store and ends the transaction. Its wallets are let go, and pending ones are open to everyone from then on
	void commit ();

	operator nano::store::transaction const & () const override;
	// The same as a write transaction
	operator nano::store::write_transaction const & () const;

private:
	friend class wallet_table;

	write_transaction (held_tables, nano::store::write_transaction);

	// Holds a pending table, which the commit opens
	void add_pending (std::shared_ptr<wallet_table>);

	nano::store::write_transaction txn;
	bool active{ true }; // Until it is committed or moved from
};
}
