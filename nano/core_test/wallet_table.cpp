#include <nano/lib/files.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/utility.hpp>
#include <nano/secure/common.hpp>
#include <nano/store/db_val_templ.hpp>
#include <nano/store/iterator.hpp>
#include <nano/test_common/hooked_wallets_backend.hpp>
#include <nano/wallet/lmdb/wallets_backend_lmdb.hpp>
#include <nano/wallet/transaction.hpp>
#include <nano/wallet/wallet_table.hpp>
#include <nano/wallet/wallet_value.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <future>
#include <latch>
#include <memory>
#include <optional>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

namespace
{
nano::account const account{ 7 };

std::unique_ptr<nano::wallet::wallets_backend> make_backend ()
{
	return std::make_unique<nano::wallet::lmdb::wallets_backend_lmdb> (nano::unique_path () / "wallet.ldb");
}

// Table of a new wallet, open to transactions
std::shared_ptr<nano::wallet::wallet_table> make_table (nano::wallet::wallets_backend & backend)
{
	nano::wallet::write_transaction transaction{ backend };
	return nano::wallet::wallet_table::create (backend, transaction, nano::random_wallet_id ().to_string (), {});
}

// Tables of all the wallets in the store
std::size_t stored_tables (nano::wallet::wallets_backend & backend)
{
	auto transaction = backend.tx_begin_read ();
	std::size_t count = 0;
	for (auto it = backend.index_begin (transaction), end = backend.index_end (transaction); it != end; ++it)
	{
		if (nano::try_parse_wallet_id (nano::bytes_to_string (it->first)))
		{
			++count;
		}
	}
	return count;
}
}

/*
 * A new wallet's table can be used by the transaction that creates it, and by nobody else until that is committed.
 * From then on other transactions begin on it and find what the first one wrote
 */
TEST (wallet_table, create)
{
	auto backend = make_backend ();
	nano::wallet::write_transaction creating{ *backend };
	auto table = nano::wallet::wallet_table::create (*backend, creating, nano::random_wallet_id ().to_string (), {});

	// The creating transaction holds the wallet and writes to it
	ASSERT_TRUE (creating.holds (*table));
	backend->entry_put (creating, table->handle_for (creating), account, nano::wallet::wallet_value{ nano::raw_key{ 42 }, 0 });

	// Another thread that has got hold of the table is told that there is no such wallet
	ASSERT_FALSE (table->is_open ());
	auto early = std::async (std::launch::async, [table] () {
		return table->tx_begin_read ().error ();
	});
	ASSERT_EQ (nano::error_wallet::wallet_not_found, early.get ());

	// Once committed, the wallet is let go and open to everyone
	creating.commit ();
	ASSERT_FALSE (creating.holds (*table));
	ASSERT_TRUE (table->is_open ());

	// A read finds the entry
	{
		auto const reading = table->tx_begin_read ();
		ASSERT_TRUE (reading);
		ASSERT_TRUE (reading.value ().holds (*table));
		ASSERT_TRUE (backend->entry_exists (reading.value (), table->handle_for (reading.value ()), account));
	}

	// A write removes it, for the read that follows
	{
		auto writing = table->tx_begin_write ();
		ASSERT_TRUE (writing);
		ASSERT_TRUE (writing.value ().holds (*table));
		ASSERT_TRUE (backend->entry_del (writing.value (), table->handle_for (writing.value ()), account));
	}
	auto const reading = table->tx_begin_read ();
	ASSERT_TRUE (reading);
	ASSERT_FALSE (backend->entry_exists (reading.value (), table->handle_for (reading.value ()), account));
}

/*
 * One transaction can create several wallets, as when the node loads those in its store. It holds and writes each of them, and its commit opens them all
 */
