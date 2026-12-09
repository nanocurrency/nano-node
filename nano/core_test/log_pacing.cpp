#include <nano/lib/log_pacing.hpp>

#include <gtest/gtest.h>

#include <chrono>

using namespace std::chrono_literals;

/*
 * A line that goes out holds its message back for the period, and the message goes out again once the period has passed.
 */
TEST (log_pacing, held_back_within_period)
{
	nano::log_pacing pacing;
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
	nano::log_pacing pacing;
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
 * In its own level mode a logger paces the lines it logs at its own level, with info and above counting as one level, and logs every line of a level above that.
 * In all levels mode it paces every line it logs.
 */
TEST (log_pacing, is_paced)
{
	auto const own_level = nano::log::pace_mode::own_level;
	auto const all_levels = nano::log::pace_mode::all_levels;

	// A logger at trace logs every line above trace of its own level messages
	ASSERT_FALSE (nano::log::is_paced (nano::log::level::debug, nano::log::level::trace, own_level));
	ASSERT_FALSE (nano::log::is_paced (nano::log::level::info, nano::log::level::trace, own_level));
	ASSERT_FALSE (nano::log::is_paced (nano::log::level::warn, nano::log::level::trace, own_level));

	// A logger at debug paces debug lines and logs every line above them
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::debug, nano::log::level::debug, own_level));
	ASSERT_FALSE (nano::log::is_paced (nano::log::level::info, nano::log::level::debug, own_level));
	ASSERT_FALSE (nano::log::is_paced (nano::log::level::warn, nano::log::level::debug, own_level));
	ASSERT_FALSE (nano::log::is_paced (nano::log::level::error, nano::log::level::debug, own_level));
	ASSERT_FALSE (nano::log::is_paced (nano::log::level::critical, nano::log::level::debug, own_level));

	// A logger at info paces info and everything above it
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::info, nano::log::level::info, own_level));
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::warn, nano::log::level::info, own_level));
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::error, nano::log::level::info, own_level));
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::critical, nano::log::level::info, own_level));

	// A logger at warn paces warnings and errors
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::warn, nano::log::level::warn, own_level));
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::error, nano::log::level::warn, own_level));

	// In all levels mode even the most verbose logger paces every line
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::debug, nano::log::level::trace, all_levels));
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::info, nano::log::level::trace, all_levels));
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::info, nano::log::level::debug, all_levels));
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::warn, nano::log::level::debug, all_levels));
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::info, nano::log::level::info, all_levels));
}

/*
 * A message is forgotten once its period has passed, so only the messages still held back are remembered.
 */
TEST (log_pacing, expired_forgotten)
{
	nano::log_pacing pacing;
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
	nano::log_pacing pacing{ /* max size */ 2 };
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
	nano::log_pacing pacing{ /* max size */ 1 };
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