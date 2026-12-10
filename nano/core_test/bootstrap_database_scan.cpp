#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/node/bootstrap/bootstrap_config.hpp>
#include <nano/node/bootstrap/database_scan_index.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/test_common/ledger_context.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

namespace
{
// Sends from genesis to `destination`, whose pending entry then makes the scan offer it as an account of its own
void fund (nano::test::ledger_context & ctx, nano::account const & destination)
{
	auto & ledger = ctx.ledger ();
	auto transaction = ledger.tx_begin_write ();

	auto const previous = ledger.any.account_head (transaction, nano::dev::genesis_key.pub);
	auto const balance = ledger.any.account_balance (transaction, nano::dev::genesis_key.pub).value ().number ();

	nano::block_builder builder;
	auto send = builder.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (previous)
				.representative (nano::dev::genesis_key.pub)
				.balance (balance - 1)
				.link (destination)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*ctx.pool ().generate (previous))
				.build ();

	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
}

// Opens the account of `key` by receiving `send`, which funded it, so the account joins the account table
void open (nano::test::ledger_context & ctx, nano::keypair const & key, nano::block_hash const & send)
{
	auto & ledger = ctx.ledger ();

	nano::block_builder builder;
	auto open = builder.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (1)
				.link (send)
				.sign (key.prv, key.pub)
				.work (*ctx.pool ().generate (key.pub))
				.build ();

	ASSERT_EQ (nano::block_status::progress, ledger.process (ledger.tx_begin_write (), open));
}
}

/*
 * An account in both the account and the pending table gets one query per batch, so it takes one request slot.
 * The funded account sorts after the genesis account, so a second genesis query would come before it.
 */
TEST (bootstrap_database_scan, next_one_query_per_account)
{
	auto ctx = nano::test::ledger_empty ();

	// A send to itself puts the genesis account in the pending table as well
	nano::account const funded{ "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF" };
	fund (ctx, nano::dev::genesis_key.pub);
	fund (ctx, funded);

	nano::bootstrap::database_scan_config const config;
	nano::bootstrap::database_scan_index scan{ config, ctx.ledger () };

	auto const accept_all = [] (nano::account const &) { return true; };

	// The batch reads the genesis account from both tables, and queues it once
	auto query1 = scan.next (accept_all);
	ASSERT_TRUE (query1.has_value ());
	ASSERT_EQ (nano::dev::genesis_key.pub, query1.value ().account);

	// The funded account follows directly
	auto query2 = scan.next (accept_all);
	ASSERT_TRUE (query2.has_value ());
	ASSERT_EQ (funded, query2.value ().account);

	// The batch is used up, so the next call starts a new pass, again with one genesis query
	auto query3 = scan.next (accept_all);
	ASSERT_TRUE (query3.has_value ());
	ASSERT_EQ (nano::dev::genesis_key.pub, query3.value ().account);

	auto query4 = scan.next (accept_all);
	ASSERT_TRUE (query4.has_value ());
	ASSERT_EQ (funded, query4.value ().account);
}

/*
 * A rejected query moves behind the rest of the queue, so later calls reach the queries behind it without checking it again.
 * Once accepted, the moved query is returned after the queries that were behind it, before the scan reads the ledger again.
 */
