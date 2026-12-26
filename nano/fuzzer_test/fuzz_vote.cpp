#include <nano/lib/assert.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/object_stream_adapters.hpp>
#include <nano/lib/stream.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/vote.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace
{
// Size of the hash count and the version that frame a vote body
std::size_t constexpr frame_size = sizeof (uint8_t) + sizeof (nano::vote_version);

// Rendering a vote costs more than every check together and takes the same paths for any number of hashes, so only votes up to this many hashes are rendered
std::size_t constexpr rendered_hashes_max = 16;

// The vote framed with its hash count and version
std::vector<uint8_t> framed_bytes (nano::vote const & vote)
{
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		vote.serialize (stream);
		bytes = stream.release ();
	}
	return bytes;
}

// The vote's bare body
std::vector<uint8_t> body_bytes (nano::vote const & vote)
{
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		vote.serialize_body (stream);
		bytes = stream.release ();
	}
	return bytes;
}

// A vote that parsed hashes without tripping an assert and gives what the node reads from votes
void check_vote (nano::vote const & vote)
{
	// The digests the uniquer and the signature check compute, which assert on a version without a digest
	vote.hash ();
	vote.full_hash ();

	// Version 1 signs no roots, so none may come with it
	if (vote.version == nano::vote_version::v1)
	{
		bool const unrooted = std::ranges::all_of (vote.hashes, [] (auto const & qual_hash) { return qual_hash.root.is_zero (); });
		release_assert (unrooted, "a version 1 vote holds a root");
	}

	// What the vote processor and the router read from a vote
	vote.timestamp ();
	vote.duration ();
	vote.is_final ();

	// What the websocket and the logs render of a vote
	if (vote.hashes.size () <= rendered_hashes_max)
	{
		vote.to_json ();
		nano::object_stream_adapters::to_json (vote);
	}
}

// Reads the bytes as a framed vote, which must take exactly the bytes its frame describes, write them back and be the body framed_body finds
void fuzz_framed_vote (std::span<uint8_t const> bytes)
{
	nano::stream_reader stream{ bytes };
	auto const parsed = nano::try_deserialize<nano::vote> (stream);

	// A version this node cannot read is refused before anything could hash the vote
	bool const unreadable = bytes.size () >= frame_size && !nano::vote::readable (static_cast<nano::vote_version> (bytes[1]));
	release_assert (!parsed.has_value () || !unreadable, "a vote of a version this node cannot read parsed");
	if (!parsed)
	{
		return;
	}
	auto const & vote = parsed.value ();

	auto const count = bytes[0];
	auto const size = frame_size + nano::vote::body_size (count, vote.version);
	release_assert (vote.hashes.size () == count, "a vote holds another number of hashes than its frame counts");
	release_assert (bytes.size () >= size, "a vote parsed from fewer bytes than its frame describes");
	release_assert (stream.remaining () == bytes.size () - size, "a vote took other bytes than its frame describes");
	bool const same_bytes = std::ranges::equal (framed_bytes (vote), bytes.first (size));
	release_assert (same_bytes, "a vote does not serialize back to the bytes it was read from");
	release_assert (vote.serialized_size () == size, "serialized_size differs from the bytes the vote was read from");

	// The duplicate filter finds the same version and body in the frame
	auto const body = nano::vote::framed_body (bytes);
	release_assert (body.has_value (), "framed_body finds no body in a frame that parsed");
	bool const same_version = body.value ().version == vote.version;
	bool const same_body = std::ranges::equal (body.value ().bytes, bytes.subspan (frame_size, size - frame_size));
	release_assert (same_version && same_body, "framed_body finds another body than the vote read");

	check_vote (vote);
}

