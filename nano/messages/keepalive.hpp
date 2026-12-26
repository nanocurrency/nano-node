#pragma once

#include <nano/lib/network_types.hpp>
#include <nano/messages/message.hpp>

#include <array>

namespace nano::messages
{
/*
 * Peers the sender knows, exchanged periodically so nodes find each other.
 *
 * Payload:
 * [8 x 18]  peers, all zero in an unused slot:
 *           [16] IPv6 address, an IPv4 address as v4-mapped
 *           [2]  port, little endian
 *
 * A first slot with an unspecified address and a nonzero port tells the receiver which port the sender listens on
 */
class keepalive final : public message
{
public:
	explicit keepalive (nano::network_constants const & constants);
	keepalive (nano::stream_reader &, message_header const &); // @throws nano::deserialization_error
	void visit (message_visitor &) const override;
	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
	bool operator== (keepalive const &) const;
	std::array<nano::endpoint, 8> peers;
	static std::size_t constexpr size = 8 * (16 + 2);

public: // Logging
	void operator() (nano::object_stream &) const override;
};
}
