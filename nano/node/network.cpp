#include <nano/crypto_lib/random_pool.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/network_formatting.hpp>
#include <nano/lib/thread_pool.hpp>
#include <nano/lib/threading.hpp>
#include <nano/lib/tomlconfig.hpp>
#include <nano/lib/utility.hpp>
#include <nano/messages/messages.hpp>
#include <nano/node/message_processor.hpp>
#include <nano/node/network.hpp>
#include <nano/node/node.hpp>
#include <nano/node/node_observers.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/peer_blocklist.hpp>
#include <nano/node/portmapping.hpp>
#include <nano/node/repcrawler.hpp>
#include <nano/node/telemetry.hpp>
#include <nano/node/transport/formatting.hpp>

#include <boost/asio/ip/address_v4.hpp>

using namespace std::chrono_literals;

/*
 * network
 */

nano::network::network (nano::node & node_a, uint16_t port_a) :
	config{ *node_a.config.network },
	node{ node_a },
	id{ node.network_params.network.network () },
	resolver{ node.io_ctx },
	filter{ config },
	tcp_channels{ node },
	port{ port_a }
{
	node.observers.channel_connected.add ([this] (std::shared_ptr<nano::transport::channel> const & channel) {
		node.stats.inc (nano::stat::type::network, nano::stat::detail::connected);
		node.logger.debug (nano::log::type::network, "Connected to: {}", channel);
	});
}

nano::network::~network ()
{
	// All threads must be stopped before this destructor
	debug_assert (!maintenance_thread.joinable ());
	debug_assert (!keepalive_thread.joinable ());
}

void nano::network::start ()
{
	maintenance_thread = std::thread ([this] () {
		nano::thread_role::set (nano::thread_role::name::network_maintenance);
		run_maintenance ();
	});

	keepalive_thread = std::thread ([this] () {
		nano::thread_role::set (nano::thread_role::name::network_keepalive);
		run_keepalive ();
	});

	if (!node.flags.disable_tcp_realtime)
	{
		tcp_channels.start ();
	}
	else
	{
		node.logger.warn (nano::log::type::network, "Realtime TCP is disabled");
	}
}

void nano::network::stop ()
{
	{
		nano::lock_guard<nano::mutex> lock{ mutex };
		stopped = true;
	}
	condition.notify_all ();

	tcp_channels.stop ();
	resolver.cancel ();

	join_or_pass (keepalive_thread);
	join_or_pass (maintenance_thread);

	port = 0;
}

void nano::network::run_maintenance ()
{
	nano::unique_lock<nano::mutex> lock{ mutex };
	while (!stopped)
	{
		std::chrono::seconds const interval = node.network_params.network.is_dev_network () ? 1s : 5s;

		condition.wait_for (lock, interval, [this] { return stopped.load (); });
		if (stopped)
		{
			return;
		}
		lock.unlock ();

		node.stats.inc (nano::stat::type::network, nano::stat::detail::loop_maintenance);

		maintenance (interval);

		lock.lock ();
	}
}

void nano::network::maintenance (std::chrono::seconds elapsed)
{
	// Drop idle channels
	if (!node.flags.disable_connection_purge)
	{
		auto const cutoff = std::chrono::steady_clock::now () - node.network_params.network.channel_purge_cutoff;
		purge (cutoff);
	}

	// Age the duplicate filter, clearing it when its entries' epoch bits wrap
	bool const filter_wrapped = filter.advance (elapsed.count ());
	if (filter_wrapped)
	{
		filter.clear ();
	}
}

void nano::network::run_keepalive ()
{
	nano::unique_lock<nano::mutex> lock{ mutex };
	while (!stopped)
	{
		condition.wait_for (lock, node.network_params.network.keepalive_period, [this] { return stopped.load (); });
		if (stopped)
		{
			return;
		}
		lock.unlock ();

		node.stats.inc (nano::stat::type::network, nano::stat::detail::loop_keepalive);

		keepalive ();

		lock.lock ();
	}
}