// Reads the bytes as a hash count and a version followed by a vote body, as confirm_ack carries one, which must take exactly body_size bytes and write them back
void fuzz_vote_body (std::span<uint8_t const> bytes)
{
	if (bytes.size () < frame_size)
	{
		return;
	}

	auto const count = bytes[0];
	auto const version = static_cast<nano::vote_version> (bytes[1]);
	auto const body = bytes.subspan (frame_size);
	nano::stream_reader stream{ body };
	auto const parsed = nano::try_deserialize<nano::vote> (stream, count, version);

	// A version this node cannot read is refused before anything could hash the vote
	release_assert (!parsed.has_value () || nano::vote::readable (version), "a vote of a version this node cannot read parsed");
	if (!parsed)
	{
		return;
	}
	auto const & vote = parsed.value ();

	auto const size = nano::vote::body_size (count, version);
	release_assert (vote.hashes.size () == count, "a vote holds another number of hashes than it was read with");
	release_assert (body.size () >= size, "a vote parsed from fewer bytes than its body size");
	release_assert (stream.remaining () == body.size () - size, "a vote took other bytes than its body size");
	bool const same_bytes = std::ranges::equal (body_bytes (vote), body.first (size));
	release_assert (same_bytes, "a vote body does not serialize back to the bytes it was read from");

	check_vote (vote);
}

// Reads the bytes as a qualified hash, which must write back the bytes it took
void fuzz_qualified_hash (std::span<uint8_t const> bytes)
{
	nano::qualified_hash qual_hash{};
	nano::stream_reader stream{ bytes };
	try
	{
		qual_hash.deserialize (stream);
	}
	catch (nano::deserialization_error const &)
	{
		return; // Bytes that do not parse have nothing to write back
	}

	std::vector<uint8_t> written;
	{
		nano::stream_writer out;
		qual_hash.serialize (out);
		written = out.release ();
	}
	bool const same_bytes = std::ranges::equal (written, bytes.first (nano::qualified_hash::size));
	release_assert (same_bytes, "a qualified hash does not serialize back to the bytes it was read from");
}

// The compact root the bytes start with, none if they are cut short or in a form no root takes
std::optional<nano::compact_root> read_compact_root (std::span<uint8_t const> bytes)
{
	nano::stream_reader stream{ bytes };
	nano::compact_root result{};
	try
	{
		result.deserialize (stream);
		return result;
	}
	catch (nano::deserialization_error const &)
	{
		// The bytes do not parse
	}
	return std::nullopt;
}

// Reads the bytes as a compact root, which must write back the bytes it took, and as a qualified root of a block's shape, whose compact form must read back as that root
void fuzz_compact_root (std::span<uint8_t const> bytes)
{
	// The bytes read as a compact form
	if (auto const parsed = read_compact_root (bytes))
	{
		auto const & compact = parsed.value ();
		std::vector<uint8_t> written;
		{
			nano::stream_writer out;
			compact.serialize (out);
			written = out.release ();
		}
		bool const same_bytes = std::ranges::equal (written, bytes.first (nano::compact_root::size));
		release_assert (same_bytes, "a compact root does not serialize back to the bytes it was read from");
		auto const [root, flag] = nano::qualified_root{ compact }.compact ();
		bool const same_form = root == compact.root && flag == compact.flag;
		release_assert (same_form, "a compact root stands for a qualified root of another compact form");
	}

	// A qualified root in one of the two shapes a block's takes: an account with no previous block, or the previous block's hash in both halves
	if (bytes.size () >= nano::compact_root::size)
	{
		nano::root root;
		std::copy_n (bytes.begin (), root.bytes.size (), root.bytes.begin ());
		bool const first_block = (bytes[root.bytes.size ()] & 1) != 0;
		nano::qualified_root const qualified{ root, first_block ? nano::block_hash{ 0 } : root.as_block_hash () };
		std::vector<uint8_t> written;
		{
			nano::stream_writer out;
			qualified.compact ().serialize (out);
			written = out.release ();
		}
		auto const read = read_compact_root (written);
		release_assert (read.has_value (), "a compact form this node writes is refused when read");
		release_assert (nano::qualified_root{ read.value () } == qualified, "a qualified root reads back from its compact form as another root");
	}
}
}

// Fuzzer entry point: reads the bytes each way a vote or a part of one arrives in
extern "C" int LLVMFuzzerTestOneInput (uint8_t const * data, size_t size)
{
	std::span<uint8_t const> const bytes{ data, size };
	fuzz_framed_vote (bytes);
	fuzz_vote_body (bytes);
	fuzz_qualified_hash (bytes);
	fuzz_compact_root (bytes);
	return 0;
}
