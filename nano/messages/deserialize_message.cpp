#include <nano/lib/block_type.hpp>
#include <nano/lib/constants.hpp>
#include <nano/lib/duplicate_filter.hpp>
#include <nano/lib/enum_util.hpp>
#include <nano/lib/stream.hpp>
#include <nano/messages/asc_pull.hpp>
#include <nano/messages/bulk_pull.hpp>
#include <nano/messages/bulk_pull_account.hpp>
#include <nano/messages/bulk_push.hpp>
#include <nano/messages/confirm.hpp>
#include <nano/messages/deserialize_message.hpp>
#include <nano/messages/frontier_req.hpp>
#include <nano/messages/keepalive.hpp>
#include <nano/messages/node_id_handshake.hpp>
#include <nano/messages/publish.hpp>
#include <nano/messages/telemetry.hpp>
#include <nano/messages/uniquers.hpp>
#include <nano/messages/vote_publish.hpp>
#include <nano/messages/vote_relay.hpp>
#include <nano/messages/vote_request.hpp>

namespace
{
// Whether the block type names an actual block rather than a placeholder
bool is_block (nano::block_type type)
{
	switch (type)
	{
		case nano::block_type::send:
		case nano::block_type::receive:
		case nano::block_type::open:
		case nano::block_type::change:
		case nano::block_type::state:
			return true;
		case nano::block_type::invalid:
		case nano::block_type::not_a_block:
			break;
	}
	return false;
}

// Whether the payload is one of the vote messages in a version newer than this node reads
bool is_newer_version (nano::messages::message_type type, nano::buffer_view payload)
{
	switch (type)
	{
		case nano::messages::message_type::vote_req:
		case nano::messages::message_type::vote_ack:
		case nano::messages::message_type::vote_publish:
		case nano::messages::message_type::vote_relay_req:
		case nano::messages::message_type::vote_relay_ack:
		{
			// Their payload leads with its version
			return !payload.empty () && payload[0] > static_cast<uint8_t> (nano::messages::vote_message_version::v1);
		}
		default:
			return false;
	}
}

// Status of a message of the type whose payload does not parse
nano::deserialize_message_status invalid_status (nano::messages::message_type type)
{
	switch (type)
	{
		case nano::messages::message_type::keepalive:
			return nano::deserialize_message_status::invalid_keepalive_message;
		case nano::messages::message_type::publish:
			return nano::deserialize_message_status::invalid_publish_message;
		case nano::messages::message_type::confirm_req:
			return nano::deserialize_message_status::invalid_confirm_req_message;
		case nano::messages::message_type::confirm_ack:
			return nano::deserialize_message_status::invalid_confirm_ack_message;
		case nano::messages::message_type::node_id_handshake:
			return nano::deserialize_message_status::invalid_node_id_handshake_message;
		case nano::messages::message_type::telemetry_req:
			return nano::deserialize_message_status::invalid_telemetry_req_message;
		case nano::messages::message_type::telemetry_ack:
			return nano::deserialize_message_status::invalid_telemetry_ack_message;
		case nano::messages::message_type::bulk_pull:
			return nano::deserialize_message_status::invalid_bulk_pull_message;
		case nano::messages::message_type::bulk_pull_account:
			return nano::deserialize_message_status::invalid_bulk_pull_account_message;
		case nano::messages::message_type::frontier_req:
			return nano::deserialize_message_status::invalid_frontier_req_message;
		case nano::messages::message_type::asc_pull_req:
			return nano::deserialize_message_status::invalid_asc_pull_req_message;
		case nano::messages::message_type::asc_pull_ack:
			return nano::deserialize_message_status::invalid_asc_pull_ack_message;
		case nano::messages::message_type::vote_relay_req:
			return nano::deserialize_message_status::invalid_vote_relay_req_message;
		case nano::messages::message_type::vote_relay_ack:
			return nano::deserialize_message_status::invalid_vote_relay_ack_message;
		case nano::messages::message_type::vote_req:
			return nano::deserialize_message_status::invalid_vote_req_message;
		case nano::messages::message_type::vote_ack:
			return nano::deserialize_message_status::invalid_vote_ack_message;
		case nano::messages::message_type::vote_publish:
			return nano::deserialize_message_status::invalid_vote_publish_message;
		case nano::messages::message_type::bulk_push: // Has no payload that could fail to parse
		case nano::messages::message_type::invalid:
		case nano::messages::message_type::not_a_type:
			break;
	}
	// No default case, so the compiler flags a message type missing above; placeholders and values outside the enum end up here
	return nano::deserialize_message_status::invalid_message_type;
}

// Reads a message that has to take up the whole payload
// @throws nano::deserialization_error
template <typename Message, typename... Args>
std::unique_ptr<Message> deserialize_whole (nano::stream_reader & stream, Args &&... args)
{
	auto message = std::make_unique<Message> (stream, std::forward<Args> (args)...);
	if (!stream.at_end ())
	{
		throw nano::deserialization_error{};
	}
	return message;
}
}

