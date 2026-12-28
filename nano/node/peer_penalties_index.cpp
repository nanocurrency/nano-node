#include <nano/node/peer_penalties_index.hpp>
#include <nano/node/transport/transport.hpp>
#include <nano/secure/network_params.hpp>

#include <algorithm>

nano::peer_penalties_index::peer_penalties_index (nano::peer_penalties_constants const & constants_a) :
	constants{ constants_a }
{
}

auto nano::peer_penalties_index::strike (nano::ip_address const & address, clock::time_point now) -> penalty
{
	// Forget the addresses whose retention has passed, the struck one may be among them
	auto & by_ban_end = entries.get<tag_ban_end> ();
	by_ban_end.erase (by_ban_end.begin (), by_ban_end.upper_bound (now - constants.retention));

	// IPv4 addresses are kept in the mapped form peers are seen with, so both spellings of an address are one entry
	auto const key = nano::transport::mapped_from_v4_or_v6 (address);
	auto & by_address = entries.get<tag_address> ();
	auto existing = by_address.find (key);
	if (existing == by_address.end ())
	{
		// A full table makes room by dropping the address that would be forgotten soonest
		if (!entries.empty () && entries.size () >= constants.max_size)
		{
			by_ban_end.erase (by_ban_end.begin ());
		}
		existing = by_address.insert ({ .address = key, .strikes = 0, .ban = std::chrono::seconds{ 0 }, .ban_end = now }).first;
	}

	auto const strikes = existing->strikes + 1;
	auto const ban = ban_for (strikes);
	by_address.modify (existing, [strikes, ban, now] (entry & record) {
		record.strikes = strikes;
		record.ban = ban;
		record.ban_end = now + ban;
	});
	return { .strikes = strikes, .ban = ban };
}

bool nano::peer_penalties_index::banned (nano::ip_address const & address, clock::time_point now) const
{
	auto const & by_address = entries.get<tag_address> ();
	auto const existing = by_address.find (nano::transport::mapped_from_v4_or_v6 (address));
	if (existing == by_address.end ())
	{
		return false;
	}
	// A warning is no ban, even for a caller whose time is from just before the strike
	bool const earned_ban = existing->ban > std::chrono::seconds{ 0 };
	return earned_ban && now < existing->ban_end;
}

std::size_t nano::peer_penalties_index::size () const
{
	return entries.size ();
}

std::chrono::seconds nano::peer_penalties_index::ban_for (std::size_t strikes) const
{
	// The first strike is a warning
	if (strikes < 2)
	{
		return std::chrono::seconds{ 0 };
	}
	// The second strike earns the initial ban, every one after it twice the ban before, up to the cap
	auto ban = std::min (constants.ban_initial, constants.ban_max);
	for (std::size_t strike = 2; strike < strikes && ban < constants.ban_max; ++strike)
	{
		ban = std::min (ban * 2, constants.ban_max);
	}
	return ban;
}
