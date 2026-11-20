#include <nano/lib/errors.hpp>
#include <nano/lib/formatting.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/network_formatting.hpp>
#include <nano/messages/keepalive.hpp>
#include <nano/node/network.hpp>
#include <nano/node/node.hpp>
#include <nano/node/node_observers.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/peer_blocklist.hpp>
#include <nano/node/transport/formatting.hpp>
#include <nano/node/transport/tcp_channels.hpp>
#include <nano/node/transport/tcp_listener.hpp>
#include <nano/node/transport/tcp_server.hpp>

#include <algorithm>
#include <ranges>

/*
 * tcp_channels
 */

nano::transport::tcp_channels::tcp_channels (nano::node & node) :
	node{ node },
	reachouts{ {
	.cooldown = node.config.network->reachout_cooldown,
	.cooldown_max = node.config.network->reachout_cooldown_max,
	} }
{
}

nano::transport::tcp_channels::~tcp_channels ()
{
	debug_assert (channels.empty ());
}

void nano::transport::tcp_channels::start ()
{
}

void nano::transport::tcp_channels::stop ()
{
	{
		nano::lock_guard<nano::mutex> lock{ mutex };
		stopped = true;
	}
	condition.notify_all ();

	close ();
}

void nano::transport::tcp_channels::close ()
{
	// Close outside the lock; close() blocks on an io_context join and can deadlock if held under the mutex
	decltype (channels) channels_l;
	{
		nano::lock_guard<nano::mutex> lock{ mutex };
		channels_l.swap (channels);
	}

	for (auto const & entry : channels_l)
	{
		entry.socket->close ();
		entry.server->close ();
		entry.channel->close ();
	}
}

auto nano::transport::tcp_channels::check (const nano::tcp_endpoint & endpoint, const nano::account & node_id) const -> channel_result
{
	debug_assert (!mutex.try_lock ());

	if (stopped)
	{
		return channel_result::rejected;
	}

	if (node.network.not_a_peer (nano::transport::map_tcp_to_endpoint (endpoint)))
	{
		node.stats.inc (nano::stat::type::tcp_channels_rejected, nano::stat::detail::not_a_peer);
		node.logger.debug (nano::log::type::tcp_channels, "Rejected invalid endpoint channel: {}", endpoint);

		return channel_result::rejected;
	}

	if (node.peer_blocklist.contains (node_id) || node.peer_blocklist.contains (endpoint.address ()))
	{
		node.stats.inc (nano::stat::type::tcp_channels_rejected, nano::stat::detail::blocklisted);
		node.logger.debug (nano::log::type::tcp_channels, "Rejected blocklisted channel: {} ({})", endpoint, nano::log::as_node_id (node_id));

		return channel_result::rejected;
	}

	// Only channels with the same node id from the same IP are duplicates
	auto const duplicate = std::find_if (channels.begin (), channels.end (), [&endpoint, &node_id] (auto const & entry) {
		return nano::transport::is_same_ip (entry.endpoint ().address (), endpoint.address ()) && entry.node_id () == node_id;
	});

	if (duplicate != channels.end ())
	{
		node.stats.inc (nano::stat::type::tcp_channels_rejected, nano::stat::detail::channel_duplicate);
		node.logger.debug (nano::log::type::tcp_channels, "Rejected duplicate channel: {} ({})", endpoint, nano::log::as_node_id (node_id));

		// The node is connected only while that channel lives, a dead one just keeps its place until purge removes it
		if (duplicate->channel->alive ())
		{
			return channel_result::duplicate;
		}
		else
		{
			return channel_result::occupied;
		}
	}

	// The registry holds one channel per endpoint under any node id, and a dead channel keeps its endpoint until purge removes it
	if (channels.get<endpoint_tag> ().contains (endpoint))
	{
		node.stats.inc (nano::stat::type::tcp_channels_rejected, nano::stat::detail::channel_duplicate_endpoint);
		node.logger.debug (nano::log::type::tcp_channels, "Rejected channel at a registered endpoint: {} ({})", endpoint, nano::log::as_node_id (node_id));

		return channel_result::occupied;
	}

	return channel_result::accepted;
}