TEST (bootstrap_database_scan, next_rotates_rejected)
{
	auto ctx = nano::test::ledger_empty ();

	// One batch holds the genesis account, then the two funded accounts in key order
	nano::account const first{ 1 };
	nano::account const second{ 2 };
	fund (ctx, first);
	fund (ctx, second);

	nano::bootstrap::database_scan_config const config;
	nano::bootstrap::database_scan_index scan{ config, ctx.ledger () };

	// Counts the queries each call checks
	size_t checked = 0;
	auto const accept_all = [&checked] (nano::account const &) {
		++checked;
		return true;
	};
	auto const reject_genesis = [&checked] (nano::account const & account) {
		++checked;
		return account != nano::dev::genesis_key.pub;
	};

	// The genesis account heads the batch, is rejected and moves to the back, the account behind it is returned
	auto query1 = scan.next (reject_genesis);
	ASSERT_TRUE (query1.has_value ());
	ASSERT_EQ (first, query1.value ().account);
	ASSERT_EQ (2, checked);

	// Now accepted, the genesis account waits behind the query that was behind it, which is returned without checking genesis again
	checked = 0;
	auto query2 = scan.next (accept_all);
	ASSERT_TRUE (query2.has_value ());
	ASSERT_EQ (second, query2.value ().account);
	ASSERT_EQ (1, checked);

	// The kept genesis query comes next
	auto query3 = scan.next (accept_all);
	ASSERT_TRUE (query3.has_value ());
	ASSERT_EQ (nano::dev::genesis_key.pub, query3.value ().account);

	// The batch is used up, so the next call starts a new pass, which offers the genesis account first
	auto query4 = scan.next (accept_all);
	ASSERT_TRUE (query4.has_value ());
	ASSERT_EQ (nano::dev::genesis_key.pub, query4.value ().account);

	// The rest of the new pass follows, so the genesis query above was not the new pass taking over a dropped one
	auto query5 = scan.next (accept_all);
	ASSERT_TRUE (query5.has_value ());
	ASSERT_EQ (first, query5.value ().account);
}

/*
 * When nothing queued is eligible, the scan reads the ledger again instead of waiting for the rejected queries.
 * Accounts new to the queue are offered ahead of the rejected one, which is not queued twice but takes the cursor of the newer read.
 */
TEST (bootstrap_database_scan, next_reads_past_rejected)
{
	auto ctx = nano::test::ledger_empty ();
	nano::bootstrap::database_scan_config const config;
	nano::bootstrap::database_scan_index scan{ config, ctx.ledger () };

	nano::account const added{ 1 };

	auto const accept_all = [] (nano::account const &) { return true; };
	auto const reject_all = [] (nano::account const &) { return false; };
	auto const accept_added = [&added] (nano::account const & account) { return account == added; };

	// The first read queues the genesis account, which is rejected and kept with its pull starting at the genesis block
	auto query1 = scan.next (reject_all);
	ASSERT_FALSE (query1.has_value ());

	// A second account joins the ledger, and confirming the send that funds it moves the genesis account's confirmed frontier
	fund (ctx, added);
	auto const frontier = ctx.ledger ().any.account_head (ctx.ledger ().tx_begin_read (), nano::dev::genesis_key.pub);
	nano::test::confirm (ctx.ledger (), frontier);

	// With the genesis account still rejected, the scan reads the ledger again and offers the new account
	auto query2 = scan.next (accept_added);
	ASSERT_TRUE (query2.has_value ());
	ASSERT_EQ (added, query2.value ().account);

	// The kept genesis query comes next, its pull now starting at the newer confirmed frontier
	auto query3 = scan.next (accept_all);
	ASSERT_TRUE (query3.has_value ());
	ASSERT_EQ (nano::dev::genesis_key.pub, query3.value ().account);
	ASSERT_EQ (nano::bootstrap::query_type::blocks_by_hash, query3.value ().type);
	ASSERT_EQ (frontier, query3.value ().start.as_block_hash ());

	// The second read queued the genesis account once, so the queue is now empty and a new pass starts with it
	auto query4 = scan.next (accept_all);
	ASSERT_TRUE (query4.has_value ());
	ASSERT_EQ (nano::dev::genesis_key.pub, query4.value ().account);

	auto query5 = scan.next (accept_all);
	ASSERT_TRUE (query5.has_value ());
	ASSERT_EQ (added, query5.value ().account);
}

/*
 * Once a whole pass over both tables finds every account already queued and none of them is eligible, the scan returns nothing and does not read the ledger again until a query is handed out.
 * An account that joins the ledger meanwhile shows that: it would pass the filter, yet it is not offered until then.
 */