auto nano::try_deserialize_message_header (nano::buffer_view buffer, nano::network_constants const & network_constants) -> deserialize_result<nano::messages::message_header>
{
	nano::stream_reader stream{ buffer };
	auto const parsed = nano::try_deserialize<nano::messages::message_header> (stream);
	if (!parsed)
	{
		return deserialize_message_status::invalid_header;
	}
	auto const & header = parsed.value ();
	if (!header.is_valid_message_type ())
	{
		return deserialize_message_status::invalid_message_type;
	}
	if (header.network != network_constants.current_network)
	{
		return deserialize_message_status::invalid_network;
	}
	if (header.version_using < network_constants.protocol_version_min)
	{
		return deserialize_message_status::outdated_version;
	}
	// The payload length of a publish follows from its block type, so a type without a block leaves the length undefined
	if (header.type == nano::messages::message_type::publish && !is_block (header.block_type ()))
	{
		return deserialize_message_status::invalid_header;
	}
	// The payload length of a confirm_ack follows from its vote version, so a version this node cannot read leaves the length undefined
	if (header.type == nano::messages::message_type::confirm_ack && !nano::vote::readable (header.vote_version ()))
	{
		return deserialize_message_status::invalid_header;
	}
	return header;
}

auto nano::deserialize_message_payload (
nano::buffer_view buffer,
nano::messages::message_header const & header,
nano::filter_digest const & digest,
nano::block_uniquer * block_uniquer,
nano::vote_uniquer * vote_uniquer)
-> std::unique_ptr<nano::messages::message>
{
	nano::stream_reader stream{ buffer };
	switch (header.type)
	{
		// Each of these takes up its whole payload
		case nano::messages::message_type::keepalive:
			return deserialize_whole<nano::messages::keepalive> (stream, header);
		case nano::messages::message_type::publish:
			return deserialize_whole<nano::messages::publish> (stream, header, digest, block_uniquer);
		case nano::messages::message_type::confirm_req:
			return deserialize_whole<nano::messages::confirm_req> (stream, header);
		case nano::messages::message_type::confirm_ack:
			return deserialize_whole<nano::messages::confirm_ack> (stream, header, digest, vote_uniquer);
		case nano::messages::message_type::node_id_handshake:
			return deserialize_whole<nano::messages::node_id_handshake> (stream, header);
		case nano::messages::message_type::bulk_pull:
			return deserialize_whole<nano::messages::bulk_pull> (stream, header);
		case nano::messages::message_type::bulk_pull_account:
			return deserialize_whole<nano::messages::bulk_pull_account> (stream, header);
		case nano::messages::message_type::frontier_req:
			return deserialize_whole<nano::messages::frontier_req> (stream, header);

		// Neither of these has a payload
		case nano::messages::message_type::telemetry_req:
			return std::make_unique<nano::messages::telemetry_req> (header);
		case nano::messages::message_type::bulk_push:
			return std::make_unique<nano::messages::bulk_push> (header);

		// Bytes left over after one of these are fields of a newer version, and ignored
		case nano::messages::message_type::telemetry_ack:
			return std::make_unique<nano::messages::telemetry_ack> (stream, header);
		case nano::messages::message_type::asc_pull_req:
			return std::make_unique<nano::messages::asc_pull_req> (stream, header);
		case nano::messages::message_type::asc_pull_ack:
			return std::make_unique<nano::messages::asc_pull_ack> (stream, header);
		case nano::messages::message_type::vote_req:
			return std::make_unique<nano::messages::vote_req> (stream, header);
		case nano::messages::message_type::vote_ack:
			return std::make_unique<nano::messages::vote_ack> (stream, header, vote_uniquer);
		case nano::messages::message_type::vote_publish:
			return std::make_unique<nano::messages::vote_publish> (stream, header, digest, vote_uniquer);
		case nano::messages::message_type::vote_relay_req:
			return std::make_unique<nano::messages::vote_relay_req> (stream, header);
		case nano::messages::message_type::vote_relay_ack:
			return std::make_unique<nano::messages::vote_relay_ack> (stream, header, vote_uniquer);

		case nano::messages::message_type::invalid:
		case nano::messages::message_type::not_a_type:
			break;
	}
	// No default case, so the compiler flags a message type missing above; placeholders and values outside the enum end up here
	throw nano::deserialization_error{};
}

auto nano::try_deserialize_message_payload (
nano::buffer_view buffer,
nano::messages::message_header const & header,
nano::filter_digest const & digest,
nano::block_uniquer * block_uniquer,
nano::vote_uniquer * vote_uniquer)
-> deserialize_result<std::unique_ptr<nano::messages::message>>
{
	// Answered before parsing, so it never throws: a newer version is the one failure after which the connection carries on
	if (is_newer_version (header.type, buffer))
	{
		return deserialize_message_status::newer_message_version;
	}

	try
	{
		return nano::deserialize_message_payload (buffer, header, digest, block_uniquer, vote_uniquer);
	}
	catch (nano::deserialization_error const &)
	{
		// The payload is cut short, goes on past the end of its message or holds a value the message refuses
	}
	return invalid_status (header.type);
}

auto nano::try_deserialize_message (
nano::buffer_view buffer,
nano::network_constants const & network_constants,
nano::block_uniquer * block_uniquer,
nano::vote_uniquer * vote_uniquer)
-> deserialize_result<std::unique_ptr<nano::messages::message>>
{
	auto const header = nano::try_deserialize_message_header (buffer, network_constants);
	if (!header)
	{
		return header.error ();
	}

	// On a stream the declared length is what separates this message from the next, so a buffer holding one message must match it exactly
	auto const payload = buffer.subspan (nano::messages::message_header::size);
	if (payload.size () != header.value ().payload_length_bytes ())
	{
		return deserialize_message_status::payload_length_mismatch;
	}

	return nano::try_deserialize_message_payload (payload, header.value (), /* digest */ 0, block_uniquer, vote_uniquer);
}

nano::stat::detail nano::to_stat_detail (nano::deserialize_message_status status)
{
	return nano::enum_convert<nano::stat::detail> (status);
}

std::string_view nano::to_string (nano::deserialize_message_status status)
{
	return nano::enum_to_string (status);
}
