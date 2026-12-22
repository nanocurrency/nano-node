#include <nano/lib/thread_pool.hpp>
#include <nano/lib/timer.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <future>
#include <latch>
#include <memory>
#include <thread>
#include <vector>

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
 * Tasks posted to a pool that has not started wait in its queue, and the start runs them in the order they were posted
 * A delayed task posted before the start runs as well
 */
TEST (thread_pool, post_before_start)
{
	// What the tasks report to is declared before the pool, so it outlives the pool's threads on every exit
	std::vector<int> order;
	std::promise<void> posted_ran;
	std::promise<void> delayed_ran;
	nano::thread_pool workers{ 1, nano::thread_role::name::unknown };

	// Without threads the tasks only wait
	workers.post ([&order] () {
		order.push_back (1);
	});
	workers.post ([&order, &posted_ran] () {
		order.push_back (2);
		posted_ran.set_value ();
	});
	workers.post_delayed (1ms, [&delayed_ran] () {
		delayed_ran.set_value ();
	});
	ASSERT_FALSE (workers.running ());
	ASSERT_EQ (2, workers.queued_tasks ());
	ASSERT_EQ (1, workers.delayed_tasks ());

	// The start runs all three
	START (workers);
	ASSERT_TRUE (workers.running ());
	ASSERT_EQ (std::future_status::ready, posted_ran.get_future ().wait_for (5s));
	ASSERT_EQ (std::future_status::ready, delayed_ran.get_future ().wait_for (5s));
	ASSERT_EQ ((std::vector<int>{ 1, 2 }), order);
}

/*
 * Tasks posted by another thread before, during and after the pool's start each run exactly once
 */
TEST (thread_pool, post_during_start)
{
	for (auto round = 0; round < 25; ++round)
	{
		std::array<std::atomic<int>, 100> runs{};
		std::atomic<int> total{ 0 };
		std::promise<void> all_ran;
		nano::thread_pool workers{ 2, nano::thread_role::name::unknown };

		// The first task is posted before the start, the first half races with it, and the second half waits for it
		std::latch posting{ 1 };
		std::latch started{ 1 };
		std::thread poster{ [&] () {
			for (auto i = 0; i < runs.size (); ++i)
			{
				if (i == runs.size () / 2)
				{
					started.wait ();
				}
				workers.post ([&, i] () {
					++runs[i];
					if (++total == runs.size ())
					{
						all_ran.set_value ();
					}
				});
				if (i == 0)
				{
					posting.count_down ();
				}
			}
		} };
		posting.wait ();
		START (workers);
		started.count_down ();
		poster.join ();

		// By the time the pool has stopped, every task has run once
		ASSERT_EQ (std::future_status::ready, all_ran.get_future ().wait_for (5s));
		workers.stop ();
		ASSERT_TRUE (std::ranges::all_of (runs, [] (auto const & count) { return count == 1; }));
	}
}

/*
 * A pool stopped without ever starting, as in a node that is built but never started, destroys the tasks waiting in it without running them
 * Tasks posted after the stop are destroyed at once
 */
TEST (thread_pool, stop_never_started)
{
	std::atomic<bool> ran{ false };
	nano::thread_pool workers{ 1, nano::thread_role::name::unknown };

	// The tasks waiting in the pool hold the token
	auto waiting = std::make_shared<int> (0);
	std::weak_ptr<int> const waiting_token{ waiting };
	workers.post ([&ran, waiting] () {
		ran = true;
	});
	workers.post_delayed (1h, [&ran, waiting] () {
		ran = true;
	});
	waiting.reset ();
	ASSERT_FALSE (waiting_token.expired ());

	// The stop lets go of both
	workers.stop ();
	ASSERT_TRUE (waiting_token.expired ());

	// Tasks posted now are not kept either
	auto late = std::make_shared<int> (0);
	std::weak_ptr<int> const late_token{ late };
	workers.post ([&ran, late] () {
		ran = true;
	});
	workers.post_delayed (1ms, [&ran, late] () {
		ran = true;
	});
	late.reset ();
	ASSERT_TRUE (late_token.expired ());
	ASSERT_FALSE (ran);
}

/*
 * A pool destroyed without being started or stopped, as when building the node that owns it fails, destroys the tasks waiting in it without running them
 * A task whose captures post to the pool again as they are destroyed is no exception
 */
TEST (thread_pool, destroy_never_started)
{
	std::atomic<bool> ran{ false };
	std::weak_ptr<void> token;
	{
		nano::thread_pool workers{ 1, nano::thread_role::name::unknown };

		// Destroying the captures of the waiting task posts to the pool once more
		auto posts_again = std::shared_ptr<void> (nullptr, [&workers, &ran] (void *) {
			workers.post ([&ran] () {
				ran = true;
			});
		});
		token = posts_again;
		workers.post ([&ran, posts_again] () {
			ran = true;
		});
		posts_again.reset ();
		ASSERT_FALSE (token.expired ());
	}

	// The task is gone together with the pool
	ASSERT_TRUE (token.expired ());
	ASSERT_FALSE (ran);
}

/*
 * Stopping a running pool waits for the task that is running and destroys the queued ones without running them
 * A queued task whose captures post to the pool again as they are destroyed does not block the stop
 */
TEST (thread_pool, stop_queued)
{
	std::atomic<bool> queued_ran{ false };
	std::atomic<bool> running_finished{ false };
	std::atomic<bool> running_after_stop{ true };
	std::atomic<bool> alive_after_stop{ false };
	std::promise<void> running_started;
	nano::thread_pool workers{ 1, nano::thread_role::name::unknown };
	START (workers);

	// The only thread is held by a task that ends once the pool no longer keeps what is posted to it, which is when the stop has begun
	workers.post ([&] () {
		running_started.set_value ();
		auto const deadline = std::chrono::steady_clock::now () + 10s;
		std::weak_ptr<int> token;
		do
		{
			auto probe = std::make_shared<int> (0);
			token = probe;
			workers.post_delayed (1h, [probe] () {});
			probe.reset ();
			std::this_thread::sleep_for (1ms);
		} while (!token.expired () && std::chrono::steady_clock::now () < deadline);
		// The threads are still there, but the pool no longer counts as running
		running_after_stop = workers.running ();
		alive_after_stop = workers.alive ();
		running_finished = true;
	});
	ASSERT_EQ (std::future_status::ready, running_started.get_future ().wait_for (5s));

	// A task waits behind it, and destroying its captures posts to the pool once more
	auto posts_again = std::shared_ptr<void> (nullptr, [&workers, &queued_ran] (void *) {
		workers.post ([&queued_ran] () {
			queued_ran = true;
		});
	});
	std::weak_ptr<void> const queued_token{ posts_again };
	workers.post ([&queued_ran, posts_again] () {
		queued_ran = true;
	});
	posts_again.reset ();
	ASSERT_FALSE (queued_token.expired ());

	// The stop returns after the running task, and the queued one is gone without having run
	workers.stop ();
	ASSERT_TRUE (running_finished);
	ASSERT_FALSE (running_after_stop);
	ASSERT_TRUE (alive_after_stop);
	ASSERT_TRUE (queued_token.expired ());
	ASSERT_FALSE (queued_ran);
	ASSERT_FALSE (workers.alive ());
}
