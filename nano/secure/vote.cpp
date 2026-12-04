#include <nano/lib/blake2b.hpp>
#include <nano/lib/enum_util.hpp>
#include <nano/lib/object_stream.hpp>
#include <nano/lib/stats_enums.hpp>
#include <nano/lib/stream.hpp>
#include <nano/lib/utility.hpp>
#include <nano/secure/vote.hpp>

#include <boost/property_tree/json_parser.hpp>

#include <array>
#include <iterator>
#include <vector>

nano::vote::vote (bool & error_a, nano::stream & stream_a) :
	vote (error_a, stream_a, read_frame (stream_a))
{
}

nano::vote::vote (bool & error_a, nano::stream & stream_a, std::optional<frame> const & frame_a) :
	version{ frame_a.has_value () ? frame_a.value ().version : nano::vote_version::v1 }
{
	error_a = !frame_a.has_value () || deserialize_body (stream_a, frame_a.value ().count);
}

nano::vote::vote (bool & error_a, nano::stream & stream_a, uint8_t count_a, nano::vote_version version_a) :
	version{ version_a }
{
	error_a = deserialize_body (stream_a, count_a);
}

nano::vote::vote (nano::account const & account_a, nano::raw_key const & prv_a, uint64_t timestamp_a, uint8_t duration, std::vector<nano::qualified_hash> const & hashes_a, nano::vote_version version_a) :
	version{ version_a },
	hashes{ hashes_a },
	account{ account_a },
	packed_timestamp{ pack_timestamp (timestamp_a, duration) }
{
	debug_assert (hashes.size () <= max_hashes);
	debug_assert (readable (version));

	// Version 1 signs no roots, and a vote without them equals what reads back from the wire
	if (version == nano::vote_version::v1)
	{
		for (auto & hash : hashes)
		{
			hash.root = nano::qualified_root{};
		}
	}

	signature = nano::sign_message (prv_a, account_a, hash ());
}

void nano::vote::serialize (nano::stream & stream_a) const
{
	debug_assert (hashes.size () <= max_hashes);

	write (stream_a, nano::narrow_cast<uint8_t> (hashes.size ()));
	write (stream_a, version);
	serialize_body (stream_a);
}

std::optional<nano::vote::frame> nano::vote::read_frame (nano::stream & stream_a)
{
	try
	{
		frame result{};
		nano::read (stream_a, result.count);
		nano::read (stream_a, result.version);
		return result;
	}
	catch (std::runtime_error const &)
	{
		return std::nullopt;
	}
}

void nano::vote::serialize_body (nano::stream & stream_a) const
{
	debug_assert (hashes.size () <= max_hashes);

	write (stream_a, account);
	write (stream_a, signature);
	write (stream_a, boost::endian::native_to_little (packed_timestamp));
	for (auto const & hash : hashes)
	{
		switch (version)
		{
			case nano::vote_version::v1:
				write (stream_a, hash.hash);
				break;
			case nano::vote_version::v2:
				hash.serialize (stream_a);
				break;
		}
	}
}

bool nano::vote::deserialize_body (nano::stream & stream_a, uint8_t count)
{
	// A version this node does not know has a body it cannot read
	if (!readable (version))
	{
		return true;
	}

	auto error = false;
	try
	{
		read_fixed_part (stream_a);

		hashes.reserve (count);
		for (uint8_t i = 0; i < count && !error; ++i)
		{
			nano::qualified_hash hash{}; // A version 1 hash keeps its root zero
			switch (version)
			{
				case nano::vote_version::v1:
					nano::read (stream_a, hash.hash);
					break;
				case nano::vote_version::v2:
					error = hash.deserialize (stream_a);
					break;
			}
			if (!error)
			{
				hashes.push_back (hash);
			}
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
	auto const count = nano::narrow_cast<uint8_t> (hashes.size ());
	return sizeof (count) + sizeof (nano::vote_version) + body_size (count, version);
}

std::size_t nano::vote::body_size (uint8_t count, nano::vote_version version)
{
	switch (version)
	{
		case nano::vote_version::v1:
			return partial_size + count * sizeof (nano::block_hash);
		case nano::vote_version::v2:
			return partial_size + count * nano::qualified_hash::size;
	}
	// No default case, so the compiler flags a version missing above; values outside the enum end up here
	debug_assert (false);
	return 0;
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
	if (!readable (version))
	{
		return std::nullopt;
	}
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
	switch (version)
	{
		case nano::vote_version::v1:
		{
			hasher.update (hash_prefix);
			for (auto const & entry : hashes)
			{
				hasher.update (entry.hash.bytes);
			}
		}
		break;
		case nano::vote_version::v2:
		{
			// The version stands where version 1 has the space after "vote", so no input of one version matches an input of another
			std::array<uint8_t, 5> const prefix{ 'v', 'o', 't', 'e', static_cast<uint8_t> (version) };
			hasher.update (prefix);

			// Each hash with its root in compact form, the bytes they take on the wire
			for (auto const & entry : hashes)
			{
				auto const [root, flag] = entry.root.compact ();
				hasher.update (entry.hash.bytes);
				hasher.update (root.bytes);
				hasher.update (flag, std::endian::little);
			}
		}
		break;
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

bool nano::vote::readable (nano::vote_version version)
{
	return version >= nano::vote_version::v1 && version <= version_max;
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
	for (auto const & hash : hashes)
	{
		boost::property_tree::ptree entry;
		entry.put ("", hash.hash.to_string ());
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

void nano::vote::read_fixed_part (nano::stream & stream_a)
{
	nano::read (stream_a, account.bytes);
	nano::read (stream_a, signature.bytes);
	nano::read (stream_a, packed_timestamp);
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
	obs.write ("version", version);
	obs.write_range ("hashes", hashes, [] (auto const & hash) { return hash.hash; });
	if (version != nano::vote_version::v1)
	{
		obs.write_range ("roots", hashes, [] (auto const & hash) { return hash.root; });
	}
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
