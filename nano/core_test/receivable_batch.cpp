#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/node/wallet/receivable_batch.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/store/ledger/pending.hpp>
#include <nano/test_common/ledger_context.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <deque>
#include <iterator>
#include <memory>

using nano::wallet::find_receivables;
using nano::wallet::receivable;

namespace
{
// Sends the amount from the genesis account, in a block that is not confirmed
std::shared_ptr<nano::block> send (nano::test::ledger_context & ctx, nano::account const & destination, nano::uint128_t const & amount)
{
	auto & ledger = ctx.ledger ();
	auto const txn = ledger.tx_begin_write ();
	auto const info = ledger.any.account_get (txn, nano::dev::genesis_key.pub).value ();
	nano::block_builder builder;
	auto block = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (info.head)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (info.balance.number () - amount)
				 .link (destination)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*ctx.pool ().generate (info.head))
				 .build ();
	EXPECT_EQ (nano::block_status::progress, ledger.process (txn, block));
	return block;
}

// The receivable that a send from the genesis account makes
receivable expected (std::shared_ptr<nano::block> const & block, nano::account const & destination, nano::uint128_t const & amount, bool confirmed)
{
	return { .account = destination, .send_hash = block->hash (), .source = nano::dev::genesis_key.pub, .amount = amount, .confirmed = confirmed };
}

// Orders receivables the way a search returns them
void sort (std::deque<receivable> & receivables)
{
	std::ranges::sort (receivables, {}, [] (receivable const & item) { return nano::pending_key{ item.account, item.send_hash }; });
}

// Everything there is to find for the accounts, read in one batch
std::deque<receivable> find_all (nano::test::ledger_context & ctx, std::deque<nano::account> const & accounts, nano::uint128_t const & min_amount)
{
	return find_receivables (ctx.ledger (), ctx.ledger ().tx_begin_read (), accounts, {}, min_amount, /* max_count */ 1000).found;
}
}

/*
 * A search returns the sends to its accounts that are at least the minimum, in the order of accounts and send hashes, each with whether it is confirmed
 * It leaves out the smaller ones and those to accounts it was not asked about, and its batch says that it is through
 */
TEST (receivable_batch, find)
{
	auto ctx = nano::test::ledger_empty ();
	nano::account const first{ 100 };
	nano::account const unopened{ 200 };
	nano::account const other{ 250 };
	nano::account const last{ 300 };

	// Two sends that count, of which one is just large enough, next to one that is too small and one to an account that is not searched
	auto const confirmed = send (ctx, first, 5);
	nano::test::confirm (ctx.ledger (), confirmed);
	auto const minimum = send (ctx, first, 3);
	send (ctx, first, 2);
	send (ctx, other, 10);
	auto const last_send = send (ctx, last, 7);

	auto const batch = find_receivables (ctx.ledger (), ctx.ledger ().tx_begin_read (), { first, unopened, last }, {}, /* min_amount */ 3, /* max_count */ 1000);

	std::deque<receivable> found{
		expected (confirmed, first, 5, true),
		expected (minimum, first, 3, false),
		expected (last_send, last, 7, false),
	};
	sort (found);
	ASSERT_EQ (found, batch.found);

	// Three accounts and the four receivables they have
	ASSERT_EQ (3, batch.accounts);
	ASSERT_EQ (4, batch.receivables);
	ASSERT_FALSE (batch.next.has_value ());
}

/*
 * However small its batches are, a search finds the same receivables as one that reads everything at once, none of them twice
 * The batches end inside of an account's receivables, between accounts and at accounts without any
 */
TEST (receivable_batch, batch_by_batch)
{
	auto ctx = nano::test::ledger_empty ();
	std::deque<nano::account> const accounts{ 100, 200, 300, 400, 500 };

	// Several receivables for the first and the last account, one in between and two accounts without any
	for (auto amount : { 1, 2, 3, 4 })
	{
		send (ctx, accounts.front (), amount);
		send (ctx, accounts.back (), amount);
	}
	send (ctx, accounts[2], 1);
	auto const all = find_all (ctx, accounts, /* min_amount */ 1);
	ASSERT_EQ (9, all.size ());

	// Five accounts and nine receivables, so the last limit reads everything in one batch
	for (std::size_t max_count = 1; max_count <= 14; ++max_count)
	{
		SCOPED_TRACE (max_count);
		std::deque<receivable> found;
		auto batches = 0;
		std::optional<nano::pending_key> next = nano::pending_key{};
		while (next)
		{
			auto const batch = find_receivables (ctx.ledger (), ctx.ledger ().tx_begin_read (), accounts, next.value (), /* min_amount */ 1, max_count);
			std::ranges::copy (batch.found, std::back_inserter (found));

			// A batch gets on by at least one account or receivable, and reads at most one more than it was allowed to
			auto const read = batch.accounts + batch.receivables;
			ASSERT_GT (read, 0);
			ASSERT_LE (read, max_count + 1);
			ASSERT_LE (++batches, 14);
			next = batch.next;
		}
		ASSERT_EQ (all, found);
	}
}