void nano::network::keepalive ()
{
	// Share random peers with three quarters of a fanout
	flood_keepalive (0.75f);

	// Advertise this node's own endpoints to a quarter of a fanout
	flood_keepalive_self (0.25f);

	// Wake the channels that have sent nothing for a whole period
	auto const cutoff = std::chrono::steady_clock::now () - node.network_params.network.keepalive_period;
	tcp_channels.keepalive (cutoff);
}

void nano::network::send_keepalive (std::shared_ptr<nano::transport::channel> const & channel) const
{
	nano::messages::keepalive message{ node.network_params.network };
	random_fill (message.peers);
	channel->send (message, nano::transport::traffic_type::keepalive);
}

void nano::network::send_keepalive_self (std::shared_ptr<nano::transport::channel> const & channel) const
{
	nano::messages::keepalive message{ node.network_params.network };
	fill_keepalive_self (message.peers);
	channel->send (message, nano::transport::traffic_type::keepalive);
}

bool nano::network::check_capacity (nano::transport::traffic_type type, size_t target_count) const
{
	auto const peers = size ();
	if (target_count == 0 || peers == 0)
	{
		return true;
	}

	// A flood never reaches more channels than there are peers
	auto const target = std::min (target_count, peers);
	auto channels = list (target, [type] (auto const & channel) {
		return !channel->max (type); // Only use channels that are not full for this traffic type
	});
	return !channels.empty () && channels.size () >= target / 2; // We need to have at least half of the target capacity available
}

bool nano::network::check_capacity_fanout (nano::transport::traffic_type type, float scale) const
{
	return check_capacity (type, fanout (scale));
}

bool nano::network::check_capacity_ratio (nano::transport::traffic_type type, float ratio) const
{
	auto const target_count = static_cast<size_t> (std::ceil (size () * ratio));
	return check_capacity (type, target_count);
}

size_t nano::network::flood_message (nano::messages::message const & message, nano::transport::traffic_type type, float scale) const
{
	auto const channels = sample (fanout (scale), [type] (auto const & channel) {
		return !channel->max (type); // Only use channels that are not full for this traffic type
	});
	return send_to (message, type, channels);
}

size_t nano::network::flood_message_all (nano::messages::message const & message, nano::transport::traffic_type type) const
{
	auto const channels = tcp_channels.list ([type] (auto const & channel) {
		return !channel->max (type); // Only use channels that are not full for this traffic type
	});
	return send_to (message, type, channels);
}

size_t nano::network::flood_keepalive (float scale) const
{
	nano::messages::keepalive message{ node.network_params.network };
	random_fill (message.peers);
	return flood_message (message, nano::transport::traffic_type::keepalive, scale);
}

size_t nano::network::flood_keepalive_self (float scale) const
{
	nano::messages::keepalive message{ node.network_params.network };
	fill_keepalive_self (message.peers);
	return flood_message (message, nano::transport::traffic_type::keepalive, scale);
}

size_t nano::network::flood_vote (std::shared_ptr<nano::vote> const & vote, nano::transport::traffic_type type, bool rebroadcasted) const
{
	nano::messages::confirm_ack message{ node.network_params.network, vote, rebroadcasted };
	return flood_message (message, type);
}

size_t nano::network::flood_vote_all (std::shared_ptr<nano::vote> const & vote, nano::transport::traffic_type type, bool rebroadcasted) const
{
	nano::messages::confirm_ack message{ node.network_params.network, vote, rebroadcasted };
	return flood_message_all (message, type);
}

size_t nano::network::flood_vote_non_pr (std::shared_ptr<nano::vote> const & vote, float scale, nano::transport::traffic_type type) const
{
	nano::messages::confirm_ack message{ node.network_params.network, vote };

	auto const channels = sample_non_pr (fanout (scale), [type] (auto const & channel) {
		return !channel->max (type); // Only use channels that are not full for this traffic type
	});
	return send_to (message, type, channels);
}

size_t nano::network::flood_vote_pr (std::shared_ptr<nano::vote> const & vote, nano::transport::traffic_type type) const
{
	nano::messages::confirm_ack message{ node.network_params.network, vote };
	return send_to (message, type, list_pr ());
}