auto nano::transport::tcp_channels::create (const std::shared_ptr<nano::transport::tcp_socket> & socket, const std::shared_ptr<nano::transport::tcp_server> & server, const nano::transport::peer_info & peer) -> create_result
{
	auto const endpoint = socket->get_remote_endpoint ();
	debug_assert (endpoint.address ().is_v6 ());

	nano::unique_lock<nano::mutex> lock{ mutex };

	if (stopped)
	{
		return { channel_result::rejected, nullptr };
	}

	auto const check_result = check (endpoint, peer.node_id);
	if (check_result != channel_result::accepted)
	{
		node.stats.inc (nano::stat::type::tcp_channels, nano::stat::detail::channel_rejected);
		node.logger.debug (nano::log::type::tcp_channels, "Rejected channel: {} ({})", endpoint, nano::log::as_node_id (peer.node_id));
		// Rejection reason should be logged earlier

		return { check_result, nullptr };
	}

	auto & index = channels.get<endpoint_tag> ();

	// check () already rejects a registered endpoint, but a channel must never be built for one: dropping it here would join its tasks on this io thread
	if (index.contains (endpoint))
	{
		debug_assert (false);
		node.stats.inc (nano::stat::type::tcp_channels_rejected, nano::stat::detail::channel_duplicate_endpoint);
		node.stats.inc (nano::stat::type::tcp_channels, nano::stat::detail::channel_rejected);
		node.logger.debug (nano::log::type::tcp_channels, "Rejected channel at a registered endpoint: {} ({})", endpoint, nano::log::as_node_id (peer.node_id));

		return { channel_result::occupied, nullptr };
	}

	// This should be the only place in node where channels are created
	auto channel = std::make_shared<nano::transport::tcp_channel> (node, socket, peer);

	// The endpoint is free and the lock is still held, so the insert cannot fail
	auto [_, inserted] = index.emplace (channel, socket, server);
	release_assert (inserted, "channel endpoint already registered");

	node.stats.inc (nano::stat::type::tcp_channels, nano::stat::detail::channel_accepted);
	node.logger.debug (nano::log::type::tcp_channels, "Accepted channel: {} ({}) ({})",
	socket->get_remote_endpoint (),
	socket->get_endpoint_type (),
	nano::log::as_node_id (peer.node_id));

	lock.unlock ();

	node.observers.channel_connected.notify (channel);

	return { channel_result::accepted, channel };
}

void nano::transport::tcp_channels::erase (nano::tcp_endpoint const & endpoint_a)
{
	// Close outside the lock like `close ()` and `purge ()`: closing joins the entry's tasks, which must not happen under the mutex or on an io thread
	std::optional<channel_entry> entry;
	{
		nano::lock_guard<nano::mutex> lock{ mutex };
		auto & index = channels.get<endpoint_tag> ();
		if (auto it = index.find (endpoint_a); it != index.end ())
		{
			entry = *it;
			index.erase (it);
		}
	}
	if (entry)
	{
		node.logger.debug (nano::log::type::tcp_channels, "Removing channel: {}", entry->channel);

		entry->socket->close ();
		entry->server->close ();
		entry->channel->close ();
	}
}

std::size_t nano::transport::tcp_channels::size () const
{
	nano::lock_guard<nano::mutex> lock{ mutex };
	return channels.size ();
}

std::shared_ptr<nano::transport::tcp_channel> nano::transport::tcp_channels::find_channel (nano::tcp_endpoint const & endpoint_a) const
{
	nano::lock_guard<nano::mutex> lock{ mutex };
	std::shared_ptr<nano::transport::tcp_channel> result;
	auto existing (channels.get<endpoint_tag> ().find (endpoint_a));
	if (existing != channels.get<endpoint_tag> ().end ())
	{
		result = existing->channel;
	}
	return result;
}

