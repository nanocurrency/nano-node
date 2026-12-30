#include <nano/lib/async_deadlines.hpp>

#include <gtest/gtest.h>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>

#include <chrono>
#include <exception>
#include <optional>
#include <stdexcept>
#include <tuple>
#include <utility>

using namespace std::chrono_literals;

namespace
{
enum class kind
{
	first,
	second,
};

// An operation that waits until `gate` is cancelled and returns `value` then, raising `started` when it begins
boost::asio::awaitable<nano::io_result<int>> wait_at (boost::asio::steady_timer & gate, bool & started, int value)
{
	started = true;
	std::ignore = co_await gate.async_wait (nano::async::use_result);
	co_return value;
}

// An operation that waits until `gate` is cancelled and throws then
boost::asio::awaitable<nano::io_result<int>> throw_at (boost::asio::steady_timer & gate)
{
	std::ignore = co_await gate.async_wait (nano::async::use_result);
	throw std::runtime_error{ "operation failed" };
}

// A stretch of operations: one wait at the gate after another, each under a deadline of the second kind, until one of them fails; `waits` counts them
boost::asio::awaitable<nano::io_result<int>> wait_repeatedly (nano::async::deadlines<kind> & deadlines, boost::asio::steady_timer & gate, int & waits)
{
	while (true)
	{
		++waits;
		bool started{ false };
		auto const waited = co_await deadlines.timed (kind::second, 200ms, wait_at (gate, started, 0));
		if (!waited)
		{
			co_return waited.error ();
		}
	}
}

// Starts a coroutine on the context and records how it ended in `result`, an exception it ends with is thrown out of the context
template <typename Value>
void spawn (boost::asio::io_context & io_ctx, boost::asio::awaitable<nano::io_result<Value>> body, std::optional<nano::io_result<Value>> & result)
{
	boost::asio::co_spawn (io_ctx, std::move (body), [&result] (std::exception_ptr const & exception, nano::io_result<Value> ended) {
		if (exception)
		{
			std::rethrow_exception (exception);
		}
		result = std::move (ended);
	});
}

// Runs everything that is ready on the context, without waiting for anything
void run_ready (boost::asio::io_context & io_ctx)
{
	io_ctx.restart ();
	io_ctx.poll ();
}
}

/*
 * Without a deadline no tick finds anything, however much time goes by
 */
TEST (deadlines, none_set)
{
	nano::async::deadlines<kind> deadlines;

	// Time goes by with nothing that could pass
	ASSERT_FALSE (deadlines.tick (1s).has_value ());
	ASSERT_FALSE (deadlines.tick (24h).has_value ());
	ASSERT_FALSE (deadlines.passed ().has_value ());
}

/*
 * A deadline is found passed by the tick that completes its timeout, counted from the first tick after it was set, so it is never found early:
 * the stretch that first tick ends does not count, as the deadline may have been set at the very end of it.
 * The tick that finds it reports it once, and it stays passed from then on
 */
TEST (deadlines, passes_after_whole_timeout)
{
	nano::async::deadlines<kind> deadlines;

	// A timeout of two ticks
	deadlines.set (kind::first, 200ms);

	// The first tick starts the count, and the two after it complete the timeout
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.passed ().has_value ());
	ASSERT_EQ (kind::first, deadlines.tick (100ms));

	// Reported once, and passed for good
	ASSERT_EQ (kind::first, deadlines.passed ());
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_EQ (kind::first, deadlines.passed ());
}

/*
 * A timeout that ends between two ticks is found at the first tick that completes it, less than two ticks after it ended
 */
TEST (deadlines, passes_between_ticks)
{
	nano::async::deadlines<kind> deadlines;

	// A timeout of one and a half ticks
	deadlines.set (kind::first, 150ms);

	// The first tick starts the count, the second leaves half a tick, and the third completes it
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_EQ (kind::first, deadlines.tick (100ms));
}

/*
 * Ticks of different lengths do not let a deadline pass early: a long tick right after it was set counts for nothing, and only what later ticks add up to completes the timeout
 */
