#include <nano/lib/numbers.hpp>
#include <nano/node/wallet/receivable_scan_index.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <optional>
#include <vector>

using namespace std::chrono_literals;

namespace
{
using index_type = nano::wallet::receivable_scan_index;
using clock_type = index_type::clock;
using reason = index_type::reason;

nano::wallet_id const wallet_a{ 1 };
nano::wallet_id const wallet_b{ 2 };
nano::wallet_id const wallet_c{ 3 };

// Where a search is after some of its batches
nano::pending_key const start{};
nano::pending_key const middle{ nano::account{ 100 }, nano::block_hash{ 1 } };
nano::pending_key const later{ nano::account{ 200 }, nano::block_hash{ 1 } };

// Runs all searches with the reason, each in a single batch at the given time, and returns their wallets in order
std::vector<nano::wallet_id> run_all (index_type & index, reason why, clock_type::time_point now)
{
	std::vector<nano::wallet_id> wallets;
	while (auto const search = index.next (why))
	{
		EXPECT_EQ (start, search->next);
		wallets.push_back (search->wallet);
		index.advance (search.value (), std::nullopt, now);
	}
	return wallets;
}
}

/*
 * Requested wallets are searched in the order of their requests, each once however often it was requested before its search began
 */
TEST (receivable_scan_index, request_order)
{
	index_type index{ /* pass_interval */ 5min };
	auto const now = clock_type::now ();
	ASSERT_TRUE (index.empty ());
	ASSERT_FALSE (index.any (reason::requested));
	ASSERT_FALSE (index.next (reason::requested).has_value ());

	// Asking for the first one again does not move it behind the others
	index.request (wallet_b);
	index.request (wallet_a);
	index.request (wallet_c);
	index.request (wallet_b);
	ASSERT_EQ (3, index.size ());
	ASSERT_TRUE (index.any (reason::requested));
	ASSERT_FALSE (index.any (reason::pass));
	ASSERT_EQ ((std::vector{ wallet_b, wallet_a, wallet_c }), run_all (index, reason::requested, now));
	ASSERT_TRUE (index.empty ());
}

/*
 * A search goes on where its last batch ended, and the next one begins only when it is over
 */
TEST (receivable_scan_index, batches)
{
	index_type index{ /* pass_interval */ 5min };
	auto const now = clock_type::now ();
	index.request (wallet_a);
	index.request (wallet_b);

	auto const first = index.next (reason::requested).value ();
	ASSERT_EQ (wallet_a, first.wallet);
	ASSERT_EQ (start, first.next);
	index.advance (first, middle, now);

	auto const second = index.next (reason::requested).value ();
	ASSERT_EQ (first.id, second.id);
	ASSERT_EQ (middle, second.next);
	index.advance (second, std::nullopt, now);

	ASSERT_EQ ((std::vector{ wallet_b }), run_all (index, reason::requested, now));
}

/*
 * A request that comes while a requested search of its wallet is under way brings another search, as that one may have gone past what the request is about
 * The search under way goes on unchanged, and however many requests come meanwhile, only one more search follows
 */
TEST (receivable_scan_index, request_during_search)
{
	index_type index{ /* pass_interval */ 5min };
	auto const now = clock_type::now ();
	index.request (wallet_a);

	// Requested during the first batch and again after it
	auto const first = index.next (reason::requested).value ();
	index.request (wallet_a);
	index.advance (first, middle, now);
	index.request (wallet_a);
	ASSERT_EQ (2, index.size ());

	auto const second = index.next (reason::requested).value ();
	ASSERT_EQ (first.id, second.id);
	ASSERT_EQ (middle, second.next);
	index.advance (second, std::nullopt, now);
	ASSERT_EQ ((std::vector{ wallet_a }), run_all (index, reason::requested, now));
}

/*
 * A requested search takes the place of the one the pass has left for the wallet, whether that is waiting or under way, and covers the whole wallet
 */