TEST (bootstrap_database_scan, next_all_rejected)
{
	auto ctx = nano::test::ledger_empty ();
	nano::bootstrap::database_scan_config const config;
	nano::bootstrap::database_scan_index scan{ config, ctx.ledger () };

	nano::account const added{ 1 };

	// Counts the queries each call checks
	size_t checked = 0;
	auto const accept_all = [&checked] (nano::account const &) {
		++checked;
		return true;
	};
	auto const reject_all = [&checked] (nano::account const &) {
		++checked;
		return false;
	};
	auto const accept_added = [&checked, &added] (nano::account const & account) {
		++checked;
		return account == added;
	};

	// The first read queues the genesis account, which is rejected
	auto query1 = scan.next (reject_all);
	ASSERT_FALSE (query1.has_value ());
	ASSERT_EQ (1, checked);

	// The second read is a whole pass that finds only the queued genesis account, so the scan stops reading; the queued query is checked once
	checked = 0;
	auto query2 = scan.next (reject_all);
	ASSERT_FALSE (query2.has_value ());
	ASSERT_EQ (1, checked);

	// A second account joins the ledger while the rejected one is queued
	fund (ctx, added);

	// The new account would pass the filter, but the ledger is not read while the queue holds the rejected account
	checked = 0;
	auto query3 = scan.next (accept_added);
	ASSERT_FALSE (query3.has_value ());
	ASSERT_EQ (1, checked);

	// The kept account is handed out once the filter accepts it
	auto query4 = scan.next (accept_all);
	ASSERT_TRUE (query4.has_value ());
	ASSERT_EQ (nano::dev::genesis_key.pub, query4.value ().account);

	// After the hand-out the scan reads the ledger again and offers the new account
	auto query5 = scan.next (accept_added);
	ASSERT_TRUE (query5.has_value ());
	ASSERT_EQ (added, query5.value ().account);
}

/*
 * The pending table counts as read whole only after a pass that queued nothing new from it, so a read that finds only queued accounts does not stop the scan before then.
 * Reading one account from each table at a time, pending accounts that join behind the scan position take further reads to reach, and each one queued starts the count again.
 */
TEST (bootstrap_database_scan, next_reads_whole_pending_pass)
{
	auto ctx = nano::test::ledger_empty ();

	// The pending table starts with one account
	nano::account const first{ 1 };
	nano::account const second{ 2 };
	nano::account const third{ 3 };
	fund (ctx, first);

	// Reads one account from each table at a time, so a table of two accounts takes two reads
	nano::bootstrap::database_scan_config const config{ .batch_size = 1 };
	nano::bootstrap::database_scan_index scan{ config, ctx.ledger () };

	// Counts the queries each call checks
	size_t checked = 0;
	auto const reject_all = [&checked] (nano::account const &) {
		++checked;
		return false;
	};
	auto const accept_third = [&checked, &third] (nano::account const & account) {
		++checked;
		return account == third;
	};

	// The first read queues the genesis account and the funded one, both rejected, and reads each table whole
	auto query1 = scan.next (reject_all);
	ASSERT_FALSE (query1.has_value ());

	// A second account joins the pending table behind the first
	fund (ctx, second);

	// The second read finds only queued accounts, the first pending account now with a page behind it; only the two queued queries are checked
	checked = 0;
	auto query2 = scan.next (reject_all);
	ASSERT_FALSE (query2.has_value ());
	ASSERT_EQ (2, checked);

	// The pending table has not been read whole since it queued the first account, so the scan reads on and queues the second, which is checked as well
	checked = 0;
	auto query3 = scan.next (reject_all);
	ASSERT_FALSE (query3.has_value ());
	ASSERT_EQ (3, checked);

	// A third account joins the pending table behind the second
	fund (ctx, third);

	// The next two reads go over the first and the second pending account, both queued
	auto query4 = scan.next (reject_all);
	ASSERT_FALSE (query4.has_value ());
	auto query5 = scan.next (reject_all);
	ASSERT_FALSE (query5.has_value ());

	// The pending table has not been read whole since it queued the second account, so the scan reads on and offers the third
	auto query6 = scan.next (accept_third);
	ASSERT_TRUE (query6.has_value ());
	ASSERT_EQ (third, query6.value ().account);
}

