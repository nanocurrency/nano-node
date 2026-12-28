#pragma once

#include <nano/store/tables.hpp>

#include <chrono>
#include <memory>

namespace nano::store
{
class transaction_impl
{
public:
	transaction_impl ();
	virtual ~transaction_impl () = default;

	// The database engine's own transaction, of a type that only the store it was begun on knows
	virtual void * get_handle () const = 0;
	// Address of the store the transaction was begun on, a store refuses the transactions of any other
	virtual void const * issuer () const = 0;
};

class read_transaction_impl : public transaction_impl
{
public:
	virtual void reset () = 0;
	virtual void renew () = 0;
};

class write_transaction_impl : public transaction_impl
{
public:
	virtual void commit () = 0;
	virtual void renew () = 0;
	virtual bool contains (nano::store::table) const = 0;
};

class transaction
{
public:
	using epoch_t = size_t;

public:
	virtual ~transaction () = default;

	// The database engine's own transaction, of a type that only the store it was begun on knows
	virtual void * get_handle () const = 0;
	// Address of the store the transaction was begun on, a store refuses the transactions of any other
	virtual void const * issuer () const = 0;
	// Ends the transaction and begins a new one on the store as it is by then
	virtual void refresh () = 0;

	epoch_t epoch () const;
	std::chrono::steady_clock::time_point timestamp () const;

protected:
	epoch_t current_epoch{ 0 };
	std::chrono::steady_clock::time_point start{};
};

/**
 * RAII wrapper of a read MDB_txn where the constructor starts the transaction
 * and the destructor aborts it.
 */
class read_transaction final : public transaction
{
public:
	explicit read_transaction (std::unique_ptr<read_transaction_impl> read_transaction_impl);

	void * get_handle () const override;
	void const * issuer () const override;

	void reset ();
	void renew ();
	void refresh () override;
	bool refresh_if_needed (std::chrono::milliseconds max_age = std::chrono::milliseconds{ 500 });

private:
	std::unique_ptr<read_transaction_impl> impl;
};

/**
 * RAII wrapper of a read-write MDB_txn where the constructor starts the transaction
 * and the destructor commits it.
 */
class write_transaction final : public transaction
{
public:
	explicit write_transaction (std::unique_ptr<write_transaction_impl> write_transaction_impl);

	void * get_handle () const override;
	void const * issuer () const override;

	void commit ();
	void renew ();
	void refresh () override;
	void refresh_if_needed (std::chrono::milliseconds max_age = std::chrono::milliseconds{ 500 });
	bool contains (nano::store::table) const;

private:
	std::unique_ptr<write_transaction_impl> impl;
};
}
