#include <nano/lib/assert.hpp>
#include <nano/lib/object_stream.hpp>
#include <nano/lib/stream.hpp>
#include <nano/messages/message.hpp>

#include <limits>

namespace nano::messages
{
message::message (nano::network_constants const & constants, message_type type_a) :
	header (constants, type_a)
{
}

message::message (message_header const & header_a) :
	header (header_a)
{
}

std::size_t message::payload_size () const
{
	return header.payload_length_bytes ();
}

std::shared_ptr<std::vector<uint8_t>> message::to_bytes () const
{
	auto const message_size = message_header::size + payload_size ();
	auto bytes = std::make_shared<std::vector<uint8_t>> ();
	{
		nano::stream_writer stream;
		// The exact message size is known up front, so the bytes are allocated once even when the stream appends a large message in several 4 KB chunks
		stream.reserve (message_size);
		serialize (stream);
		*bytes = stream.release ();
	}
	debug_assert (bytes->size () == message_size); // The receiver reads as many bytes as the header declares
	return bytes;
}

void message::serialize_header (nano::stream_writer & stream, std::size_t payload_length) const
{
	debug_assert (payload_length <= std::numeric_limits<uint16_t>::max ()); // Max uint16 for storing size
	auto header_with_length = header;
	header_with_length.extensions = message_header::extensions_bitset_t{ payload_length };
	header_with_length.serialize (stream);
}

nano::shared_const_buffer message::to_shared_const_buffer () const
{
	return shared_const_buffer (to_bytes ());
}

message_type message::type () const
{
	return header.type;
}

void message::operator() (nano::object_stream & obs) const
{
	obs.write ("header", header);
}
}
