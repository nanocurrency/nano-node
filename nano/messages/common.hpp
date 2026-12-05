#pragma once

#include <nano/lib/assert.hpp>
#include <nano/lib/stream.hpp>

#include <cstddef>

namespace nano::messages
{
struct empty_payload
{
	void serialize (nano::stream &) const
	{
		debug_assert (false);
	}
	void deserialize (nano::stream &)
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