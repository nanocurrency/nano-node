#include <nano/lib/memory.hpp>
#include <nano/lib/numbers_templ.hpp>
#include <nano/lib/object_stream.hpp>
#include <nano/lib/stream.hpp>
#include <nano/lib/utility.hpp>
#include <nano/messages/message_visitor.hpp>
#include <nano/messages/vote_request.hpp>
#include <nano/secure/vote.hpp>

namespace nano::messages
{
/*
 * vote_req
 */

vote_req::vote_req (nano::network_constants const & constants) :
	message (constants, message_type::vote_req)
{
}

vote_req::vote_req (nano::network_constants const & constants, id_t id_a, std::vector<nano::qualified_hash> const & roots_hashes_a, nano::vote_finality finality_a) :
	message (constants, message_type::vote_req),
	id{ id_a },
	roots_hashes{ roots_hashes_a }
{
	debug_assert (!roots_hashes.empty ());
	debug_assert (roots_hashes.size () <= max_hashes);

	if (finality_a == nano::vote_finality::any)
	{
		flags |= flag_include_non_final;
	}
}

vote_req::vote_req (bool & error, nano::stream & stream, message_header const & header_a) :
	message (header_a)
{
	error = deserialize (stream);
}

nano::vote_finality vote_req::finality () const
{
	return (flags & flag_include_non_final) != 0 ? nano::vote_finality::any : nano::vote_finality::final;
}

void vote_req::visit (message_visitor & visitor) const
{
	visitor.vote_req (*this);
}

void vote_req::serialize (nano::stream & stream) const
{
	debug_assert (roots_hashes.size () <= max_hashes);

	serialize_header (stream, payload_size ());
	nano::write (stream, version);
	nano::write_big_endian (stream, id);
	nano::write (stream, flags);
	nano::write (stream, vote_version);
	nano::write (stream, nano::narrow_cast<uint8_t> (roots_hashes.size ()));
	for (auto const & qual_hash : roots_hashes)
	{
		qual_hash.serialize (stream);
	}
}

bool vote_req::deserialize (nano::stream & stream)
{
	debug_assert (header.type == message_type::vote_req);
	bool error = false;
	try
	{
		nano::read (stream, version);

		// Version 1 is the only layout this node reads
		if (version != nano::messages::vote_message_version::v1)
		{
			return true;
		}

		nano::read_big_endian (stream, id);
		nano::read (stream, flags);
		nano::read (stream, vote_version);
		uint8_t count{ 0 };
		nano::read (stream, count);

		// No vote version precedes the first, and a request names at least one block
		if (vote_version < nano::vote_version::v1 || count == 0)
		{
			return true;
		}

		roots_hashes.reserve (count);
		for (uint8_t i = 0; i < count; ++i)
		{
			nano::qualified_hash qual_hash;
			if (qual_hash.deserialize (stream))
			{
				return true;
			}
			roots_hashes.push_back (qual_hash);
		}
	}
	catch (std::runtime_error const &)
	{
		error = true;
	}
	return error;
}

std::size_t vote_req::payload_size () const
{
	return sizeof (version) + sizeof (id) + sizeof (flags) + sizeof (vote_version) + sizeof (uint8_t) + roots_hashes.size () * nano::qualified_hash::size;
}

std::size_t vote_req::size (message_header const & header)
{
	// Payload length is stored in the header extensions
	return nano::narrow_cast<uint16_t> (header.extensions.to_ulong ());
}

void vote_req::operator() (nano::object_stream & obs) const
{
	message::operator() (obs); // Write common data

	obs.write ("version", static_cast<uint16_t> (version));
	obs.write ("id", id);
	obs.write ("finality", finality ());
	obs.write ("vote_version", static_cast<uint16_t> (vote_version));
	obs.write ("count", roots_hashes.size ());
}

/*
 * vote_ack
 */

vote_ack::vote_ack (nano::network_constants const & constants) :
	message (constants, message_type::vote_ack)
{
}

vote_ack::vote_ack (nano::network_constants const & constants, id_t id_a, std::vector<std::shared_ptr<nano::vote>> const & votes_a) :
	message (constants, message_type::vote_ack),
	id{ id_a }
{
	// A request gets exactly one ack, so a vote that would overflow it is left out instead of going to another ack
	std::size_t payload = base_size;
	for (auto const & vote : votes_a)
	{
		auto const bytes = vote->serialized_size ();
		bool const fits = votes.size () < max_votes && payload + bytes <= max_payload;
		if (fits)
		{
			votes.push_back (vote);
			payload += bytes;
		}
	}

	debug_assert (votes.size () <= max_votes);
}

vote_ack::vote_ack (bool & error, nano::stream & stream, message_header const & header_a, nano::vote_uniquer * uniquer) :
	message (header_a)
{
	error = deserialize (stream, uniquer);
}

vote_ack vote_ack::refusal (nano::network_constants const & constants, id_t id_a)
{
	vote_ack result{ constants };
	result.id = id_a;
	result.flags |= flag_refused;
	return result;
}

bool vote_ack::refused () const
{
	return (flags & flag_refused) != 0;
}

void vote_ack::visit (message_visitor & visitor) const
{
	visitor.vote_ack (*this);
}

void vote_ack::serialize (nano::stream & stream) const
{
	debug_assert (votes.size () <= max_votes);

	auto const payload_length = payload_size ();
	debug_assert (payload_length <= max_payload);
	serialize_header (stream, payload_length);
	nano::write (stream, version);
	nano::write_big_endian (stream, id);
	nano::write (stream, flags);
	nano::write (stream, nano::narrow_cast<uint8_t> (votes.size ()));
	for (auto const & vote : votes)
	{
		vote->serialize (stream);
	}
}

bool vote_ack::deserialize (nano::stream & stream, nano::vote_uniquer * uniquer)
{
	debug_assert (header.type == message_type::vote_ack);
	bool error = false;
	try
	{
		nano::read (stream, version);

		// Version 1 is the only layout this node reads
		if (version != nano::messages::vote_message_version::v1)
		{
			return true;
		}

		nano::read_big_endian (stream, id);
		nano::read (stream, flags);

		uint8_t votes_count{ 0 };
		nano::read (stream, votes_count);
		votes.reserve (votes_count);
		for (uint8_t i = 0; i < votes_count && !error; ++i)
		{
			auto vote = nano::make_shared<nano::vote> (error, stream);
			if (!error)
			{
				if (uniquer)
				{
					vote = uniquer->unique (vote);
				}
				votes.push_back (vote);
			}
		}
	}
	catch (std::runtime_error const &)
	{
		error = true;
	}

	// A refusal carries no votes
	bool const refusal_with_votes = refused () && !votes.empty ();
	return error || refusal_with_votes;
}

std::size_t vote_ack::payload_size () const
{
	std::size_t result = base_size;
	for (auto const & vote : votes)
	{
		result += vote->serialized_size ();
	}
	return result;
}

std::size_t vote_ack::size (message_header const & header)
{
	// Payload length is stored in the header extensions
	return nano::narrow_cast<uint16_t> (header.extensions.to_ulong ());
}

void vote_ack::operator() (nano::object_stream & obs) const
{
	message::operator() (obs); // Write common data

	obs.write ("version", static_cast<uint16_t> (version));
	obs.write ("id", id);
	obs.write ("refused", refused ());
	obs.write ("count", votes.size ());
}
}
