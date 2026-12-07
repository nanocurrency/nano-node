#include <nano/lib/background_pacer.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>

using namespace std::chrono_literals;

namespace
{
using test_clock = nano::background_pacer::clock;

// A demand for the blocking enter that never changes
auto fixed_demand (std::size_t count)
{
	return [count] { return count; };
}
}

/*
 * Without limits every batch enters at once, and leaving reports the time the batch took
 */
TEST (background_pacer, unlimited)
{
	auto now = test_clock::now ();
	nano::background_pacer pacer{ {}, now };

	// Batches of any size and length follow each other without a wait
	for (int batch = 0; batch < 3; ++batch)
	{
		auto ticket = pacer.try_enter (1'000'000, now);
		ASSERT_TRUE (ticket);
		now += 10s;
		ASSERT_EQ (ticket.leave (1'000'000, now), 10s);
	}
}

/*
 * The rate limit holds a batch back until its items are available: at 100 items per second a second batch of 60 waits for the 20 it is short of
 */
TEST (background_pacer, rate_limit)
{
	auto const now = test_clock::now ();
	nano::background_pacer pacer{ { .rate_limit = 100 }, now };

	// The first batch processes 60 of the 100 items the limit starts with
	auto first = pacer.try_enter (60, now);
	ASSERT_TRUE (first);
	first.leave (60, now);

	// The 40 that remain do not cover the second batch, the missing 20 take 200ms
	auto const refused = pacer.try_enter (60, now);
	ASSERT_FALSE (refused);
	ASSERT_EQ (refused.retry_after, 200ms);
	ASSERT_TRUE (refused.rate_limited);
	ASSERT_FALSE (refused.duty_limited);

	// A refused attempt takes nothing, so the batch enters as soon as the wait is over
	ASSERT_FALSE (pacer.try_enter (60, now + 199ms));
	auto second = pacer.try_enter (60, now + 200ms);
	ASSERT_TRUE (second);
	second.leave (60, now + 200ms);
}

/*
 * A batch pays for the items it processed, not the ones it asked for: one that asked for 60 and processed 10, or none, leaves the rest for the next batch
 */
TEST (background_pacer, rate_charged_on_leave)
{
	auto const now = test_clock::now ();
	nano::background_pacer pacer{ { .rate_limit = 100 }, now };

	// Asked for 60 but found only 10 to process
	auto partial = pacer.try_enter (60, now);
	ASSERT_TRUE (partial);
	partial.leave (10, now);

	// Asked for 60 and found nothing at all
	auto empty = pacer.try_enter (60, now);
	ASSERT_TRUE (empty);
	empty.leave (0, now);

	// 90 of the 100 are left, enough for a batch of 90 right away and not a single item more
	ASSERT_FALSE (pacer.try_enter (91, now));
	auto full = pacer.try_enter (90, now);
	ASSERT_TRUE (full);
	full.leave (90, now);
}

/*
 * The duty limit makes the next batch rest after a slow one: at 10% a batch that took 500ms holds the next one back for 3.5s
 */
TEST (background_pacer, duty_limit)
{
	auto const start = test_clock::now ();
	nano::background_pacer pacer{ { .duty_limit = 10 }, start };

	// The first batch enters at once and takes 500ms
	auto first = pacer.try_enter (1, start);
	ASSERT_TRUE (first);
	auto const end = start + 500ms;
	ASSERT_EQ (first.leave (1, end), 500ms);

	// The 100ms allowance and the 50ms earned while it ran cover part of it, the other 350ms are owed and take 3.5s to earn back
	auto const refused = pacer.try_enter (1, end);
	ASSERT_FALSE (refused);
	ASSERT_EQ (refused.retry_after, 3501ms);
	ASSERT_TRUE (refused.duty_limited);
	ASSERT_FALSE (refused.rate_limited);

	// The next batch enters once nothing is owed
	ASSERT_FALSE (pacer.try_enter (1, end + 3500ms));
	auto second = pacer.try_enter (1, end + 3501ms);
	ASSERT_TRUE (second);
	second.leave (1, end + 3501ms);
}

/*
 * With both limits set a batch waits for whichever takes longer: for its items after a quick batch, for the rest owed after a slow one
 */
TEST (background_pacer, both_limits)
{
	auto now = test_clock::now ();
	nano::background_pacer pacer{ { .rate_limit = 10, .duty_limit = 10 }, now };

	// A batch that takes no time owes no rest, but it used all 10 items and the next one waits a second for its own
	auto first = pacer.try_enter (10, now);
	ASSERT_TRUE (first);
	first.leave (10, now);
	auto const quick = pacer.try_enter (10, now);
	ASSERT_FALSE (quick);
	ASSERT_EQ (quick.retry_after, 1000ms);
	ASSERT_TRUE (quick.rate_limited);
	ASSERT_FALSE (quick.duty_limited);

	// A batch that takes 500ms owes 3.5s of rest, longer than the wait for its next items
	now += 1000ms;
	auto second = pacer.try_enter (10, now);
	ASSERT_TRUE (second);
	now += 500ms;
	second.leave (10, now);
	auto const slow = pacer.try_enter (10, now);
	ASSERT_FALSE (slow);
	ASSERT_EQ (slow.retry_after, 3501ms);
	ASSERT_TRUE (slow.duty_limited);
	ASSERT_FALSE (slow.rate_limited);
}