size_t nano::network::flood_block (std::shared_ptr<nano::block> const & block, nano::transport::traffic_type type, float scale) const
{
	nano::messages::publish message{ node.network_params.network, block };
	return flood_message (message, type, scale);
}

size_t nano::network::flood_block_initial (std::shared_ptr<nano::block> const & block) const
{
	nano::messages::publish message{ node.network_params.network, block, /* is_originator */ true };
	auto const buffer = message.to_shared_const_buffer ();
	auto const type = nano::transport::traffic_type::block_broadcast_initial;

	size_t result = send_to (buffer, message.type (), type, list_pr ());
	result += send_to (buffer, message.type (), type, sample_non_pr (fanout (1.0)));
	return result;
}

size_t nano::network::flood_block_all (std::shared_ptr<nano::block> const & block, nano::transport::traffic_type type) const
{
	nano::messages::publish message{ node.network_params.network, block };
	return flood_message_all (message, type);
}

void nano::network::flood_block_many (std::deque<std::shared_ptr<nano::block>> blocks, nano::transport::traffic_type type, std::chrono::milliseconds delay, std::function<void ()> callback) const
{
	if (blocks.empty ())
	{
		return;
	}

	auto block = blocks.front ();
	blocks.pop_front ();

	flood_block (block, type);

	if (!blocks.empty ())
	{
		std::weak_ptr<nano::node> node_w (node.shared ());
		node.workers.post_delayed (delay, [node_w, type, blocks = std::move (blocks), delay, callback] () mutable {
			if (auto node_l = node_w.lock ())
			{
				node_l->network.flood_block_many (std::move (blocks), type, delay, callback);
			}
		});
	}
	else if (callback)
	{
		callback ();
	}
}

bool nano::network::merge_peer (nano::endpoint const & peer)
{
	// Nothing is recorded for an endpoint not worth reaching out to or still held by an earlier reachout
	auto reachout = track_reachout (peer);
	if (!reachout)
	{
		return false; // Not initiated
	}

	node.stats.inc (nano::stat::type::network, nano::stat::detail::merge_peer);
	node.logger.debug (nano::log::type::network, "Initiating peer merge: {}", peer);

	// The callback takes the reachout along for the whole attempt: letting go of it without an outcome is the failure report
	tcp_channels.start_tcp (peer, [this, reachout = std::move (reachout)] (nano::tcp_endpoint const &, std::error_code ec) {
		// The node is connected once the handshake made a channel, or found a live one to the same node already
		auto const connected = !ec || ec == nano::error_handshake::channel_duplicate;
		if (connected)
		{
			node.stats.inc (nano::stat::type::network, nano::stat::detail::reachout_connected);
			reachout->mark_connected ();
		}
		else if (ec.category () == nano::error_network_category ())
		{
			// This node refused the connection itself, which says nothing about the endpoint
			node.stats.inc (nano::stat::type::network, nano::stat::detail::reachout_dropped);
			reachout->drop ();
		}
		else
		{
			node.stats.inc (nano::stat::type::network, nano::stat::detail::reachout_failed);
		}
	});

	return true; // Initiated
}

bool nano::network::not_a_peer (nano::endpoint const & endpoint) const
{
	if (endpoint.address ().to_v6 ().is_unspecified ())
	{
		return true;
	}
	auto const address = endpoint.address ().to_v6 ();
	auto const is_loopback = address.is_loopback () || (address.is_v4_mapped () && boost::asio::ip::make_address_v4 (boost::asio::ip::v4_mapped, address).is_loopback ());
	if (node.flags.disable_non_loopback_peers && !is_loopback)
	{
		return true;
	}
	if (nano::transport::reserved_address (endpoint, node.config.allow_local_peers))
	{
		return true;
	}
	if (endpoint == this->endpoint ())
	{
		return true;
	}
	return false;
}

