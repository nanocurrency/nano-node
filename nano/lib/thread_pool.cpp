#include <nano/lib/container_info.hpp>
#include <nano/lib/thread_pool.hpp>

nano::thread_pool::thread_pool (unsigned num_threads_a, nano::thread_role::name thread_name_a, bool auto_start) :
	num_threads{ num_threads_a },
	thread_name{ thread_name_a },
	thread_names_latch{ num_threads_a }
{
	if (auto_start)
	{
		start ();
	}
}

nano::thread_pool::~thread_pool ()
{
	// Must be stopped before destruction to avoid running tasks when node components are being destroyed
	debug_assert (!thread_pool_impl);
}

void nano::thread_pool::start ()
{
	debug_assert (!stopped);
	debug_assert (!thread_pool_impl);
	thread_pool_impl = std::make_unique<boost::asio::thread_pool> (num_threads);
	set_thread_names ();
}

void nano::thread_pool::stop ()
{
	nano::unique_lock<nano::mutex> lock{ mutex };
	auto const was_stopped = stopped.exchange (true);
	if (!was_stopped && thread_pool_impl)
	{
		// TODO: Is this still needed?
#if defined(BOOST_ASIO_HAS_IOCP)
		// A hack needed for Windows to prevent deadlock during destruction, described here: https://github.com/chriskohlhoff/asio/issues/431
		boost::asio::use_service<boost::asio::detail::win_iocp_io_context> (*thread_pool_impl).stop ();
#endif

		lock.unlock ();

		thread_pool_impl->stop ();
		thread_pool_impl->join ();

		lock.lock ();
		thread_pool_impl = nullptr;
	}
}

bool nano::thread_pool::alive () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };
	return thread_pool_impl != nullptr;
}

uint64_t nano::thread_pool::queued_tasks () const
{
	return num_tasks;
}

uint64_t nano::thread_pool::delayed_tasks () const
{
	return num_delayed;
}

uint64_t nano::thread_pool::dropped_tasks () const
{
	return num_dropped;
}

nano::container_info nano::thread_pool::container_info () const
{
	nano::container_info info;
	info.put ("tasks", num_tasks);
	info.put ("delayed", num_delayed);
	info.put ("dropped", num_dropped);
	return info;
}

bool nano::thread_pool::running () const
{
	debug_assert (!mutex.try_lock ());

	// A stopped pool takes no more tasks
	if (stopped)
	{
		return false;
	}

	// A pool that has not started has no threads to run tasks on
	if (!thread_pool_impl)
	{
		return false;
	}

	return true;
}

void nano::thread_pool::set_thread_names ()
{
	for (auto i = 0u; i < num_threads; ++i)
	{
		boost::asio::post (*thread_pool_impl, [this] () {
			nano::thread_role::set (thread_name);
			thread_names_latch.arrive_and_wait ();
		});
	}
	thread_names_latch.wait ();
}