/*
 * A ticket dropped without leaving still charges its batch, for the time until it was dropped and the items it asked for, and charges it once however often it was moved
 */
TEST (background_pacer, dropped_ticket)
{
	// At 1% a batch that ran for the last hour owes days of rest, and at 100 items per second asking for all 100 leaves none
	auto const now = test_clock::now ();
	nano::background_pacer pacer{ { .rate_limit = 100, .duty_limit = 1 }, now - 1h };
	{
		auto ticket = pacer.try_enter (100, now - 1h);
		ASSERT_TRUE (ticket);

		// Moving the ticket hands over the batch, so the moved-from one charges nothing when it goes
		auto moved = std::move (ticket);
	}

	// The hour was charged to the duty limit
	auto const refused = pacer.try_enter (1, test_clock::now ());
	ASSERT_FALSE (refused);
	ASSERT_TRUE (refused.duty_limited);
	ASSERT_GE (refused.retry_after, 24h);

	// A separate pacer with only the rate limit shows the items were charged exactly once, refilling one second's worth brings them all back
	nano::background_pacer items{ { .rate_limit = 100 }, now };
	{
		auto ticket = items.try_enter (100, now);
		auto moved = std::move (ticket);
	}
	ASSERT_FALSE (items.try_enter (100, test_clock::now ()));
	auto refilled = items.try_enter (100, test_clock::now () + 1s);
	ASSERT_TRUE (refilled);
	refilled.leave (0, test_clock::now () + 1s);
}

/*
 * Batches may overlap, each is charged for its own time when it leaves: at 10% two batches of 100ms that ran side by side owe 90ms between them, 900ms of rest
 */
TEST (background_pacer, batches_overlap)
{
	auto const start = test_clock::now ();
	nano::background_pacer pacer{ { .duty_limit = 10 }, start };

	// Both enter before either leaves
	auto first = pacer.try_enter (1, start);
	auto second = pacer.try_enter (1, start);
	ASSERT_TRUE (first);
	ASSERT_TRUE (second);

	// Together they took 200ms against the 100ms allowance and the 10ms it earned meanwhile
	auto const end = start + 100ms;
	first.leave (1, end);
	second.leave (1, end);
	auto const refused = pacer.try_enter (1, end);
	ASSERT_FALSE (refused);
	ASSERT_EQ (refused.retry_after, 901ms);
}

/*
 * The blocking enter waits out a limit on the caller's condition variable, then lets the batch run with the lock held again and reports which limit it waited for
 */
TEST (background_pacer, enter_waits)
{
	std::mutex mutex;
	std::condition_variable condition;
	std::unique_lock lock{ mutex };
	auto const stop = [] { return false; };

	// 1000 items per second, all of them processed by a first batch that nothing holds back
	auto const before = test_clock::now ();
	nano::background_pacer by_rate{ { .rate_limit = 1000 } };
	auto first = by_rate.enter (fixed_demand (1000), lock, condition, stop);
	ASSERT_TRUE (first);
	ASSERT_FALSE (first.rate_limited);
	ASSERT_FALSE (first.duty_limited);
	first.leave (1000);

	// The second batch needs 100 items, which take 100ms to refill
	auto second = by_rate.enter (fixed_demand (100), lock, condition, stop);
	ASSERT_TRUE (second);
	ASSERT_TRUE (second.rate_limited);
	ASSERT_FALSE (second.duty_limited);
	ASSERT_TRUE (lock.owns_lock ());
	second.leave (100);

	// Measured from before the first batch, so the bound holds however slowly the test runs
	ASSERT_GE (test_clock::now () - before, 100ms);

	// At 10% a batch that ran for the last 120ms overdraws the 100ms allowance and the 12ms it earned meanwhile by 8ms, which takes 80ms to earn back
	auto const now = test_clock::now ();
	nano::background_pacer by_duty{ { .duty_limit = 10 }, now - 120ms };
	auto earlier = by_duty.try_enter (1, now - 120ms);
	ASSERT_TRUE (earlier);
	earlier.leave (1, now);

	// The next batch waits for that and names the duty limit
	auto rested = by_duty.enter (fixed_demand (1), lock, condition, stop);
	ASSERT_TRUE (rested);
	ASSERT_TRUE (rested.duty_limited);
	ASSERT_FALSE (rested.rate_limited);
	ASSERT_GE (test_clock::now () - now, 80ms);
	rested.leave (1);
}

/*
 * A stop request ends the wait: the ticket of enter is false and the batch does not run, from within the wait when the request comes later and at once when it already holds
 */