TEST (wallet_table, create_many)
{
	auto backend = make_backend ();
	std::vector<std::shared_ptr<nano::wallet::wallet_table>> tables;
	auto const count = 10;
	{
		nano::wallet::write_transaction creating{ *backend };
		for (auto i = 0; i < count; ++i)
		{
			tables.push_back (nano::wallet::wallet_table::create (*backend, creating, nano::random_wallet_id ().to_string (), {}));
		}

		// Every one of them can be used, not only the last
		for (auto i = 0; i < count; ++i)
		{
			ASSERT_TRUE (creating.holds (*tables[i]));
			backend->entry_put (creating, tables[i]->handle_for (creating), account, nano::wallet::wallet_value{ nano::raw_key{ static_cast<uint64_t> (i) }, 0 });
		}
	}

	// Each is open and has its own entry
	ASSERT_EQ (count, stored_tables (*backend));
	for (auto i = 0; i < count; ++i)
	{
		auto const transaction = tables[i]->tx_begin_read ();
		ASSERT_TRUE (transaction);
		auto const stored = backend->entry_get (transaction.value (), tables[i]->handle_for (transaction.value ()), account);
		ASSERT_TRUE (stored);
		ASSERT_EQ (nano::raw_key{ static_cast<uint64_t> (i) }, nano::wallet::wallet_value{ stored.value () }.key);
	}
}

/*
 * A table that is in the store already is opened as it is, as when the node loads its wallets
 * It can be used by the transaction it is opened in, and by everyone else once that is committed
 */
TEST (wallet_table, open_existing)
{
	auto backend = make_backend ();

	// A wallet with an entry is in the store
	auto const id = nano::random_wallet_id ().to_string ();
	{
		nano::wallet::write_transaction creating{ *backend };
		auto const table = nano::wallet::wallet_table::create (*backend, creating, id, {});
		backend->entry_put (creating, table->handle_for (creating), account, nano::wallet::wallet_value{ nano::raw_key{ 42 }, 0 });
	}

	// Opened again, it has the entry for the transaction, and no other transaction begins on it yet
	nano::wallet::write_transaction opening{ *backend };
	auto const table = nano::wallet::wallet_table::open (*backend, opening, id);
	ASSERT_TRUE (backend->entry_exists (opening, table->handle_for (opening), account));
	ASSERT_FALSE (table->is_open ());

	// Once that is committed, others begin on it
	opening.commit ();
	auto const reading = table->tx_begin_read ();
	ASSERT_TRUE (reading);
	ASSERT_TRUE (backend->entry_exists (reading.value (), table->handle_for (reading.value ()), account));
	ASSERT_EQ (1, stored_tables (*backend));
}

/*
 * A table that is dropped by the transaction that created it, as when creating its wallet fails, never opens and is not in the store afterwards
 */
TEST (wallet_table, drop_created)
{
	auto backend = make_backend ();
	std::shared_ptr<nano::wallet::wallet_table> table;
	{
		nano::wallet::write_transaction creating{ *backend };
		table = nano::wallet::wallet_table::create (*backend, creating, nano::random_wallet_id ().to_string (), {});
		table->drop (creating);
	}

	// Nothing begins on it, and nothing is left of it
	ASSERT_FALSE (table->is_open ());
	ASSERT_EQ (nano::error_wallet::wallet_not_found, table->tx_begin_read ().error ());
	ASSERT_EQ (0, stored_tables (*backend));
}

/*
 * A closed table refuses every kind of transaction, for good. It is still in the store until it is dropped, and only one caller gets to close it
 */
TEST (wallet_table, close)
{
	auto backend = make_backend ();
	auto table = make_table (*backend);
	auto other = make_table (*backend);
	ASSERT_EQ (2, stored_tables (*backend));

	// The first call closes the table, a later one finds it closed
	ASSERT_TRUE (table->close ());
	ASSERT_FALSE (table->is_open ());
	ASSERT_FALSE (table->close ());
	table->wait_closed ();

	// No transaction begins on it, whether it is asked for alone or together with a wallet that is open
	ASSERT_EQ (nano::error_wallet::wallet_not_found, table->tx_begin_read ().error ());
	ASSERT_EQ (nano::error_wallet::wallet_not_found, table->tx_begin_write ().error ());
	ASSERT_EQ (nano::error_wallet::wallet_not_found, nano::wallet::wallet_table::tx_begin_write (*table, *other).error ());
	ASSERT_EQ (nano::error_wallet::wallet_not_found, nano::wallet::wallet_table::tx_begin_write (*other, *table).error ());

	// Dropping it takes it out of the store
	ASSERT_EQ (2, stored_tables (*backend));
	{
		nano::wallet::write_transaction dropping{ *backend };
		table->drop (dropping);
	}
	ASSERT_EQ (1, stored_tables (*backend));

	// The refused transactions have let go of the other wallet, or waiting for it would not end
	ASSERT_TRUE (other->is_open ());
	ASSERT_TRUE (other->close ());
	other->wait_closed ();
}

