#include <nano/lib/object_stream.hpp>
#include <nano/lib/stream.hpp>
#include <nano/lib/utility.hpp>
#include <nano/messages/keepalive.hpp>
#include <nano/messages/message_visitor.hpp>

#include <boost/asio/ip/address_v6.hpp>

namespace nano::messages
{
keepalive::keepalive (nano::network_constants const & constants) :
	message (constants, message_type::keepalive)
{
	nano::endpoint endpoint (boost::asio::ip::address_v6{}, 0);
	for (auto i (peers.begin ()), n (peers.end ()); i != n; ++i)
	{
		*i = endpoint;
	}
}

keepalive::keepalive (bool & error_a, nano::stream_reader & stream_a, message_header const & header_a) :
	message (header_a)
{
	if (!error_a)
	{
		error_a = deserialize (stream_a);
	}
}

void keepalive::visit (message_visitor & visitor_a) const
{
	visitor_a.keepalive (*this);
}

void keepalive::serialize (nano::stream_writer & stream) const
{
	header.serialize (stream);
	for (auto i (peers.begin ()), j (peers.end ()); i != j; ++i)
	{
		debug_assert (i->address ().is_v6 ());
		auto bytes (i->address ().to_v6 ().to_bytes ());
		stream.write (bytes);
		stream.write (i->port (), std::endian::little);
	}
}

bool keepalive::deserialize (nano::stream_reader & stream)
{
	debug_assert (header.type == message_type::keepalive);
	auto error (false);
	for (auto i (peers.begin ()), j (peers.end ()); i != j && !error; ++i)
	{
		// A peer whose address is cut short leaves the port unread
		auto const address = stream.try_read<std::array<uint8_t, 16>> ();
		auto const port = address ? stream.try_read<uint16_t> (std::endian::little) : std::nullopt;
		if (address && port)
		{
			*i = nano::endpoint (boost::asio::ip::address_v6 (address.value ()), port.value ());
		}
		else
		{
			error = true;
		}
	}
	return error;
}

bool keepalive::operator== (keepalive const & other_a) const
{
	return peers == other_a.peers;
}

void keepalive::operator() (nano::object_stream & obs) const
{
	message::operator() (obs); // Write common data

	obs.write_range ("peers", peers);
}
}
