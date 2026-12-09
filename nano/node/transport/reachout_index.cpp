#include <nano/node/transport/reachout_index.hpp>
#include <nano/node/transport/transport.hpp>

bool nano::transport::reachout_index::track (nano::tcp_endpoint const & endpoint, std::chrono::steady_clock::time_point now)
{
	auto const [_, inserted] = entries.insert ({
	.endpoint = endpoint,
	.address = nano::transport::ipv4_address_or_ipv6_subnet (endpoint.address ()),
	.subnetwork = nano::transport::map_address_to_subnetwork (endpoint.address ()),
	.start = now,
	});
	return inserted;
}

void nano::transport::reachout_index::erase (nano::tcp_endpoint const & endpoint)
{
	entries.get<tag_endpoint> ().erase (endpoint);
}

void nano::transport::reachout_index::purge (std::chrono::steady_clock::time_point cutoff)
{
	auto & by_start = entries.get<tag_start> ();
	by_start.erase (by_start.begin (), by_start.lower_bound (cutoff));
}

std::size_t nano::transport::reachout_index::count_per_ip (nano::ip_address const & address) const
{
	return entries.get<tag_address> ().count (nano::transport::ipv4_address_or_ipv6_subnet (address));
}

std::size_t nano::transport::reachout_index::count_per_subnetwork (nano::ip_address const & address) const
{
	return entries.get<tag_subnetwork> ().count (nano::transport::map_address_to_subnetwork (address));
}

std::size_t nano::transport::reachout_index::size () const
{
	return entries.size ();
}