auto nano::network::track_reachout (nano::endpoint const & endpoint) -> std::shared_ptr<nano::transport::reachout>
{
	// Don't contact invalid IPs
	if (not_a_peer (endpoint))
	{
		return nullptr;
	}

	// Nor blocklisted peers
	if (node.peer_blocklist.contains (endpoint.address ()))
	{
		return nullptr;
	}

	// Nor peers excluded for misbehaving
	if (excluded_peers.check (nano::transport::map_endpoint_to_tcp (endpoint)))
	{
		return nullptr;
	}

	// Reachouts go over realtime TCP, there is nothing to reach out with while it is disabled
	if (node.flags.disable_tcp_realtime)
	{
		return nullptr;
	}

	// The channels apply the per IP and per subnetwork limits and record the reachout
	return tcp_channels.track_reachout (endpoint);
}

std::deque<std::shared_ptr<nano::transport::channel>> nano::network::list (std::size_t max_count, channel_filter filter) const
{
	auto result = tcp_channels.list (filter);
	if (max_count > 0 && result.size () > max_count)
	{
		result.resize (max_count, nullptr);
	}
	return result;
}

nano::transport::channel_list nano::network::list_pr () const
{
	return node.rep_crawler.principal_channels ();
}

nano::transport::channel_list nano::network::sample (std::size_t count, channel_filter filter) const
{
	return tcp_channels.sample (count, filter);
}

nano::transport::channel_list nano::network::sample_non_pr (std::size_t count, channel_filter filter) const
{
	// The crawler takes its own lock to tell a principal representative, and it calls into the channels under that lock, so the check runs outside the channel lock over twice the candidates
	auto const candidates = tcp_channels.sample (2 * count, filter);
	nano::transport::channel_list result;
	// A sample comes in random order, so keeping the first candidates that qualify is a fair pick
	for (auto const & channel : candidates)
	{
		if (result.size () == count)
		{
			break;
		}
		if (!node.rep_crawler.is_pr (channel))
		{
			result.push_back (channel);
		}
	}
	return result;
}

std::deque<std::shared_ptr<nano::transport::channel>> nano::network::list (std::size_t max_count, uint8_t minimum_version) const
{
	return list (max_count, [minimum_version] (auto const & channel) { return channel->get_network_version () >= minimum_version; });
}

// Gossip that every node passes on to ln (peer count) random peers misses a given node with a probability of about e^-fanout, a larger scale trades traffic for fewer misses
std::size_t nano::network::fanout (float scale) const
{
	auto fanout_l = std::max (static_cast<float> (config.minimum_fanout), size_log ());
	return static_cast<std::size_t> (std::ceil (scale * fanout_l));
}

std::unordered_set<std::shared_ptr<nano::transport::channel>> nano::network::random_set (std::size_t max_count, uint8_t minimum_version) const
{
	return tcp_channels.random_set (max_count, minimum_version);
}

void nano::network::random_fill (std::array<nano::endpoint, 8> & target_a) const
{
	auto peers (random_set (target_a.size (), 0));
	debug_assert (peers.size () <= target_a.size ());
	auto endpoint (nano::endpoint (boost::asio::ip::address_v6{}, 0));
	debug_assert (endpoint.address ().is_v6 ());
	std::fill (target_a.begin (), target_a.end (), endpoint);
	auto j (target_a.begin ());
	for (auto i (peers.begin ()), n (peers.end ()); i != n; ++i, ++j)
	{
		debug_assert ((*i)->get_peering_endpoint ().address ().is_v6 ());
		debug_assert (j < target_a.end ());
		*j = (*i)->get_peering_endpoint ();
	}
}

void nano::network::fill_keepalive_self (std::array<nano::endpoint, 8> & target_a) const
{
	random_fill (target_a);
	// We will clobber values in index 0 and 1 and if there are only 2 nodes in the system, these are the only positions occupied
	// Move these items to index 2 and 3 so they propagate
	target_a[2] = target_a[0];
	target_a[3] = target_a[1];
	// Replace part of message with node external address or listening port
	target_a[1] = nano::endpoint (boost::asio::ip::address_v6{}, 0); // Blank unless port mapping fills it below, peers skip an unspecified slot
	if (node.config.external_address != boost::asio::ip::address_v6{}.to_string () && node.config.external_port != 0)
	{
		target_a[0] = nano::endpoint (boost::asio::ip::make_address_v6 (node.config.external_address), node.config.external_port);
	}
	else
	{
		auto external_address (node.port_mapping.external_address ());
		if (external_address.address () != boost::asio::ip::address_v4::any ())
		{
			target_a[0] = nano::endpoint (boost::asio::ip::address_v6{}, port);
			boost::system::error_code ec;
			auto external_v6 = boost::asio::ip::make_address_v6 (external_address.address ().to_string (), ec);
			target_a[1] = nano::endpoint (external_v6, external_address.port ());
		}
		else
		{
			target_a[0] = nano::endpoint (boost::asio::ip::address_v6{}, port);
		}
	}
}

