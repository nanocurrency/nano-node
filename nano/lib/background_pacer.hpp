#pragma once

#include <nano/lib/container_info.hpp>
#include <nano/lib/duty_limiter.hpp>
#include <nano/lib/rate_limiting.hpp>

#include <chrono>
#include <cstddef>
#include <optional>

namespace nano
{
// Result of asking a pacer to let a batch in, contextually convertible to bool (true = entered)
struct pacer_result
{
	bool entered{ false };
	// Time until retry is worthwhile; zero when entered or when the pacer did the waiting
	std::chrono::milliseconds retry_after{ 0 };
	// Whether the rate limit held the batch back
	bool rate_limited{ false };
	// Whether the duty limit held the batch back
	bool duty_limited{ false };

	explicit operator bool () const
	{
		return entered;
	}
};

/**
 * Paces batches of background work, so that the machine is left to more important work.
 * Two limits apply together: how many items are processed per second and what share of wall time the batches take.
 * A batch runs between enter and leave. Not thread-safe; the lock its user waits with guards it.
 */
class background_pacer final
{
public:
	using clock = std::chrono::steady_clock;

	// The `now` parameters default to the current time; tests may inject timestamps for deterministic behavior

	background_pacer (nano::rate_limit rate_limit, nano::duty_limit duty_limit, clock::time_point now = clock::now ());

	// Waits on the condition until a batch of `count` items may run; the result is false once `stop` holds, the batch must not run then
	template <typename Lock, typename Condition, typename Stop>
	nano::pacer_result enter (std::size_t count, Lock & lock, Condition & condition, Stop stop);

	// Attempts to enter a batch of `count` items without waiting; on failure includes how long until retry is worthwhile
	nano::pacer_result try_enter (std::size_t count, clock::time_point now = clock::now ());

	// Leaves the batch and charges the time it took, which is returned
	std::chrono::nanoseconds leave (clock::time_point now = clock::now ());

	nano::container_info container_info () const;

private:
	// Items per second
	nano::rate_limiter_st rate;

	// Share of wall time spent inside batches
	nano::duty_limiter duty;

	// When the running batch was entered, empty between batches
	std::optional<clock::time_point> enter_timestamp;
};
}

template <typename Lock, typename Condition, typename Stop>
nano::pacer_result nano::background_pacer::enter (std::size_t count, Lock & lock, Condition & condition, Stop stop)
{
	nano::pacer_result result;
	while (!stop ())
	{
		auto const attempt = try_enter (count);
		if (attempt)
		{
			result.entered = true;
			return result;
		}

		// Keep which limits held the batch back, more than one may over the retries
		result.rate_limited |= attempt.rate_limited;
		result.duty_limited |= attempt.duty_limited;

		// Only a stop ends the wait early
		condition.wait_for (lock, attempt.retry_after, stop);
	}

	return result;
}