/*
 * A search that stopped in the middle of an account goes on with what the ledger holds by then
 * A receivable that was received meanwhile is not found, even the very one the search was to go on with, and one that arrived ahead of the search is
 */
TEST (receivable_batch, resume_after_change)
{
	auto ctx = nano::test::ledger_empty ();
	nano::account const account{ 100 };
	nano::account const other{ 200 };
	for (auto amount : { 1, 2, 3, 4 })
	{
		send (ctx, account, amount);
	}
	send (ctx, other, 1);
	auto const before = find_all (ctx, { account, other }, /* min_amount */ 1);
	ASSERT_EQ (5, before.size ());

	// The first batch reads the account and two of its receivables, so it stops ahead of the third
	auto const first = find_receivables (ctx.ledger (), ctx.ledger ().tx_begin_read (), { account, other }, {}, /* min_amount */ 1, /* max_count */ 3);
	ASSERT_EQ (std::deque<receivable> (before.begin (), before.begin () + 2), first.found);
	ASSERT_EQ ((nano::pending_key{ account, before[2].send_hash }), first.next);

	// Meanwhile the third one is received, which takes its entry out of the ledger, and more sends arrive
	{
		auto const txn = ctx.ledger ().tx_begin_write ();
		ctx.store ().pending.del (txn, first.next.value ());
	}
	for (auto amount : { 5, 6, 7, 8 })
	{
		send (ctx, account, amount);
	}

	// The search finds what is there from its position on
	auto expected_rest = find_all (ctx, { account, other }, /* min_amount */ 1);
	std::erase_if (expected_rest, [&first] (receivable const & item) { return nano::pending_key{ item.account, item.send_hash } < first.next.value (); });
	ASSERT_NE (before[2], expected_rest.front ());
	ASSERT_GT (expected_rest.size (), 2); // The fourth one, the one of the other account and at least one that arrived meanwhile
	auto const rest = find_receivables (ctx.ledger (), ctx.ledger ().tx_begin_read (), { account, other }, first.next.value (), /* min_amount */ 1, /* max_count */ 1000);
	ASSERT_EQ (expected_rest, rest.found);
	ASSERT_FALSE (rest.next.has_value ());
}

/*
 * The accounts of a search can change between its batches: the accounts ahead of its position are not read again, and when the one it stopped in is gone it goes on with the first receivable of the next one
 */
TEST (receivable_batch, resume_without_account)
{
	auto ctx = nano::test::ledger_empty ();
	send (ctx, nano::account{ 100 }, 1);
	send (ctx, nano::account{ 200 }, 1);
	auto const last = send (ctx, nano::account{ 300 }, 1);

	// Stopped at the highest hash of an account that is no longer searched
	nano::pending_key const start{ nano::account{ 200 }, nano::block_hash{ std::numeric_limits<nano::uint256_t>::max () } };
	auto const batch = find_receivables (ctx.ledger (), ctx.ledger ().tx_begin_read (), { nano::account{ 100 }, nano::account{ 300 } }, start, /* min_amount */ 1, /* max_count */ 1000);
	ASSERT_EQ ((std::deque<receivable>{ expected (last, nano::account{ 300 }, 1, false) }), batch.found);
	ASSERT_EQ (1, batch.accounts);
	ASSERT_EQ (1, batch.receivables);
	ASSERT_FALSE (batch.next.has_value ());
}

/*
 * A search without accounts, or one whose accounts are all ahead of its position, is through at once
 */
TEST (receivable_batch, no_accounts)
{
	auto ctx = nano::test::ledger_empty ();
	send (ctx, nano::account{ 100 }, 1);

	auto const none = find_receivables (ctx.ledger (), ctx.ledger ().tx_begin_read (), {}, {}, /* min_amount */ 1, /* max_count */ 1000);
	ASSERT_TRUE (none.found.empty ());
	ASSERT_EQ (0, none.accounts);
	ASSERT_EQ (0, none.receivables);
	ASSERT_FALSE (none.next.has_value ());

	auto const passed = find_receivables (ctx.ledger (), ctx.ledger ().tx_begin_read (), { nano::account{ 100 } }, { nano::account{ 101 }, 0 }, /* min_amount */ 1, /* max_count */ 1000);
	ASSERT_TRUE (passed.found.empty ());
	ASSERT_FALSE (passed.next.has_value ());
}

/*
 * A send that was pruned from the ledger was confirmed before that, so its receivable can be received
 */
TEST (receivable_batch, pruned_send)
{
	auto ctx = nano::test::ledger_empty (nano::ledger_options{ .enable_pruning = true, .enable_topo_index = false });
	nano::account const account{ 100 };
	auto const pruned = send (ctx, account, 1);
	auto const head = send (ctx, account, 1);
	nano::test::confirm (ctx.ledger (), head);
	{
		auto txn = ctx.ledger ().tx_begin_write ();
		ASSERT_EQ (1, ctx.ledger ().pruning_action (txn, pruned->hash (), 1));
	}

	std::deque<receivable> both{ expected (pruned, account, 1, true), expected (head, account, 1, true) };
	sort (both);
	ASSERT_EQ (both, find_all (ctx, { account }, /* min_amount */ 1));
}