std::shared_ptr<nano::transport::channel> nano::network::find_channel (nano::endpoint const & endpoint_a)
{
	return tcp_channels.find_channel (nano::transport::map_endpoint_to_tcp (endpoint_a));
}

std::shared_ptr<nano::transport::channel> nano::network::find_node_id (nano::account const & node_id_a)
{
	return tcp_channels.find_node_id (node_id_a);
}

nano::endpoint nano::network::endpoint () const
{
	return nano::endpoint{ boost::asio::ip::address_v6::loopback (), port };
}

void nano::network::purge (std::chrono::steady_clock::time_point const & cutoff)
{
	tcp_channels.purge (cutoff);

	if (node.network.empty ())
	{
		disconnect_observer ();
	}
}

std::size_t nano::network::size () const
{
	return tcp_channels.size ();
}

float nano::network::size_log () const
{
	auto size_l = std::max (static_cast<size_t> (1u), size ()); // Clamp size to domain of std::log
	return static_cast<float> (std::log (size_l));
}

bool nano::network::empty () const
{
	return size () == 0;
}

void nano::network::erase (nano::transport::channel const & channel_a)
{
	auto const channel_type = channel_a.get_type ();
	if (channel_type == nano::transport::transport_type::tcp)
	{
		tcp_channels.erase (channel_a.get_remote_endpoint ());
	}
}

void nano::network::exclude (std::shared_ptr<nano::transport::channel> const & channel)
{
	// Add to peer exclusion list
	excluded_peers.add (channel->get_remote_endpoint ());

	// Disconnect
	erase (*channel);
}

std::error_code nano::network::check_handshake_response (nano::messages::node_id_handshake::response_payload const & response, std::optional<nano::uint256_union> const & cookie)
{
	// Prevent connection with ourselves
	if (response.node_id == node.node_id.pub)
	{
		node.stats.inc (nano::stat::type::handshake, nano::stat::detail::invalid_node_id);
		return nano::error_handshake::own_node_id;
	}

	// Prevent responses in a version this node does not accept
	bool const v1_response = std::holds_alternative<std::monostate> (response.ext);
	if (v1_response)
	{
		node.stats.inc (nano::stat::type::handshake, nano::stat::detail::unsupported_response_version);
		return nano::error_handshake::unsupported_version;
	}

	// Prevent mismatched genesis
	auto genesis = response.genesis ();
	if (genesis && *genesis != node.network_params.ledger.genesis->hash ())
	{
		node.stats.inc (nano::stat::type::handshake, nano::stat::detail::invalid_genesis);
		return nano::error_handshake::genesis_mismatch;
	}

	if (!cookie)
	{
		node.stats.inc (nano::stat::type::handshake, nano::stat::detail::missing_cookie);
		return nano::error_handshake::missing_cookie;
	}

	if (!response.validate (*cookie))
	{
		node.stats.inc (nano::stat::type::handshake, nano::stat::detail::invalid_signature);
		return nano::error_handshake::invalid_signature;
	}

	node.stats.inc (nano::stat::type::handshake, nano::stat::detail::ok);
	return {}; // OK
}

nano::messages::node_id_handshake::query_payload nano::network::prepare_handshake_query () const
{
	nano::messages::node_id_handshake::query_payload query{ nano::random_pool::generate<nano::uint256_union> () };
	return query;
}

