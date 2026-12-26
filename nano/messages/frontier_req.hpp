#pragma once

#include <nano/lib/numbers.hpp>
#include <nano/messages/message.hpp>

#include <cstdint>

namespace nano::messages
{
/*
 * Legacy bootstrap request for account frontiers, which this node does not serve.
 *
 * Payload:
 * [32]      start account, frontiers are listed from it upwards
 * [4]       age, little endian: only accounts changed within this many seconds, all ones for any age
 * [4]       count, little endian: most frontiers to send
 *
 * Header extensions:
 * [0x0002]  confirmed only: confirmed frontiers are listed rather than heads, regardless of age
 */
class frontier_req final : public message
{
public:
	explicit frontier_req (nano::network_constants const & constants);
	frontier_req (nano::stream_reader &, message_header const &); // @throws nano::deserialization_error
	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
	void visit (message_visitor &) const override;
	bool operator== (frontier_req const &) const;
	nano::account start;
	uint32_t age;
	uint32_t count;
	static std::size_t constexpr size = sizeof (start) + sizeof (age) + sizeof (count);

public: // Logging
	void operator() (nano::object_stream &) const override;
};
}
