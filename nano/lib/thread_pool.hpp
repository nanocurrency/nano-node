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
#include <latch>
#include <memory>
#include <type_traits>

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

	// Runs the task on the pool, or drops and counts it while the pool is not running
	template <typename F>
	void post (F && task);
	// Runs the task on the pool once the delay passes, or drops and counts it while the pool is not running
	template <typename F>
	void post_delayed (std::chrono::steady_clock::duration const & delay, F && task);

	// Whether the pool's threads exist, from start until stop has joined them
	bool alive () const;

	// Tasks posted and not finished yet
	uint64_t queued_tasks () const;
	// Delayed tasks whose delay has not passed yet
	uint64_t delayed_tasks () const;
	// Tasks dropped because the pool was not running, before start or after stop
	uint64_t dropped_tasks () const;

	nano::container_info container_info () const;

private:
	// Whether posted tasks run: the pool has started and has not stopped; expects the mutex held
	bool running () const;

	// Names every thread of the pool with the pool's thread role, and waits until all are named
	void set_thread_names ();

private:
	unsigned const num_threads;
	nano::thread_role::name const thread_name;

	std::latch thread_names_latch;
	mutable nano::mutex mutex;
	std::atomic<bool> stopped{ false };
	std::unique_ptr<boost::asio::thread_pool> thread_pool_impl;
	std::atomic<uint64_t> num_tasks{ 0 };
	std::atomic<uint64_t> num_delayed{ 0 };
	std::atomic<uint64_t> num_dropped{ 0 };
};
}

template <typename F>
void nano::thread_pool::post (F && task)
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	debug_assert (stopped || thread_pool_impl);
	if (running ())
	{
		// The task runs on one of the pool's threads
		++num_tasks;
		boost::asio::post (*thread_pool_impl, [this, t = std::forward<F> (task)] () mutable {
			t ();
			--num_tasks;
		});
	}
	else
	{
		// The pool has not started or has stopped, so the task is dropped
		++num_dropped;
	}
}

template <typename F>
void nano::thread_pool::post_delayed (std::chrono::steady_clock::duration const & delay, F && task)
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	debug_assert (stopped || thread_pool_impl);
	if (running ())
	{
		// A timer on the pool posts the task when the delay passes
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
	else
	{
		// The pool has not started or has stopped, so the task is dropped
		++num_dropped;
	}
}
