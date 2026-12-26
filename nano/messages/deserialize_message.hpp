#pragma once

#include <nano/lib/asio.hpp>
#include <nano/lib/duplicate_filter.hpp>
#include <nano/lib/enum_util.hpp>
#include <nano/lib/stats_enums.hpp>
#include <nano/messages/fwd.hpp>
#include <nano/messages/message_header.hpp>

#include <boost/system/result.hpp>

#include <memory>
#include <string_view>

namespace nano
{
enum class deserialize_message_status
{
	success,
	invalid_header,
	invalid_message_type,
	payload_length_mismatch,
	invalid_keepalive_message,
	invalid_publish_message,
	invalid_confirm_req_message,
	invalid_confirm_ack_message,
	invalid_node_id_handshake_message,
	invalid_telemetry_req_message,
	invalid_telemetry_ack_message,
	invalid_bulk_pull_message,
	invalid_bulk_pull_account_message,
	invalid_frontier_req_message,
	invalid_asc_pull_req_message,
	invalid_asc_pull_ack_message,
	invalid_vote_relay_req_message,
	invalid_vote_relay_ack_message,
	invalid_vote_req_message,
	invalid_vote_ack_message,
	invalid_vote_publish_message,
	invalid_network,
	outdated_version,
	newer_message_version,
	duplicate_publish_message,
	duplicate_confirm_ack_message,
	duplicate_vote_publish_message,
};

nano::stat::detail to_stat_detail (deserialize_message_status);
std::string_view to_string (deserialize_message_status);

// A value read from the bytes of a message, or the status it was refused with; a message is never null
template <typename T>
using deserialize_result = boost::system::result<T, nano::deserialize_message_status>;

/*
 * Reads the header at the start of the buffer and checks that this node can accept the message it announces
 * Does not throw
 */
auto try_deserialize_message_header (nano::buffer_view, nano::network_constants const &) -> deserialize_result<nano::messages::message_header>;

/*
 * Reads the payload that follows a header into the message the header announces, without judging it: a publish reads whatever work its block carries
 * A publish, confirm_ack or vote_publish carries `digest`, the one it entered a duplicate filter under, zero if it went through none
 * With a uniquer, a block or vote already seen is the instance it keeps
 * @throws nano::deserialization_error
 */
auto deserialize_message_payload (
nano::buffer_view buffer,
nano::messages::message_header const & header,
nano::filter_digest const & digest = 0,
nano::block_uniquer * = nullptr,
nano::vote_uniquer * = nullptr)
-> std::unique_ptr<nano::messages::message>;

/*
 * Reads a payload the same way, giving a status where deserialize_message_payload throws
 * Does not throw
 */
auto try_deserialize_message_payload (
nano::buffer_view buffer,
nano::messages::message_header const & header,
nano::filter_digest const & digest = 0,
nano::block_uniquer * = nullptr,
nano::vote_uniquer * = nullptr)
-> deserialize_result<std::unique_ptr<nano::messages::message>>;

/*
 * Reads one complete serialized message, header included
 * Does not throw
 */
auto try_deserialize_message (
nano::buffer_view buffer,
nano::network_constants const &,
nano::block_uniquer * = nullptr,
nano::vote_uniquer * = nullptr)
-> deserialize_result<std::unique_ptr<nano::messages::message>>;
}
