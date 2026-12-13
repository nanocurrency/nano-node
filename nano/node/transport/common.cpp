#include <nano/lib/assert.hpp>
#include <nano/lib/enum_util.hpp>
#include <nano/lib/error_codes.hpp>
#include <nano/node/transport/common.hpp>

std::string_view nano::transport::to_string (socket_type type)
{
	return nano::enum_to_string (type);
}

std::string_view nano::transport::to_string (socket_endpoint type)
{
	return nano::enum_to_string (type);
}

std::string_view nano::transport::to_string (connection_type type)
{
	return nano::enum_to_string (type);
}

std::string_view nano::transport::to_string (handshake_status status)
{
	return nano::enum_to_string (status);
}

std::error_code nano::transport::to_error_code (handshake_status status)
{
	switch (status)
	{
		case handshake_status::realtime:
			return {};
		case handshake_status::handshake:
		case handshake_status::incomplete:
			return nano::error_handshake::incomplete;
		case handshake_status::realtime_disabled:
			return nano::error_handshake::realtime_disabled;
		case handshake_status::invalid_message:
			return nano::error_handshake::invalid_message;
		case handshake_status::wrong_network:
			return nano::error_handshake::wrong_network;
		case handshake_status::outdated_version:
			return nano::error_handshake::outdated_version;
		case handshake_status::unsupported_version:
			return nano::error_handshake::unsupported_version;
		case handshake_status::own_node_id:
			return nano::error_handshake::own_node_id;
		case handshake_status::genesis_mismatch:
			return nano::error_handshake::genesis_mismatch;
		case handshake_status::missing_cookie:
			return nano::error_handshake::missing_cookie;
		case handshake_status::invalid_signature:
			return nano::error_handshake::invalid_signature;
		case handshake_status::channel_rejected:
			return nano::error_handshake::channel_rejected;
		case handshake_status::channel_duplicate:
			return nano::error_handshake::channel_duplicate;
		case handshake_status::channel_occupied:
			return nano::error_handshake::channel_occupied;
	}
	debug_assert (false);
	return nano::error_handshake::generic;
}

auto nano::transport::to_handshake_status (admission_result result) -> handshake_status
{
	switch (result)
	{
		case admission_result::accepted:
			return handshake_status::realtime;
		case admission_result::rejected:
			return handshake_status::channel_rejected;
		case admission_result::duplicate:
			return handshake_status::channel_duplicate;
		case admission_result::occupied:
			return handshake_status::channel_occupied;
	}
	debug_assert (false);
	return handshake_status::channel_rejected;
}