std::unordered_set<std::shared_ptr<nano::transport::channel>> nano::transport::tcp_channels::random_set (std::size_t count_a, uint8_t min_version) const
{
	std::unordered_set<std::shared_ptr<nano::transport::channel>> result;
	result.reserve (count_a);
	nano::lock_guard<nano::mutex> lock{ mutex };
	// Stop trying to fill result with random samples after this many attempts
	auto random_cutoff (count_a * 2);
	// Usually count_a will be much smaller than peers.size()
	// Otherwise make sure we have a cutoff on attempting to randomly fill
	if (!channels.empty ())
	{
		for (auto i (0); i < random_cutoff && result.size () < count_a; ++i)
		{
			auto index = rng.random (channels.size ());
			auto channel = channels.get<random_access_tag> ()[index].channel;
			if (!channel->alive ())
			{
				continue;
			}

			if (channel->get_network_version () >= min_version)
			{
				result.insert (channel);
			}
		}
	}
	return result;
}

auto nano::transport::tcp_channels::sample (std::size_t count, channel_filter const & filter) const -> nano::transport::channel_list
{
	nano::transport::channel_list result;
	nano::lock_guard<nano::mutex> lock{ mutex };
	// Reservoir sampling: every channel passing the filter ends up in the result with the same probability, in one pass and without a copy of the list
	std::size_t passed = 0;
	for (auto const & entry : channels)
	{
		if (filter != nullptr && !filter (entry.channel))
		{
			continue;
		}
		++passed;
		if (result.size () < count)
		{
			result.push_back (entry.channel);
		}
		else if (auto const slot = rng.random (passed); slot < count)
		{
			result[slot] = entry.channel;
		}
	}
	// The first channels walked keep the slots they filled in walk order, so a shuffle makes the front of a sample as fair a pick as the whole
	for (std::size_t i = result.size (); i > 1; --i)
	{
		std::swap (result[i - 1], result[rng.random (i)]);
	}
	return result;
}

std::shared_ptr<nano::transport::tcp_channel> nano::transport::tcp_channels::find_node_id (nano::account const & node_id_a)
{
	std::shared_ptr<nano::transport::tcp_channel> result;
	nano::lock_guard<nano::mutex> lock{ mutex };
	auto existing (channels.get<node_id_tag> ().find (node_id_a));
	if (existing != channels.get<node_id_tag> ().end ())
	{
		result = existing->channel;
	}
	return result;
}

auto nano::transport::tcp_channels::track_reachout (nano::endpoint const & endpoint) -> std::shared_ptr<nano::transport::reachout>
{
	auto const tcp_endpoint = nano::transport::map_endpoint_to_tcp (endpoint);
	auto const address = tcp_endpoint.address ();
	auto const now = std::chrono::steady_clock::now ();

	nano::lock_guard<nano::mutex> lock{ mutex };

	// Don't overload a single IP: the channels cap the peers on it and the reachouts still holding cap how many of its endpoints are dialled per cooldown
	if (!node.flags.disable_max_peers_per_ip)
	{
		auto const connected = channels.get<ip_address_tag> ().count (nano::transport::ipv4_address_or_ipv6_subnet (address));
		auto const dialled = reachouts.count_per_ip (address, now);
		if (connected >= node.config.network->max_peers_per_ip || dialled >= node.config.network->max_peers_per_ip)
		{
			node.stats.inc (nano::stat::type::tcp, nano::stat::detail::max_per_ip, nano::stat::dir::out);
			return nullptr;
		}
	}

	if (!node.flags.disable_max_peers_per_subnetwork)
	{
		auto const connected = channels.get<subnetwork_tag> ().count (nano::transport::map_address_to_subnetwork (address));
		auto const dialled = reachouts.count_per_subnetwork (address, now);
		if (connected >= node.config.network->max_peers_per_subnetwork || dialled >= node.config.network->max_peers_per_subnetwork)
		{
			node.stats.inc (nano::stat::type::tcp, nano::stat::detail::max_per_subnetwork, nano::stat::dir::out);
			return nullptr;
		}
	}

	// Don't keepalive to nodes that already sent us something
	if (channels.get<endpoint_tag> ().contains (tcp_endpoint))
	{
		return nullptr;
	}

	// Nor to the endpoint a peer connected from another port reports as the one it listens on, which would only end in a duplicate channel
	auto const [same_ip_begin, same_ip_end] = channels.get<ip_address_tag> ().equal_range (nano::transport::ipv4_address_or_ipv6_subnet (address));
	auto const listening_here = std::any_of (same_ip_begin, same_ip_end, [&tcp_endpoint] (auto const & entry) {
		return entry.channel->get_peering_endpoint () == tcp_endpoint;
	});
	if (listening_here)
	{
		node.stats.inc (nano::stat::type::tcp_channels, nano::stat::detail::reachout_listener_connected);
		return nullptr;
	}

	// Recorded unless an earlier reachout still holds the endpoint
	return reachouts.track (tcp_endpoint, now);
}

