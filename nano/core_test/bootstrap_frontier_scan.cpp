#include <nano/lib/blocks.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/tomlconfig.hpp>
#include <nano/node/bootstrap/bootstrap_service.hpp>
#include <nano/node/bootstrap/frontier_scan_index.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <sstream>

using namespace std::chrono_literals;

namespace
{
struct test_context
{
	nano::stats stats;
	nano::bootstrap::frontier_scan_config config;
	nano::bootstrap::frontier_scan_index frontier_scan;

	explicit test_context (nano::bootstrap::frontier_scan_config config_a = {}) :
		stats{ nano::default_logger () },
		config{ config_a },
		frontier_scan{ config, stats }
	{
	}
};
}

TEST (bootstrap_frontier_scan, construction)
{
	test_context ctx{};
	auto & frontier_scan = ctx.frontier_scan;
}

TEST (bootstrap_frontier_scan, next_basic)
{
	nano::bootstrap::frontier_scan_config config;
	config.head_parallelism = 2; // Two heads for simpler testing
	config.consideration_count = 3;
	test_context ctx{ config };
	auto & frontier_scan = ctx.frontier_scan;

	// First call should return first head, account number 1 (avoiding burn account 0)
	auto first = frontier_scan.next ();
	ASSERT_EQ (first.number (), 1);

	// Second call should return second head, account number 0x7FF... (half the range)
	auto second = frontier_scan.next ();
	ASSERT_EQ (second.number (), nano::account{ "7FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF" });

	// Third call should return first head again, sequentially iterating through heads
	auto third = frontier_scan.next ();
	ASSERT_EQ (third.number (), 1);
}

TEST (bootstrap_frontier_scan, process_basic)
{
	nano::bootstrap::frontier_scan_config config;
	config.head_parallelism = 1; // Single head for simpler testing
	config.consideration_count = 3;
	config.candidates = 5;
	test_context ctx{ config };
	auto & frontier_scan = ctx.frontier_scan;

	// Get initial account to scan
	auto start = frontier_scan.next ();
	ASSERT_EQ (start.number (), 1);

	// Create response with some frontiers
	std::deque<std::pair<nano::account, nano::block_hash>> response;
	response.push_back ({ nano::account{ 2 }, nano::block_hash{ 1 } });
	response.push_back ({ nano::account{ 3 }, nano::block_hash{ 2 } });

	// Process should not be done until consideration_count is reached
	ASSERT_FALSE (frontier_scan.process (start, response));
	ASSERT_FALSE (frontier_scan.process (start, response));

	// Head should not advance before reaching `consideration_count` responses
	ASSERT_EQ (frontier_scan.next (), 1);

	// After consideration_count responses, should be done
	ASSERT_TRUE (frontier_scan.process (start, response));

	// Head should advance to next account and start subsequent scan from there
	ASSERT_EQ (frontier_scan.next (), 3);
}

TEST (bootstrap_frontier_scan, range_wrap_around)
{
	nano::bootstrap::frontier_scan_config config;
	config.head_parallelism = 1;
	config.consideration_count = 1;
	config.candidates = 1;
	test_context ctx{ config };
	auto & frontier_scan = ctx.frontier_scan;

	auto start = frontier_scan.next ();

	// Create response that would push next beyond the range end
	std::deque<std::pair<nano::account, nano::block_hash>> response;
	response.push_back ({ nano::account{ std::numeric_limits<nano::uint256_t>::max () }, nano::block_hash{ 1 } });

	// Process should succeed and wrap around
	ASSERT_TRUE (frontier_scan.process (start, response));

	// Next account should be back at start of range
	auto next = frontier_scan.next ();
	ASSERT_EQ (next.number (), 1);
}

/*
 * A head that has sent all its requests is handed out again only once its cooldown, counted from its last request, is over.
 * The test passes the time in, an hour ahead of the clock, so no waiting is needed and a stray read of the clock would show.
 */
