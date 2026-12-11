#pragma once

#include <nano/lib/numbers.hpp>
#include <nano/messages/fwd.hpp>
#include <nano/messages/message.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/vote.hpp>

#include <limits>
#include <memory>
#include <vector>

namespace nano::messages
{
/*
 * Request for votes on a set of blocks, each named with the qualified root it sits at, answered by exactly one vote_ack carrying the same id.
 *
 * Binary Format:
 * [message_header] Common message header
 * [1 byte] Version of the payload, 1; a node skips a newer version it does not read, and 0 is malformed
 * [8 bytes] Request id (big endian)
 * [1 byte] Flags
 * - [0x01] Include non-final votes, otherwise only final votes are wanted
 * [1 byte] Highest vote version the requester reads, at least 1; the answer carries no newer votes
 * [1 byte] Count of requested blocks, at least one
 * [N x 65 bytes] Requested blocks, each a block hash with the qualified root it sits at, see nano::qualified_hash
 *
 * Header extensions:
 * - [0xffff] Payload length in bytes
 *
 * Bytes past the fields above are ignored, which leaves room for fields added by newer versions
 */
class vote_req final : public message
{
public:
	using id_t = uint64_t;

	// Most blocks a request names, its count takes one byte
	constexpr static std::size_t max_hashes = 255;

	// Wire flag set when any vote is wanted, otherwise only final votes are
	static uint8_t constexpr flag_include_non_final = 1 << 0;

public:
	explicit vote_req (nano::network_constants const &);
	vote_req (nano::network_constants const &, id_t, std::vector<nano::qualified_hash> const &, nano::vote_finality = nano::vote_finality::final);
	vote_req (bool & error, nano::stream &, message_header const &);

	void serialize (nano::stream &) const override;
	bool deserialize (nano::stream &);
	void visit (message_visitor &) const override;

	static std::size_t size (message_header const &);
	std::size_t payload_size () const override;

	// Which votes are wanted, read from the flags
	nano::vote_finality finality () const;

public: // Payload
	nano::messages::vote_message_version version{ nano::messages::vote_message_version::v1 }; // Layout version of the payload, its first byte
	id_t id{ 0 };
	uint8_t flags{ 0 };
	nano::vote_version vote_version{ nano::vote_version::v1 }; // Highest vote version the requester reads, the answer carries no newer votes
	std::vector<nano::qualified_hash> roots_hashes; // Blocks whose votes are wanted, each with the qualified root it sits at

public: // Logging
	void operator() (nano::object_stream &) const override;
};

/*
 * Answer to the vote_req with the same id: the votes the node gives for the requested blocks.
 * A request gets exactly one ack.
 *
 * Binary Format:
 * [message_header] Common message header
 * [1 byte] Version of the payload, 1; a node skips a newer version it does not read, and 0 is malformed
 * [8 bytes] Request id (big endian)
 * [1 byte] Flags
 * - [0x01] The request was refused, no votes follow
 * [1 byte] Count of votes, none when refused
 * [N x vote] Votes, each framed as [1 byte] hash count, [1 byte] vote version, then the vote body, see nano::vote
 *
 * Header extensions:
 * - [0xffff] Payload length in bytes
 *
 * Bytes past the fields above are ignored, which leaves room for fields added by newer versions
 */
class vote_ack final : public message
{
public:
	using id_t = vote_req::id_t;

	// Most votes an ack holds, its count takes one byte; the payload limit usually binds first
	constexpr static std::size_t max_votes = 255;
	// Maximum total payload size that fits the 16 bit length field
	constexpr static std::size_t max_payload = std::numeric_limits<uint16_t>::max ();

	// Wire flag set when the request was refused, the ack then carries no votes
	static uint8_t constexpr flag_refused = 1 << 0;

public:
	explicit vote_ack (nano::network_constants const &);

	// Holds as many of the votes as one ack fits, in their order: a vote that would overflow the vote count or the payload length is left out
	vote_ack (nano::network_constants const &, id_t, std::vector<std::shared_ptr<nano::vote>> const &);

	vote_ack (bool & error, nano::stream &, message_header const &, nano::vote_uniquer * = nullptr);

	// Answer to a request the node did not take
	static vote_ack refusal (nano::network_constants const &, id_t);
	// Whether the request was refused, read from the flags
	bool refused () const;

	void serialize (nano::stream &) const override;
	bool deserialize (nano::stream &, nano::vote_uniquer * = nullptr);
	void visit (message_visitor &) const override;

	static std::size_t size (message_header const &);
	std::size_t payload_size () const override;

private:
	// Payload bytes besides the votes: version, id, flags and the vote count
	constexpr static std::size_t base_size = sizeof (nano::messages::vote_message_version) + sizeof (id_t) + sizeof (uint8_t) + sizeof (uint8_t);

public: // Payload
	nano::messages::vote_message_version version{ nano::messages::vote_message_version::v1 }; // Layout version of the payload, its first byte
	id_t id{ 0 };
	uint8_t flags{ 0 };
	std::vector<std::shared_ptr<nano::vote>> votes; // Votes of the node's representatives for the requested blocks

public: // Logging
	void operator() (nano::object_stream &) const override;
};
}