void nano::transport::tcp_channels::purge (std::chrono::steady_clock::time_point cutoff_deadline)
{
	auto channels_l = all_channels ();

	auto should_close = [this, cutoff_deadline] (auto const & channel) {
		// Close channels to peers that were blocklisted after connecting, checked first so the stat counts every channel dropped by the list
		if (node.peer_blocklist.contains (channel->get_node_id ()) || node.peer_blocklist.contains (channel->get_remote_endpoint ().address ()))
		{
			node.stats.inc (nano::stat::type::tcp_channels_purge, nano::stat::detail::blocklisted);
			node.logger.debug (nano::log::type::tcp_channels, "Closing channel to blocklisted peer: {}", channel);

			return true; // Close
		}
		// Remove channels that haven't successfully sent a message within the cutoff time
		if (auto last = channel->get_last_packet_sent (); last < cutoff_deadline)
		{
			node.stats.inc (nano::stat::type::tcp_channels_purge, nano::stat::detail::idle);
			node.logger.debug (nano::log::type::tcp_channels, "Closing idle channel: {} (idle for {}s)",
			channel,
			nano::log::seconds_delta (last));

			return true; // Close
		}
		// Check if any tcp channels belonging to old protocol versions which may still be alive due to async operations
		if (channel->get_network_version () < node.network_params.network.protocol_version_min)
		{
			node.stats.inc (nano::stat::type::tcp_channels_purge, nano::stat::detail::outdated);
			node.logger.debug (nano::log::type::tcp_channels, "Closing channel with old protocol version: {}", channel);

			return true; // Close
		}
		return false;
	};

	// Close stale channels without holding the mutex
	for (auto const & channel : channels_l)
	{
		if (should_close (channel))
		{
			channel->close ();
		}
	}

	nano::unique_lock<nano::mutex> lock{ mutex };

	// Forget old reachouts, counting the ones the size limit evicts
	auto const evicted = reachouts.purge (std::chrono::steady_clock::now ());
	node.stats.add (nano::stat::type::tcp_channels, nano::stat::detail::reachout_evicted, evicted);

	// Erase dead channels from list, but close them outside of the lock
	auto erased_connections = erase_if_and_collect (channels, [this] (auto const & entry) {
		return !entry.channel->alive ();
	});

	lock.unlock ();

	for (auto const & connection : erased_connections)
	{
		node.stats.inc (nano::stat::type::tcp_channels, nano::stat::detail::erase_dead);
		node.logger.debug (nano::log::type::tcp_channels, "Removing dead channel: {}", connection.channel);

		connection.channel->close ();
	}
}

