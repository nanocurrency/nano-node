#include <nano/lib/thread_pool.hpp>
#include <nano/lib/timer.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <future>

using namespace std::chrono_literals;

TEST (thread_pool, thread_pool)
{
	std::atomic<bool> passed_sleep{ false };

	auto func = [&passed_sleep] () {
		std::this_thread::sleep_for (std::chrono::seconds (1));
		passed_sleep = true;
	};

	nano::thread_pool workers (1u, nano::thread_role::name::unknown);
	START (workers);
	workers.post (func);
	ASSERT_FALSE (passed_sleep);

	nano::timer<std::chrono::milliseconds> timer_l;
	timer_l.start ();
	while (!passed_sleep)
	{
		if (timer_l.since_start () > std::chrono::seconds (10))
		{
			break;
		}
	}
	ASSERT_TRUE (passed_sleep);
}

TEST (thread_pool, one)
{
	std::atomic<bool> done (false);
	nano::mutex mutex;
	nano::condition_variable condition;
	nano::thread_pool workers (1u, nano::thread_role::name::unknown);
	START (workers);
	workers.post ([&] () {
		{
			nano::lock_guard<nano::mutex> lock{ mutex };
			done = true;
		}
		condition.notify_one ();
	});
	nano::unique_lock<nano::mutex> unique{ mutex };
	condition.wait (unique, [&] () { return !!done; });
}

TEST (thread_pool, many)
{
	std::atomic<int> count (0);
	nano::mutex mutex;
	nano::condition_variable condition;
	nano::thread_pool workers (50u, nano::thread_role::name::unknown);
	START (workers);
	for (auto i (0); i < 50; ++i)
	{
		workers.post ([&] () {
			{
				nano::lock_guard<nano::mutex> lock{ mutex };
				count += 1;
			}
			condition.notify_one ();
		});
	}
	nano::unique_lock<nano::mutex> unique{ mutex };
	condition.wait (unique, [&] () { return count == 50; });
}

TEST (thread_pool, top_execution)
{
	int value1 (0);
	int value2 (0);
	nano::mutex mutex;
	std::promise<bool> promise;
	nano::thread_pool workers (1u, nano::thread_role::name::unknown);
	START (workers);
	workers.post ([&] () {
		nano::lock_guard<nano::mutex> lock{ mutex };
		value1 = 1;
		value2 = 1;
	});
	workers.post_delayed (std::chrono::milliseconds (1), [&] () {
		nano::lock_guard<nano::mutex> lock{ mutex };
		value2 = 2;
		promise.set_value (false);
	});
	promise.get_future ().get ();
	nano::lock_guard<nano::mutex> lock{ mutex };
	ASSERT_EQ (1, value1);
	ASSERT_EQ (2, value2);
}

/*
 * A pool that has stopped drops what is posted to it and counts it, plain and delayed tasks alike
 */
TEST (thread_pool, post_after_stop)
{
	// The promise the task fulfils is declared before the pool, so it outlives the pool's threads on every exit
	std::promise<void> ran;
	nano::thread_pool workers{ 1, nano::thread_role::name::unknown };
	START (workers);

	// The running pool runs a posted task
	workers.post ([&ran] () {
		ran.set_value ();
	});
	ASSERT_EQ (std::future_status::ready, ran.get_future ().wait_for (5s));

	// After the stop a task and a delayed task are dropped without running
	workers.stop ();
	std::atomic<bool> ran_after_stop{ false };
	workers.post ([&ran_after_stop] () {
		ran_after_stop = true;
	});
	workers.post_delayed (1ms, [&ran_after_stop] () {
		ran_after_stop = true;
	});
	ASSERT_FALSE (ran_after_stop);
	ASSERT_EQ (2, workers.dropped_tasks ());
}

/*
 * A pool stopped without ever starting counts as stopped, as in a node that is built and stopped without starting
 * What is posted to it afterwards is dropped and counted, never queued
 */
TEST (thread_pool, post_after_stop_never_started)
{
	nano::thread_pool workers{ 1, nano::thread_role::name::unknown };

	// The pool is stopped before it starts
	workers.stop ();

	// A task and a delayed task are both dropped, and neither waits in the pool
	workers.post ([] () {});
	workers.post_delayed (1ms, [] () {});
	ASSERT_EQ (2, workers.dropped_tasks ());
	ASSERT_EQ (0, workers.queued_tasks ());
	ASSERT_EQ (0, workers.delayed_tasks ());
}