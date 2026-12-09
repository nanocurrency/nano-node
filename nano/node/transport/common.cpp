#include <nano/lib/assert.hpp>
#include <nano/lib/enum_util.hpp>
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