TEST (bootstrap_frontier_scan, cooldown)
{
	nano::bootstrap::frontier_scan_config config;
	config.head_parallelism = 1;
	config.consideration_count = 1;
	config.cooldown = 250ms;
	test_context ctx{ config };
	auto & frontier_scan = ctx.frontier_scan;
	auto const now = std::chrono::steady_clock::now () + 1h;

	// The head hands out its one request
	auto const first = frontier_scan.next (now);
	ASSERT_NE (first.number (), 0);

	// It is not due again before or at the end of its cooldown
	ASSERT_TRUE (frontier_scan.next (now).is_zero ());
	ASSERT_TRUE (frontier_scan.next (now + 250ms).is_zero ());

	// Just after the cooldown it is due again, with the same cursor
	ASSERT_EQ (first, frontier_scan.next (now + 250ms + 1ms));
}

TEST (bootstrap_frontier_scan, candidate_trimming)
{
	nano::bootstrap::frontier_scan_config config;
	config.head_parallelism = 1;
	config.consideration_count = 2;
	config.candidates = 3; // Only keep the lowest candidates
	test_context ctx{ config };
	auto & frontier_scan = ctx.frontier_scan;

	auto start = frontier_scan.next ();
	ASSERT_EQ (start.number (), 1);

	// Create response with more candidates than limit
	// Response contains: 1, 4, 7, 10
	std::deque<std::pair<nano::account, nano::block_hash>> response1;
	for (int i = 0; i <= 9; i += 3)
	{
		response1.push_back ({ nano::account{ start.number () + i }, nano::block_hash{ static_cast<uint64_t> (i) } });
	}
	ASSERT_FALSE (frontier_scan.process (start, response1));

	// Response contains: 1, 3, 5, 7, 9
	std::deque<std::pair<nano::account, nano::block_hash>> response2;
	for (int i = 0; i <= 8; i += 2)
	{
		response2.push_back ({ nano::account{ start.number () + i }, nano::block_hash{ static_cast<uint64_t> (i) } });
	}
	ASSERT_TRUE (frontier_scan.process (start, response2));

	// After processing replies candidates should be ordered and trimmed
	auto next = frontier_scan.next ();
	ASSERT_EQ (next.number (), 5);
}

TEST (bootstrap_frontier_scan, heads_distribution)
{
	nano::bootstrap::frontier_scan_config config;
	config.head_parallelism = 4;
	test_context ctx{ config };
	auto & frontier_scan = ctx.frontier_scan;

	// Collect initial accounts from each head
	std::vector<nano::account> initial_accounts;
	for (int i = 0; i < 4; i++)
	{
		initial_accounts.push_back (frontier_scan.next ());
	}

	// Verify accounts are properly distributed across the range
	for (size_t i = 1; i < initial_accounts.size (); i++)
	{
		ASSERT_GT (initial_accounts[i].number (), initial_accounts[i - 1].number ());
	}
}

TEST (bootstrap_frontier_scan, invalid_response_ordering)
{
	nano::bootstrap::frontier_scan_config config;
	config.head_parallelism = 1;
	config.consideration_count = 1;
	test_context ctx{ config };
	auto & frontier_scan = ctx.frontier_scan;

	auto start = frontier_scan.next ();

	// Create response with out-of-order accounts
	std::deque<std::pair<nano::account, nano::block_hash>> response;
	response.push_back ({ nano::account{ start.number () + 2 }, nano::block_hash{ 1 } });
	response.push_back ({ nano::account{ start.number () + 1 }, nano::block_hash{ 2 } }); // Out of order

	// Should still process successfully
	ASSERT_TRUE (frontier_scan.process (start, response));
	ASSERT_EQ (frontier_scan.next (), start.number () + 2);
}

