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
 * Payload:
 * [1]       payload version, 1; a node skips a newer version it does not read, and 0 is malformed
 * [8]       id, big endian
 * [1]       flags: 0x01 include non-final votes (voting nodes), otherwise only final votes are served
 * [1]       highest vote version the requester reads, at least 1; the relay serves no newer votes
 * [1]       count of requested blocks, 1 to 255
 * [N x 65]  requested blocks, each [32] block hash, [32] root, then [1] 1 when the root is an account, 0 when it is the previous block's hash
 * [1]       count of requested representatives
 * [M x 32]  representatives whose votes are wanted, votes from other representatives are not served; none means votes from any representative are wanted
 *
 * Header extensions:
 * [0xffff]  payload length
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
	vote_relay_req (nano::stream_reader &, message_header const &); // @throws nano::deserialization_error

	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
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
 * Payload:
 * [1]       payload version, 1; a node skips a newer version it does not read, and 0 is malformed
 * [8]       id of the request, big endian
 * [1]       flags: 0x01 the relay refused the request, no votes follow; 0x02 last ack of the request, no more votes follow
 * [1]       count of votes, at most 64; an ack without votes ends its request as well
 * [N x ...] votes, each framed as [1] hash count, [1] vote version, then the body, see nano::vote
 *
 * Header extensions:
 * [0xffff]  payload length
 *
 * Bytes past the fields above are ignored, which leaves room for fields added by newer versions
 */
class vote_relay_ack final : public message
{
public:
	using id_t = vote_relay_req::id_t;

	explicit vote_relay_ack (nano::network_constants const &);
	vote_relay_ack (nano::network_constants const &, id_t, std::vector<std::shared_ptr<nano::vote>> const &);
	vote_relay_ack (nano::stream_reader &, message_header const &, nano::vote_uniquer * = nullptr); // @throws nano::deserialization_error

	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &, nano::vote_uniquer * = nullptr); // @throws nano::deserialization_error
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
