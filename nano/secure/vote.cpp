#include <nano/lib/blake2b.hpp>
#include <nano/lib/enum_util.hpp>
#include <nano/lib/object_stream.hpp>
#include <nano/lib/stats_enums.hpp>
#include <nano/lib/stream.hpp>
#include <nano/lib/utility.hpp>
#include <nano/secure/vote.hpp>

#include <boost/property_tree/json_parser.hpp>

#include <iterator>

nano::vote::vote (bool & error_a, nano::stream & stream_a)
{
	error_a = deserialize (stream_a);
}

nano::vote::vote (bool & error_a, nano::stream & stream_a, uint8_t count_a, nano::vote_version version_a)
{
	error_a = deserialize_body (stream_a, count_a, version_a);
}

nano::vote::vote (nano::account const & account_a, nano::raw_key const & prv_a, uint64_t timestamp_a, uint8_t duration, std::vector<nano::qualified_hash> const & hashes_a) :
	hashes{ hashes_a },
	packed_timestamp{ pack_timestamp (timestamp_a, duration) },
	account{ account_a }
{
	debug_assert (hashes.size () <= max_hashes);

	// Version 1 signs no roots, and a vote without them equals what reads back from the wire
	for (auto & qual_hash : hashes)
	{
		qual_hash.root = nano::qualified_root{};
	}

	signature = nano::sign_message (prv_a, account_a, hash ());
}

void nano::vote::serialize (nano::stream & stream) const
{
	debug_assert (hashes.size () <= max_hashes);

	// A frame of the hash count and the version, which tell a reader how long the body is and how to read it
	write (stream, nano::narrow_cast<uint8_t> (hashes.size ()));
	write (stream, nano::vote_version::v1); // Every vote is version 1 so far
	serialize_body (stream);
}

bool nano::vote::deserialize (nano::stream & stream)
{
	auto error = false;
	try
	{
		// The frame says how many hashes the body holds and which version it reads in
		uint8_t count{ 0 };
		nano::read (stream, count);
		nano::vote_version version{};
		nano::read (stream, version);

		error = deserialize_body (stream, count, version);
	}
	catch (std::runtime_error const &)
	{
		error = true;
	}
	return error;
}

void nano::vote::serialize_body (nano::stream & stream) const
{
	debug_assert (hashes.size () <= max_hashes);

	// Account, signature and timestamp, then the hashes; their count travels in the frame or the confirm_ack header
	write (stream, account);
	write (stream, signature);
	write (stream, boost::endian::native_to_little (packed_timestamp));
	for (auto const & qual_hash : hashes)
	{
		qual_hash.hash.serialize (stream);
	}
}

bool nano::vote::deserialize_body (nano::stream & stream, uint8_t count, nano::vote_version version)
{
	// A version this node does not know has a body it cannot read
	if (version != nano::vote_version::v1)
	{
		return true;
	}

	auto error = false;
	try
	{
		// Account, signature and timestamp, then exactly count hashes; bytes after them stay in the stream
		read_fixed_part (stream);

		hashes.reserve (count);
		for (uint8_t i = 0; i < count; ++i)
		{
			nano::block_hash block_hash;
			nano::read (stream, block_hash);
			hashes.push_back ({ block_hash });
		}
	}
	catch (std::runtime_error const &)
	{
		error = true;
	}
	return error;
}

std::size_t nano::vote::serialized_size () const
{
	// The frame's hash count and version, then the body
	auto const count = nano::narrow_cast<uint8_t> (hashes.size ());
	return sizeof (count) + sizeof (nano::vote_version) + body_size (count, nano::vote_version::v1);
}

std::size_t nano::vote::body_size (uint8_t count, nano::vote_version version)
{
	// Only version 1 exists so far: account, signature and timestamp, then the hashes
	debug_assert (version == nano::vote_version::v1);
	return partial_size + count * sizeof (nano::block_hash);
}

std::optional<nano::vote_body_view> nano::vote::framed_body (std::span<uint8_t const> bytes)
{
	// The hash count and the version ahead of the body
	std::size_t constexpr prefix = sizeof (uint8_t) + sizeof (nano::vote_version);
	if (bytes.size () < prefix)
	{
		return std::nullopt;
	}

	auto const count = bytes[0];
	auto const version = static_cast<nano::vote_version> (bytes[1]);

	// A version this node does not know has a body of unknown length
	if (version != nano::vote_version::v1)
	{
		return std::nullopt;
	}

	// The body must be there in full, while bytes past it are left out
	auto const size = body_size (count, version);
	if (bytes.size () - prefix < size)
	{
		return std::nullopt;
	}
	return nano::vote_body_view{ version, bytes.subspan (prefix, size) };
}

