#pragma once

#include <nano/lib/duplicate_filter.hpp>
#include <nano/messages/fwd.hpp>
#include <nano/messages/message.hpp>

#include <memory>

namespace nano::messages
{
/*
 * A block flooded to peers.
 *
 * Payload:
 * [...]     block, with no type in front since the header holds it
 *
 * Header extensions:
 * [0x0f00]  block type, which also gives the payload length; a type that names no block is refused
 * [0x0004]  originator: the block was submitted to the sending node, not passed on from a peer
 */
class publish final : public message
{
public:
	publish (nano::stream_reader &, message_header const &, nano::filter_digest const & digest = 0, nano::block_uniquer * = nullptr); // @throws nano::deserialization_error
	publish (nano::network_constants const & constants, std::shared_ptr<nano::block> const &, bool is_originator = false);

	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &, nano::block_uniquer * = nullptr); // @throws nano::deserialization_error
	void visit (message_visitor &) const override;
	bool operator== (publish const &) const;

	static uint8_t constexpr originator_flag = 2; // 0x0004
	bool is_originator () const;

public: // Payload
	std::shared_ptr<nano::block> block;

	// Messages deserialized from network should have their digest set
	nano::filter_digest digest{ 0 };

public: // Logging
	void operator() (nano::object_stream &) const override;
};
}
