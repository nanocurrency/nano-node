#include <nano/lib/interval.hpp>

/*
 * interval
 */

void nano::interval::reset ()
{
	last = {};
}

/*
 * interval_mt
 */

void nano::interval_mt::reset ()
{
	std::lock_guard guard{ mutex };
	inner.reset ();
}