TEST (receivable_scan_index, request_replaces_pass)
{
	index_type index{ /* pass_interval */ 5min };
	auto const now = clock_type::now ();
	index.begin_pass ({ wallet_a, wallet_b, wallet_c }, now);

	// The pass has got into the first wallet when that is requested during a batch, together with the last one
	index.advance (index.next (reason::pass).value (), middle, now);
	auto const replaced = index.next (reason::pass).value ();
	ASSERT_EQ (middle, replaced.next);
	index.request (wallet_a);
	index.request (wallet_c);

	// The end of that batch changes nothing for the requested search, which has yet to begin
	index.advance (replaced, later, now);
	ASSERT_EQ (3, index.size ());
	ASSERT_EQ ((std::vector{ wallet_a, wallet_c }), run_all (index, reason::requested, now));
	ASSERT_EQ ((std::vector{ wallet_b }), run_all (index, reason::pass, now));
}

/*
 * A pass leaves out the wallets with a requested search, whether that is waiting or under way
 */
TEST (receivable_scan_index, pass_skips_requested)
{
	index_type index{ /* pass_interval */ 5min };
	auto const now = clock_type::now ();
	index.request (wallet_a);
	index.request (wallet_b);
	auto const under_way = index.next (reason::requested).value ();
	index.begin_pass ({ wallet_a, wallet_b, wallet_c }, now);
	ASSERT_EQ ((std::vector{ wallet_c }), run_all (index, reason::pass, now));

	index.advance (under_way, std::nullopt, now);
	ASSERT_EQ ((std::vector{ wallet_b }), run_all (index, reason::requested, now));
}

/*
 * The first pass begins at once, and each later one an interval after the last search of the one before was over
 * That holds however long the searches take, and requested searches do not count
 */
TEST (receivable_scan_index, pass_interval)
{
	index_type index{ /* pass_interval */ 5min };
	auto const begin = clock_type::now ();
	ASSERT_TRUE (index.pass_due (begin));

	// None begins while one is going on, even past the interval
	index.begin_pass ({ wallet_a, wallet_b }, begin);
	ASSERT_FALSE (index.pass_due (begin));
	index.advance (index.next (reason::pass).value (), std::nullopt, begin + 10min);
	ASSERT_FALSE (index.pass_due (begin + 10min));
	auto const last = index.next (reason::pass).value ();
	index.advance (last, middle, begin + 15min);
	ASSERT_FALSE (index.pass_due (begin + 30min));
	index.advance (last, std::nullopt, begin + 20min);

	// The interval counts from the end of the last search
	ASSERT_EQ (begin + 25min, index.next_pass ());
	ASSERT_FALSE (index.pass_due (begin + 25min - 1ms));
	ASSERT_TRUE (index.pass_due (begin + 25min));

	// A requested search that is over later does not put the next pass off
	index.request (wallet_c);
	ASSERT_EQ ((std::vector{ wallet_c }), run_all (index, reason::requested, begin + 24min));
	ASSERT_EQ (begin + 25min, index.next_pass ());
}

/*
 * A pass that has no search of its own is over at once, and one whose last wallet was requested is over with the next batch
 */
TEST (receivable_scan_index, pass_without_searches)
{
	index_type index{ /* pass_interval */ 5min };
	auto const begin = clock_type::now ();

	// No wallets at all
	index.begin_pass ({}, begin);
	ASSERT_EQ (begin + 5min, index.next_pass ());

	// The only wallet has a requested search
	index.request (wallet_a);
	index.begin_pass ({ wallet_a }, begin + 5min);
	ASSERT_EQ (begin + 10min, index.next_pass ());
	ASSERT_EQ ((std::vector{ wallet_a }), run_all (index, reason::requested, begin + 6min));

	// The only wallet is requested after the pass has begun
	index.begin_pass ({ wallet_a }, begin + 10min);
	index.request (wallet_a);
	ASSERT_FALSE (index.pass_due (begin + 20min));
	index.advance (index.next (reason::requested).value (), middle, begin + 11min);
	ASSERT_EQ (begin + 16min, index.next_pass ());
}
