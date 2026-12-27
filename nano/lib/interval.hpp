#pragma once

#include <chrono>
#include <mutex>

namespace nano
{
// Spaces out repeated work by telling when enough time has passed since the last round, not thread-safe
class interval
{
public:
	using clock = std::chrono::steady_clock;

	// True when target has passed since the last call that returned true
	template <typename Duration>
	bool elapse (Duration target, clock::time_point now = clock::now ());

	// Forgets the last call that returned true
	void reset ();

private:
	// When elapse last returned true
	clock::time_point last{};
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
	if (now - last >= target)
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
