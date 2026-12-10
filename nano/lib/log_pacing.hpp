#pragma once

#include <boost/multi_index/hashed_index.hpp>
#include <boost/multi_index/member.hpp>
#include <boost/multi_index/ordered_index.hpp>
#include <boost/multi_index_container.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace mi = boost::multi_index;

namespace nano::log
{
/**
 * Holds paced log messages back, letting one line of each message out per period.
 * Safe to call from any thread: a message that is held back is answered without locking, from a cache of the holds, and anything else is decided under a lock.
 * Remembers only the messages it currently holds back, the ones expiring first are evicted beyond its size limit
 */
class pacing_memo final
{
public:
	static std::size_t constexpr default_max_size = 4 * 1024;

	// Buckets of the lock-free cache and the messages each has room for
	static std::size_t constexpr bucket_count = 128;
	static std::size_t constexpr bucket_size = 8;

	using clock = std::chrono::steady_clock;

public:
	explicit pacing_memo (std::size_t max_size = default_max_size);

	// Whether a line of the message with the given identity goes out now; one that does holds the message back for `period`
	bool admit (uint64_t id, clock::duration period, clock::time_point now);

	// Messages remembered, which includes holds that have passed since a line was last decided
	std::size_t size () const;

private:
	// Whether the cache knows the message to be held back, asked without the mutex
	bool held (uint64_t id, clock::time_point now) const;

	// Notes the message's hold in the cache, if its bucket has room
	void remember (uint64_t id, clock::time_point expiry, clock::time_point now);

	// Drops the message's hold from the cache
	void forget (uint64_t id);

	// Whether every cache slot carrying the message's tag was written for it, which debug builds check to catch two messages sharing a tag
	bool tag_unshared (uint64_t id) const;

private:
	// A message held back from logging until its expiry
	struct entry
	{
		uint64_t id;
		clock::time_point expiry;
	};

	std::size_t const max_size;

	// clang-format off
	class tag_id {};
	class tag_expiry {};

	using ordered_entries = boost::multi_index_container<entry,
	mi::indexed_by<
		mi::hashed_unique<mi::tag<tag_id>,
			mi::member<entry, uint64_t, &entry::id>>,
		mi::ordered_non_unique<mi::tag<tag_expiry>,
			mi::member<entry, clock::time_point, &entry::expiry>>
	>>;
	// clang-format on

	// Every message held back, which decides what goes out
	ordered_entries entries;
	mutable std::mutex mutex;

	// One cache line of words, each packing a tag of a message with the end of its hold
	struct alignas (64) bucket
	{
		std::array<std::atomic<uint64_t>, bucket_size> slots{};
	};

	// Holds copied from the entries for readers to check without the mutex, written only under it
	std::array<bucket, bucket_count> buckets;

	// Message each cache slot was last written for, which only debug builds keep
	std::vector<uint64_t> slot_ids;
};
}