TEST (background_pacer, enter_stopped)
{
	std::mutex mutex;
	std::condition_variable condition;
	bool stopped{ false };
	auto const stop = [&stopped] { return stopped; };

	// A batch that ran for the last hour owes days of rest at 1%
	auto const now = test_clock::now ();
	nano::background_pacer pacer{ { .duty_limit = 1 }, now - 1h };
	auto earlier = pacer.try_enter (1, now - 1h);
	ASSERT_TRUE (earlier);
	earlier.leave (1, now);

	// The other thread gets the mutex only while this one waits inside enter, so the stop arrives during the wait
	std::unique_lock lock{ mutex };
	std::thread stopper{ [&] {
		std::lock_guard guard{ mutex };
		stopped = true;
		condition.notify_all ();
	} };
	auto const ticket = pacer.enter (fixed_demand (1), lock, condition, stop);
	stopper.join ();
	ASSERT_FALSE (ticket);

	// The ticket still names the limit it was waiting for
	ASSERT_TRUE (ticket.duty_limited);
	ASSERT_FALSE (ticket.rate_limited);

	// With the stop holding, a pacer that would let the batch in refuses it too
	nano::background_pacer idle{ {} };
	ASSERT_FALSE (idle.enter (fixed_demand (1), lock, condition, stop));
}

/*
 * The items that refill while a batch runs count for the next one: at 100 items per second batches of 100 that take a second each follow one another without a wait, and after a batch that took half a second the next one waits for the other half
 */
TEST (background_pacer, rate_refills_during_batch)
{
	auto now = test_clock::now ();
	nano::background_pacer pacer{ { .rate_limit = 100 }, now };

	// Each batch processes every item the limit holds and takes as long as they take to refill
	for (int batch = 0; batch < 3; ++batch)
	{
		auto ticket = pacer.try_enter (100, now);
		ASSERT_TRUE (ticket);
		now += 1s;
		ticket.leave (100, now);
	}

	// A batch half as long has half of its items back when it leaves
	auto quick = pacer.try_enter (100, now);
	ASSERT_TRUE (quick);
	now += 500ms;
	quick.leave (100, now);
	auto const refused = pacer.try_enter (100, now);
	ASSERT_FALSE (refused);
	ASSERT_EQ (refused.retry_after, 500ms);
	ASSERT_TRUE (refused.rate_limited);
	ASSERT_FALSE (refused.duty_limited);
}

/*
 * The blocking enter takes a lower demand when a notification finds one: a batch waiting for more items than the pacer holds enters at once for a demand that has fallen to what it holds, gives up without running once the demand has fallen to nothing, and does not wait for a demand that has grown
 */
TEST (background_pacer, enter_follows_demand)
{
	std::mutex mutex;
	std::condition_variable condition;
	std::size_t demand{ 100 };
	auto const current = [&demand] { return demand; };
	auto const stop = [] { return false; };

	// 10 items per second with room for 100, of which a first batch processes 95, so a batch of 100 would wait 9.5s
	nano::background_pacer pacer{ { .rate_limit = 10, .burst_ratio = 10.0 } };
	auto first = pacer.try_enter (95);
	ASSERT_TRUE (first);
	first.leave (95);

	// The other thread gets the mutex only while this one waits inside enter, and lowers the demand to the 5 items left
	std::unique_lock lock{ mutex };
	std::thread lower{ [&] {
		std::lock_guard guard{ mutex };
		demand = 5;
		condition.notify_all ();
	} };
	auto const before = test_clock::now ();
	auto ticket = pacer.enter (current, lock, condition, stop);
	lower.join ();

	// The batch entered for the lower demand, long before the higher one could have been met, and knows it was held back
	ASSERT_TRUE (ticket);
	ASSERT_EQ (ticket.count, 5u);
	ASSERT_TRUE (ticket.rate_limited);
	ASSERT_LT (test_clock::now () - before, 5s);
	ticket.leave (5);

	// Waiting again for 100, the demand falls to nothing and the batch does not run
	demand = 100;
	std::thread drain{ [&] {
		std::lock_guard guard{ mutex };
		demand = 0;
		condition.notify_all ();
	} };
	auto const nothing = pacer.enter (current, lock, condition, stop);
	drain.join ();
	ASSERT_FALSE (nothing);
	ASSERT_TRUE (nothing.rate_limited);
	ASSERT_EQ (nothing.count, 0u);

	// With no demand from the start there is nothing to wait for
	ASSERT_FALSE (pacer.enter (fixed_demand (0), lock, condition, stop));

	// Waiting for 5 items, which take half a second, the demand grows to 50 and the batch still enters for the 5 it asked for
	demand = 5;
	std::thread raise{ [&] {
		std::lock_guard guard{ mutex };
		demand = 50;
		condition.notify_all ();
	} };
	auto grown = pacer.enter (current, lock, condition, stop);
	raise.join ();
	ASSERT_TRUE (grown);
	ASSERT_EQ (grown.count, 5u);
	grown.leave (5);
}
