#include <nano/lib/numbers.hpp>
#include <nano/node/wallet/receivable_scan_index.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <optional>
#include <vector>

using namespace std::chrono_literals;

namespace
{
using clock_type = nano::wallet::receivable_scan_index::clock;

nano::wallet_id const wallet_a{ 1 };
nano::wallet_id const wallet_b{ 2 };
nano::wallet_id const wallet_c{ 3 };

// Takes out the wallets that wait, one search after the other at the given time
std::vector<nano::wallet_id> pop_all (nano::wallet::receivable_scan_index & index, clock_type::time_point now)
{
	std::vector<nano::wallet_id> popped;
	while (auto const wallet = index.pop (now))
	{
		popped.push_back (wallet.value ());
	}
	return popped;
}
}

/*
 * Requested wallets are searched in the order of their requests, each once however often it was requested while it waited
 */
TEST (receivable_scan_index, request_order)
{
	nano::wallet::receivable_scan_index index{ /* pass_interval */ 5min };
	auto const now = clock_type::now ();
	ASSERT_TRUE (index.empty ());
	ASSERT_EQ (std::nullopt, index.pop (now));

	// Asking for the first one again does not move it behind the others
	index.request (wallet_b);
	index.request (wallet_a);
	index.request (wallet_c);
	index.request (wallet_b);
	ASSERT_EQ (3, index.size ());
	ASSERT_EQ ((std::vector{ wallet_b, wallet_a, wallet_c }), pop_all (index, now));
	ASSERT_TRUE (index.empty ());
}

/*
 * A request that comes while its wallet is being searched is not lost, as that search may have gone past what it is about
 */
TEST (receivable_scan_index, request_during_search)
{
	nano::wallet::receivable_scan_index index{ /* pass_interval */ 5min };
	auto const now = clock_type::now ();
	index.request (wallet_a);
	ASSERT_EQ (wallet_a, index.pop (now));

	// The wallet was taken out for its search, so it can be requested again
	index.request (wallet_a);
	ASSERT_EQ ((std::vector{ wallet_a }), pop_all (index, now));
}

/*
 * Requested wallets are searched ahead of the ones that wait for the pass, also those requested after the pass has begun
 * No wallet is searched twice for it: one that waits for the pass moves to the requested ones, and a requested one is not added to the pass
 */
TEST (receivable_scan_index, request_ahead_of_pass)
{
	nano::wallet::receivable_scan_index index{ /* pass_interval */ 5min };
	auto const now = clock_type::now ();

	// Requested before the pass begins, and not added by it
	index.request (wallet_c);
	index.begin_pass ({ wallet_a, wallet_b, wallet_c });
	ASSERT_EQ (3, index.size ());

	// Requested while it waits for the pass
	index.request (wallet_b);
	ASSERT_EQ (3, index.size ());
	ASSERT_EQ ((std::vector{ wallet_c, wallet_b, wallet_a }), pop_all (index, now));
}

/*
 * The first pass begins at once, and each later one an interval after the last wallet of the one before was searched
 * That holds however long the searches take, requested searches in between do not count
 */
TEST (receivable_scan_index, pass_interval)
{
	nano::wallet::receivable_scan_index index{ /* pass_interval */ 5min };
	auto const start = clock_type::now ();
	ASSERT_TRUE (index.pass_due (start));

	// None begins while one is going on, even past the interval
	index.begin_pass ({ wallet_a, wallet_b });
	ASSERT_FALSE (index.pass_due (start));
	ASSERT_EQ (wallet_a, index.pop (start));
	ASSERT_FALSE (index.pass_due (start + 10min));
	ASSERT_EQ (wallet_b, index.pop (start + 10min));

	// The last search is still running, so the pass is not over yet
	ASSERT_FALSE (index.pass_due (start + 20min));

	// It is over once the next wallet is asked for, which is a requested one here
	index.request (wallet_c);
	ASSERT_EQ (wallet_c, index.pop (start + 20min));
	ASSERT_EQ (start + 25min, index.next_pass ());
	ASSERT_FALSE (index.pass_due (start + 25min - 1ms));
	ASSERT_TRUE (index.pass_due (start + 25min));

	// Another search that ends later does not put it off
	ASSERT_EQ (std::nullopt, index.pop (start + 24min));
	ASSERT_EQ (start + 25min, index.next_pass ());
}

/*
 * A pass without wallets, or one whose wallets were all requested meanwhile, is over with the next search too
 */
TEST (receivable_scan_index, pass_without_wallets)
{
	nano::wallet::receivable_scan_index index{ /* pass_interval */ 5min };
	auto const start = clock_type::now ();

	// No wallets at all
	index.begin_pass ({});
	ASSERT_FALSE (index.pass_due (start));
	ASSERT_EQ (std::nullopt, index.pop (start));
	ASSERT_EQ (start + 5min, index.next_pass ());

	// The only wallet is requested before the pass gets to it
	index.begin_pass ({ wallet_a });
	index.request (wallet_a);
	ASSERT_EQ (wallet_a, index.pop (start + 6min));
	ASSERT_EQ (std::nullopt, index.pop (start + 7min));
	ASSERT_EQ (start + 11min, index.next_pass ());
}
