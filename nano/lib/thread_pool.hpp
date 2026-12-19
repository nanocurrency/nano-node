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

	template <typename F>
	void post (F && task);
	template <typename F>
	void post_delayed (std::chrono::steady_clock::duration const & delay, F && task);

	bool alive () const;
	uint64_t queued_tasks () const;
	uint64_t delayed_tasks () const;

	nano::container_info container_info () const;

private:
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
};
}

template <typename F>
void nano::thread_pool::post (F && task)
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	if (!stopped)
	{
		++num_tasks;
		release_assert (thread_pool_impl);
		boost::asio::post (*thread_pool_impl, [this, t = std::forward<F> (task)] () mutable {
			t ();
			--num_tasks;
		});
	}
}

template <typename F>
void nano::thread_pool::post_delayed (std::chrono::steady_clock::duration const & delay, F && task)
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	if (!stopped)
	{
		++num_delayed;
		release_assert (thread_pool_impl);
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
}
