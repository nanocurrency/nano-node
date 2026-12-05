#pragma once

#include <nano/lib/rate_limiting.hpp>

#include <chrono>
#include <cstddef>

namespace nano
{
/** Share of wall time a task may spend working; a percent of 0 disables limiting */
struct duty_limit
{
	std::size_t percent{ 0 };

	static constexpr duty_limit unlimited ()
	{
		return {};
	}
};

/**
 * Limits the share of wall time a task spends working.
 * The task charges the time each stretch of work took and may start the next one once nothing is owed, so a long stretch is followed by a rest in proportion.
 * A token bucket over time, where a token is a nanosecond of work. Not thread-safe.
 */
class duty_limiter final
{
public:
	using clock = nano::rate::token_bucket::clock;

	// The `now` parameters default to the current time; tests may inject timestamps for deterministic behavior

	explicit duty_limiter (nano::duty_limit limit, clock::time_point now = clock::now ());

	// Whether work may start; on failure includes how long until retry is worthwhile
	nano::limiter_result ready (clock::time_point now = clock::now ()) const;
	// Charges a stretch of work that ended at `now`, however much is still owed for earlier work
	void charge (std::chrono::nanoseconds worked, clock::time_point now = clock::now ());

	// Time that can still be worked before a rest is owed
	std::chrono::nanoseconds available (clock::time_point now = clock::now ()) const;
	// Time that can be worked in one go starting from a full allowance; zero without a limit
	std::chrono::nanoseconds capacity () const;

private:
	nano::rate::token_bucket bucket;
};
}