TEST (bootstrap_frontier_scan, empty_responses)
{
	nano::bootstrap::frontier_scan_config config;
	config.head_parallelism = 1;
	config.consideration_count = 2;
	test_context ctx{ config };
	auto & frontier_scan = ctx.frontier_scan;

	auto start = frontier_scan.next ();

	// Empty response should not advance head even after receiving `consideration_count` responses
	std::deque<std::pair<nano::account, nano::block_hash>> empty_response;
	ASSERT_FALSE (frontier_scan.process (start, empty_response));
	ASSERT_FALSE (frontier_scan.process (start, empty_response));
	ASSERT_EQ (frontier_scan.next (), start);

	// Let the head advance
	std::deque<std::pair<nano::account, nano::block_hash>> response;
	response.push_back ({ nano::account{ start.number () + 1 }, nano::block_hash{ 1 } });
	ASSERT_TRUE (frontier_scan.process (start, response));
	ASSERT_EQ (frontier_scan.next (), start.number () + 1);

	// However, after receiving enough empty responses to its new cursor, head should wrap around to the start
	nano::account const second{ start.number () + 1 };
	ASSERT_FALSE (frontier_scan.process (second, empty_response));
	ASSERT_FALSE (frontier_scan.process (second, empty_response));
	ASSERT_FALSE (frontier_scan.process (second, empty_response));
	ASSERT_EQ (frontier_scan.next (), second);
	ASSERT_TRUE (frontier_scan.process (second, empty_response));
	ASSERT_EQ (frontier_scan.next (), start); // Wraps around
}

/*
 * A reply to a cursor its head has already moved past counts toward no page, so the next page still collects consideration_count replies to its own cursor.
 * Such a reply comes from a request that was picked before the head advanced and answered after it.
 */
TEST (bootstrap_frontier_scan, stale_reply_not_counted)
{
	nano::bootstrap::frontier_scan_config config;
	config.head_parallelism = 1;
	config.consideration_count = 2;
	test_context ctx{ config };
	auto & frontier_scan = ctx.frontier_scan;

	// Two requests go out for the first page
	auto const first = frontier_scan.next ();
	ASSERT_EQ (first, frontier_scan.next ());

	// Both replies arrive and the head advances to the last account they reported
	std::deque<std::pair<nano::account, nano::block_hash>> const first_reply{ { nano::account{ 2 }, nano::block_hash{ 1 } }, { nano::account{ 3 }, nano::block_hash{ 2 } } };
	ASSERT_FALSE (frontier_scan.process (first, first_reply));
	ASSERT_TRUE (frontier_scan.process (first, first_reply));
	auto const second = frontier_scan.next ();
	ASSERT_EQ (nano::account{ 3 }, second);

	// A late reply to the first cursor arrives
	std::deque<std::pair<nano::account, nano::block_hash>> const late_reply{ { nano::account{ 2 }, nano::block_hash{ 1 } }, { nano::account{ 3 }, nano::block_hash{ 2 } }, { nano::account{ 4 }, nano::block_hash{ 3 } } };
	ASSERT_FALSE (frontier_scan.process (first, late_reply));

	// The second page still needs two replies to its own cursor before it advances
	std::deque<std::pair<nano::account, nano::block_hash>> const second_reply{ { nano::account{ 4 }, nano::block_hash{ 3 } }, { nano::account{ 5 }, nano::block_hash{ 4 } } };
	ASSERT_FALSE (frontier_scan.process (second, second_reply));
	ASSERT_TRUE (frontier_scan.process (second, second_reply));
	ASSERT_EQ (nano::account{ 5 }, frontier_scan.next ());

	// The late reply was counted as stale
	ASSERT_EQ (1, ctx.stats.count (nano::stat::type::bootstrap_frontier_scan, nano::stat::detail::stale));
}

/*
 * A reply to the last page of a sweep that arrives after its head wrapped around to the start of the range leaves the head at the start.
 * Its accounts lie at the far end of the range, so taking them as candidates of the first page would skip the whole range on this sweep.
 */