std::deque<std::vector<nano::qualified_hash>> nano::vote::batch_hashes (std::deque<nano::qualified_hash> const & hashes)
{
	std::deque<std::vector<nano::qualified_hash>> result;
	for (auto begin = hashes.begin (); begin != hashes.end ();)
	{
		auto const end = std::ranges::next (begin, max_hashes, hashes.end ());
		result.emplace_back (begin, end);
		begin = end;
	}
	return result;
}

std::string const nano::vote::hash_prefix = "vote ";

nano::block_hash nano::vote::hash () const
{
	nano::blake2b<32> hasher;
	hasher.update (hash_prefix);
	for (auto const & qual_hash : hashes)
	{
		hasher.update (qual_hash.hash.bytes);
	}

	hasher.update (packed_timestamp, std::endian::little);
	return nano::block_hash{ hasher.final () };
}

nano::block_hash nano::vote::full_hash () const
{
	nano::blake2b<32> hasher;
	hasher.update (hash ().bytes);
	hasher.update (account.bytes);
	hasher.update (signature.bytes);
	return nano::block_hash{ hasher.final () };
}

bool nano::vote::validate () const
{
	return nano::validate_message (account, hash (), signature);
}

uint64_t nano::vote::timestamp () const
{
	return (packed_timestamp == nano::vote::timestamp_final)
	? packed_timestamp // final vote
	: (packed_timestamp & timestamp_mask);
}

uint8_t nano::vote::duration_bits () const
{
	// Duration field is specified in the 4 low-order bits of the timestamp.
	// This makes the timestamp have a minimum granularity of 16ms
	// The duration is specified as 2^(duration + 4) giving it a range of 16-524,288ms in power of two increments
	auto result = packed_timestamp & ~timestamp_mask;
	debug_assert (result < 16);
	return static_cast<uint8_t> (result);
}

std::chrono::milliseconds nano::vote::duration () const
{
	return std::chrono::milliseconds{ 1u << (duration_bits () + 4) };
}

bool nano::vote::is_final () const
{
	return is_final_timestamp (packed_timestamp);
}

bool nano::vote::satisfies (nano::vote_finality finality) const
{
	return finality == nano::vote_finality::any || is_final ();
}

void nano::vote::serialize_json (boost::property_tree::ptree & tree) const
{
	tree.put ("account", account.to_account ());
	tree.put ("signature", signature.to_string ());
	tree.put ("sequence", std::to_string (timestamp ()));
	tree.put ("timestamp", std::to_string (timestamp ()));
	tree.put ("duration", std::to_string (duration_bits ()));
	boost::property_tree::ptree blocks_tree;
	for (auto const & qual_hash : hashes)
	{
		boost::property_tree::ptree entry;
		entry.put ("", qual_hash.hash.to_string ());
		blocks_tree.push_back (std::make_pair ("", entry));
	}
	tree.add_child ("blocks", blocks_tree);
}

std::string nano::vote::to_json () const
{
	std::stringstream stream;
	boost::property_tree::ptree tree;
	serialize_json (tree);
	boost::property_tree::write_json (stream, tree);
	return stream.str ();
}

uint64_t nano::vote::pack_timestamp (uint64_t timestamp, uint8_t duration)
{
	release_assert (duration <= duration_max, "duration exponent does not fit in the four duration bits", std::to_string (duration));
	release_assert (((timestamp & timestamp_mask) != timestamp_max) || (duration == duration_max), "maximum timestamp is reserved for final votes, which need duration_max", std::to_string (duration));
	return (timestamp & timestamp_mask) | duration;
}

void nano::vote::read_fixed_part (nano::stream & stream)
{
	nano::read (stream, account.bytes);
	nano::read (stream, signature.bytes);
	nano::read (stream, packed_timestamp);
}

bool nano::vote::is_final_timestamp (uint64_t timestamp)
{
	return timestamp == nano::vote::timestamp_final;
}

void nano::vote::operator() (nano::object_stream & obs) const
{
	obs.write ("account", account);
	obs.write ("final", is_final_timestamp (packed_timestamp));
	obs.write ("timestamp", packed_timestamp);
	obs.write_range ("hashes", hashes, [] (auto const & qual_hash) { return qual_hash.hash; });
}

std::string_view nano::to_string (nano::vote_finality finality)
{
	return nano::enum_to_string (finality);
}

nano::stat::detail nano::to_stat_detail (nano::vote_code code)
{
	return nano::enum_convert<nano::stat::detail> (code);
}

std::string_view nano::to_string (nano::vote_code code)
{
	return nano::enum_to_string (code);
}

nano::stat::detail nano::to_stat_detail (nano::vote_source source)
{
	return nano::enum_convert<nano::stat::detail> (source);
}

std::string_view nano::to_string (nano::vote_source source)
{
	return nano::enum_to_string (source);
}
