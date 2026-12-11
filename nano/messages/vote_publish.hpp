#pragma once

#include <nano/lib/duplicate_filter.hpp>
#include <nano/messages/fwd.hpp>
#include <nano/messages/message.hpp>
#include <nano/secure/vote.hpp>

#include <memory>
#include <optional>
#include <span>

namespace nano::messages
{
/*
 * A vote flooded to peers, sent by the node of the representative that signed it or rebroadcast by a peer.
 *
 * Binary Format:
 * [message_header] Common message header
 * [1 byte] Version of the payload, 1; a node skips a newer version it does not read, and 0 is malformed
 * [1 byte] Flags
 * - [0x01] Rebroadcasted by a peer, not sent by the node of the representative that signed the vote
 * [variable] Vote, framed as [1 byte] hash count, [1 byte] vote version, then the vote body, see nano::vote
 *
 * Header extensions:
 * - [0xffff] Payload length in bytes
 *
 * Bytes past the fields above are ignored, which leaves room for fields added by newer versions
 */
class vote_publish final : public message
{
public:
	// Wire flag set on a vote a peer passes on, otherwise the node of the representative that signed it sent it
	static uint8_t constexpr flag_rebroadcasted = 1 << 0;

public:
	// A vote sent by the node of the representative that signed it
	vote_publish (nano::network_constants const &, std::shared_ptr<nano::vote> const &);
	vote_publish (bool & error, nano::stream &, message_header const &, nano::filter_digest const & digest = 0, nano::vote_uniquer * = nullptr);

	// A vote a peer passes on
	static vote_publish rebroadcast (nano::network_constants const &, std::shared_ptr<nano::vote> const &);

	// Whether a peer passed the vote on, read from the flags
	bool rebroadcasted () const;

	// Body of the vote in a payload, which copies of one vote share whatever their flags or trailing bytes; none if the payload is cut short or names a version this node cannot read
	static std::optional<nano::vote_body_view> vote_body (std::span<uint8_t const> payload);

	void serialize (nano::stream &) const override;
	bool deserialize (nano::stream &, nano::vote_uniquer * = nullptr);
	void visit (message_visitor &) const override;

	static std::size_t size (message_header const &);
	std::size_t payload_size () const override;

public: // Payload
	nano::messages::vote_message_version version{ nano::messages::vote_message_version::v1 }; // Layout version of the payload, its first byte
	uint8_t flags{ 0 };
	std::shared_ptr<nano::vote> vote;

	// Messages deserialized from network should have their digest set
	nano::filter_digest digest{ 0 };

public: // Logging
	void operator() (nano::object_stream &) const override;
};
}