/*
 * The account table counts as read whole only after a pass that queued nothing new from it, so a read that finds only queued accounts does not stop the scan before then.
 * Reading one account from each table at a time, an account opened behind the genesis account takes a second read to reach.
 */
TEST (bootstrap_database_scan, next_reads_whole_account_pass)
{
	auto ctx = nano::test::ledger_empty ();
	// Reads one account from each table at a time, so a table of two accounts takes two reads
	nano::bootstrap::database_scan_config const config{ .batch_size = 1 };
	nano::bootstrap::database_scan_index scan{ config, ctx.ledger () };

	// Sorts after the genesis account, so the account table holds it on a page of its own behind genesis
	nano::keypair const key{ "0000000000000000000000000000000000000000000000000000000000000001" };
	ASSERT_TRUE (nano::dev::genesis_key.pub < key.pub);

	auto const reject_all = [] (nano::account const &) { return false; };
	auto const accept_opened = [&key] (nano::account const & account) { return account == key.pub; };

	// The first read queues the genesis account, which is rejected, and reads both tables whole
	auto query1 = scan.next (reject_all);
	ASSERT_FALSE (query1.has_value ());

	// A second account is funded and opened, joining the account table behind the genesis account
	fund (ctx, key.pub);
	auto const send = ctx.ledger ().any.account_head (ctx.ledger ().tx_begin_read (), nano::dev::genesis_key.pub);
	open (ctx, key, send);

	// The second read finds only the queued genesis account, which now has a page behind it
	auto query2 = scan.next (accept_opened);
	ASSERT_FALSE (query2.has_value ());

	// The account table has not been read whole since it queued the genesis account, so the scan reads on and offers the opened account
	auto query3 = scan.next (accept_opened);
	ASSERT_TRUE (query3.has_value ());
	ASSERT_EQ (key.pub, query3.value ().account);
}

/*
 * Handing out a query means the scan reads again before it stops: the account has left the queue and may be eligible again before the ones still queued.
 * Two rejected accounts stop the scan reading; once one of them is handed out, the next call reads and queues it again, so it is offered when its next request completes.
 */
TEST (bootstrap_database_scan, next_reads_after_hand_out)
{
	auto ctx = nano::test::ledger_empty ();

	nano::account const funded{ 1 };
	fund (ctx, funded);

	nano::bootstrap::database_scan_config const config;
	nano::bootstrap::database_scan_index scan{ config, ctx.ledger () };

	auto const reject_all = [] (nano::account const &) { return false; };
	auto const accept_funded = [&funded] (nano::account const & account) { return account == funded; };

	// The first read queues the genesis account and the funded one, both rejected
	auto query1 = scan.next (reject_all);
	ASSERT_FALSE (query1.has_value ());

	// The second read is a whole pass that finds only queued accounts, so the scan stops reading
	auto query2 = scan.next (reject_all);
	ASSERT_FALSE (query2.has_value ());

	// The funded account's request completes, and its query is handed out
	auto query3 = scan.next (accept_funded);
	ASSERT_TRUE (query3.has_value ());
	ASSERT_EQ (funded, query3.value ().account);

	// While its next request is in flight, the scan reads again and queues the funded account behind the rejected genesis account
	auto query4 = scan.next (reject_all);
	ASSERT_FALSE (query4.has_value ());

	// When that request completes, the funded account is offered again, though the genesis account is still rejected
	auto query5 = scan.next (accept_funded);
	ASSERT_TRUE (query5.has_value ());
	ASSERT_EQ (funded, query5.value ().account);
}

