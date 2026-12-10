#include <nano/lib/log_pacing.hpp>

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

/*
 * A line that goes out holds its message back for the period, and the message goes out again once the period has passed.
 */
TEST (log_pacing, held_back_within_period)
{
	nano::log::pacing_memo pacing;
	auto const now = std::chrono::steady_clock::now ();

	// The first line of a message goes out
	ASSERT_TRUE (pacing.admit (1, 1h, now));

	// Further lines are held back until the period has passed
	ASSERT_FALSE (pacing.admit (1, 1h, now));
	ASSERT_FALSE (pacing.admit (1, 1h, now + 1h - 1s));

	// Once it has, the next line goes out and holds the message back for another period
	ASSERT_TRUE (pacing.admit (1, 1h, now + 1h));
	ASSERT_FALSE (pacing.admit (1, 1h, now + 2h - 1s));
}

/*
 * Each message keeps a pace of its own, so holding one back leaves the others free to go out.
 */
TEST (log_pacing, messages_paced_apart)
{
	nano::log::pacing_memo pacing;
	auto const now = std::chrono::steady_clock::now ();

	// The first line of each message goes out
	ASSERT_TRUE (pacing.admit (1, 1h, now));
	ASSERT_TRUE (pacing.admit (2, 1h, now));

	// Both are held back from then on
	ASSERT_FALSE (pacing.admit (1, 1h, now));
	ASSERT_FALSE (pacing.admit (2, 1h, now));
	ASSERT_EQ (2, pacing.size ());
}

/*
 * A message is forgotten once its period has passed, so only the messages still held back are remembered.
 */
TEST (log_pacing, expired_forgotten)
{
	nano::log::pacing_memo pacing;
	auto const now = std::chrono::steady_clock::now ();

	// Two messages held back for different periods
	ASSERT_TRUE (pacing.admit (1, 1h, now));
	ASSERT_TRUE (pacing.admit (2, 2h, now));
	ASSERT_EQ (2, pacing.size ());

	// Once the shorter period has passed, its message is forgotten while the other is still held back
	ASSERT_TRUE (pacing.admit (3, 1h, now + 1h));
	ASSERT_EQ (2, pacing.size ());
	ASSERT_FALSE (pacing.admit (2, 2h, now + 1h));
}

/*
 * Beyond its size limit the pacing evicts the message closest to being released, whatever order the messages came in, and the evicted one may then go out early.
 */
TEST (log_pacing, max_size)
{
	nano::log::pacing_memo pacing{ /* max size */ 2 };
	auto const now = std::chrono::steady_clock::now ();

	// A long hold first, then a shorter one, so the oldest message is not the one closest to release
	ASSERT_TRUE (pacing.admit (1, 20s, now));
	ASSERT_TRUE (pacing.admit (2, 10s, now));

	// A third message evicts the shorter hold
	ASSERT_TRUE (pacing.admit (3, 30s, now));
	ASSERT_EQ (2, pacing.size ());

	// The oldest is still held back, the evicted one goes out again
	ASSERT_FALSE (pacing.admit (1, 20s, now));
	ASSERT_TRUE (pacing.admit (2, 10s, now));
	ASSERT_EQ (2, pacing.size ());
}

/*
 * A line without a hold goes out every time and takes no room, so it never evicts a message that is held back.
 */
TEST (log_pacing, zero_period)
{
	nano::log::pacing_memo pacing{ /* max size */ 1 };
	auto const now = std::chrono::steady_clock::now ();

	// A message held back for an hour fills the pacing
	ASSERT_TRUE (pacing.admit (1, 1h, now));

	// Lines of another message without a hold all go out
	ASSERT_TRUE (pacing.admit (2, 0s, now));
	ASSERT_TRUE (pacing.admit (2, 0s, now));

	// The held message stays held, the only one remembered
	ASSERT_FALSE (pacing.admit (1, 1h, now));
	ASSERT_EQ (1, pacing.size ());
}

/*
 * A hold too short for the lock-free cache to keep is still enforced.
 */
TEST (log_pacing, short_period)
{
	nano::log::pacing_memo pacing;

	// Start on a whole second, so that the hold ends within the cache's first tenth of a second and cannot be cached
	auto const now = std::chrono::steady_clock::time_point{ std::chrono::duration_cast<std::chrono::seconds> (std::chrono::steady_clock::now ().time_since_epoch ()) };

	// A hold shorter than the tenth of a second the cache keeps time in
	ASSERT_TRUE (pacing.admit (1, 50ms, now));

	// The message is held back until the hold has passed
	ASSERT_FALSE (pacing.admit (1, 50ms, now));
	ASSERT_FALSE (pacing.admit (1, 50ms, now + 49ms));
	ASSERT_TRUE (pacing.admit (1, 50ms, now + 50ms));
}

/*
 * More messages than the lock-free cache has room for are all still held back.
 */
TEST (log_pacing, beyond_memo_room)
{
	nano::log::pacing_memo pacing;
	auto const now = std::chrono::steady_clock::now ();

	// Three times as many messages as the cache holds, within the size limit
	auto const messages = nano::log::pacing_memo::bucket_count * nano::log::pacing_memo::bucket_size * 3;
	ASSERT_LT (messages, nano::log::pacing_memo::default_max_size);

	// The first line of every message goes out
	for (uint64_t id = 0; id < messages; ++id)
	{
		ASSERT_TRUE (pacing.admit (id, 1h, now));
	}
	ASSERT_EQ (messages, pacing.size ());

	// Every message is held back from then on, asked twice so that the locked path and the cache both answer
	for (auto round = 0; round < 2; ++round)
	{
		for (uint64_t id = 0; id < messages; ++id)
		{
			ASSERT_FALSE (pacing.admit (id, 1h, now + 1min));
		}
	}

	// And every one goes out again once its period has passed
	for (uint64_t id = 0; id < messages; ++id)
	{
		ASSERT_TRUE (pacing.admit (id, 1h, now + 1h));
	}
}

/*
 * However many threads log a message at once, one line of it goes out.
 */
TEST (log_pacing, one_line_across_threads)
{
	nano::log::pacing_memo pacing;
	auto const now = std::chrono::steady_clock::now ();

	// Every thread logs each of the messages in turn, all starting together
	constexpr std::size_t messages = 100;
	constexpr std::size_t thread_count = 8;
	std::array<std::atomic<std::size_t>, messages> admitted{};
	std::atomic<bool> start{ false };

	std::vector<std::thread> threads;
	for (std::size_t thread = 0; thread < thread_count; ++thread)
	{
		threads.emplace_back ([&] {
			while (!start)
			{
				std::this_thread::yield ();
			}
			for (std::size_t id = 0; id < messages; ++id)
			{
				if (pacing.admit (id, 1h, now))
				{
					++admitted[id];
				}
			}
		});
	}
	start = true;
	for (auto & thread : threads)
	{
		thread.join ();
	}

	// Exactly one thread got each message out
	for (std::size_t id = 0; id < messages; ++id)
	{
		ASSERT_EQ (1, admitted[id]);
	}
	ASSERT_EQ (messages, pacing.size ());
}
