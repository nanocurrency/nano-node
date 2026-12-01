#include <nano/lib/assert.hpp>
#include <nano/lib/background_pacer.hpp>

nano::background_pacer::background_pacer (nano::rate_limit rate_limit, nano::duty_limit duty_limit, clock::time_point now) :
	rate{ rate_limit, now },
	duty{ duty_limit, now }
{
}

nano::pacer_result nano::background_pacer::try_enter (std::size_t count, clock::time_point now)
{
	debug_assert (!enter_timestamp.has_value ());

	// The rest owed for earlier batches comes first, the items keep refilling meanwhile
	auto const rested = duty.ready (now);
	if (!rested)
	{
		return { .retry_after = rested.retry_after, .duty_limited = true };
	}

	auto const allowed = rate.consume (count, now);
	if (!allowed)
	{
		return { .retry_after = allowed.retry_after, .rate_limited = true };
	}

	enter_timestamp = now;
	return { .entered = true };
}

std::chrono::nanoseconds nano::background_pacer::leave (clock::time_point now)
{
	debug_assert (enter_timestamp.has_value ());

	auto const elapsed = now - enter_timestamp.value_or (now);
	enter_timestamp.reset ();
	duty.charge (elapsed, now);
	return elapsed;
}

nano::container_info nano::background_pacer::container_info () const
{
	auto const items = rate.available ();
	auto const microseconds = std::chrono::duration_cast<std::chrono::microseconds> (duty.available ()).count ();

	nano::container_info info;
	info.put ("rate", items);
	info.put ("duty", static_cast<std::size_t> (microseconds));
	return info;
}
