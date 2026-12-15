#include <nano/lib/memory.hpp>
#include <nano/lib/numbers_templ.hpp>
#include <nano/lib/object_stream.hpp>
#include <nano/lib/stream.hpp>
#include <nano/lib/utility.hpp>
#include <nano/messages/message_visitor.hpp>
#include <nano/messages/vote_relay.hpp>
#include <nano/secure/vote.hpp>

namespace nano::messages
{
/*
 * vote_relay_req
 */

vote_relay_req::vote_relay_req (nano::network_constants const & constants) :
	message (constants, message_type::vote_relay_req)
{
}

vote_relay_req::vote_relay_req (nano::network_constants const & constants, id_t id_a, std::vector<nano::qualified_hash> const & roots_hashes_a, std::vector<nano::account> const & reps_a, nano::vote_finality finality_a) :
	message (constants, message_type::vote_relay_req),
	id{ id_a },
	roots_hashes{ roots_hashes_a },
	reps{ reps_a }
{
	debug_assert (roots_hashes.size () > 0);
	debug_assert (roots_hashes.size () <= max_hashes);
	debug_assert (reps.size () <= max_reps);

	if (finality_a == nano::vote_finality::any)
	{
		flags |= flag_include_non_final;
	}
}

nano::vote_finality vote_relay_req::finality () const
{
	return (flags & flag_include_non_final) != 0 ? nano::vote_finality::any : nano::vote_finality::final;
}

vote_relay_req::vote_relay_req (bool & error, nano::stream & stream, message_header const & header_a) :
	message (header_a)
{
	error = deserialize (stream);
}

void vote_relay_req::visit (message_visitor & visitor) const
{
	visitor.vote_relay_req (*this);
}

void vote_relay_req::serialize (nano::stream & stream) const
{
	debug_assert (roots_hashes.size () <= max_hashes);
	debug_assert (reps.size () <= max_reps);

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
	nano::write (stream, nano::narrow_cast<uint8_t> (reps.size ()));
	for (auto const & rep : reps)
	{
		nano::write (stream, rep);
	}
}

bool vote_relay_req::deserialize (nano::stream & stream)
{
	debug_assert (header.type == message_type::vote_relay_req);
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
		// No vote version precedes the first
		if (vote_version < nano::vote_version::v1 || count == 0 || count > max_hashes)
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
		uint8_t reps_count{ 0 };
		nano::read (stream, reps_count);
		if (reps_count > max_reps)
		{
			return true;
		}
		reps.reserve (reps_count);
		for (uint8_t i = 0; i < reps_count; ++i)
		{
			nano::account rep;
			nano::read (stream, rep);
			reps.push_back (rep);
		}
	}
	catch (std::runtime_error const &)
	{
		error = true;
	}
	return error;
}

std::size_t vote_relay_req::payload_size () const
{
	return sizeof (version) + sizeof (id) + sizeof (flags) + sizeof (vote_version) + sizeof (uint8_t) + roots_hashes.size () * nano::qualified_hash::size + sizeof (uint8_t) + reps.size () * sizeof (nano::account);
}

std::size_t vote_relay_req::size (message_header const & header)
{
	// Payload length is stored in the header extensions
	return nano::narrow_cast<uint16_t> (header.extensions.to_ulong ());
}

void vote_relay_req::operator() (nano::object_stream & obs) const
{
	message::operator() (obs); // Write common data

	obs.write ("version", static_cast<uint16_t> (version));
	obs.write ("id", id);
	obs.write ("finality", finality ());
	obs.write ("vote_version", static_cast<uint16_t> (vote_version));
	obs.write ("count", roots_hashes.size ());
	obs.write ("reps", reps.size ());
}

/*
 * vote_relay_ack
 */

vote_relay_ack::vote_relay_ack (nano::network_constants const & constants) :
	message (constants, message_type::vote_relay_ack)
{
}

vote_relay_ack::vote_relay_ack (nano::network_constants const & constants, id_t id_a, std::vector<std::shared_ptr<nano::vote>> const & votes_a) :
	message (constants, message_type::vote_relay_ack),
	id{ id_a },
	votes{ votes_a }
{
	// An empty ack is valid, it signals that no more votes will be sent for the request
	debug_assert (votes.size () <= max_votes);
}

vote_relay_ack::vote_relay_ack (bool & error, nano::stream & stream, message_header const & header_a, nano::vote_uniquer * uniquer) :
	message (header_a)
{
	error = deserialize (stream, uniquer);
}

vote_relay_ack vote_relay_ack::refusal (nano::network_constants const & constants, id_t id_a)
{
	vote_relay_ack result{ constants, id_a, {} };
	result.flags |= flag_refused;
	return result;
}

bool vote_relay_ack::refused () const
{
	return (flags & flag_refused) != 0;
}

vote_relay_ack vote_relay_ack::completion (nano::network_constants const & constants, id_t id_a, std::vector<std::shared_ptr<nano::vote>> const & votes_a)
{
	vote_relay_ack result{ constants, id_a, votes_a };
	result.flags |= flag_completed;
	return result;
}

bool vote_relay_ack::completed () const
{
	return (flags & flag_completed) != 0;
}

void vote_relay_ack::visit (message_visitor & visitor) const
{
	visitor.vote_relay_ack (*this);
}

void vote_relay_ack::serialize (nano::stream & stream) const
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

bool vote_relay_ack::deserialize (nano::stream & stream, nano::vote_uniquer * uniquer)
{
	debug_assert (header.type == message_type::vote_relay_ack);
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
		uint8_t count{ 0 };
		nano::read (stream, count);
		if (count > max_votes)
		{
			return true;
		}
		votes.reserve (count);
		for (uint8_t i = 0; i < count && !error; ++i)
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
	return error;
}

std::deque<std::vector<std::shared_ptr<nano::vote>>> vote_relay_ack::batch_votes (std::deque<std::shared_ptr<nano::vote>> const & votes)
{
	std::deque<std::vector<std::shared_ptr<nano::vote>>> result;
	std::vector<std::shared_ptr<nano::vote>> batch;
	std::size_t payload{ base_size };
	for (auto const & vote : votes)
	{
		auto const bytes = vote->serialized_size ();
		if (batch.size () >= max_votes || payload + bytes > max_payload)
		{
			result.push_back (std::move (batch));
			batch.clear ();
			payload = base_size;
		}
		batch.push_back (vote);
		payload += bytes;
	}
	if (!batch.empty ())
	{
		result.push_back (std::move (batch));
	}
	return result;
}

std::size_t vote_relay_ack::payload_size () const
{
	std::size_t result = base_size;
	for (auto const & vote : votes)
	{
		result += vote->serialized_size ();
	}
	return result;
}

std::size_t vote_relay_ack::size (message_header const & header)
{
	// Payload length is stored in the header extensions
	return nano::narrow_cast<uint16_t> (header.extensions.to_ulong ());
}

void vote_relay_ack::operator() (nano::object_stream & obs) const
{
	message::operator() (obs); // Write common data

	obs.write ("version", static_cast<uint16_t> (version));
	obs.write ("id", id);
	obs.write ("refused", refused ());
	obs.write ("completed", completed ());
	obs.write ("count", votes.size ());
}
}
