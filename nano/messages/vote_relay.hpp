#pragma once

#include <nano/lib/numbers.hpp>
#include <nano/messages/fwd.hpp>
#include <nano/messages/message.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/vote.hpp>

#include <deque>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

namespace nano::messages
{
/*
 * Request for known votes on a set of blocks, served by peers advertising the vote_relay capability.
 *
 * Binary Format:
 * [message_header] Common message header
 * [1 byte] Version of the payload, 1; a node skips a newer version it does not read, and 0 is malformed
 * [8 bytes] Request id (big endian)
 * [1 byte] Flags
 * - [0x01] Include non-final votes (voting nodes), otherwise only final votes are served
 * [1 byte] Highest vote version the requester reads, at least 1; the relay serves no newer votes
 * [1 byte] Count of requested blocks
 * [N x 65 bytes] Requested blocks, each a block hash with the qualified root it sits at, see nano::qualified_hash
 * [1 byte] Count of requested representatives
 * [M x 32 bytes] Representatives whose votes are wanted, votes from other representatives are not served
 * - An empty list means votes from any representative are wanted
 *
 * Header extensions:
 * - [0xffff] Payload length in bytes
 *
 * Bytes past the fields above are ignored, which leaves room for fields added by newer versions
 */
class vote_relay_req final : public message
{
public:
	using id_t = uint64_t;

	explicit vote_relay_req (nano::network_constants const &);
	// An empty list of requested representatives means votes from any representative are wanted
	vote_relay_req (nano::network_constants const &, id_t, std::vector<nano::qualified_hash> const &, std::vector<nano::account> const & reps = {}, nano::vote_finality = nano::vote_finality::final);
	vote_relay_req (bool & error, nano::stream &, message_header const &);

	void serialize (nano::stream &) const override;
	bool deserialize (nano::stream &);
	void visit (message_visitor &) const override;

	static std::size_t size (message_header const &);
	std::size_t payload_size () const override;

	constexpr static std::size_t max_hashes = 255;
	constexpr static std::size_t max_reps = 255;

	// Wire flag set when any vote is wanted, otherwise only final votes are served
	static uint8_t constexpr flag_include_non_final = 1 << 0;

	// Which votes are wanted, read from the flags
	nano::vote_finality finality () const;

public: // Payload
	nano::messages::vote_message_version version{ nano::messages::vote_message_version::v1 }; // Layout version of the payload, its first byte
	id_t id{ 0 };
	uint8_t flags{ 0 };
	nano::vote_version vote_version{ nano::vote_version::v1 }; // Highest vote version the requester reads, the relay serves no newer votes
	std::vector<nano::qualified_hash> roots_hashes;
	std::vector<nano::account> reps;

public: // Logging
	void operator() (nano::object_stream &) const override;
};

/*
 * Response carrying a batch of votes for a previously issued vote relay request.
 *
 * Binary Format:
 * [message_header] Common message header
 * [1 byte] Version of the payload, 1; a node skips a newer version it does not read, and 0 is malformed
 * [8 bytes] Request id (big endian)
 * [1 byte] Flags
 * - [0x01] The relay refused the request, no votes follow
 * - [0x02] Last ack of the request, no more votes follow
 * [1 byte] Count of votes
 * - An ack without votes ends its request as well
 * [N x vote] Votes, each framed as [1 byte] hash count, [1 byte] vote version, then the vote body, see nano::vote
 *
 * Header extensions:
 * - [0xffff] Payload length in bytes
 *
 * Bytes past the fields above are ignored, which leaves room for fields added by newer versions
 */
class vote_relay_ack final : public message
{
public:
	using id_t = vote_relay_req::id_t;

	explicit vote_relay_ack (nano::network_constants const &);
	vote_relay_ack (nano::network_constants const &, id_t, std::vector<std::shared_ptr<nano::vote>> const &);
	vote_relay_ack (bool & error, nano::stream &, message_header const &, nano::vote_uniquer * = nullptr);

	void serialize (nano::stream &) const override;
	bool deserialize (nano::stream &, nano::vote_uniquer * = nullptr);
	void visit (message_visitor &) const override;

	static std::size_t size (message_header const &);
	std::size_t payload_size () const override;

	constexpr static std::size_t max_votes = 64;

	// Maximum total payload size that fits the 16 bit length field
	constexpr static std::size_t max_payload = std::numeric_limits<uint16_t>::max ();

	// Split votes into the acks they fit, by vote count and payload size, keeping their order
	static std::deque<std::vector<std::shared_ptr<nano::vote>>> batch_votes (std::deque<std::shared_ptr<nano::vote>> const &);

	// Wire flag set on the terminator of a request the relay did not take, which tells it from an answer with no votes
	static uint8_t constexpr flag_refused = 1 << 0;
	// Wire flag set on the last ack of a request, no more votes follow it; an empty ack ends a request as well
	static uint8_t constexpr flag_completed = 1 << 1;

	// Whether the relay refused the request, read from the flags
	bool refused () const;

	// Terminator of a request the relay did not take
	static vote_relay_ack refusal (nano::network_constants const &, id_t);

	// Whether no more votes follow this ack, read from the flags
	bool completed () const;

	// Last ack of a request, carrying its final votes if any
	static vote_relay_ack completion (nano::network_constants const &, id_t, std::vector<std::shared_ptr<nano::vote>> const &);

private:
	// Payload bytes ahead of the votes: version, id, flags and vote count
	constexpr static std::size_t base_size = sizeof (nano::messages::vote_message_version) + sizeof (id_t) + sizeof (uint8_t) + sizeof (uint8_t);

public: // Payload
	nano::messages::vote_message_version version{ nano::messages::vote_message_version::v1 }; // Layout version of the payload, its first byte
	id_t id{ 0 };
	uint8_t flags{ 0 };
	std::vector<std::shared_ptr<nano::vote>> votes;

public: // Logging
	void operator() (nano::object_stream &) const override;
};
}
