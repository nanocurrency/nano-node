#include <nano/lib/duty_limiter.hpp>

#include <gtest/gtest.h>

#include <chrono>

using namespace std::chrono_literals;

namespace
{
using test_clock = nano::duty_limiter::clock;
}

/*
 * Without a limit work may always start, however much time was charged
 */
TEST (duty_limiter, unlimited)
{
	auto const now = test_clock::now ();
	nano::duty_limiter limiter{ nano::duty_limit::unlimited (), now };

	// Nothing has been charged yet
	ASSERT_TRUE (limiter.ready (now));

	// An hour of work charged at once owes no rest
	limiter.charge (1h, now);
	ASSERT_TRUE (limiter.ready (now));
}

/*
 * A stretch of work longer than the allowance is followed by its rest right away: at 10% the allowance is 100ms and 500ms of work earn another 50ms while they run, which leaves 350ms owed and takes 3.5s to earn back
 */
TEST (duty_limiter, rest_follows_work)
{
	auto const start = test_clock::now ();
	nano::duty_limiter limiter{ nano::duty_limit{ .percent = 10 }, start };

	// A fresh limiter holds its full allowance
	ASSERT_TRUE (limiter.ready (start));
	ASSERT_EQ (limiter.available (start), 100ms);

	// The work ran from the start for 500ms and is charged when it ends
	auto const end = start + 500ms;
	limiter.charge (500ms, end);

	// The next stretch has to wait until the 350ms owed and a little more are earned back
	auto const result = limiter.ready (end);
	ASSERT_FALSE (result);
	ASSERT_EQ (result.retry_after, 3501ms);
	ASSERT_EQ (limiter.available (end), 0ms);

	// Nothing is owed after 3.5s, but the balance is not positive yet
	ASSERT_FALSE (limiter.ready (end + 3500ms));
	ASSERT_TRUE (limiter.ready (end + 3501ms));
}

/*
 * Stretches that each wait for the limiter settle at the configured share: at 10% every 500ms of work is followed by 4.5s of rest
 */
TEST (duty_limiter, steady_share)
{
	auto now = test_clock::now ();
	nano::duty_limiter limiter{ nano::duty_limit{ .percent = 10 }, now };

	// The first stretch spends the allowance the limiter starts with, so its rest is shorter
	now += 500ms;
	limiter.charge (500ms, now);
	auto const first = limiter.ready (now);
	ASSERT_FALSE (first);
	ASSERT_EQ (first.retry_after, 3501ms);
	now += first.retry_after;

	// From then on nothing is banked and each stretch rests nine times as long as it worked
	for (int cycle = 0; cycle < 3; ++cycle)
	{
		ASSERT_TRUE (limiter.ready (now));

		now += 500ms;
		limiter.charge (500ms, now);

		auto const result = limiter.ready (now);
		ASSERT_FALSE (result);
		ASSERT_EQ (result.retry_after, 4500ms);
		now += result.retry_after;
	}
}

/*
 * After idling, short stretches run back to back while the allowance lasts and no longer: at 10% three 30ms stretches fit the 100ms allowance and the fourth owes a rest
 */
TEST (duty_limiter, allowance_after_idle)
{
	auto now = test_clock::now ();
	nano::duty_limiter limiter{ nano::duty_limit{ .percent = 10 }, now };

	// Each stretch earns 3ms while it runs, so three of them leave 19ms of the allowance
	for (int stretch = 0; stretch < 3; ++stretch)
	{
		now += 30ms;
		limiter.charge (30ms, now);
		ASSERT_TRUE (limiter.ready (now));
	}
	ASSERT_EQ (limiter.available (now), 19ms);

	// The fourth overdraws by 8ms, which takes 80ms to earn back
	now += 30ms;
	limiter.charge (30ms, now);
	auto const result = limiter.ready (now);
	ASSERT_FALSE (result);
	ASSERT_EQ (result.retry_after, 81ms);
}

/*
 * Time is charged whether or not work was allowed to start, so work done while a rest is owed makes the rest longer
 */
TEST (duty_limiter, charge_while_owing)
{
	auto const start = test_clock::now ();
	nano::duty_limiter limiter{ nano::duty_limit{ .percent = 10 }, start };

	// 500ms of work leaves 350ms owed
	limiter.charge (500ms, start + 500ms);
	ASSERT_FALSE (limiter.ready (start + 500ms));

	// Another 200ms of work right after earns 20ms back and adds 200ms, leaving 530ms owed
	limiter.charge (200ms, start + 700ms);
	auto const result = limiter.ready (start + 700ms);
	ASSERT_FALSE (result);
	ASSERT_EQ (result.retry_after, 5301ms);
}

/*
 * At 100% a task that works without pause never has to rest, however long a single stretch is
 */
TEST (duty_limiter, full_share)
{
	auto now = test_clock::now ();
	nano::duty_limiter limiter{ nano::duty_limit{ .percent = 100 }, now };

	// Every stretch earns back while it runs exactly what it is charged, also one far longer than the second the limiter can bank
	for (std::chrono::milliseconds const stretch : { 500ms, 2000ms, 30'000ms, 500ms })
	{
		now += stretch;
		limiter.charge (stretch, now);
		ASSERT_TRUE (limiter.ready (now));
		ASSERT_EQ (limiter.available (now), 1s);
	}
}

/*
 * Time is charged to the nanosecond, so a task that works in steps far shorter than a millisecond is held to its share like any other
 */
TEST (duty_limiter, short_stretches)
{
	auto const now = test_clock::now ();
	nano::duty_limiter limiter{ nano::duty_limit{ .percent = 10 }, now };

	// A hundred stretches of just under a microsecond each
	for (int stretch = 0; stretch < 100; ++stretch)
	{
		limiter.charge (999ns, now);
	}

	// All of them came off the 100ms allowance
	ASSERT_EQ (limiter.available (now), 100ms - 99'900ns);
}

/*
 * The capacity is the work a full allowance covers, a second's worth of the share: 100ms at 10%, a whole second at 100%, and nothing without a limit
 */
TEST (duty_limiter, capacity)
{
	nano::duty_limiter tenth{ nano::duty_limit{ .percent = 10 } };
	ASSERT_EQ (tenth.capacity (), 100ms);

	nano::duty_limiter full{ nano::duty_limit{ .percent = 100 } };
	ASSERT_EQ (full.capacity (), 1s);

	nano::duty_limiter unlimited{ nano::duty_limit::unlimited () };
	ASSERT_EQ (unlimited.capacity (), 0ns);
}

/*
 * Stretches longer than the second of work-time the limiter can bank settle at the configured share too: at 10% every 2s of work is followed by 18s of rest
 */
TEST (duty_limiter, long_stretches)
{
	auto now = test_clock::now ();
	nano::duty_limiter limiter{ nano::duty_limit{ .percent = 10 }, now };

	// The first stretch spends the allowance the limiter starts with, so its rest is shorter
	now += 2s;
	limiter.charge (2s, now);
	auto const first = limiter.ready (now);
	ASSERT_FALSE (first);
	ASSERT_EQ (first.retry_after, 17'001ms);
	now += first.retry_after;

	// From then on each stretch earns 200ms while it runs, twice what the limiter can bank, and all of it counts
	for (int cycle = 0; cycle < 3; ++cycle)
	{
		ASSERT_TRUE (limiter.ready (now));

		now += 2s;
		limiter.charge (2s, now);

		auto const result = limiter.ready (now);
		ASSERT_FALSE (result);
		ASSERT_EQ (result.retry_after, 18'000ms);
		now += result.retry_after;
	}
}