TEST (deadlines, uneven_ticks_never_early)
{
	nano::async::deadlines<kind> deadlines;

	// A timeout of five seconds, set at the very end of a stretch of ten
	deadlines.set (kind::first, 5s);
	ASSERT_FALSE (deadlines.tick (10s).has_value ());

	// A millisecond later nothing has passed, nor after four more seconds
	ASSERT_FALSE (deadlines.tick (1ms).has_value ());
	ASSERT_FALSE (deadlines.tick (4s).has_value ());

	// The tick that brings the count to five seconds finds it
	ASSERT_EQ (kind::first, deadlines.tick (1s));
}

/*
 * A timeout shorter than the unit the deadlines count in counts as one whole unit, so even the shortest deadline needs time to pass before it is found
 */
TEST (deadlines, fraction_of_unit_rounds_up)
{
	nano::async::deadlines<kind> deadlines;

	// Half a millisecond, where whole milliseconds are counted
	deadlines.set (kind::first, 500us);

	// It starts to count, and a tick that adds no time does not find it
	ASSERT_FALSE (deadlines.tick (1ms).has_value ());
	ASSERT_FALSE (deadlines.tick (0ms).has_value ());

	// A millisecond completes it
	ASSERT_EQ (kind::first, deadlines.tick (1ms));
}

/*
 * Setting a deadline again replaces it: the timeout counts from the moment it was set last, which is how a deadline is pushed back
 */
TEST (deadlines, set_again_replaces)
{
	nano::async::deadlines<kind> deadlines;

	// A timeout of two ticks, set again when the next tick would have found it passed
	deadlines.set (kind::first, 200ms);
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	deadlines.set (kind::first, 200ms);

	// It gets its whole timeout once more
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_EQ (kind::first, deadlines.tick (100ms));
}

/*
 * A deadline that was lifted does not pass
 */
TEST (deadlines, clear_lifts)
{
	nano::async::deadlines<kind> deadlines;

	// Lifted when the next tick would have found it passed
	deadlines.set (kind::first, 200ms);
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	deadlines.clear (kind::first);

	// Nothing is left to pass
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.tick (1s).has_value ());
	ASSERT_FALSE (deadlines.passed ().has_value ());
}

/*
 * A timeout of zero means no deadline, and setting it lifts the deadline the kind had
 */
TEST (deadlines, zero_timeout_gives_none)
{
	nano::async::deadlines<kind> deadlines;

	// One kind gets no deadline from the start, the other loses the one it had
	deadlines.set (kind::first, 0s);
	deadlines.set (kind::second, 100ms);
	deadlines.set (kind::second, 0ms);

	// Neither passes
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.tick (1s).has_value ());
	ASSERT_FALSE (deadlines.passed ().has_value ());
}

/*
 * A timeout too long to count, such as the longest value of a duration type used for "never", means no deadline.
 * Neither such a timeout nor a tick of that length overflows anything
 */
TEST (deadlines, unbounded_timeout_gives_none)
{
	nano::async::deadlines<kind> deadlines;

	// The longest timeouts there are, in units coarser than the one counted in
	deadlines.set (kind::first, std::chrono::seconds::max ());
	deadlines.set (kind::second, std::chrono::hours::max ());

	// They never pass, not even with ticks as long as a tick can be
	ASSERT_FALSE (deadlines.tick (1s).has_value ());
	ASSERT_FALSE (deadlines.tick (nano::async::deadlines<kind>::duration::max ()).has_value ());
	ASSERT_FALSE (deadlines.tick (nano::async::deadlines<kind>::duration::max ()).has_value ());
	ASSERT_FALSE (deadlines.passed ().has_value ());
}

/*
 * The first deadline found passed is the one that stays: a later one of another kind is not reported, since the object is over by then
 */
TEST (deadlines, first_found_stays)
{
	nano::async::deadlines<kind> deadlines;

	// The second kind is due two ticks before the first
	deadlines.set (kind::first, 300ms);
	deadlines.set (kind::second, 100ms);

	// It is found, and the other one is not reported when its time has come as well
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_EQ (kind::second, deadlines.tick (100ms));
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_EQ (kind::second, deadlines.passed ());
}