/*
 * Waiting for a closed table takes until each transaction that was open on it has ended: a read, a write, and either of them on two wallets, whichever of the two the table belongs to.
 * The transaction ends by going out of scope or by its commit
 */
TEST (wallet_table, wait_closed)
{
	auto backend = make_backend ();

	// Closes the table while the transaction is open, ends that, and expects the waiting to have lasted until then
	auto const expect_waits = [] (auto const & table, auto & transaction, auto const & end) {
		ASSERT_TRUE (transaction.has_value ());
		ASSERT_TRUE (table->close ());
		auto closed = std::async (std::launch::async, [table] () {
			table->wait_closed ();
		});

		// It is still waiting after a time in which it would otherwise be long done
		ASSERT_EQ (std::future_status::timeout, closed.wait_for (100ms));

		// The end of the transaction lets it through
		end ();
		closed.get ();
	};

	// A read that goes out of scope
	{
		auto table = make_table (*backend);
		std::optional<nano::wallet::read_transaction> transaction{ table->tx_begin_read ().value () };
		expect_waits (table, transaction, [&] () { transaction.reset (); });
	}

	// A write that goes out of scope
	{
		auto table = make_table (*backend);
		std::optional<nano::wallet::write_transaction> transaction{ table->tx_begin_write ().value () };
		expect_waits (table, transaction, [&] () { transaction.reset (); });
	}

	// A write that is committed and stays in scope
	{
		auto table = make_table (*backend);
		std::optional<nano::wallet::write_transaction> transaction{ table->tx_begin_write ().value () };
		expect_waits (table, transaction, [&] () { transaction.value ().commit (); });
	}

	// A write on two wallets, of which the first and then the second is closed
	for (auto const close_first : { true, false })
	{
		auto first = make_table (*backend);
		auto second = make_table (*backend);
		std::optional<nano::wallet::write_transaction> transaction{ nano::wallet::wallet_table::tx_begin_write (*first, *second).value () };
		expect_waits (close_first ? first : second, transaction, [&] () { transaction.reset (); });
	}

	// A read on two wallets, of which the first and then the second is closed
	for (auto const close_first : { true, false })
	{
		auto first = make_table (*backend);
		auto second = make_table (*backend);
		std::optional<nano::wallet::read_transaction> transaction{ nano::wallet::wallet_table::tx_begin_read (*backend, { first, second }) };
		expect_waits (close_first ? first : second, transaction, [&] () { transaction.reset (); });
	}
}

/*
 * One write transaction holds both wallets it was begun on and no other. Both can be the same wallet, which it then holds just the same
 */
TEST (wallet_table, begin_two)
{
	auto backend = make_backend ();
	auto first = make_table (*backend);
	auto second = make_table (*backend);
	auto unrelated = make_table (*backend);

	// Writes to both wallets
	{
		auto transaction = nano::wallet::wallet_table::tx_begin_write (*first, *second);
		ASSERT_TRUE (transaction);
		ASSERT_TRUE (transaction.value ().holds (*first));
		ASSERT_TRUE (transaction.value ().holds (*second));
		ASSERT_FALSE (transaction.value ().holds (*unrelated));
		backend->entry_put (transaction.value (), first->handle_for (transaction.value ()), account, nano::wallet::wallet_value{ nano::raw_key{ 1 }, 0 });
		backend->entry_put (transaction.value (), second->handle_for (transaction.value ()), account, nano::wallet::wallet_value{ nano::raw_key{ 2 }, 0 });
	}

	// Each wallet got its own entry
	for (auto const & [table, expected] : { std::pair{ first, uint64_t{ 1 } }, std::pair{ second, uint64_t{ 2 } } })
	{
		auto const transaction = table->tx_begin_read ();
		ASSERT_TRUE (transaction);
		auto const stored = backend->entry_get (transaction.value (), table->handle_for (transaction.value ()), account);
		ASSERT_TRUE (stored);
		ASSERT_EQ (nano::raw_key{ expected }, nano::wallet::wallet_value{ stored.value () }.key);
	}

	// The same wallet on both sides, which is let go like any other
	{
		auto transaction = nano::wallet::wallet_table::tx_begin_write (*first, *first);
		ASSERT_TRUE (transaction);
		ASSERT_TRUE (transaction.value ().holds (*first));
	}
	ASSERT_TRUE (first->close ());
	first->wait_closed ();
}

