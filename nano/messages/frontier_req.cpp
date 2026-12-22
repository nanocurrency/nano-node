#include <nano/lib/object_stream.hpp>
#include <nano/lib/stream.hpp>
#include <nano/lib/utility.hpp>
#include <nano/messages/frontier_req.hpp>
#include <nano/messages/message_visitor.hpp>

namespace nano::messages
{
frontier_req::frontier_req (nano::network_constants const & constants) :
	message (constants, message_type::frontier_req)
{
}

frontier_req::frontier_req (bool & error_a, nano::stream_reader & stream_a, message_header const & header_a) :
	message (header_a)
{
	if (!error_a)
	{
		error_a = deserialize (stream_a);
	}
}

void frontier_req::serialize (nano::stream_writer & stream) const
{
	header.serialize (stream);
	stream.write (start.bytes);
	stream.write (age, std::endian::little);
	stream.write (count, std::endian::little);
}

bool frontier_req::deserialize (nano::stream_reader & stream)
{
	debug_assert (header.type == message_type::frontier_req);
	auto error (false);
	try
	{
		stream.read (start.bytes);
		stream.read (age, std::endian::little);
		stream.read (count, std::endian::little);
	}
	catch (nano::deserialization_error const &)
	{
		error = true;
	}

	return error;
}

void frontier_req::visit (message_visitor & visitor_a) const
{
	visitor_a.frontier_req (*this);
}

bool frontier_req::operator== (frontier_req const & other_a) const
{
	return start == other_a.start && age == other_a.age && count == other_a.count;
}

void frontier_req::operator() (nano::object_stream & obs) const
{
	message::operator() (obs); // Write common data

	obs.write ("start", start);
	obs.write ("age", age);
	obs.write ("count", count);
}
}
