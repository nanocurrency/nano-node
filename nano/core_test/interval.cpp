#include <nano/lib/interval.hpp>

#include <gtest/gtest.h>

#include <chrono>

using namespace std::chrono_literals;

/*
 * A reset makes the next elapse succeed at once
 */
TEST (interval, reset)
{
	nano::interval interval;
	auto const now = nano::interval::clock::now ();

	// The first elapse succeeds and the next one has to wait for the target
	ASSERT_TRUE (interval.elapse (1min, now));
	ASSERT_FALSE (interval.elapse (1min, now));

	// After a reset it succeeds at the same moment, and the wait starts again
	interval.reset ();
	ASSERT_TRUE (interval.elapse (1min, now));
	ASSERT_FALSE (interval.elapse (1min, now));
}

/*
 * A reset of the thread-safe interval does the same
 */
TEST (interval_mt, reset)
{
	nano::interval_mt interval;
	auto const now = nano::interval_mt::clock::now ();

	// The first elapse succeeds and the next one has to wait for the target
	ASSERT_TRUE (interval.elapse (1min, now));
	ASSERT_FALSE (interval.elapse (1min, now));

	// After a reset it succeeds at the same moment, and the wait starts again
	interval.reset ();
	ASSERT_TRUE (interval.elapse (1min, now));
	ASSERT_FALSE (interval.elapse (1min, now));
}
