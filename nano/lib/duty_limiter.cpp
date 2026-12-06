#include <nano/lib/assert.hpp>
#include <nano/lib/duty_limiter.hpp>

#include <algorithm>

namespace
{
// Nanoseconds of work the limit allows per second of wall time
std::size_t compute_rate (nano::duty_limit limit)
{
	return limit.percent * 10'000'000;
}
}

nano::duty_limiter::duty_limiter (nano::duty_limit limit, clock::time_point now) :
	bucket{ compute_rate (limit), /* burst ratio */ 1.0, now }
{
}

nano::limiter_result nano::duty_limiter::ready (clock::time_point now) const
{
	// What the work costs is only known once it is done, so any positive balance lets it start
	auto const wait = bucket.time_to_consume (1, now);
	bool const granted = wait == std::chrono::milliseconds::zero ();
	return { granted, wait };
}

void nano::duty_limiter::charge (std::chrono::nanoseconds worked, clock::time_point now)
{
	debug_assert (worked >= std::chrono::nanoseconds::zero ());

	auto const tokens = std::max<std::chrono::nanoseconds::rep> (worked.count (), 0);
	auto const started = now - worked;

	// Charged as of when the work started, so what it earned while it ran counts in full and only what was banked before is capped
	bucket.force_consume (static_cast<std::size_t> (tokens), started);
}

std::chrono::nanoseconds nano::duty_limiter::available (clock::time_point now) const
{
	auto const tokens = bucket.available (now);
	return std::chrono::nanoseconds{ static_cast<std::chrono::nanoseconds::rep> (tokens) };
}

std::chrono::nanoseconds nano::duty_limiter::capacity () const
{
	auto const tokens = bucket.capacity ();
	return std::chrono::nanoseconds{ static_cast<std::chrono::nanoseconds::rep> (tokens) };
}
