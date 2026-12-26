#pragma once

#include <nano/lib/duplicate_filter.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/messages/fwd.hpp>
#include <nano/messages/message.hpp>
#include <nano/secure/vote.hpp>

#include <deque>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nano::messages
{
/*
 * Request for votes on a set of blocks, answered with confirm_ack messages.
 *
 * Payload:
 * [N x 64]  requested blocks, each [32] block hash then [32] root; at least one, and an all-zero pair is refused
 *
 * Header extensions:
 * [0xf000]  count of requested blocks, 1 to 15
 * [0x0001]  v2 count: 0xf000 holds the high 4 bits of the count and 0x00f0 the low 4 bits, which reaches 255
 * [0x0f00]  highest vote version the requester reads, at least 1; older nodes write the block type not_a_block (1) here, which reads as version 1, and ignore it when they reply
 * [0x0008]  include non-final votes, otherwise only final votes are wanted; nodes that predate the flag ignore it and answer with final votes only
 * [0x0002]  reserved
 */
class confirm_req final : public message
{
public:
	// Most (hash, root) pairs a request carries, the header counts them in a single byte
	constexpr static std::size_t max_hashes = 255;

	// Header flag set when any vote is wanted, otherwise only final votes are
	static uint8_t constexpr include_non_final_flag = 3; // 0x0008

public:
	confirm_req (nano::stream_reader &, message_header const &); // @throws nano::deserialization_error
	confirm_req (nano::network_constants const & constants, std::vector<std::pair<nano::block_hash, nano::root>> const &, nano::vote_finality = nano::vote_finality::final);
	confirm_req (nano::network_constants const & constants, nano::block_hash const &, nano::root const &);

	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
	void visit (message_visitor &) const override;
	bool operator== (confirm_req const &) const;
	std::string roots_string () const;

	// Which votes are wanted, read from the header flags
	nano::vote_finality finality () const;

	static std::size_t size (message_header const &);

	// Split pairs into the requests they fit, keeping their order
	static std::deque<std::vector<std::pair<nano::block_hash, nano::root>>> batch_hashes (std::deque<std::pair<nano::block_hash, nano::root>> const &);

private:
	static uint8_t hash_count (message_header const &);

public: // Payload
	std::vector<std::pair<nano::block_hash, nano::root>> roots_hashes;

public: // Logging
	void operator() (nano::object_stream &) const override;
};

/*
 * A vote, flooded to peers or sent in answer to a confirm_req.
 *
 * Payload:
 * [...]     vote body, see nano::vote, whose hash count and version the header holds
 *
 * Header extensions:
 * [0xf000]  count of hashes in the vote, up to 15
 * [0x0001]  v2 count: 0xf000 holds the high 4 bits of the count and 0x00f0 the low 4 bits, which reaches 255
 * [0x0f00]  vote version, which decides the length of the body; a version this node cannot read is refused with the header; older nodes write the block type not_a_block (1) here, which reads as version 1, and RsNano writes 0, which reads as version 1 as well
 * [0x0004]  rebroadcasted: passed on by a peer, not sent by the node of the representative that signed the vote
 * [0x0002]  reserved
 */
class confirm_ack final : public message
{
public:
	confirm_ack (nano::stream_reader &, message_header const &, nano::filter_digest const & digest = 0, nano::vote_uniquer * = nullptr); // @throws nano::deserialization_error
	confirm_ack (nano::network_constants const & constants, std::shared_ptr<nano::vote> const &, bool rebroadcasted = false);

	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &, nano::vote_uniquer * = nullptr); // @throws nano::deserialization_error
	void visit (message_visitor &) const override;
	bool operator== (confirm_ack const &) const;

	static std::size_t size (message_header const &);

	static uint8_t constexpr rebroadcasted_flag = 2; // 0x0004
	bool is_rebroadcasted () const;

private:
	static uint8_t hash_count (message_header const &);

public: // Payload
	std::shared_ptr<nano::vote> vote;

	// Messages deserialized from network should have their digest set
	nano::filter_digest digest{ 0 };

public: // Logging
	void operator() (nano::object_stream &) const override;
};
}
