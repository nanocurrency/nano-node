#pragma once

#include <nano/lib/numbers.hpp>
#include <nano/messages/message.hpp>

#include <cstdint>

namespace nano::messages
{
/*
 * Legacy bootstrap request for blocks of one account chain, which this node does not serve.
 *
 * Payload:
 * [32]      start: a block hash, or an account for its whole chain
 * [32]      end: block hash to stop at, zero for none
 * [8]       with the count flag only: [1] zero, [4] most blocks to send, little endian, [3] zero; a nonzero first byte is refused
 *
 * Header extensions:
 * [0x0001]  count: the 8 bytes with a nonzero count follow; without the flag there is no limit
 * [0x0002]  ascending: blocks go up the chain towards the head rather than down towards the open block
 */
class bulk_pull final : public message
{
public:
	using count_t = uint32_t;
	explicit bulk_pull (nano::network_constants const & constants);
	bulk_pull (nano::stream_reader &, message_header const &); // @throws nano::deserialization_error
	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
	void visit (message_visitor &) const override;
	nano::hash_or_account start{ 0 };
	nano::block_hash end{ 0 };
	count_t count{ 0 };
	bool is_count_present () const;
	void set_count_present (bool);
	static std::size_t constexpr count_present_flag = message_header::bulk_pull_count_present_flag;
	static std::size_t constexpr extended_parameters_size = 8;
	static std::size_t constexpr size = sizeof (start) + sizeof (end);

public: // Logging
	void operator() (nano::object_stream &) const override;
};
}