/*
 * One read transaction holds every wallet it was begun on that is open, and reads each of them
 * It holds a wallet once that it is given twice, leaves out one that is closed and one that is still being created, and holds none that it was not begun on
 */
TEST (wallet_table, begin_many)
{
	auto backend = make_backend ();

	// Open wallets with an entry each
	std::vector<std::shared_ptr<nano::wallet::wallet_table>> open;
	for (auto i = 0; i < 5; ++i)
	{
		open.push_back (make_table (*backend));
	}
	auto const key_of = [&open] (auto const & table) {
		return nano::raw_key{ static_cast<uint64_t> (std::ranges::find (open, table) - open.begin () + 1) };
	};
	for (auto const & table : open)
	{
		auto transaction = table->tx_begin_write ();
		ASSERT_TRUE (transaction);
		backend->entry_put (transaction.value (), table->handle_for (transaction.value ()), account, nano::wallet::wallet_value{ key_of (table), 0 });
	}

	// One that is closed, one whose creation this thread has yet to commit, and one the transaction is not begun on
	auto closed = make_table (*backend);
	ASSERT_TRUE (closed->close ());
	auto unrelated = make_table (*backend);
	nano::wallet::write_transaction creating{ *backend };
	auto created = nano::wallet::wallet_table::create (*backend, creating, nano::random_wallet_id ().to_string (), {});

	// The first of the open ones is given twice
	auto given = open;
	given.push_back (open.front ());
	given.push_back (closed);
	given.push_back (created);
	auto reading = std::async (std::launch::async, [&] () {
		auto const transaction = nano::wallet::wallet_table::tx_begin_read (*backend, given);

		// The open wallets are held and read
		for (auto const & table : open)
		{
			EXPECT_TRUE (transaction.holds (*table));
			auto const stored = backend->entry_get (transaction, table->handle_for (transaction), account);
			EXPECT_TRUE (stored);
			EXPECT_EQ (key_of (table), nano::wallet::wallet_value{ stored.value () }.key);
		}

		// The others are not held
		EXPECT_FALSE (transaction.holds (*closed));
		EXPECT_FALSE (transaction.holds (*created));
		EXPECT_FALSE (transaction.holds (*unrelated));
	});
	reading.get ();
}

/*
 * A read transaction on several wallets leaves out one whose creation is committed while the transaction begins, as it might not see that wallet's table
 * Here the commit comes right after the transaction's view of the store is fixed, which is too late for it to find the table
 */
TEST (wallet_table, begin_many_during_create)
{
	// The first read transaction that is begun waits, with its view of the store fixed, until the new wallet is there
	auto inner = make_backend ();
	auto backend = std::make_unique<nano::test::hooked_wallets_backend> (*inner);
	auto table = make_table (*backend);
	std::promise<void> begun;
	std::promise<void> created;
	backend->after_begin_read = [&] () {
		begun.set_value ();
		created.get_future ().wait ();
	};

	// Begin on a wallet that is open and on one that is being created
	nano::wallet::write_transaction creating{ *backend };
	auto created_table = nano::wallet::wallet_table::create (*backend, creating, nano::random_wallet_id ().to_string (), {});
	auto reading = std::async (std::launch::async, [&] () {
		auto const transaction = nano::wallet::wallet_table::tx_begin_read (*backend, { table, created_table });
		EXPECT_TRUE (transaction.holds (*table));
		EXPECT_FALSE (transaction.holds (*created_table));
	});
	begun.get_future ().wait ();
	creating.commit ();
	created.set_value ();
	reading.get ();

	// The next one holds both
	backend->after_begin_read = nullptr;
	auto const transaction = nano::wallet::wallet_table::tx_begin_read (*backend, { table, created_table });
	ASSERT_TRUE (transaction.holds (*table));
	ASSERT_TRUE (transaction.holds (*created_table));
}

/*
 * A read transaction can be begun on no wallets at all, it then holds none
 */
