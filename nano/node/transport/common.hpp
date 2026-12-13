#pragma once

#include <nano/lib/function.hpp>
#include <nano/lib/network_types.hpp>
#include <nano/node/transport/fwd.hpp>

#include <boost/container/small_vector.hpp>
#include <boost/system/error_code.hpp>

#include <chrono>
#include <functional>
#include <memory>
#include <string_view>
#include <system_error>

namespace nano::transport
{
// Pause between two checks whether channels have room again, taken by a sender that found none
// Writes complete within milliseconds, so a pause this short notices freed room promptly without busy polling
constexpr std::chrono::milliseconds capacity_wait{ 25 };

// Channels picked for one send, with inline room for the fanout of a flood or the principal representatives
using channel_list = boost::container::small_vector<std::shared_ptr<channel>, 128>;

/** Completion callback for an outbound connection attempt, called once when the attempt is over. An empty error code means it ended in a channel. Must not throw. */
using connect_callback = std::function<void (nano::tcp_endpoint const & endpoint, std::error_code ec)>;

/** Completion callback for a send through a channel. An empty error code means the whole message was written. */
using send_callback = std::function<void (boost::system::error_code const &)>;

/** Policy to affect at which stage a buffer can be dropped */
enum class buffer_drop_policy
{
	/** Can be dropped by bandwidth limiter (default) */
	limiter,
	/** Should not be dropped by bandwidth limiter */
	no_limiter_drop,
	/** Should not be dropped by bandwidth limiter or socket write queue limiter */
	no_socket_drop
};

enum class socket_type
{
	undefined,
	realtime,
	realtime_response_server // special type for tcp channel response server
};

std::string_view to_string (socket_type);

enum class socket_endpoint
{
	server, // Socket was created by accepting an incoming connection
	client, // Socket was created by initiating an outgoing connection
};

std::string_view to_string (socket_endpoint);

// Which side opened a connection
enum class connection_type
{
	inbound, // Accepted by this node's listener
	outbound, // Initiated by this node
};

std::string_view to_string (connection_type);

// How a handshake went: still going, switched to realtime, or why it ended
enum class handshake_status
{
	handshake, // Still going
	realtime, // Switched the connection to realtime
	realtime_disabled, // This node takes no realtime connections
	invalid_message, // A message that is unreadable, no handshake, empty or a second query
	wrong_network, // The peer is on another network
	outdated_version, // The peer's protocol version is below the minimum
	unsupported_version, // A query or response in a handshake version this node does not accept
	own_node_id, // The response carries this node's own id
	genesis_mismatch, // The response names another genesis
	missing_cookie, // A response arrived with no query of this node awaiting one
	invalid_signature, // The response does not sign the cookie sent on its connection
	channel_rejected, // The channels refused the peer
	channel_duplicate, // A live channel to the same node from the same IP exists
	channel_occupied, // The endpoint, or a dead channel to the node waiting for purge, is still registered
	incomplete, // Two messages went by without completing it
};

std::string_view to_string (handshake_status);
// Maps how a handshake went to the error it ends with, empty when it switched to realtime
std::error_code to_error_code (handshake_status);

// Verdict on admitting a new channel to the channels container
enum class admission_result
{
	accepted, // Admitted, and registered by `tcp_channels::create`
	rejected, // Refused for any other reason, such as not a peer, blocklisted or the container stopped
	duplicate, // A live channel to the same node from the same IP exists
	occupied, // The endpoint, or a dead channel to the node waiting for purge, is still registered
};

// Maps a channel admission verdict to how the handshake goes, realtime when admitted
handshake_status to_handshake_status (admission_result);
}
