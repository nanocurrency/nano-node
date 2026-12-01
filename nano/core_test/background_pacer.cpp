#include <nano/lib/background_pacer.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

using namespace std::chrono_literals;

namespace
{
using test_clock = nano::background_pacer::clock;
}

/*
 * Without limits every batch enters at once, and leaving reports the time the batch took
 */
TEST (background_pacer, unlimited)
{
	auto now = test_clock::now ();
	nano::background_pacer pacer{ nano::rate_limit::unlimited (), nano::duty_limit::unlimited (), now };

	// Batches of any size and length follow each other without a wait
	for (int batch = 0; batch < 3; ++batch)
	{
		ASSERT_TRUE (pacer.try_enter (1'000'000, now));
		now += 10s;
		ASSERT_EQ (pacer.leave (now), 10s);
	}
}

/*
 * The rate limit holds a batch back until its items are available: at 100 items per second a second batch of 60 waits for the 20 it is short of
 */
TEST (background_pacer, rate_limit)
{
	auto const now = test_clock::now ();
	nano::background_pacer pacer{ nano::rate_limit{ .rate = 100 }, nano::duty_limit::unlimited (), now };

	// The first batch takes 60 of the 100 items the limit starts with
	ASSERT_TRUE (pacer.try_enter (60, now));
	pacer.leave (now);

	// The 40 that remain do not cover the second batch, the missing 20 take 200ms
	auto const result = pacer.try_enter (60, now);
	ASSERT_FALSE (result);
	ASSERT_EQ (result.retry_after, 200ms);
	ASSERT_TRUE (result.rate_limited);
	ASSERT_FALSE (result.duty_limited);

	// A refused attempt takes nothing, so the batch enters as soon as the wait is over
	ASSERT_FALSE (pacer.try_enter (60, now + 199ms));
	ASSERT_TRUE (pacer.try_enter (60, now + 200ms));
}

/*
 * The duty limit makes the next batch rest after a slow one: at 10% a batch that took 500ms holds the next one back for 4s
 */
TEST (background_pacer, duty_limit)
{
	auto const start = test_clock::now ();
	nano::background_pacer pacer{ nano::rate_limit::unlimited (), nano::duty_limit{ .percent = 10 }, start };

	// The first batch enters at once and takes 500ms
	ASSERT_TRUE (pacer.try_enter (1, start));
	auto const end = start + 500ms;
	ASSERT_EQ (pacer.leave (end), 500ms);

	// The 100ms allowance covers part of it, the other 400ms are owed and take 4s to earn back
	auto const result = pacer.try_enter (1, end);
	ASSERT_FALSE (result);
	ASSERT_EQ (result.retry_after, 4001ms);
	ASSERT_TRUE (result.duty_limited);
	ASSERT_FALSE (result.rate_limited);

	// The next batch enters once nothing is owed
	ASSERT_FALSE (pacer.try_enter (1, end + 4000ms));
	ASSERT_TRUE (pacer.try_enter (1, end + 4001ms));
}

/*
 * With both limits set a batch waits for whichever takes longer: for its items after a quick batch, for the rest owed after a slow one
 */
TEST (background_pacer, both_limits)
{
	auto now = test_clock::now ();
	nano::background_pacer pacer{ nano::rate_limit{ .rate = 10 }, nano::duty_limit{ .percent = 10 }, now };

	// A batch that takes no time owes no rest, but it used all 10 items and the next one waits a second for its own
	ASSERT_TRUE (pacer.try_enter (10, now));
	pacer.leave (now);
	auto const quick = pacer.try_enter (10, now);
	ASSERT_FALSE (quick);
	ASSERT_EQ (quick.retry_after, 1000ms);
	ASSERT_TRUE (quick.rate_limited);
	ASSERT_FALSE (quick.duty_limited);

	// A batch that takes 500ms has its next items back within that time, but owes 4s of rest
	now += 1000ms;
	ASSERT_TRUE (pacer.try_enter (10, now));
	now += 500ms;
	pacer.leave (now);
	auto const slow = pacer.try_enter (10, now);
	ASSERT_FALSE (slow);
	ASSERT_EQ (slow.retry_after, 4001ms);
	ASSERT_TRUE (slow.duty_limited);
	ASSERT_FALSE (slow.rate_limited);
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

	// 1000 items per second, all of them taken by a first batch that nothing holds back
	auto const before = test_clock::now ();
	nano::background_pacer by_rate{ nano::rate_limit{ .rate = 1000 }, nano::duty_limit::unlimited () };
	auto const first = by_rate.enter (1000, lock, condition, stop);
	ASSERT_TRUE (first);
	ASSERT_FALSE (first.rate_limited);
	ASSERT_FALSE (first.duty_limited);
	by_rate.leave ();

	// The second batch needs 100 items, which take 100ms to refill
	auto const second = by_rate.enter (100, lock, condition, stop);
	ASSERT_TRUE (second);
	ASSERT_TRUE (second.rate_limited);
	ASSERT_FALSE (second.duty_limited);
	ASSERT_TRUE (lock.owns_lock ());

	// Measured from before the first batch, so the bound holds however slowly the test runs
	ASSERT_GE (test_clock::now () - before, 100ms);

	// At 10% a batch that ran for the last 110ms overdraws the 100ms allowance by 10ms, which takes 100ms to earn back
	auto const now = test_clock::now ();
	nano::background_pacer by_duty{ nano::rate_limit::unlimited (), nano::duty_limit{ .percent = 10 }, now - 110ms };
	ASSERT_TRUE (by_duty.try_enter (1, now - 110ms));
	by_duty.leave (now);

	// The next batch waits for that and names the duty limit
	auto const rested = by_duty.enter (1, lock, condition, stop);
	ASSERT_TRUE (rested);
	ASSERT_TRUE (rested.duty_limited);
	ASSERT_FALSE (rested.rate_limited);
	ASSERT_GE (test_clock::now () - now, 100ms);
}

/*
 * A stop request ends the wait: the result of enter is false and the batch does not run, from within the wait when the request comes later and at once when it already holds
 */
TEST (background_pacer, enter_stopped)
{
	std::mutex mutex;
	std::condition_variable condition;
	bool stopped{ false };
	auto const stop = [&stopped] { return stopped; };

	// A batch that ran for the last hour owes days of rest at 1%
	auto const now = test_clock::now ();
	nano::background_pacer pacer{ nano::rate_limit::unlimited (), nano::duty_limit{ .percent = 1 }, now - 1h };
	ASSERT_TRUE (pacer.try_enter (1, now - 1h));
	pacer.leave (now);

	// The other thread gets the mutex only while this one waits inside enter, so the stop arrives during the wait
	std::unique_lock lock{ mutex };
	std::thread stopper{ [&] {
		std::lock_guard guard{ mutex };
		stopped = true;
		condition.notify_all ();
	} };
	auto const entered = pacer.enter (1, lock, condition, stop);
	stopper.join ();
	ASSERT_FALSE (entered);

	// The result still names the limit it was waiting for
	ASSERT_TRUE (entered.duty_limited);
	ASSERT_FALSE (entered.rate_limited);

	// With the stop holding, a pacer that would let the batch in refuses it too
	nano::background_pacer idle{ nano::rate_limit::unlimited (), nano::duty_limit::unlimited () };
	ASSERT_FALSE (idle.enter (1, lock, condition, stop));

	// Neither pacer entered a batch, which a second entry without a leave in between would trip over
	ASSERT_TRUE (idle.try_enter (1));
}