/*
 * A reset drops the queued queries along with the scan position, so the next call reads the ledger again from the start.
 * A kept query shows that: after its account's confirmed frontier moves and the scan is reset, the account is offered with the newer frontier.
 */
TEST (bootstrap_database_scan, reset_drops_rejected)
{
	auto ctx = nano::test::ledger_empty ();
	nano::bootstrap::database_scan_config const config;
	nano::bootstrap::database_scan_index scan{ config, ctx.ledger () };

	nano::account const added{ 1 };

	auto const accept_all = [] (nano::account const &) { return true; };
	auto const reject_all = [] (nano::account const &) { return false; };

	// Nothing was read from the ledger yet
	ASSERT_FALSE (scan.warmed_up ());

	// The first read reaches the end of the ledger and keeps the rejected genesis account, its pull starting at the genesis block
	auto query1 = scan.next (reject_all);
	ASSERT_FALSE (query1.has_value ());
	ASSERT_TRUE (scan.warmed_up ());

	// Funding a second account and confirming the send moves the genesis account's confirmed frontier
	fund (ctx, added);
	auto const frontier = ctx.ledger ().any.account_head (ctx.ledger ().tx_begin_read (), nano::dev::genesis_key.pub);
	nano::test::confirm (ctx.ledger (), frontier);

	// The reset forgets the completed pass and the kept query
	scan.reset ();
	ASSERT_FALSE (scan.warmed_up ());

	// The scan reads the ledger again, so the genesis query starts at the newer frontier
	auto query2 = scan.next (accept_all);
	ASSERT_TRUE (query2.has_value ());
	ASSERT_EQ (nano::dev::genesis_key.pub, query2.value ().account);
	ASSERT_EQ (frontier, query2.value ().start.as_block_hash ());
	ASSERT_TRUE (scan.warmed_up ());
}

/*
 * A reset also forgets the passes in which the queue last changed, so the scan stops reading as soon after a reset as on a new index.
 * The pending table is empty, so after the reset only the account table records a change; a pass recorded before the reset would keep the pending table from counting as read whole.
 */
TEST (bootstrap_database_scan, reset_forgets_passes)
{
	auto ctx = nano::test::ledger_empty ();
	nano::bootstrap::database_scan_config const config;
	nano::bootstrap::database_scan_index scan{ config, ctx.ledger () };

	nano::account const added{ 1 };

	auto const accept_all = [] (nano::account const &) { return true; };
	auto const reject_all = [] (nano::account const &) { return false; };
	auto const accept_added = [&added] (nano::account const & account) { return account == added; };

	// Handing out the genesis query records a change in the pass the scan has reached
	auto query1 = scan.next (accept_all);
	ASSERT_TRUE (query1.has_value ());
	ASSERT_EQ (nano::dev::genesis_key.pub, query1.value ().account);

	scan.reset ();

	// Two reads that find only the rejected genesis account stop the scan reading, as on a new index
	auto query2 = scan.next (reject_all);
	ASSERT_FALSE (query2.has_value ());
	auto query3 = scan.next (reject_all);
	ASSERT_FALSE (query3.has_value ());

	// An account that joins the ledger now is not offered, since the scan does not read again while nothing was handed out
	fund (ctx, added);
	auto query4 = scan.next (accept_added);
	ASSERT_FALSE (query4.has_value ());
}

/*
 * Every query asks for the configured number of blocks, the block it starts from included.
 */
TEST (bootstrap_database_scan, next_pull_count)
{
	auto ctx = nano::test::ledger_empty ();
	nano::bootstrap::database_scan_config const config{ .pull_count = 7 };
	nano::bootstrap::database_scan_index scan{ config, ctx.ledger () };

	auto const accept_all = [] (nano::account const &) { return true; };

	// The genesis account's query asks for the configured count
	auto query = scan.next (accept_all);
	ASSERT_TRUE (query.has_value ());
	ASSERT_EQ (nano::dev::genesis_key.pub, query.value ().account);
	ASSERT_EQ (7, query.value ().count);
}
