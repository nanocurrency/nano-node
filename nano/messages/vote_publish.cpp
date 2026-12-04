#include <nano/lib/memory.hpp>
#include <nano/lib/numbers_templ.hpp>
#include <nano/lib/object_stream.hpp>
#include <nano/lib/stream.hpp>
#include <nano/lib/utility.hpp>
#include <nano/messages/message_visitor.hpp>
#include <nano/messages/vote_publish.hpp>
#include <nano/secure/vote.hpp>

#include <limits>

namespace nano::messages
{
vote_publish::vote_publish (nano::network_constants const & constants, std::shared_ptr<nano::vote> const & vote_a) :
	message (constants, message_type::vote_publish),
	vote{ vote_a }
{
	debug_assert (vote != nullptr);
	debug_assert (vote->hashes.size () <= nano::vote::max_hashes);

	update_header ();
}

vote_publish::vote_publish (bool & error, nano::stream & stream, message_header const & header_a, nano::filter_digest const & digest_a, nano::vote_uniquer * uniquer) :
	message (header_a),
	digest{ digest_a }
{
	error = deserialize (stream, uniquer);
}

vote_publish vote_publish::rebroadcast (nano::network_constants const & constants, std::shared_ptr<nano::vote> const & vote_a)
{
	vote_publish result{ constants, vote_a };
	result.flags |= flag_rebroadcasted;
	return result;
}

bool vote_publish::rebroadcasted () const
{
	return (flags & flag_rebroadcasted) != 0;
}

std::optional<nano::vote_body_view> vote_publish::vote_body (std::span<uint8_t const> payload)
{
	// The vote's frame follows the flags
	if (payload.size () < sizeof (flags))
	{
		return std::nullopt;
	}
	return nano::vote::framed_body (payload.subspan (sizeof (flags)));
}

void vote_publish::visit (message_visitor & visitor) const
{
	visitor.vote_publish (*this);
}

void vote_publish::serialize (nano::stream & stream) const
{
	header.serialize (stream);
	nano::write (stream, flags);
	vote->serialize (stream);
}

bool vote_publish::deserialize (nano::stream & stream, nano::vote_uniquer * uniquer)
{
	debug_assert (header.type == message_type::vote_publish);
	bool error = false;
	try
	{
		nano::read (stream, flags);
		auto parsed = nano::make_shared<nano::vote> (error, stream);
		if (!error)
		{
			vote = uniquer ? uniquer->unique (parsed) : parsed;
		}
	}
	catch (std::runtime_error const &)
	{
		error = true;
	}
	return error;
}

std::size_t vote_publish::payload_size () const
{
	return sizeof (flags) + vote->serialized_size ();
}

void vote_publish::update_header ()
{
	auto const size = payload_size ();
	debug_assert (size <= std::numeric_limits<uint16_t>::max ()); // Max uint16 for storing size
	header.extensions = std::bitset<16> (size);
}

std::size_t vote_publish::size (message_header const & header)
{
	// Payload length is stored in the header extensions
	return nano::narrow_cast<uint16_t> (header.extensions.to_ulong ());
}

void vote_publish::operator() (nano::object_stream & obs) const
{
	message::operator() (obs); // Write common data

	obs.write ("rebroadcasted", rebroadcasted ());
	obs.write ("vote", vote);
}
}