TEST (wallet_table, begin_none)
{
	auto backend = make_backend ();
	auto table = make_table (*backend);
	auto const transaction = nano::wallet::wallet_table::tx_begin_read (*backend, {});
	ASSERT_FALSE (transaction.holds (*table));
}

/*
 * A closed table refuses transactions at once also while it is still waited for, however long the last transaction on it lasts
 * One on two wallets does not keep the other wallet either, and a read on several goes ahead with the rest of them
 */
TEST (wallet_table, refused_while_waited_for)
{
	auto backend = make_backend ();
	auto table = make_table (*backend);
	auto other = make_table (*backend);

	// The table is closed and waited for while a read is open on it
	std::optional<nano::wallet::read_transaction> reading{ table->tx_begin_read ().value () };
	ASSERT_TRUE (table->close ());
	auto closed = std::async (std::launch::async, [table] () {
		table->wait_closed ();
	});
	std::this_thread::sleep_for (50ms);

	// Every kind of transaction on it is refused, and the other wallet can be closed and waited for
	auto refused = std::async (std::launch::async, [&backend, table, other] () {
		EXPECT_EQ (nano::error_wallet::wallet_not_found, table->tx_begin_read ().error ());
		EXPECT_EQ (nano::error_wallet::wallet_not_found, table->tx_begin_write ().error ());
		EXPECT_EQ (nano::error_wallet::wallet_not_found, nano::wallet::wallet_table::tx_begin_write (*table, *other).error ());
		EXPECT_EQ (nano::error_wallet::wallet_not_found, nano::wallet::wallet_table::tx_begin_write (*other, *table).error ());
		{
			auto const transaction = nano::wallet::wallet_table::tx_begin_read (*backend, { table, other });
			EXPECT_FALSE (transaction.holds (*table));
			EXPECT_TRUE (transaction.holds (*other));
		}
		EXPECT_TRUE (other->close ());
		other->wait_closed ();
	});
	EXPECT_EQ (std::future_status::ready, refused.wait_for (5s));

	// All of that while the read was still there
	EXPECT_EQ (std::future_status::timeout, closed.wait_for (0ms));
	reading.reset ();
	closed.get ();
	refused.get ();
}

/*
 * A write that waits for the store's writer is refused when its wallet is closed during the wait, also when it is one of two. One that comes after the close does not wait at all
 * The wallet can be gone from the store by the time the writer is free, as when that was a reload that found it removed
 */
TEST (wallet_table, close_during_write_wait)
{
	// A backend that counts the writes that get as far as waiting for the writer
	auto store = make_backend ();
	nano::test::hooked_wallets_backend backend{ *store };
	auto table = make_table (backend);
	auto other = make_table (backend);
	auto closed_later = make_table (backend);
	std::latch waiting{ 3 };
	backend.before_begin_write = [&waiting] () { waiting.count_down (); };

	// A write on one wallet and two on a pair of them, named in either order, wait for the writer
	std::optional<nano::store::write_transaction> writer{ store->tx_begin_write () };
	auto single = std::async (std::launch::async, [table] () {
		return table->tx_begin_write ().error ();
	});
	auto first_of_two = std::async (std::launch::async, [other, closed_later] () {
		return nano::wallet::wallet_table::tx_begin_write (*closed_later, *other).error ();
	});
	auto second_of_two = std::async (std::launch::async, [other, closed_later] () {
		return nano::wallet::wallet_table::tx_begin_write (*other, *closed_later).error ();
	});
	waiting.wait ();

	// Their wallets are closed before the writer is free, and a write that comes only now is refused without waiting for it
	ASSERT_TRUE (table->close ());
	ASSERT_TRUE (closed_later->close ());
	auto late = std::async (std::launch::async, [table] () {
		return table->tx_begin_write ().error ();
	});
	EXPECT_EQ (std::future_status::ready, late.wait_for (5s));

	// The others are refused once they get the writer
	writer.reset ();
	EXPECT_EQ (nano::error_wallet::wallet_not_found, late.get ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, single.get ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, first_of_two.get ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, second_of_two.get ());
}

/*
 * A table that is closed right after the store has committed its creation stays closed, the end of the commit does not open it
 * A reload closes it like that when another process has removed the wallet again by then
 */