TEST (bootstrap_frontier_scan, stale_reply_after_wrap_around)
{
	nano::bootstrap::frontier_scan_config config;
	config.head_parallelism = 1;
	config.consideration_count = 1;
	test_context ctx{ config };
	auto & frontier_scan = ctx.frontier_scan;

	// The first page reports an account near the end of the range, which becomes the next cursor
	auto const first = frontier_scan.next ();
	nano::account const far_account{ "F000000000000000000000000000000000000000000000000000000000000000" };
	std::deque<std::pair<nano::account, nano::block_hash>> const first_reply{ { far_account, nano::block_hash{ 1 } } };
	ASSERT_TRUE (frontier_scan.process (first, first_reply));
	ASSERT_EQ (far_account, frontier_scan.next ());

	// One reply to the last page reaches the end of the range and the head wraps around to the start
	std::deque<std::pair<nano::account, nano::block_hash>> const end_reply{ { nano::account{ std::numeric_limits<nano::uint256_t>::max () }, nano::block_hash{ 2 } } };
	ASSERT_TRUE (frontier_scan.process (far_account, end_reply));
	ASSERT_EQ (first, frontier_scan.next ());

	// Another reply to the last page arrives late and is ignored
	std::deque<std::pair<nano::account, nano::block_hash>> const late_reply{ { nano::account{ far_account.number () + 1 }, nano::block_hash{ 3 } }, { nano::account{ far_account.number () + 2 }, nano::block_hash{ 4 } } };
	ASSERT_FALSE (frontier_scan.process (far_account, late_reply));

	// The first page of the new sweep advances only as far as its own reply reports
	std::deque<std::pair<nano::account, nano::block_hash>> const restart_reply{ { nano::account{ 2 }, nano::block_hash{ 5 } }, { nano::account{ 3 }, nano::block_hash{ 6 } } };
	ASSERT_TRUE (frontier_scan.process (first, restart_reply));
	ASSERT_EQ (nano::account{ 3 }, frontier_scan.next ());
}

/*
 * ready () says whether next () would hand out a head, without handing it out, so asking takes no request from the head and starts no cooldown.
 * A head is due while it has room for another request, and again once its cooldown is over.
 * The test passes the time in, an hour ahead of the clock, so no waiting is needed and a stray read of the clock would show.
 */
TEST (bootstrap_frontier_scan, ready)
{
	nano::bootstrap::frontier_scan_config config;
	config.head_parallelism = 1;
	config.consideration_count = 2;
	config.cooldown = 250ms;
	test_context ctx{ config };
	auto & frontier_scan = ctx.frontier_scan;
	auto const now = std::chrono::steady_clock::now () + 1h;

	// A new head is due, however often that is asked
	ASSERT_TRUE (frontier_scan.ready (now));
	ASSERT_TRUE (frontier_scan.ready (now));

	// Asking took no request from it, so it still hands out both of its requests
	auto const start = frontier_scan.next (now);
	ASSERT_TRUE (frontier_scan.ready (now));
	ASSERT_EQ (start, frontier_scan.next (now));

	// With both requests out it is not due until its cooldown is over, and each check that finds no head is counted
	ASSERT_FALSE (frontier_scan.ready (now));
	ASSERT_FALSE (frontier_scan.ready (now + 250ms));
	ASSERT_EQ (2, ctx.stats.count (nano::stat::type::bootstrap_frontier_scan, nano::stat::detail::next_none));
	ASSERT_TRUE (frontier_scan.ready (now + 250ms + 1ms));

	// Handing it out then starts the cooldown again, from that time
	ASSERT_EQ (start, frontier_scan.next (now + 250ms + 1ms));
	ASSERT_FALSE (frontier_scan.ready (now + 250ms + 1ms));
	ASSERT_TRUE (frontier_scan.ready (now + 500ms + 2ms));
}
