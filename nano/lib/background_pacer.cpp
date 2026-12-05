#include <nano/lib/assert.hpp>
#include <nano/lib/background_pacer.hpp>

#include <utility>

using namespace std::chrono_literals;

/*
 * pacer_ticket
 */

nano::pacer_ticket::pacer_ticket (nano::background_pacer & pacer_a, std::size_t count_a, clock::time_point now) :
	pacer{ &pacer_a },
	entered{ true },
	enter_timestamp{ now },
	count{ count_a }
{
}

nano::pacer_ticket::pacer_ticket (std::chrono::milliseconds retry_after_a, bool rate_limited_a, bool duty_limited_a) :
	retry_after_m{ retry_after_a },
	rate_limited_m{ rate_limited_a },
	duty_limited_m{ duty_limited_a }
{
}

nano::pacer_ticket::pacer_ticket (pacer_ticket && other) noexcept :
	pacer{ std::exchange (other.pacer, nullptr) },
	entered{ other.entered },
	enter_timestamp{ other.enter_timestamp },
	count{ other.count },
	retry_after_m{ other.retry_after_m },
	rate_limited_m{ other.rate_limited_m },
	duty_limited_m{ other.duty_limited_m }
{
}

nano::pacer_ticket::~pacer_ticket ()
{
	if (pacer != nullptr)
	{
		leave (count);
	}
}

nano::pacer_ticket::operator bool () const
{
	return entered;
}

std::chrono::nanoseconds nano::pacer_ticket::leave (std::size_t items, clock::time_point now)
{
	debug_assert (pacer != nullptr, "the batch did not run or has already left");

	auto const elapsed = now - enter_timestamp;
	if (auto * const owner = std::exchange (pacer, nullptr))
	{
		owner->charge (items, elapsed, now);
	}
	return elapsed;
}

std::chrono::milliseconds nano::pacer_ticket::retry_after () const
{
	return retry_after_m;
}

bool nano::pacer_ticket::rate_limited () const
{
	return rate_limited_m;
}

bool nano::pacer_ticket::duty_limited () const
{
	return duty_limited_m;
}

/*
 * background_pacer
 */

nano::background_pacer::background_pacer (nano::pacer_params const & params, clock::time_point now) :
	rate{ nano::rate_limit{ .rate = params.rate_limit, .burst_ratio = params.burst_ratio }, now },
	duty{ nano::duty_limit{ .percent = params.duty_limit }, now }
{
}

nano::pacer_ticket nano::background_pacer::try_enter (std::size_t count, clock::time_point now)
{
	// The rest owed for earlier batches comes first, the items keep refilling meanwhile
	auto const rested = duty.ready (now);
	if (!rested)
	{
		return nano::pacer_ticket{ rested.retry_after, /* rate limited */ false, /* duty limited */ true };
	}

	// Items are only checked here, the batch pays for the ones it processed when it leaves
	auto const wait = rate.time_to_consume (count, now);
	if (wait > 0ms)
	{
		return nano::pacer_ticket{ wait, /* rate limited */ true, /* duty limited */ false };
	}

	return nano::pacer_ticket{ *this, count, now };
}

void nano::background_pacer::charge (std::size_t items, std::chrono::nanoseconds elapsed, clock::time_point now)
{
	rate.force_consume (items, now);
	duty.charge (elapsed, now);
}

nano::container_info nano::background_pacer::container_info () const
{
	auto const items = rate.available ();

	// Share of the duty allowance left, from 0 when it is used up or owed to 100 when it is full or there is no limit
	auto const capacity = duty.capacity ();
	auto const available = duty.available ();
	std::size_t const duty_percent = capacity.count () > 0 ? static_cast<std::size_t> (available.count () * 100 / capacity.count ()) : 100;

	nano::container_info info;
	info.put ("rate", items);
	info.put ("duty", duty_percent);
	return info;
}