void nano::transport::tcp_channels::keepalive (std::chrono::steady_clock::time_point cutoff_deadline)
{
	nano::messages::keepalive message{ node.network_params.network };
	node.network.random_fill (message.peers);

	nano::unique_lock<nano::mutex> lock{ mutex };

	// Wake up channels
	std::vector<std::shared_ptr<nano::transport::tcp_channel>> to_wakeup;
	for (auto const & entry : channels)
	{
		if (entry.channel->get_last_packet_sent () < cutoff_deadline)
		{
			to_wakeup.push_back (entry.channel);
		}
	}

	lock.unlock ();

	for (auto & channel : to_wakeup)
	{
		channel->send (message, nano::transport::traffic_type::keepalive);
	}
}

std::optional<nano::messages::keepalive> nano::transport::tcp_channels::sample_keepalive ()
{
	nano::lock_guard<nano::mutex> lock{ mutex };

	size_t counter = 0;
	while (counter++ < channels.size ())
	{
		auto index = rng.random (channels.size ());
		if (auto channel = channels.get<random_access_tag> ()[index].channel)
		{
			if (auto keepalive = channel->pop_last_keepalive ())
			{
				return keepalive;
			}
		}
	}

	return std::nullopt;
}

std::deque<std::shared_ptr<nano::transport::channel>> nano::transport::tcp_channels::list (uint8_t minimum_version) const
{
	nano::lock_guard<nano::mutex> lock{ mutex };

	std::deque<std::shared_ptr<nano::transport::channel>> result;
	for (auto const & entry : channels)
	{
		if (entry.channel->get_network_version () >= minimum_version)
		{
			result.push_back (entry.channel);
		}
	}
	return result;
}

std::deque<std::shared_ptr<nano::transport::channel>> nano::transport::tcp_channels::list (channel_filter filter) const
{
	nano::lock_guard<nano::mutex> lock{ mutex };

	std::deque<std::shared_ptr<nano::transport::channel>> result;
	for (auto const & entry : channels)
	{
		if (filter == nullptr || filter (entry.channel))
		{
			result.push_back (entry.channel);
		}
	}
	return result;
}

void nano::transport::tcp_channels::start_tcp (nano::endpoint const & endpoint, nano::transport::connect_callback callback)
{
	node.tcp_listener.connect (endpoint.address (), endpoint.port (), std::move (callback));
}

auto nano::transport::tcp_channels::all_sockets () const -> std::deque<std::shared_ptr<tcp_socket>>
{
	nano::lock_guard<nano::mutex> lock{ mutex };
	auto r = channels | std::views::transform ([] (auto const & entry) { return entry.socket; });
	return { r.begin (), r.end () };
}

auto nano::transport::tcp_channels::all_servers () const -> std::deque<std::shared_ptr<tcp_server>>
{
	nano::lock_guard<nano::mutex> lock{ mutex };
	auto r = channels | std::views::transform ([] (auto const & entry) { return entry.server; });
	return { r.begin (), r.end () };
}

auto nano::transport::tcp_channels::all_channels () const -> std::deque<std::shared_ptr<tcp_channel>>
{
	nano::lock_guard<nano::mutex> lock{ mutex };
	auto r = channels | std::views::transform ([] (auto const & entry) { return entry.channel; });
	return { r.begin (), r.end () };
}

nano::container_info nano::transport::tcp_channels::container_info () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };

	nano::container_info info;
	info.put ("channels", channels.size ());
	info.add ("reachouts", reachouts.container_info ());
	return info;
}

std::error_code nano::transport::to_error_code (nano::transport::tcp_channels::channel_result result)
{
	using channel_result = nano::transport::tcp_channels::channel_result;
	switch (result)
	{
		case channel_result::accepted:
			return {};
		case channel_result::rejected:
			return nano::error_handshake::channel_rejected;
		case channel_result::duplicate:
			return nano::error_handshake::channel_duplicate;
		case channel_result::occupied:
			return nano::error_handshake::channel_occupied;
	}
	debug_assert (false);
	return nano::error_handshake::channel_rejected;
}
