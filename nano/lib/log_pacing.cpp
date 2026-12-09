#include <nano/lib/assert.hpp>
#include <nano/lib/log_pacing.hpp>

#include <algorithm>

nano::log_pacing::log_pacing (std::size_t max_size_a) :
	max_size{ max_size_a }
{
	debug_assert (max_size > 0);
}

bool nano::log_pacing::admit (uint64_t id, std::chrono::steady_clock::duration period, std::chrono::steady_clock::time_point now)
{
	// Forget the messages whose hold has passed, so whatever is left is still held back
	auto & by_expiry = entries.get<tag_expiry> ();
	while (!by_expiry.empty () && by_expiry.begin ()->expiry <= now)
	{
		by_expiry.erase (by_expiry.begin ());
	}

	if (entries.get<tag_id> ().contains (id))
	{
		return false;
	}

	// A line without a hold leaves nothing to remember, so it evicts nothing either
	if (period <= std::chrono::steady_clock::duration::zero ())
	{
		return true;
	}

	// Make room by evicting the messages closest to being released anyway
	while (!entries.empty () && entries.size () >= max_size)
	{
		by_expiry.erase (by_expiry.begin ());
	}

	entries.insert (entry{ id, now + period });
	return true;
}

std::size_t nano::log_pacing::size () const
{
	return entries.size ();
}

/*
 *
 */

bool nano::log::is_paced (nano::log::level level, nano::log::level threshold, nano::log::pace_mode mode)
{
	switch (mode)
	{
		case nano::log::pace_mode::own_level:
		{
			// Info and above count as one level, so a logger at info paces warnings and errors too
			auto const paced_from = std::min (level, nano::log::level::info);
			return threshold >= paced_from;
		}
		case nano::log::pace_mode::all_levels:
		{
			return true;
		}
	}
	debug_assert (false);
	return true;
}
