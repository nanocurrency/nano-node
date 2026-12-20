#pragma once

#include <nano/lib/numbers.hpp>
#include <nano/lib/timer.hpp>
#include <nano/lib/uniquer.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/fwd.hpp>

#include <boost/property_tree/ptree_fwd.hpp>

#include <array>
#include <deque>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace nano
{
// Which votes satisfy a request: any vote, or only final ones
enum class vote_finality : uint8_t
{
	any, // Any vote, final or not
	final, // Only final votes
};

std::string_view to_string (vote_finality);

enum class vote_code : uint8_t
{
	invalid, // Vote is not signed correctly
	replay, // Vote does not have the highest timestamp, it's a replay
	vote, // Vote has the highest timestamp
	indeterminate, // Unknown if replay or vote
	ignored, // Vote is valid, but got ignored (e.g. due to cooldown)
	late, // Vote is late, the election is already confirmed and present in the recently confirmed set
};

nano::stat::detail to_stat_detail (vote_code);
std::string_view to_string (vote_code);

enum class vote_source : uint8_t
{
	live,
	rebroadcast,
	cache,
};

nano::stat::detail to_stat_detail (vote_source);
std::string_view to_string (vote_source);

// Version of a vote, which decides what its signature covers and how its body reads on the wire
enum class vote_version : uint8_t
{
	v1 = 1, // Signs and carries plain block hashes
	v2 = 2, // Signs and carries each block hash with the qualified root it sits at
	// 32 stays unused: its byte is the space that ends version 1's digest prefix "vote ", so its digests could match version 1's
};

// The serialized body of a vote, with the version it reads in
struct vote_body_view final
{
	nano::vote_version version;
	std::span<uint8_t const> bytes;
};

/**
 * A representative's signed statement for a batch of block hashes.
 * The signature covers hash (): a prefix naming the version, the hashes, from version 2 on each with its qualified root, and the packed timestamp, so the same content signed by two representatives shares a hash () and differs only in full_hash ().
 * The timestamp packs milliseconds since epoch into the upper 60 bits and the duration exponent into the low 4 bits; the all-ones value is reserved for final votes.
 * On the wire a vote is a body of account, signature, packed timestamp and hashes, which says neither how many hashes it holds nor which version it is.
 * A message carrying several votes frames each body with its hash count and version through serialize (); confirm_ack keeps both in its header and carries the bare body.
 */
class vote final
{
public:
	vote () = default;
	// Deserialize a framed vote, sets error on failure, which includes a version this node cannot read; the rest of the stream stays unread
	vote (bool & error, nano::stream_reader &);
	// Deserialize a body of count hashes in the given version, sets error on failure, which includes a version this node cannot read; the rest of the stream stays unread
	vote (bool & error, nano::stream_reader &, uint8_t count, nano::vote_version);
	// Sign the hashes with the representative's key in the given version, which from version 2 on signs their roots too and in version 1 leaves them zero; the timestamp is packed with the duration exponent and the hashes must fit max_hashes
	vote (nano::account const &, nano::raw_key const &, nano::millis_t timestamp, uint8_t duration, std::vector<nano::qualified_hash> const & hashes, nano::vote_version = nano::vote_version::v1);

	// Serialize framed: the hash count, the version, then the body
	void serialize (nano::stream_writer &) const;
	// Serialize the body alone: account, signature, packed timestamp, then the hashes
	void serialize_body (nano::stream_writer &) const;
	// Bytes serialize () writes
	std::size_t serialized_size () const;
	// Bytes of a body holding count hashes in the given version
	static std::size_t body_size (uint8_t count, nano::vote_version);
	// Body of the framed vote at the start of the bytes, none if they are cut short or name a version this node cannot read
	static std::optional<nano::vote_body_view> framed_body (std::span<uint8_t const>);

	// Digest the signature covers, identical for the same hashes and timestamp regardless of the signer
	nano::block_hash hash () const;
	// Digest over hash (), account and signature, unique per vote; keys the vote uniquer
	nano::block_hash full_hash () const;
	// Verify the signature against the account, returns true on error
	bool validate () const;

	bool operator== (nano::vote const &) const = default;

	// Property tree with the account, signature, timestamp (also as the legacy `sequence`), duration bits and the hashes under `blocks`
	void serialize_json (boost::property_tree::ptree & tree) const;
	std::string to_json () const;

	// Timestamp with the duration bits cleared; a final vote returns timestamp_final unchanged
	uint64_t timestamp () const;
	// Duration exponent from the low 4 bits
	uint8_t duration_bits () const;
	// How long the vote stays valid, 2^(duration_bits + 4) milliseconds, so 16 ms up to about 9 minutes
	std::chrono::milliseconds duration () const;
	// Whether the vote is final
	bool is_final () const;
	// Whether the vote meets the finality requirement
	bool satisfies (nano::vote_finality) const;

public:
	// The vote timestamp packs the timestamp itself into the upper 60 bits and the duration exponent into the low 4 bits; the all-ones value marks a final vote
	static uint64_t constexpr timestamp_mask = { 0xffff'ffff'ffff'fff0ULL }; // Masks off the duration bits to extract the timestamp
	static uint64_t constexpr timestamp_final = { 0xffff'ffff'ffff'ffffULL }; // Timestamp of a final vote, the reserved all-ones value
	static uint64_t constexpr timestamp_max = { 0xffff'ffff'ffff'fff0ULL }; // Highest timestamp, packable only together with duration_max, which forms timestamp_final; not itself the final marker
	static uint64_t constexpr timestamp_min = { 0x0000'0000'0000'0010ULL }; // Lowest nonzero timestamp, a single timestamp step
	static uint8_t constexpr duration_max = { 0x0fu }; // Highest duration exponent, fills the low 4 bits

	// Most hashes one vote carries, the message header counts them in a single byte
	static std::size_t constexpr max_hashes = 255;

	// Highest version this node reads and signs
	static nano::vote_version constexpr version_max = nano::vote_version::v2;
	// Whether this node reads votes of the version
	static bool readable (nano::vote_version);
	// The bytes that start the digest of a vote in the version: "vote" and a fifth byte that keeps the versions apart
	static std::array<uint8_t, 5> hash_prefix (nano::vote_version);

	// Split hashes into the votes they fit, keeping their order
	static std::deque<std::vector<nano::qualified_hash>> batch_hashes (std::deque<nano::qualified_hash> const &);

	// Whether a packed timestamp is the final vote marker
	static bool is_final_timestamp (uint64_t timestamp);

public:
	nano::vote_version const version{ nano::vote_version::v1 }; // Version the vote is signed in, which decides its digest and its body on the wire

public: // Payload
	std::vector<nano::qualified_hash> hashes; // Blocks the vote covers, each with the qualified root it sits at, which version 1 leaves zero
	nano::account account{ 0 }; // Representative that cast the vote
	nano::signature signature{ 0 }; // The account's signature over hash ()

private: // Payload
	uint64_t packed_timestamp{ 0 }; // Timestamp packed with the duration exponent, read through timestamp () and duration_bits ()

private:
	static std::size_t constexpr partial_size = sizeof (account) + sizeof (signature) + sizeof (packed_timestamp); // Body size without the hashes

	// The hash count and the version ahead of the body of a framed vote
	struct frame
	{
		uint8_t count;
		nano::vote_version version;
	};

	// Deserialize the body behind a frame read ahead of it, sets error on failure, which includes a stream that ended inside the frame
	vote (bool & error, nano::stream_reader &, std::optional<frame> const &);

	// Combine a timestamp and a duration exponent into the packed form; rejects an exponent over duration_max and timestamp_max without it
	static uint64_t pack_timestamp (uint64_t timestamp, uint8_t duration);

	// Read the frame ahead of a body, none if the stream ends inside it
	static std::optional<frame> read_frame (nano::stream_reader &);
	// Read a body of count hashes in the vote's version, returns true on error, which includes a version this node cannot read; the rest of the stream stays unread
	bool deserialize_body (nano::stream_reader &, uint8_t count);
	// Read the account, signature and timestamp ahead of the hashes, throws on a short stream
	void read_fixed_part (nano::stream_reader &);

public: // Logging
	void operator() (nano::object_stream &) const;
};

// Shares one instance among votes with the same full_hash (), so a vote received from many peers is kept once
using vote_uniquer = nano::uniquer<nano::block_hash, nano::vote>;
}
