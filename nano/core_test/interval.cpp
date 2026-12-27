#include <nano/lib/interval.hpp>

#include <gtest/gtest.h>

#include <chrono>

using namespace std::chrono_literals;

TEST (interval, reset)
{
	nano::interval interval;

	// First elapse always fires
	ASSERT_TRUE (interval.elapse (1min));

	// Immediate second call should not fire
	ASSERT_FALSE (interval.elapse (1min));

	// After reset, next elapse should fire immediately
	interval.reset ();
	ASSERT_TRUE (interval.elapse (1min));
}

TEST (interval_mt, reset)
{
	nano::interval_mt interval;

	ASSERT_TRUE (interval.elapse (1min));
	ASSERT_FALSE (interval.elapse (1min));

	interval.reset ();
	ASSERT_TRUE (interval.elapse (1min));
}
