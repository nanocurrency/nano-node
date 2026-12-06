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
 * Binary Format:
 * [message_header] Common message header
 * [N x (32 bytes (block hash) + 32 bytes (root))] Pairs of (block_hash, root)
 * - The count is determined by the header's count bits.
 *
 * Header extensions:
 * - [0xf000] Count (for V1 protocol)
 * - [0x0f00] Highest vote version the requester reads, at least 1
 *   - Older nodes write the block type `not_a_block = 0x1` here, which reads as version 1, and ignore it when they reply
 * - [0xf000 (high), 0x00f0 (low)] Count V2 (for V2 protocol)
 * - [0x0001] Confirm V2 flag
 * - [0x0002] Reserved for V3+ versioning
 * - [0x0008] Include non-final votes, otherwise only final votes are wanted
 *   - Nodes that predate the flag ignore it and answer with final votes only
 */
class confirm_req final : public message
{
public:
	// Most (hash, root) pairs a request carries, the header counts them in a single byte
	constexpr static std::size_t max_hashes = 255;

	// Header flag set when any vote is wanted, otherwise only final votes are
	static uint8_t constexpr include_non_final_flag = 3; // 0x0008

public:
	confirm_req (bool & error, nano::stream &, message_header const &);
	confirm_req (nano::network_constants const & constants, std::vector<std::pair<nano::block_hash, nano::root>> const &, nano::vote_finality = nano::vote_finality::final);
	confirm_req (nano::network_constants const & constants, nano::block_hash const &, nano::root const &);

	void serialize (nano::stream &) const override;
	bool deserialize (nano::stream &);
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
 * Binary Format:
 * [message_header] Common message header
 * [variable] Vote body, see nano::vote
 * - Its hash count is determined by the header's count bits.
 *
 * Header extensions:
 * - [0xf000] Count (for V1 protocol)
 * - [0x0f00] Version of the vote, which decides the length of its body; a version this node cannot read is refused with the header
 *   - Older nodes write the block type `not_a_block = 0x1` here, which reads as version 1
 * - [0xf000 (high), 0x00f0 (low)] Count V2 masks (for V2 protocol)
 * - [0x0001] Confirm V2 flag
 * - [0x0002] Reserved for V3+ versioning
 * - [0x0004] Rebroadcasted flag
 */
class confirm_ack final : public message
{
public:
	confirm_ack (bool & error, nano::stream &, message_header const &, nano::filter_digest const & digest = 0, nano::vote_uniquer * = nullptr);
	confirm_ack (nano::network_constants const & constants, std::shared_ptr<nano::vote> const &, bool rebroadcasted = false);

	void serialize (nano::stream &) const override;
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