TEST (wallet_table, close_during_commit)
{
	auto store = make_backend ();
	nano::test::hooked_wallets_backend backend{ *store };
	std::shared_ptr<nano::wallet::wallet_table> table;

	// Closed between the commit in the store and the end of the transaction, the table was not open yet
	backend.after_commit = [&table] () { EXPECT_FALSE (table->close ()); };
	nano::wallet::write_transaction creating{ backend };
	table = nano::wallet::wallet_table::create (backend, creating, nano::random_wallet_id ().to_string (), {});
	creating.commit ();
	backend.after_commit = nullptr;

	// No transaction begins on it
	ASSERT_FALSE (table->is_open ());
	ASSERT_EQ (nano::error_wallet::wallet_not_found, table->tx_begin_read ().error ());
	ASSERT_EQ (nano::error_wallet::wallet_not_found, table->tx_begin_write ().error ());
}

/*
 * A wallet that is closed while a read is being begun on it is not read, and a read of several wallets leaves it out
 * The store may not have the wallet any more by then, as when it was closed by a reload that found it removed
 */
TEST (wallet_table, close_during_read_begin)
{
	// Wallets on a backend that runs a hook once a read transaction has been begun
	auto store = make_backend ();
	nano::test::hooked_wallets_backend backend{ *store };
	auto single = make_table (backend);
	auto one_of_two = make_table (backend);
	auto other = make_table (backend);

	// A read of one wallet that is closed at that moment is refused, and lets go of the wallet or waiting for it would not end
	backend.after_begin_read = [&single] () { EXPECT_TRUE (single->close ()); };
	ASSERT_EQ (nano::error_wallet::wallet_not_found, single->tx_begin_read ().error ());
	single->wait_closed ();

	// A read of two wallets leaves out the one that is closed
	backend.after_begin_read = [&one_of_two] () { EXPECT_TRUE (one_of_two->close ()); };
	auto const transaction = nano::wallet::wallet_table::tx_begin_read (backend, { one_of_two, other });
	ASSERT_FALSE (transaction.holds (*one_of_two));
	ASSERT_TRUE (transaction.holds (*other));
}

/*
 * A transaction keeps the table it holds, also when whoever owned the table lets go of it first
 */
TEST (wallet_table, transaction_outlives_owner)
{
	auto backend = make_backend ();
	auto table = make_table (*backend);
	std::weak_ptr<nano::wallet::wallet_table> const observed = table;

	// A transaction begun on the table
	{
		auto const transaction = table->tx_begin_read ();
		ASSERT_TRUE (transaction);
		table.reset ();
		ASSERT_FALSE (observed.expired ());
	}
	ASSERT_TRUE (observed.expired ());

	// The transaction that created it
	{
		nano::wallet::write_transaction transaction{ *backend };
		auto created = nano::wallet::wallet_table::create (*backend, transaction, nano::random_wallet_id ().to_string (), {});
		created.reset ();
	}
	ASSERT_EQ (2, stored_tables (*backend));
}

/*
 * Only a transaction that holds a wallet gets at its table: one begun on another wallet is stopped
 */
TEST (wallet_table_DeathTest, handle_for_other_wallet)
{
	auto backend = make_backend ();
	auto table = make_table (*backend);
	auto other = make_table (*backend);
	auto const transaction = other->tx_begin_read ();
	ASSERT_TRUE (transaction);
	ASSERT_DEATH_IF_SUPPORTED (table->handle_for (transaction.value ()), "transaction does not hold the wallet");
}

/*
 * A table that transactions can still begin on is not dropped, not even by a transaction that holds its wallet
 */
TEST (wallet_table_DeathTest, drop_open)
{
	auto backend = make_backend ();
	auto table = make_table (*backend);
	auto transaction = table->tx_begin_write ();
	ASSERT_TRUE (transaction);
	ASSERT_DEATH_IF_SUPPORTED (table->drop (transaction.value ()), "wallet dropped while it is open");
}

/*
 * One transaction cannot span two stores
 */
TEST (wallet_table_DeathTest, begin_two_stores)
{
	auto backend1 = make_backend ();
	auto backend2 = make_backend ();
	auto table1 = make_table (*backend1);
	auto table2 = make_table (*backend2);
	ASSERT_DEATH_IF_SUPPORTED (std::ignore = nano::wallet::wallet_table::tx_begin_write (*table1, *table2), "wallets of different stores");
	ASSERT_DEATH_IF_SUPPORTED (std::ignore = nano::wallet::wallet_table::tx_begin_read (*backend1, { table1, table2 }), "wallets of different stores");
}