/*
 * An operation that ends within its deadline returns its own result, and the deadline goes with it
 */
TEST (deadlines, timed_returns_result)
{
	std::optional<nano::io_result<int>> result;
	bool started{ false };
	nano::async::deadlines<kind> deadlines;
	boost::asio::io_context io_ctx;
	boost::asio::steady_timer gate{ io_ctx, boost::asio::steady_timer::time_point::max () };

	// The operation starts under a deadline of two ticks and waits
	spawn (io_ctx, deadlines.timed (kind::first, 200ms, wait_at (gate, started, 7)), result);
	run_ready (io_ctx);
	ASSERT_TRUE (started);
	ASSERT_FALSE (result.has_value ());

	// It ends after one tick, with the value it returned
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	gate.cancel ();
	run_ready (io_ctx);
	ASSERT_TRUE (result.has_value ());
	auto const ended = result.value ();
	ASSERT_TRUE (ended.has_value ());
	ASSERT_EQ (7, ended.value ());

	// Its deadline was lifted, so nothing passes afterwards
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.passed ().has_value ());
}

/*
 * An operation that fails for a reason of its own within its deadline returns that error, not a timeout.
 * The operation is one awaited directly, without a coroutine around it
 */
TEST (deadlines, timed_passes_error_on)
{
	std::optional<nano::io_result<void>> result;
	nano::async::deadlines<kind> deadlines;
	boost::asio::io_context io_ctx;
	boost::asio::steady_timer gate{ io_ctx, boost::asio::steady_timer::time_point::max () };

	// A wait starts under a deadline of two ticks
	spawn (io_ctx, deadlines.timed (kind::first, 200ms, gate.async_wait (nano::async::use_result)), result);
	run_ready (io_ctx);
	ASSERT_FALSE (result.has_value ());

	// It is aborted from outside, and that error is what comes back
	gate.cancel ();
	run_ready (io_ctx);
	ASSERT_TRUE (result.has_value ());
	auto const ended = result.value ();
	ASSERT_TRUE (ended.has_error ());
	ASSERT_EQ (boost::asio::error::operation_aborted, ended.error ());
	ASSERT_FALSE (deadlines.passed ().has_value ());
}

/*
 * An operation that outlasts its deadline reports timed_out once whoever ticks has ended what it waits on.
 * The deadline holds for as long as the operation runs, so it is found by the tick that comes with the whole timeout counted
 */
TEST (deadlines, timed_reports_timeout)
{
	std::optional<nano::io_result<int>> result;
	bool started{ false };
	nano::async::deadlines<kind> deadlines;
	boost::asio::io_context io_ctx;
	boost::asio::steady_timer gate{ io_ctx, boost::asio::steady_timer::time_point::max () };

	// The operation starts under a deadline of two ticks and waits
	spawn (io_ctx, deadlines.timed (kind::first, 200ms, wait_at (gate, started, 7)), result);
	run_ready (io_ctx);
	ASSERT_TRUE (started);

	// The deadline passes while it waits, which by itself does not end it
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_EQ (kind::first, deadlines.tick (100ms));
	run_ready (io_ctx);
	ASSERT_FALSE (result.has_value ());

	// Once its wait is ended, it reports the timeout and not what it returned
	gate.cancel ();
	run_ready (io_ctx);
	ASSERT_TRUE (result.has_value ());
	auto const ended = result.value ();
	ASSERT_TRUE (ended.has_error ());
	ASSERT_EQ (boost::asio::error::timed_out, ended.error ());
}

/*
 * A deadline that is found passed before the operation gets to return its result still ends it:
 * the result is on its way when the tick comes, and the tick is handled first, so the operation reports timed_out and its caller does not go on
 */
