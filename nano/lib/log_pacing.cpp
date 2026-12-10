#include <nano/lib/assert.hpp>
#include <nano/lib/config.hpp>
#include <nano/lib/hashing.hpp>
#include <nano/lib/log_pacing.hpp>

#include <algorithm>
#include <limits>

namespace
{
// Tenths of a second since the clock's epoch, rounded down, which is how the lock-free cache keeps time
uint32_t cache_ticks (nano::log::pacing_memo::clock::time_point time)
{
	auto const tenths = std::chrono::duration_cast<std::chrono::duration<int64_t, std::ratio<1, 10>>> (time.time_since_epoch ()).count ();
	return static_cast<uint32_t> (std::clamp<int64_t> (tenths, 0, std::numeric_limits<uint32_t>::max ()));
}
}

nano::log::pacing_memo::pacing_memo (std::size_t max_size_a) :
	max_size{ max_size_a },
	slot_ids (nano::is_debug_build () ? bucket_count * bucket_size : 0)
{
	debug_assert (max_size > 0);
}

bool nano::log::pacing_memo::admit (uint64_t id, clock::duration period, clock::time_point now)
{
	// A message the cache knows to be held back needs no lock
	if (held (id, now))
	{
		// Two messages sharing a bucket and a tag would hold each other back without anyone noticing
		debug_assert (tag_unshared (id));
		return false;
	}

	std::lock_guard guard{ mutex };

	// Forget the messages whose hold has passed, so whatever is left is still held back
	auto & by_expiry = entries.get<tag_expiry> ();
	while (!by_expiry.empty () && by_expiry.begin ()->expiry <= now)
	{
		by_expiry.erase (by_expiry.begin ());
	}

	// A held message the cache had no note of gets one for the next call
	auto & by_id = entries.get<tag_id> ();
	if (auto existing = by_id.find (id); existing != by_id.end ())
	{
		remember (id, existing->expiry, now);
		return false;
	}

	// A line without a hold leaves nothing to remember, so it evicts nothing either
	if (period <= clock::duration::zero ())
	{
		return true;
	}

	// Make room by evicting the messages closest to being released anyway
	while (!entries.empty () && entries.size () >= max_size)
	{
		forget (by_expiry.begin ()->id);
		by_expiry.erase (by_expiry.begin ());
	}

	auto const expiry = now + period;
	entries.insert (entry{ id, expiry });
	remember (id, expiry, now);
	return true;
}

std::size_t nano::log::pacing_memo::size () const
{
	std::lock_guard guard{ mutex };
	return entries.size ();
}

bool nano::log::pacing_memo::held (uint64_t id, clock::time_point now) const
{
	auto const mixed = nano::mix64 (id);
	auto const tag = mixed >> 32;
	auto const now_ticks = cache_ticks (now);

	for (auto const & slot : buckets[mixed % bucket_count].slots)
	{
		auto const word = slot.load (std::memory_order_relaxed);
		auto const same_message = (word >> 32) == tag;
		auto const still_held = now_ticks < static_cast<uint32_t> (word);
		if (same_message && still_held)
		{
			return true;
		}
	}
	return false;
}

void nano::log::pacing_memo::remember (uint64_t id, clock::time_point expiry, clock::time_point now)
{
	auto const mixed = nano::mix64 (id);
	auto const tag = mixed >> 32;
	auto const now_ticks = cache_ticks (now);
	auto const expiry_ticks = cache_ticks (expiry);

	// The cache lets go at the start of the tick a hold ends in, so one ending in the current tick is not worth a slot
	if (expiry_ticks <= now_ticks)
	{
		return;
	}

	// Take the slot the message has already, or one whose hold has passed; with neither, the message is decided under the lock until one frees up
	auto const bucket_index = mixed % bucket_count;
	auto & slots = buckets[bucket_index].slots;
	for (std::size_t index = 0; index < slots.size (); ++index)
	{
		auto const word = slots[index].load (std::memory_order_relaxed);
		auto const same_message = (word >> 32) == tag;
		auto const passed = static_cast<uint32_t> (word) <= now_ticks;
		if (same_message || passed)
		{
			slots[index].store ((tag << 32) | expiry_ticks, std::memory_order_relaxed);
			if (nano::is_debug_build ())
			{
				slot_ids[bucket_index * bucket_size + index] = id;
			}
			return;
		}
	}
}

void nano::log::pacing_memo::forget (uint64_t id)
{
	auto const mixed = nano::mix64 (id);
	auto const tag = mixed >> 32;

	for (auto & slot : buckets[mixed % bucket_count].slots)
	{
		auto const word = slot.load (std::memory_order_relaxed);
		if ((word >> 32) == tag)
		{
			slot.store (0, std::memory_order_relaxed);
		}
	}
}

bool nano::log::pacing_memo::tag_unshared (uint64_t id) const
{
	// Under the mutex no slot is being rewritten, so a slot and the message noted for it belong together
	std::lock_guard guard{ mutex };

	auto const mixed = nano::mix64 (id);
	auto const tag = mixed >> 32;
	auto const bucket_index = mixed % bucket_count;
	auto const & slots = buckets[bucket_index].slots;

	for (std::size_t index = 0; index < slots.size (); ++index)
	{
		auto const word = slots[index].load (std::memory_order_relaxed);
		auto const carries_tag = word != 0 && (word >> 32) == tag;
		auto const written_for = slot_ids[bucket_index * bucket_size + index];
		if (carries_tag && written_for != id)
		{
			return false;
		}
	}
	return true;
}
