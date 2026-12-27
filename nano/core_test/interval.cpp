#include <nano/lib/interval.hpp>

#include <gtest/gtest.h>

#include <chrono>

using namespace std::chrono_literals;

namespace
{
// The steady clock counts from boot, so this is what it reads on a machine that has been up for a minute
nano::interval::clock::time_point constexpr just_booted{ 1min };
}

/*
 * A reset makes the next elapse succeed at once, also on a machine that has been up for less than the target
 */
TEST (interval, reset)
{
	nano::interval interval;

	// The first elapse succeeds and the next one has to wait for the target
	ASSERT_TRUE (interval.elapse (10min, just_booted));
	ASSERT_FALSE (interval.elapse (10min, just_booted));

	// After a reset it succeeds at the same moment, and the wait starts again
	interval.reset ();
	ASSERT_TRUE (interval.elapse (10min, just_booted));
	ASSERT_FALSE (interval.elapse (10min, just_booted));
}

/*
 * A reset of the thread-safe interval does the same
 */
TEST (interval_mt, reset)
{
	nano::interval_mt interval;

	// The first elapse succeeds and the next one has to wait for the target
	ASSERT_TRUE (interval.elapse (10min, just_booted));
	ASSERT_FALSE (interval.elapse (10min, just_booted));

	// After a reset it succeeds at the same moment, and the wait starts again
	interval.reset ();
	ASSERT_TRUE (interval.elapse (10min, just_booted));
	ASSERT_FALSE (interval.elapse (10min, just_booted));
}

/*
 * The first elapse succeeds on a machine that has been up for less than the target, and the next one once the target has passed since
 */
TEST (interval, first_elapse)
{
	nano::interval interval;

	// The first elapse succeeds although the clock has not counted up to the target yet
	ASSERT_TRUE (interval.elapse (10min, just_booted));

	// The next one waits for the target to pass, counted from the first
	ASSERT_FALSE (interval.elapse (10min, just_booted + 10min - 1ns));
	ASSERT_TRUE (interval.elapse (10min, just_booted + 10min));
}

/*
 * The first elapse of the thread-safe interval does the same
 */
TEST (interval_mt, first_elapse)
{
	nano::interval_mt interval;

	// The first elapse succeeds although the clock has not counted up to the target yet
	ASSERT_TRUE (interval.elapse (10min, just_booted));

	// The next one waits for the target to pass, counted from the first
	ASSERT_FALSE (interval.elapse (10min, just_booted + 10min - 1ns));
	ASSERT_TRUE (interval.elapse (10min, just_booted + 10min));
}
