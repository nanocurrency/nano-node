#include <nano/lib/assert.hpp>
#include <nano/lib/background_pacer.hpp>

#include <utility>

using namespace std::chrono_literals;

/*
 * pacer_ticket
 */

nano::pacer_ticket::pacer_ticket (background_pacer & pacer_a, std::size_t count_a, clock::time_point now) :
	count{ count_a },
	pacer{ &pacer_a },
	entered{ true },
	enter_timestamp{ now }
{
}

nano::pacer_ticket::pacer_ticket (std::chrono::milliseconds retry_after_a, bool rate_limited_a, bool duty_limited_a) :
	retry_after{ retry_after_a },
	rate_limited{ rate_limited_a },
	duty_limited{ duty_limited_a }
{
}

nano::pacer_ticket::pacer_ticket (pacer_ticket && entered_a, bool rate_limited_a, bool duty_limited_a) :
	count{ entered_a.count },
	retry_after{ entered_a.retry_after },
	rate_limited{ rate_limited_a },
	duty_limited{ duty_limited_a },
	pacer{ std::exchange (entered_a.pacer, nullptr) },
	entered{ entered_a.entered },
	enter_timestamp{ entered_a.enter_timestamp }
{
}

nano::pacer_ticket::pacer_ticket (pacer_ticket && other) noexcept :
	count{ other.count },
	retry_after{ other.retry_after },
	rate_limited{ other.rate_limited },
	duty_limited{ other.duty_limited },
	pacer{ std::exchange (other.pacer, nullptr) },
	entered{ other.entered },
	enter_timestamp{ other.enter_timestamp }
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

/*
 * background_pacer
 */

nano::background_pacer::background_pacer (pacer_params const & params, clock::time_point now) :
	rate{ nano::rate_limit{ .rate = params.rate_limit, .burst_ratio = params.burst_ratio }, now },
	duty{ nano::duty_limit{ .percent = params.duty_limit }, now }
{
}

auto nano::background_pacer::try_enter (std::size_t count, clock::time_point now) -> pacer_ticket
{
	// Batches are charged as of when they entered, which loses refill unless they leave in the order they entered
	debug_assert (!running);

	// The rest owed for earlier batches comes first, the items keep refilling meanwhile
	auto const rested = duty.ready (now);
	if (!rested)
	{
		return pacer_ticket{ rested.retry_after, /* rate limited */ false, /* duty limited */ true };
	}

	// Items are only checked here, the batch pays for the ones it processed when it leaves
	auto const wait = rate.time_to_consume (count, now);
	if (wait > 0ms)
	{
		return pacer_ticket{ wait, /* rate limited */ true, /* duty limited */ false };
	}

	running = true;
	return pacer_ticket{ *this, count, now };
}

void nano::background_pacer::charge (std::size_t items, std::chrono::nanoseconds elapsed, clock::time_point now)
{
	running = false;

	auto const entered = now - elapsed;

	// Charged as of when the batch entered, so the items that refilled while it ran count in full
	rate.force_consume (items, entered);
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
