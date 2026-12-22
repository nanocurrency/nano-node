#include <nano/lib/object_stream.hpp>
#include <nano/lib/stream.hpp>
#include <nano/lib/utility.hpp>
#include <nano/messages/bulk_pull.hpp>
#include <nano/messages/message_visitor.hpp>

namespace nano::messages
{
bulk_pull::bulk_pull (nano::network_constants const & constants) :
	message (constants, message_type::bulk_pull)
{
}

bulk_pull::bulk_pull (bool & error_a, nano::stream_reader & stream_a, message_header const & header_a) :
	message (header_a)
{
	if (!error_a)
	{
		error_a = deserialize (stream_a);
	}
}

void bulk_pull::visit (message_visitor & visitor_a) const
{
	visitor_a.bulk_pull (*this);
}

void bulk_pull::serialize (nano::stream_writer & stream) const
{
	/*
	 * Ensure the "count_present" flag is set if there
	 * is a limit specified.  Additionally, do not allow
	 * the "count_present" flag with a value of 0, since
	 * that is a sentinel which we use to mean "all blocks"
	 * and that is the behavior of not having the flag set
	 * so it is wasteful to do this.
	 */
	debug_assert ((count == 0 && !is_count_present ()) || (count != 0 && is_count_present ()));

	header.serialize (stream);
	stream.write (start);
	stream.write (end);

	if (is_count_present ())
	{
		// The count travels in a block of eight bytes: a zero byte, the count, then three unused bytes
		std::array<uint8_t, 3> const unused{};
		static_assert (sizeof (uint8_t) + sizeof (count) + sizeof (unused) == extended_parameters_size, "count block must fill the extended parameters");

		stream.write (uint8_t{ 0 });
		stream.write (count, std::endian::little);
		stream.write (unused);
	}
}

bool bulk_pull::deserialize (nano::stream_reader & stream)
{
	debug_assert (header.type == message_type::bulk_pull);
	auto error (false);
	try
	{
		stream.read (start);
		stream.read (end);

		if (is_count_present ())
		{
			// The count travels in a block of eight bytes: a zero byte, the count, then three unused bytes
			uint8_t leading{ 0 };
			count_t parsed_count{ 0 };
			std::array<uint8_t, 3> unused{};
			static_assert (sizeof (leading) + sizeof (parsed_count) + sizeof (unused) == extended_parameters_size, "count block must fill the extended parameters");

			stream.read (leading);
			stream.read (parsed_count, std::endian::little);
			stream.read (unused);

			// A block that does not start with a zero byte is refused
			if (leading != 0)
			{
				error = true;
			}
			else
			{
				count = parsed_count;
			}
		}
		else
		{
			count = 0;
		}
	}
	catch (nano::deserialization_error const &)
	{
		error = true;
	}

	return error;
}

bool bulk_pull::is_count_present () const
{
	return header.extensions.test (count_present_flag);
}

void bulk_pull::set_count_present (bool value_a)
{
	header.extensions.set (count_present_flag, value_a);
}

void bulk_pull::operator() (nano::object_stream & obs) const
{
	message::operator() (obs); // Write common data

	obs.write ("start", start);
	obs.write ("end", end);
	obs.write ("count", count);
}
}
