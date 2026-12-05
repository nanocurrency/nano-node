#pragma once

#include <nano/lib/container_info.hpp>
#include <nano/lib/duty_limiter.hpp>
#include <nano/lib/fwd.hpp>
#include <nano/lib/rate_limiting.hpp>

#include <chrono>
#include <cstddef>

namespace nano
{
/** The limits a background pacer holds its batches to; 0 disables a limit */
struct pacer_params
{
	std::size_t rate_limit{ 0 }; // Items per second
	double burst_ratio{ 1.0 }; // Item allowance as a multiple of the rate limit
	std::size_t duty_limit{ 0 }; // Share of wall time in percent
};

/**
 * The answer to asking a pacer to let a batch in, contextually convertible to bool (true = the batch may run).
 * A batch that runs is charged to its pacer when it leaves, and at the latest when the ticket is destroyed, so a batch is never free.
 * Must not outlive its pacer.
 */
class pacer_ticket final
{
public:
	using clock = std::chrono::steady_clock;

	pacer_ticket (pacer_ticket &&) noexcept;
	pacer_ticket & operator= (pacer_ticket &&) = delete;
	pacer_ticket (pacer_ticket const &) = delete;
	pacer_ticket & operator= (pacer_ticket const &) = delete;

	// Leaves with the item count asked for, if the batch runs and has not left yet
	~pacer_ticket ();

	explicit operator bool () const;

	// Ends the batch, charging the time it took and the `items` it processed; returns the time it took
	std::chrono::nanoseconds leave (std::size_t items, clock::time_point now = clock::now ());

	// Time until retry is worthwhile; zero when the batch may run or when the pacer did the waiting
	std::chrono::milliseconds retry_after () const;

	// Whether the rate limit held the batch back
	bool rate_limited () const;

	// Whether the duty limit held the batch back
	bool duty_limited () const;

private:
	friend class nano::background_pacer;

	// A batch the pacer lets in
	pacer_ticket (nano::background_pacer & pacer, std::size_t count, clock::time_point now);

	// A batch the pacer holds back
	pacer_ticket (std::chrono::milliseconds retry_after, bool rate_limited, bool duty_limited);

	// The pacer to charge, null once the batch has left or when it never ran
	nano::background_pacer * pacer{ nullptr };

	bool entered{ false }; // Whether the batch may run
	clock::time_point enter_timestamp{}; // When the batch was let in
	std::size_t count{ 0 }; // Items asked for, charged when the ticket is dropped without leaving
	std::chrono::milliseconds retry_after_m{ 0 };
	bool rate_limited_m{ false };
	bool duty_limited_m{ false };
};

/**
 * Paces batches of background work, so that the machine is left to more important work.
 * Two limits apply together: how many items are processed per second and what share of wall time the batches take.
 * A batch runs from enter until its ticket leaves, and is charged then for its time and the items it processed.
 * The item check at enter reserves nothing, so batches that overlap can together exceed the rate until they leave.
 * Not thread-safe; the lock its user waits with guards it.
 */
class background_pacer final
{
public:
	using clock = std::chrono::steady_clock;

	// The `now` parameters default to the current time; tests may inject timestamps for deterministic behavior

	explicit background_pacer (nano::pacer_params const &, clock::time_point now = clock::now ());

	// Waits on the condition until a batch of up to `count` items may run; the ticket is false once `stop` holds, the batch must not run then
	template <typename Lock, typename Condition, typename Stop>
	nano::pacer_ticket enter (std::size_t count, Lock & lock, Condition & condition, Stop stop);

	// Attempts to enter a batch of up to `count` items without waiting; a false ticket says how long until retry is worthwhile
	nano::pacer_ticket try_enter (std::size_t count, clock::time_point now = clock::now ());

	nano::container_info container_info () const;

private:
	friend class nano::pacer_ticket;

	// Charges a batch that left: its time to the duty limit and its items to the rate limit
	void charge (std::size_t items, std::chrono::nanoseconds elapsed, clock::time_point now);

	// Items per second
	nano::rate::token_bucket rate;

	// Share of wall time spent inside batches
	nano::duty_limiter duty;
};
}

template <typename Lock, typename Condition, typename Stop>
nano::pacer_ticket nano::background_pacer::enter (std::size_t count, Lock & lock, Condition & condition, Stop stop)
{
	// Which limits held the batch back, more than one may over the retries
	bool rate_limited = false;
	bool duty_limited = false;

	while (!stop ())
	{
		auto ticket = try_enter (count);
		if (ticket)
		{
			ticket.rate_limited_m = rate_limited;
			ticket.duty_limited_m = duty_limited;
			return ticket;
		}

		rate_limited |= ticket.rate_limited ();
		duty_limited |= ticket.duty_limited ();

		// Only a stop ends the wait early
		condition.wait_for (lock, ticket.retry_after (), stop);
	}

	return nano::pacer_ticket{ std::chrono::milliseconds{ 0 }, rate_limited, duty_limited };
}