TEST (deadlines, timed_result_behind_tick)
{
	std::optional<nano::io_result<int>> result;
	bool started{ false };
	nano::async::deadlines<kind> deadlines;
	boost::asio::io_context io_ctx;
	boost::asio::steady_timer gate{ io_ctx, boost::asio::steady_timer::time_point::max () };

	// The operation starts under a deadline of two ticks and waits
	spawn (io_ctx, deadlines.timed (kind::first, 200ms, wait_at (gate, started, 7)), result);
	run_ready (io_ctx);
	ASSERT_TRUE (started);
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());

	// Its wait ends, and before it resumes the next tick finds the deadline passed
	gate.cancel ();
	ASSERT_EQ (kind::first, deadlines.tick (100ms));

	// It reports the timeout, although it had its value to return
	run_ready (io_ctx);
	ASSERT_TRUE (result.has_value ());
	auto const ended = result.value ();
	ASSERT_TRUE (ended.has_error ());
	ASSERT_EQ (boost::asio::error::timed_out, ended.error ());
}

/*
 * Once a deadline has passed nothing is started: an operation of any kind reports timed_out without running at all
 */
TEST (deadlines, timed_starts_nothing_once_passed)
{
	std::optional<nano::io_result<int>> result;
	bool started{ false };
	nano::async::deadlines<kind> deadlines;
	boost::asio::io_context io_ctx;
	boost::asio::steady_timer gate{ io_ctx, boost::asio::steady_timer::time_point::max () };

	// A deadline that is not tied to an operation passes
	deadlines.set (kind::second, 100ms);
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_EQ (kind::second, deadlines.tick (100ms));

	// An operation of the other kind is refused before it begins
	spawn (io_ctx, deadlines.timed (kind::first, 200ms, wait_at (gate, started, 7)), result);
	run_ready (io_ctx);
	ASSERT_FALSE (started);
	ASSERT_TRUE (result.has_value ());
	auto const ended = result.value ();
	ASSERT_TRUE (ended.has_error ());
	ASSERT_EQ (boost::asio::error::timed_out, ended.error ());
}

/*
 * A timeout of zero gives an operation no deadline of its own, so it can wait for as long as it takes
 */
TEST (deadlines, timed_without_timeout)
{
	std::optional<nano::io_result<int>> result;
	bool started{ false };
	nano::async::deadlines<kind> deadlines;
	boost::asio::io_context io_ctx;
	boost::asio::steady_timer gate{ io_ctx, boost::asio::steady_timer::time_point::max () };

	// The operation starts without a deadline and waits through any number of ticks
	spawn (io_ctx, deadlines.timed (kind::first, 0s, wait_at (gate, started, 7)), result);
	run_ready (io_ctx);
	ASSERT_TRUE (started);
	ASSERT_FALSE (deadlines.tick (1s).has_value ());
	ASSERT_FALSE (deadlines.tick (1h).has_value ());
	ASSERT_FALSE (deadlines.tick (1h).has_value ());

	// It ends with its own value whenever its wait is over
	gate.cancel ();
	run_ready (io_ctx);
	ASSERT_TRUE (result.has_value ());
	auto const ended = result.value ();
	ASSERT_TRUE (ended.has_value ());
	ASSERT_EQ (7, ended.value ());
}

/*
 * The deadline of a stretch of operations counts from the start of the stretch: the operations inside it, each under a deadline of its own, do not extend it.
 * The stretch is past its time while the operation it is in still has time left, and it is the stretch's deadline that is found
 */
TEST (deadlines, timed_stretch_not_extended)
{
	std::optional<nano::io_result<int>> result;
	int waits{ 0 };
	nano::async::deadlines<kind> deadlines;
	boost::asio::io_context io_ctx;
	boost::asio::steady_timer gate{ io_ctx, boost::asio::steady_timer::time_point::max () };

	// A stretch of two ticks starts, and inside it a first wait with two ticks of its own
	spawn (io_ctx, deadlines.timed (kind::first, 200ms, wait_repeatedly (deadlines, gate, waits)), result);
	run_ready (io_ctx);
	ASSERT_EQ (1, waits);

	// After one tick the first wait ends and a second one starts, with two fresh ticks
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	gate.cancel ();
	run_ready (io_ctx);
	ASSERT_EQ (2, waits);

	// The stretch's two ticks are over one tick later, and its deadline is the one found
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_EQ (kind::first, deadlines.tick (100ms));

	// Once the wait in progress is ended, the stretch reports the timeout without starting another
	gate.cancel ();
	run_ready (io_ctx);
	ASSERT_EQ (2, waits);
	ASSERT_TRUE (result.has_value ());
	auto const ended = result.value ();
	ASSERT_TRUE (ended.has_error ());
	ASSERT_EQ (boost::asio::error::timed_out, ended.error ());
}

