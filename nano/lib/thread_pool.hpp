#pragma once

#include <nano/lib/fwd.hpp>
#include <nano/lib/locks.hpp>
#include <nano/lib/relaxed_atomic.hpp>
#include <nano/lib/thread_roles.hpp>
#include <nano/lib/threading.hpp>

#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/thread_pool.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <type_traits>
#include <vector>

namespace nano
{
class thread_pool final
{
public:
	// TODO: Auto start should be removed once the node is refactored to start the thread pool explicitly
	thread_pool (unsigned num_threads, nano::thread_role::name thread_name, bool auto_start = false);
	~thread_pool ();

	void start ();
	void stop ();

	// Runs the task on the pool; a task posted before start waits for it, one posted after stop is dropped
	template <typename F>
	void post (F && task);
	// Runs the task on the pool once the delay passes, counted from this call even if the pool starts later
	template <typename F>
	void post_delayed (std::chrono::steady_clock::duration const & delay, F && task);

	// Whether the pool's threads exist, from start until stop has joined them
	bool alive () const;
	// Whether the pool runs the tasks posted to it, from start until stop is called
	bool running () const;

	// Tasks posted and not finished yet
	uint64_t queued_tasks () const;
	// Delayed tasks whose delay has not passed yet
	uint64_t delayed_tasks () const;

	nano::container_info container_info () const;

private:
	unsigned const num_threads;
	nano::thread_role::name const thread_name;

	mutable nano::mutex mutex;
	bool stopped{ false };

	// Queues the tasks and has no threads of its own, exists from construction until stop
	std::unique_ptr<boost::asio::thread_pool> thread_pool_impl;
	// Threads that run the queued tasks, exist from start until stop
	std::vector<std::thread> threads;

	std::atomic<uint64_t> num_tasks{ 0 };
	std::atomic<uint64_t> num_delayed{ 0 };
};
}

template <typename F>
void nano::thread_pool::post (F && task)
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	if (stopped)
	{
		return;
	}
	debug_assert (thread_pool_impl);

	++num_tasks;
	boost::asio::post (*thread_pool_impl, [this, t = std::forward<F> (task)] () mutable {
		t ();
		--num_tasks;
	});
}

template <typename F>
void nano::thread_pool::post_delayed (std::chrono::steady_clock::duration const & delay, F && task)
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	if (stopped)
	{
		return;
	}
	debug_assert (thread_pool_impl);

	++num_delayed;
	auto timer = std::make_shared<boost::asio::steady_timer> (thread_pool_impl->get_executor ());
	timer->expires_after (delay);
	timer->async_wait ([this, t = std::forward<F> (task), /* preserve lifetime */ timer] (boost::system::error_code const & ec) mutable {
		if (!ec)
		{
			--num_delayed;
			post (std::move (t));
		}
	});
}
