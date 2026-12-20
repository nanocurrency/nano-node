#pragma once

#include <nano/lib/assert.hpp>
#include <nano/lib/stream.hpp>

#include <cstddef>
#include <cstdint>

namespace nano::messages
{
// Version of a vote message's payload, its first byte, which decides how the rest of the payload reads; 0 is never a version
enum class vote_message_version : uint8_t
{
	v1 = 1,
};

struct empty_payload
{
	void serialize (nano::stream_writer &) const
	{
		debug_assert (false);
	}
	void deserialize (nano::stream_reader &)
	{
		debug_assert (false);
	}
	std::size_t serialized_size () const
	{
		debug_assert (false);
		return 0;
	}
	void operator() (nano::object_stream &) const
	{
		debug_assert (false);
	}
};
}