/*
 * A transaction is over once it is committed, committing it again is stopped
 */
TEST (wallet_table_DeathTest, commit_twice)
{
	auto backend = make_backend ();
	auto table = make_table (*backend);
	auto transaction = table->tx_begin_write ();
	ASSERT_TRUE (transaction);
	transaction.value ().commit ();
	ASSERT_DEATH_IF_SUPPORTED (transaction.value ().commit (), "wallet transaction has ended");
}

/*
 * A table is created with its entries in it: the creating transaction finds them, and so does a later one once that is committed
 */
TEST (wallet_table, create_with_entries)
{
	auto backend = make_backend ();
	std::deque<nano::wallet::wallet_entry> const entries{
		{ nano::account{ 7 }, nano::wallet::wallet_value{ nano::raw_key{ 42 }, 1 } },
		{ nano::account{ 8 }, nano::wallet::wallet_value{ nano::raw_key{ 43 }, 2 } },
	};

	// The creating transaction reads each of them back
	nano::wallet::write_transaction creating{ *backend };
	auto const table = nano::wallet::wallet_table::create (*backend, creating, nano::random_wallet_id ().to_string (), entries);
	ASSERT_EQ (entries.size (), backend->entry_count (creating, table->handle_for (creating)));
	for (auto const & [key, value] : entries)
	{
		auto const stored = backend->entry_get (creating, table->handle_for (creating), key);
		ASSERT_TRUE (stored);
		ASSERT_EQ (value.key, nano::wallet::wallet_value{ stored.value () }.key);
		ASSERT_EQ (value.work, nano::wallet::wallet_value{ stored.value () }.work);
	}

	// A later transaction finds as many
	creating.commit ();
	auto const reading = table->tx_begin_read ();
	ASSERT_TRUE (reading);
	ASSERT_EQ (entries.size (), backend->entry_count (reading.value (), table->handle_for (reading.value ())));
}

/*
 * A table that the store holds is not created again: that is refused with the reason, and the stored table keeps the entry it was made with
 */
TEST (wallet_table, create_stored)
{
	auto backend = make_backend ();
	auto const id = nano::random_wallet_id ().to_string ();

	// A wallet with an entry is in the store
	std::shared_ptr<nano::wallet::wallet_table> stored;
	{
		nano::wallet::write_transaction creating{ *backend };
		stored = nano::wallet::wallet_table::create (*backend, creating, id, { { account, nano::wallet::wallet_value{ nano::raw_key{ 42 }, 0 } } });
	}

	// Creating it again with another entry is refused
	{
		nano::wallet::write_transaction creating{ *backend };
		try
		{
			nano::wallet::wallet_table::create (*backend, creating, id, { { account, nano::wallet::wallet_value{ nano::raw_key{ 43 }, 0 } } });
			FAIL () << "a stored table was created again";
		}
		catch (std::system_error const & error)
		{
			ASSERT_EQ (nano::error_wallet::wallet_already_exists, error.code ());
		}
	}

	// The stored one is the only table and holds its first entry
	ASSERT_EQ (1, stored_tables (*backend));
	auto const reading = stored->tx_begin_read ();
	ASSERT_TRUE (reading);
	auto const value = backend->entry_get (reading.value (), stored->handle_for (reading.value ()), account);
	ASSERT_TRUE (value);
	ASSERT_EQ (nano::raw_key{ 42 }, nano::wallet::wallet_value{ value.value () }.key);
}

/*
 * Opening a table that the store does not hold is refused with the reason, and the store holds none afterwards
 */
TEST (wallet_table, open_missing)
{
	auto backend = make_backend ();

	// The table is not opened
	{
		nano::wallet::write_transaction opening{ *backend };
		try
		{
			nano::wallet::wallet_table::open (*backend, opening, nano::random_wallet_id ().to_string ());
			FAIL () << "a table that is not stored was opened";
		}
		catch (std::system_error const & error)
		{
			ASSERT_EQ (nano::error_wallet::wallet_not_found, error.code ());
		}
	}

	// Nor was one made
	ASSERT_EQ (0, stored_tables (*backend));
}
