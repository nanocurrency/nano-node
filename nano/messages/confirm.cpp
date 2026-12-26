#include <nano/lib/memory.hpp>
#include <nano/lib/numbers_templ.hpp>
#include <nano/lib/object_stream.hpp>
#include <nano/lib/stream.hpp>
#include <nano/lib/utility.hpp>
#include <nano/messages/confirm.hpp>
#include <nano/messages/message_visitor.hpp>
#include <nano/secure/vote.hpp>

#include <iterator>

namespace nano::messages
{
/*
 * confirm_req
 */

confirm_req::confirm_req (nano::stream_reader & stream_a, message_header const & header_a) :
	message (header_a)
{
	deserialize (stream_a);
}

confirm_req::confirm_req (nano::network_constants const & constants, std::vector<std::pair<nano::block_hash, nano::root>> const & roots_hashes_a, nano::vote_finality finality_a) :
	message (constants, message_type::confirm_req),
	roots_hashes (roots_hashes_a)
{
	debug_assert (!roots_hashes.empty ());
	debug_assert (roots_hashes.size () <= max_hashes);

	// Version 1 unless the header is set otherwise, the bits older nodes read as the block type not_a_block
	header.vote_version_set (nano::vote_version::v1);

	header.flag_set (include_non_final_flag, finality_a == nano::vote_finality::any);

	if (roots_hashes.size () >= 16)
	{
		// Set v2 flag and use extended count if there are more than 15 hash + root pairs
		header.confirm_set_v2 (true);
		header.count_v2_set (static_cast<uint8_t> (roots_hashes.size ()));
	}
	else
	{
		header.count_set (static_cast<uint8_t> (roots_hashes.size ()));
	}
}

confirm_req::confirm_req (nano::network_constants const & constants, nano::block_hash const & hash_a, nano::root const & root_a) :
	confirm_req (constants, std::vector<std::pair<nano::block_hash, nano::root>>{ { hash_a, root_a } })
{
}

void confirm_req::visit (message_visitor & visitor_a) const
{
	visitor_a.confirm_req (*this);
}

void confirm_req::serialize (nano::stream_writer & stream) const
{
	debug_assert (!roots_hashes.empty ());

	header.serialize (stream);

	// Write hashes & roots
	for (auto & root_hash : roots_hashes)
	{
		stream.write (root_hash.first);
		stream.write (root_hash.second);
	}
}

void confirm_req::deserialize (nano::stream_reader & stream)
{
	debug_assert (header.type == message_type::confirm_req);

	uint8_t const count = hash_count (header);
	for (auto i (0); i != count; ++i)
	{
		nano::block_hash block_hash (0);
		nano::block_hash root (0);
		stream.read (block_hash);
		stream.read (root);
		if (!block_hash.is_zero () || !root.is_zero ())
		{
			roots_hashes.emplace_back (block_hash, root);
		}
	}

	// A request names at least one block, none of its pairs is all zero, and no vote version precedes the first
	if (roots_hashes.empty () || (roots_hashes.size () != count) || header.vote_version () < nano::vote_version::v1)
	{
		throw nano::deserialization_error{};
	}
}

bool confirm_req::operator== (confirm_req const & other_a) const
{
	bool equal (false);
	if (!roots_hashes.empty () && !other_a.roots_hashes.empty ())
	{
		equal = roots_hashes == other_a.roots_hashes && finality () == other_a.finality () && header.vote_version () == other_a.header.vote_version ();
	}
	return equal;
}

nano::vote_finality confirm_req::finality () const
{
	return header.flag_test (include_non_final_flag) ? nano::vote_finality::any : nano::vote_finality::final;
}

uint8_t confirm_req::hash_count (const message_header & header)
{
	if (header.confirm_is_v2 ())
	{
		return header.count_v2_get ();
	}
	else
	{
		return header.count_get ();
	}
}

std::size_t confirm_req::size (message_header const & header)
{
	auto const count = hash_count (header);
	return count * (sizeof (decltype (roots_hashes)::value_type::first) + sizeof (decltype (roots_hashes)::value_type::second));
}

std::deque<std::vector<std::pair<nano::block_hash, nano::root>>> confirm_req::batch_hashes (std::deque<std::pair<nano::block_hash, nano::root>> const & roots_hashes)
{
	std::deque<std::vector<std::pair<nano::block_hash, nano::root>>> result;
	for (auto begin = roots_hashes.begin (); begin != roots_hashes.end ();)
	{
		auto const end = std::ranges::next (begin, max_hashes, roots_hashes.end ());
		result.emplace_back (begin, end);
		begin = end;
	}
	return result;
}

void confirm_req::operator() (nano::object_stream & obs) const
{
	message::operator() (obs); // Write common data

	obs.write ("finality", finality ());
	obs.write ("vote_version", static_cast<uint16_t> (header.vote_version ()));

	// Write roots as: [ { root: ##, hash: ## } ,...]
	obs.write_range ("roots", roots_hashes, [] (auto const & root_hash, nano::object_stream & obs) {
		auto [root, hash] = root_hash;
		obs.write ("root", root);
		obs.write ("hash", hash);
	});
}

/*
 * confirm_ack
 */

confirm_ack::confirm_ack (nano::stream_reader & stream_a, message_header const & header_a, nano::filter_digest const & digest_a, nano::vote_uniquer * uniquer_a) :
	message (header_a),
	digest{ digest_a }
{
	deserialize (stream_a, uniquer_a);
}

confirm_ack::confirm_ack (nano::network_constants const & constants, std::shared_ptr<nano::vote> const & vote_a, bool rebroadcasted_a) :
	message (constants, message_type::confirm_ack),
	vote{ vote_a }
{
	debug_assert (vote->hashes.size () <= nano::vote::max_hashes);

	// Older nodes read the bits of version 1 as the block type not_a_block, and never get a later version
	header.vote_version_set (vote->version);
	header.flag_set (rebroadcasted_flag, rebroadcasted_a);

	if (vote->hashes.size () >= 16)
	{
		// Set v2 flag and use extended count if there are more than 15 hashes
		header.confirm_set_v2 (true);
		header.count_v2_set (static_cast<uint8_t> (vote->hashes.size ()));
	}
	else
	{
		header.count_set (static_cast<uint8_t> (vote->hashes.size ()));
	}
}

void confirm_ack::serialize (nano::stream_writer & stream) const
{
	header.serialize (stream);
	vote->serialize_body (stream);
}

void confirm_ack::deserialize (nano::stream_reader & stream, nano::vote_uniquer * uniquer)
{
	debug_assert (header.type == message_type::confirm_ack);
	auto const parsed = nano::make_shared<nano::vote> (stream, hash_count (header), header.vote_version ());
	vote = uniquer ? uniquer->unique (parsed) : parsed;
}

bool confirm_ack::operator== (confirm_ack const & other_a) const
{
	auto result (*vote == *other_a.vote);
	return result;
}

void confirm_ack::visit (message_visitor & visitor_a) const
{
	visitor_a.confirm_ack (*this);
}

uint8_t confirm_ack::hash_count (const message_header & header)
{
	if (header.confirm_is_v2 ())
	{
		return header.count_v2_get ();
	}
	else
	{
		return header.count_get ();
	}
}

std::size_t confirm_ack::size (const message_header & header)
{
	auto const count = hash_count (header);
	return nano::vote::body_size (count, header.vote_version ());
}

bool confirm_ack::is_rebroadcasted () const
{
	return header.flag_test (rebroadcasted_flag);
}

void confirm_ack::operator() (nano::object_stream & obs) const
{
	message::operator() (obs); // Write common data

	obs.write ("vote", vote);
	obs.write ("rebroadcasted", is_rebroadcasted ());
}
}
