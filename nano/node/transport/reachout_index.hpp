#pragma once

#include <nano/lib/network_types.hpp>
#include <nano/node/endpoint.hpp>
#include <nano/node/endpoint_templ.hpp>

#include <boost/multi_index/hashed_index.hpp>
#include <boost/multi_index/member.hpp>
#include <boost/multi_index/ordered_index.hpp>
#include <boost/multi_index_container.hpp>

#include <chrono>
#include <cstddef>

namespace mi = boost::multi_index;

namespace nano::transport
{
/**
 * Endpoints this node has reached out to. Each one is held back from further reachouts until it is erased, when a channel to it is created or the reachout is released, or until a purge drops it.
 * Holds no lock and reads no clock: the channels container drives it under its own mutex, and tests drive it directly
 */
class reachout_index final
{
public:
	// Records a reachout to the endpoint started at `now`, false while an earlier one still holds it
	bool track (nano::tcp_endpoint const &, std::chrono::steady_clock::time_point now);
	// Forgets the reachout to the endpoint, so it can be reached out to again at once
	void erase (nano::tcp_endpoint const &);
	// Forgets the reachouts started before the cutoff
	void purge (std::chrono::steady_clock::time_point cutoff);

	// Reachouts at the address, where an IPv4 address or an IPv6 /48 counts as one IP
	std::size_t count_per_ip (nano::ip_address const &) const;
	// Reachouts in the address's subnetwork, an IPv4 /24 or an IPv6 /32
	std::size_t count_per_subnetwork (nano::ip_address const &) const;

	std::size_t size () const;

private:
	// A reachout, with the keys it is counted under
	struct entry
	{
		nano::tcp_endpoint endpoint;
		nano::ip_address address; // The IPv4 address or IPv6 subnet the per IP count goes by
		nano::ip_address subnetwork; // The subnetwork the per subnetwork count goes by
		std::chrono::steady_clock::time_point start; // When the reachout was made
	};

	// clang-format off
	class tag_endpoint {};
	class tag_address {};
	class tag_subnetwork {};
	class tag_start {};

	using ordered_entries = boost::multi_index_container<entry,
	mi::indexed_by<
		mi::hashed_unique<mi::tag<tag_endpoint>,
			mi::member<entry, nano::tcp_endpoint, &entry::endpoint>>,
		mi::hashed_non_unique<mi::tag<tag_address>,
			mi::member<entry, nano::ip_address, &entry::address>>,
		mi::hashed_non_unique<mi::tag<tag_subnetwork>,
			mi::member<entry, nano::ip_address, &entry::subnetwork>>,
		mi::ordered_non_unique<mi::tag<tag_start>,
			mi::member<entry, std::chrono::steady_clock::time_point, &entry::start>>
	>>;
	// clang-format on

	ordered_entries entries;
};
}
