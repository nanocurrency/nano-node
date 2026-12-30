#pragma once

#include <nano/lib/assert.hpp>
#include <nano/lib/enum_util.hpp>
#include <nano/lib/io_result.hpp>

#include <boost/asio/awaitable.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <chrono>
#include <optional>

namespace nano::async
{
/*
 * The deadlines of one object, one for each value of the enum `Kind`, kept as plain numbers and looked at on a tick instead of by a timer for every operation.
 * Time passes for them only in `tick`, so the class has no timer, no system clock and no lock, and is called from one thread or strand at a time.
 * A deadline starts to count at the first tick after it was set and is found passed by the tick that completes its timeout: never early, and less than two ticks late.
 * The first deadline found passed stays, since the object it belongs to is over then, and `timed` starts nothing more for it.
 * When one tick finds several passed, the kind that comes first in the enum is the one found.
 */
template <typename Kind>
class deadlines final
{
public:
	using duration = std::chrono::milliseconds;

	// Gives `kind` a deadline `timeout` from now, replacing the one it had; a timeout of zero, or one too long to count, gives it none
	template <typename Timeout>
	void set (Kind kind, Timeout timeout);
	// Lifts the deadline of `kind`
	void clear (Kind kind);
	// Lets `elapsed` pass and returns the deadline that is found passed, which only the first tick to find one does
	std::optional<Kind> tick (duration elapsed);
	// The deadline that was found passed, from the tick that found it on
	std::optional<Kind> passed () const;

	/*
	 * Awaits `operation` with a deadline of `kind` for as long as it runs, one operation for each kind at a time.
	 * Returns timed_out without starting it when a deadline has passed already, and in place of its result when one has passed by the time it ends.
	 * A deadline does not end the operation by itself: whoever ticks ends what the operation waits on, as by closing its socket.
	 * A refusal is not returned within the call that starts it, so `timed` completes within that call only where the operation itself does.
	 */
	template <typename Value, typename Timeout>
	boost::asio::awaitable<nano::io_result<Value>> timed (Kind kind, Timeout timeout, boost::asio::awaitable<nano::io_result<Value>> operation);

private:
	// The timeout in the unit the deadlines count in; nothing when it is zero, or too long to count
	template <typename Timeout>
	static std::optional<duration> countable (Timeout timeout);

private:
	// A deadline that has not passed yet
	struct pending
	{
		duration left; // What is left of its timeout
		bool counting; // Whether a tick has come since it was set, the time before that tick does not count
	};

	nano::enum_array<Kind, std::optional<pending>> entries{}; // The deadline of each kind, nothing for a kind without one
	std::optional<Kind> found; // The deadline that was found passed
};
}

template <typename Kind>
template <typename Timeout>
void nano::async::deadlines<Kind>::set (Kind kind, Timeout timeout)
{
	auto const limit = countable (timeout);
	if (limit.has_value ())
	{
		// It starts to count at the next tick
		entries[kind] = pending{ .left = limit.value (), .counting = false };
	}
	else
	{
		// Nothing to count, so no deadline
		entries[kind] = std::nullopt;
	}
}

template <typename Kind>
void nano::async::deadlines<Kind>::clear (Kind kind)
{
	entries[kind] = std::nullopt;
}

template <typename Kind>
auto nano::async::deadlines<Kind>::tick (duration elapsed) -> std::optional<Kind>
{
	// Only the first deadline found is reported, the object does not get past it
	if (found.has_value ())
	{
		return std::nullopt;
	}

	for (auto const kind : nano::enum_values<Kind> ())
	{
		auto & entry = entries[kind];
		if (!entry.has_value ())
		{
			continue;
		}

		auto & deadline = entry.value ();
		if (deadline.counting)
		{
			// Its timeout is over once the ticks since it started to count add up to it
			deadline.left -= elapsed;
			if (deadline.left <= duration::zero () && !found.has_value ())
			{
				found = kind;
			}
		}
		else
		{
			// It was set somewhere within the stretch this tick ends, which does not count, or it could pass early
			deadline.counting = true;
		}
	}

	return found;
}

template <typename Kind>
auto nano::async::deadlines<Kind>::passed () const -> std::optional<Kind>
{
	return found;
}

template <typename Kind>
template <typename Value, typename Timeout>
auto nano::async::deadlines<Kind>::timed (Kind kind, Timeout timeout, boost::asio::awaitable<nano::io_result<Value>> operation) -> boost::asio::awaitable<nano::io_result<Value>>
{
	auto const timed_out = [] () {
		return nano::io_result<Value>{ boost::system::in_place_error, boost::asio::error::make_error_code (boost::asio::error::timed_out) };
	};

	// Nothing starts once a deadline has passed
	if (found.has_value ())
	{
		// A caller may count on an operation not completing within the call that starts it, as when it starts one with a lock held
		co_await boost::asio::post (boost::asio::use_awaitable);
		co_return timed_out ();
	}

	// The deadline holds while the operation runs; it is lifted in line and not by a destructor, which would reach this object from a frame destroyed after it
	debug_assert (!entries[kind].has_value (), "one operation for each kind of deadline at a time");
	set (kind, timeout);
	try
	{
		auto result = co_await std::move (operation);
		clear (kind);

		if (found.has_value ())
		{
			// A deadline passed meanwhile, which is what ended the operation, also when its own result was already on its way
			co_return timed_out ();
		}
		else
		{
			// It ended by itself
			co_return std::move (result);
		}
	}
	catch (...)
	{
		// An operation that throws is over as well
		clear (kind);
		throw;
	}
}

template <typename Kind>
template <typename Timeout>
auto nano::async::deadlines<Kind>::countable (Timeout timeout) -> std::optional<duration>
{
	// Compared in floating point seconds, a unit that no timeout overflows
	using seconds = std::chrono::duration<double>;
	bool const counts = seconds{ timeout } > seconds::zero () && seconds{ timeout } < seconds{ duration::max () };
	if (counts)
	{
		// A fraction of the unit counts as a whole one, so that no deadline passes early
		return std::chrono::ceil<duration> (timeout);
	}
	else
	{
		return std::nullopt;
	}
}