std::optional<nano::messages::node_id_handshake::response_payload> nano::network::prepare_handshake_response (const nano::messages::node_id_handshake::query_payload & query, nano::messages::handshake_version version) const
{
	using handshake_version = nano::messages::handshake_version;
	using response_payload = nano::messages::node_id_handshake::response_payload;

	response_payload response{};
	response.node_id = node.node_id.pub;
	switch (version)
	{
		case handshake_version::v3:
		{
			response_payload::v3_payload v3{};
			v3.salt = nano::random_pool::generate<uint256_union> ();
			v3.genesis = node.network_params.ledger.genesis->hash ();
			v3.flags = node.get_capabilities ();
			response.ext = v3;
			break;
		}
		case handshake_version::v2:
		{
			response_payload::v2_payload v2{};
			v2.salt = nano::random_pool::generate<uint256_union> ();
			v2.genesis = node.network_params.ledger.genesis->hash ();
			response.ext = v2;
			break;
		}
		case handshake_version::v1:
		{
			// This node no longer answers in v1
			node.stats.inc (nano::stat::type::handshake, nano::stat::detail::unsupported_query_version);
			return std::nullopt;
		}
	}
	response.sign (query.cookie, node.node_id);
	return response;
}

nano::container_info nano::network::container_info () const
{
	nano::container_info info;
	info.add ("tcp_channels", tcp_channels.container_info ());
	info.add ("excluded_peers", excluded_peers.container_info ());
	return info;
}

/*
 * network_config
 */

nano::error nano::network_config::serialize (nano::tomlconfig & toml) const
{
	toml.put ("peer_reachout", peer_reachout.count (), "Time between attempts to reach out to peers. \ntype:milliseconds");
	toml.put ("cached_peer_reachout", cached_peer_reachout.count (), "Time between attempts to reach out to cached peers. \ntype:milliseconds");
	toml.put ("reachout_cooldown", reachout_cooldown.count (), "Time a reachout to a peer holds that peer back from further reachouts, doubled after each reachout in a row that ends without a connection. A reachout this node refuses itself holds nothing. \ntype:seconds");
	toml.put ("reachout_cooldown_max", reachout_cooldown_max.count (), "Longest time the doubling of reachout_cooldown reaches. \ntype:seconds");
	toml.put ("max_peers_per_ip", max_peers_per_ip, "Maximum number of peers allowed from a single IP address. \ntype:size_t");
	toml.put ("max_peers_per_subnetwork", max_peers_per_subnetwork, "Maximum number of peers allowed from the same subnetwork. \ntype:size_t");
	toml.put ("duplicate_filter_enable", duplicate_filter_enable, "Enable or disable dropping repeated blocks and votes before they are processed. \ntype:bool");
	toml.put ("duplicate_filter_size", duplicate_filter_size, "Size of the duplicate detection filter. \ntype:size_t");
	toml.put ("duplicate_filter_cutoff", duplicate_filter_cutoff, "Time in seconds before a duplicate entry expires, at most 65535. \ntype:uint64");
	toml.put ("minimum_fanout", minimum_fanout, "Minimum number of peers to fan out messages to. \ntype:size_t");

	return toml.get_error ();
}

nano::error nano::network_config::deserialize (nano::tomlconfig & toml)
{
	toml.get_duration ("peer_reachout", peer_reachout);
	toml.get_duration ("cached_peer_reachout", cached_peer_reachout);
	toml.get_duration ("reachout_cooldown", reachout_cooldown);
	toml.get_duration ("reachout_cooldown_max", reachout_cooldown_max);
	toml.get ("max_peers_per_ip", max_peers_per_ip);
	toml.get ("max_peers_per_subnetwork", max_peers_per_subnetwork);
	toml.get ("duplicate_filter_enable", duplicate_filter_enable);
	toml.get ("duplicate_filter_size", duplicate_filter_size);
	toml.get ("duplicate_filter_cutoff", duplicate_filter_cutoff);
	toml.get ("minimum_fanout", minimum_fanout);

	if (duplicate_filter_cutoff > nano::duplicate_filter::max_age_cutoff)
	{
		toml.get_error ().set ("duplicate_filter_cutoff must be less than or equal to " + std::to_string (nano::duplicate_filter::max_age_cutoff));
	}

	return toml.get_error ();
}
