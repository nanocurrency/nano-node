#pragma once

#include <nano/lib/async.hpp>
#include <nano/lib/async_deadlines.hpp>

#include <functional>

namespace nano::async
{
/*
 * Keeps the deadlines of one object and ticks them on the object's strand, so that a time limit costs no timer for every operation.
 * The object runs `run` as a task of its own, and is told, once, when a deadline has passed, to end whatever it waits on, as a socket does by closing.
 * The object's operations go through `timed`, which reports timed_out for one that a deadline ended and starts nothing more afterwards.
 * Time is counted in ticks, so a stretch in which the strand could not run does not count against a deadline.
 */
template <typename Kind>
class watchdog final
{
public:
	using duration = typename nano::async::deadlines<Kind>::duration;
	using callback = std::function<void (Kind)>;

	// Ticks every `interval` while `run` runs, and never with an interval of zero; `on_passed` is called on the strand with the deadline that passed
	watchdog (nano::async::strand &, duration interval, callback on_passed = nullptr);
	watchdog (watchdog const &) = delete; // The coroutine of `run` holds on to this object

	// Watches the deadlines until its task is cancelled, `cancel` is called or a deadline has passed; run once, on the strand
	asio::awaitable<void> run ();
	// Ends the watch from the strand: no deadline is reported from here on, and `run` returns
	void cancel ();

	// Gives `kind` a deadline `timeout` from now, replacing the one it had; a timeout of zero gives it none. Called on the strand, or before `run` starts
	template <typename Timeout>
	void set (Kind kind, Timeout timeout);

	/*
	 * Awaits `operation` with a deadline of `kind` for as long as it runs, one operation for each kind at a time; called on the strand.
	 * Returns timed_out without starting it when a deadline has passed already, and in place of its result when one has passed by the time it ends.
	 * A timeout of zero gives the operation no deadline of its own.
	 */
	template <typename Value, typename Timeout>
	asio::awaitable<nano::io_result<Value>> timed (Kind kind, Timeout timeout, asio::awaitable<nano::io_result<Value>> operation);

private:
	nano::async::strand & strand;
	duration const interval;
	callback on_passed;

	asio::steady_timer timer; // The wait between two ticks, accessed only from the strand
	nano::async::deadlines<Kind> state; // Accessed only from the strand once `run` has started
	bool started{ false }; // Whether `run` has started
	bool cancelled{ false }; // Accessed only from the strand
};
}

template <typename Kind>
nano::async::watchdog<Kind>::watchdog (nano::async::strand & strand_a, duration interval_a, callback on_passed_a) :
	strand{ strand_a },
	interval{ interval_a },
	on_passed{ std::move (on_passed_a) },
	timer{ strand_a }
{
}

template <typename Kind>
auto nano::async::watchdog<Kind>::run () -> asio::awaitable<void>
{
	debug_assert (strand.running_in_this_thread ());
	debug_assert (!started, "watchdog run twice");
	started = true;

	while (!cancelled && !co_await nano::async::cancelled ())
	{
		if (interval > duration::zero ())
		{
			// The next tick is one interval away
			timer.expires_after (interval);
		}
		else
		{
			// Without an interval the watch never ticks: no deadline is ever found, and the wait only ends with the watch
			timer.expires_at (asio::steady_timer::time_point::max ());
		}
		auto const waited = co_await timer.async_wait (nano::async::use_result);

		// A cancel or a cancelled task ends the wait, and one that comes once the wait has ended still keeps the tick from running
		if (!waited || cancelled || co_await nano::async::cancelled ())
		{
			break;
		}

		auto const passed = state.tick (interval);
		if (passed.has_value ())
		{
			// Nothing is left to watch, the object does not get past a deadline
			if (on_passed)
			{
				on_passed (passed.value ());
			}
			break;
		}
	}
}

template <typename Kind>
void nano::async::watchdog<Kind>::cancel ()
{
	debug_assert (strand.running_in_this_thread ());
	cancelled = true;
	timer.cancel ();
}

template <typename Kind>
template <typename Timeout>
void nano::async::watchdog<Kind>::set (Kind kind, Timeout timeout)
{
	debug_assert (!started || strand.running_in_this_thread ());
	state.set (kind, timeout);
}

template <typename Kind>
template <typename Value, typename Timeout>
auto nano::async::watchdog<Kind>::timed (Kind kind, Timeout timeout, asio::awaitable<nano::io_result<Value>> operation) -> asio::awaitable<nano::io_result<Value>>
{
	debug_assert (strand.running_in_this_thread ());
	return state.timed (kind, timeout, std::move (operation));
}