/*
 * An operation that ends by throwing gives up its deadline like one that returns: the exception reaches the caller, nothing passes afterwards, and the kind can hold an operation again
 */
TEST (deadlines, timed_clears_after_exception)
{
	std::exception_ptr thrown;
	std::optional<nano::io_result<int>> result;
	bool started{ false };
	nano::async::deadlines<kind> deadlines;
	boost::asio::io_context io_ctx;
	boost::asio::steady_timer gate{ io_ctx, boost::asio::steady_timer::time_point::max () };

	// An operation under a deadline of two ticks throws when its wait ends
	boost::asio::co_spawn (io_ctx, deadlines.timed (kind::first, 200ms, throw_at (gate)), [&thrown] (std::exception_ptr const & exception, nano::io_result<int>) {
		thrown = exception;
	});
	run_ready (io_ctx);
	gate.cancel ();
	run_ready (io_ctx);
	ASSERT_TRUE (thrown != nullptr);

	// Its deadline went with it, so nothing passes
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_FALSE (deadlines.passed ().has_value ());

	// Another operation of the same kind runs under a deadline of its own and returns its value
	spawn (io_ctx, deadlines.timed (kind::first, 200ms, wait_at (gate, started, 7)), result);
	run_ready (io_ctx);
	ASSERT_TRUE (started);
	gate.cancel ();
	run_ready (io_ctx);
	ASSERT_TRUE (result.has_value ());
	auto const ended = result.value ();
	ASSERT_TRUE (ended.has_value ());
	ASSERT_EQ (7, ended.value ());
}

/*
 * A refused operation completes like any other: not within the call that starts it, but once its caller has let go of the thread.
 * What was queued before the operation was started therefore runs before the refusal comes back
 */
TEST (deadlines, timed_refuses_after_letting_go)
{
	bool queued_ran{ false };
	std::optional<bool> queued_ran_first;
	bool started{ false };
	nano::async::deadlines<kind> deadlines;
	boost::asio::io_context io_ctx;
	boost::asio::steady_timer gate{ io_ctx, boost::asio::steady_timer::time_point::max () };

	// A deadline has passed
	deadlines.set (kind::second, 100ms);
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());
	ASSERT_EQ (kind::second, deadlines.tick (100ms));

	// A caller queues some work and then starts an operation, which is refused
	auto const caller = [&] () -> boost::asio::awaitable<void> {
		boost::asio::post (io_ctx, [&queued_ran] () {
			queued_ran = true;
		});
		auto const refused = co_await deadlines.timed (kind::first, 200ms, wait_at (gate, started, 7));
		queued_ran_first = queued_ran && refused.has_error ();
	};
	boost::asio::co_spawn (io_ctx, caller (), boost::asio::detached);
	run_ready (io_ctx);

	// The queued work ran before the caller heard of the refusal
	ASSERT_FALSE (started);
	ASSERT_TRUE (queued_ran_first.has_value ());
	ASSERT_TRUE (queued_ran_first.value ());
}

/*
 * Of two deadlines that the same tick finds passed, the one whose kind comes first in the enum is reported, whichever was set first
 */
TEST (deadlines, first_kind_found_of_two)
{
	nano::async::deadlines<kind> deadlines;

	// Both kinds get the same timeout, the later kind before the earlier one
	deadlines.set (kind::second, 100ms);
	deadlines.set (kind::first, 100ms);
	ASSERT_FALSE (deadlines.tick (100ms).has_value ());

	// The tick that completes both reports the first kind, which stays the one found
	ASSERT_EQ (kind::first, deadlines.tick (100ms));
	ASSERT_EQ (kind::first, deadlines.passed ());
}
