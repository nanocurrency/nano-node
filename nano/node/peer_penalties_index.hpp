#pragma once

#include <nano/lib/network_types.hpp>
#include <nano/node/endpoint.hpp>
#include <nano/node/endpoint_templ.hpp>
#include <nano/secure/fwd.hpp>

#include <boost/multi_index/hashed_index.hpp>
#include <boost/multi_index/member.hpp>
#include <boost/multi_index/ordered_index.hpp>
#include <boost/multi_index_container.hpp>

#include <chrono>
#include <cstddef>

namespace mi = boost::multi_index;

namespace nano
{
/**
 * Strikes against the addresses of misbehaving peers and the bans they earn.
 * The first strike against an address is a warning.
 * Every further one while the address is remembered bans it, for a time that doubles with each strike up to a cap.
 * An address is forgotten once the retention time has passed since its last strike or the end of its ban, and its next strike is a first one again.
 * Holds no lock and reads no clock: the component around it drives it under its own mutex, and tests drive it directly
 */
class peer_penalties_index final
{
public:
	using clock = std::chrono::steady_clock;

public:
	// What a strike earned an address
	struct penalty final
	{
		std::size_t strikes; // Strikes against the address since it was last forgotten, this one included
		std::chrono::seconds ban; // How long the address is banned from the strike on, zero for a warning
	};

	explicit peer_penalties_index (nano::peer_penalties_constants const &);

	// Records a strike against the address at `now`, and forgets every address whose retention has passed by then
	penalty strike (nano::ip_address const &, clock::time_point now);
	// Whether the address is banned at `now`
	bool banned (nano::ip_address const &, clock::time_point now) const;

	// Addresses remembered, counting those whose retention has passed since the last strike
	std::size_t size () const;

private:
	// The ban an address earns with the given number of strikes against it
	std::chrono::seconds ban_for (std::size_t strikes) const;

private: // Dependencies
	nano::peer_penalties_constants const & constants;

private:
	// An address with the strikes against it
	struct entry
	{
		nano::ip_address address;
		std::size_t strikes;
		std::chrono::seconds ban; // Ban the latest strike earned, zero for a warning
		clock::time_point ban_end; // End of that ban, the time of the strike itself when it was a warning
	};

	// clang-format off
	class tag_address {};
	class tag_ban_end {};

	using ordered_entries = boost::multi_index_container<entry,
	mi::indexed_by<
		mi::hashed_unique<mi::tag<tag_address>,
			mi::member<entry, nano::ip_address, &entry::address>>,
		mi::ordered_non_unique<mi::tag<tag_ban_end>,
			mi::member<entry, clock::time_point, &entry::ban_end>>
	>>;
	// clang-format on

	ordered_entries entries;
};
}
