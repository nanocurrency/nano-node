#include <nano/lib/container_info.hpp>
#include <nano/lib/thread_pool.hpp>

#include <boost/asio/config.hpp>

nano::thread_pool::thread_pool (unsigned num_threads_a, nano::thread_role::name thread_name_a, bool auto_start) :
	num_threads{ num_threads_a },
	thread_name{ thread_name_a },
	// Built without threads, the concurrency hint tells asio whether a single thread will run the tasks
	thread_pool_impl{ std::make_unique<boost::asio::thread_pool> (/* num_threads */ 0, boost::asio::config_from_concurrency_hint{ num_threads_a == 1 ? 1 : 0 }) }
{
	if (auto_start)
	{
		start ();
	}
}

nano::thread_pool::~thread_pool ()
{
	// Must be stopped before destruction to avoid running tasks when node components are being destroyed
	debug_assert (threads.empty ());

	// The threads have to be joined even when an exception while building the pool's owner kept it from being stopped
	stop ();
}

void nano::thread_pool::start ()
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	debug_assert (!stopped);
	debug_assert (threads.empty ());

	// A stopped pool has no queue left to run
	if (stopped)
	{
		return;
	}

	for (auto i = 0u; i < num_threads; ++i)
	{
		threads.emplace_back ([this] () {
			nano::thread_role::set (thread_name);
			// Runs tasks until the pool stops
			thread_pool_impl->attach ();
		});
	}
}

void nano::thread_pool::stop ()
{
	// From here on no queued task starts and no new one is accepted
	{
		nano::lock_guard<nano::mutex> guard{ mutex };
		if (stopped)
		{
			return;
		}
		stopped = true;
		thread_pool_impl->stop ();
	}

	// Wait for the tasks that are already running
	for (auto & thread : threads)
	{
		thread.join ();
	}
	{
		nano::lock_guard<nano::mutex> guard{ mutex };
		threads.clear ();
	}

	// Destroy the tasks that never ran, without the mutex because a task's captures may post again as they go
	thread_pool_impl = nullptr;
}

bool nano::thread_pool::alive () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return !threads.empty ();
}

bool nano::thread_pool::running () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };

	// A stopped pool takes no more tasks
	if (stopped)
	{
		return false;
	}

	// A pool that has not started has no threads to run tasks on
	if (threads.empty ())
	{
		return false;
	}

	return true;
}

uint64_t nano::thread_pool::queued_tasks () const
{
	return num_tasks;
}

uint64_t nano::thread_pool::delayed_tasks () const
{
	return num_delayed;
}

nano::container_info nano::thread_pool::container_info () const
{
	nano::container_info info;
	info.put ("tasks", num_tasks);
	info.put ("delayed", num_delayed);
	return info;
}
