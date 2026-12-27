#pragma once

#include <chrono>
#include <mutex>
#include <optional>

namespace nano
{
// Spaces out repeated work by telling when enough time has passed since the last round, not thread-safe
class interval
{
public:
	using clock = std::chrono::steady_clock;

	// True when target has passed since the last call that returned true, always true for the first call and the first after a reset
	template <typename Duration>
	bool elapse (Duration target, clock::time_point now = clock::now ());

	// Makes the next elapse return true, whatever its target
	void reset ();

private:
	// When elapse last returned true, empty before the first time and after a reset
	std::optional<clock::time_point> last;
};

// An interval that several threads can share
class interval_mt
{
public:
	using clock = interval::clock;

	// Same as interval::elapse, only one of several threads asking at once gets true
	template <typename Duration>
	bool elapse (Duration target, clock::time_point now = clock::now ());

	// Same as interval::reset
	void reset ();

private:
	std::mutex mutex;
	interval inner;
};
}

template <typename Duration>
bool nano::interval::elapse (Duration target, clock::time_point now)
{
	if (!last || now - last.value () >= target)
	{
		last = now;
		return true;
	}
	return false;
}

template <typename Duration>
bool nano::interval_mt::elapse (Duration target, clock::time_point now)
{
	std::lock_guard guard{ mutex };
	return inner.elapse (target, now);
}
