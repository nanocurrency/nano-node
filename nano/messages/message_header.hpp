#pragma once

#include <nano/lib/block_type.hpp>
#include <nano/lib/fwd.hpp>
#include <nano/lib/networks.hpp>
#include <nano/messages/message_type.hpp>
#include <nano/secure/fwd.hpp>

#include <bitset>
#include <cstdint>

namespace nano::messages
{
/*
 * Header in front of every message.
 *
 * [2]       network, big endian, see nano::network_type
 * [1]       highest protocol version the sender speaks
 * [1]       protocol version the sender uses
 * [1]       lowest protocol version the sender accepts
 * [1]       message type
 * [2]       extensions, little endian: flags and small fields whose meaning each message type defines
 *
 * There is no length field: each message type works out its payload length from the header, see payload_length_bytes ()
 */
class message_header final
{
public:
	using extensions_bitset_t = std::bitset<16>;

	message_header (nano::network_constants const &, message_type);
	explicit message_header (nano::stream_reader &); // @throws nano::deserialization_error

	void serialize (nano::stream_writer &) const;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error

public: // Payload
	nano::network_type network;
	uint8_t version_max;
	uint8_t version_using;
	uint8_t version_min;
	message_type type;
	extensions_bitset_t extensions;

public:
	static std::size_t constexpr size = sizeof (nano::network_type) + sizeof (version_max) + sizeof (version_using) + sizeof (version_min) + sizeof (type) + sizeof (/* extensions */ uint16_t);

	bool flag_test (uint8_t flag) const;
	void flag_set (uint8_t flag, bool enable = true);

	nano::block_type block_type () const;
	void block_type_set (nano::block_type);

	uint8_t count_get () const;
	void count_set (uint8_t);
	uint8_t count_v2_get () const;
	void count_v2_set (uint8_t);

	static uint8_t constexpr bulk_pull_count_present_flag = 0;
	static uint8_t constexpr bulk_pull_ascending_flag = 1;
	bool bulk_pull_is_count_present () const;
	bool bulk_pull_ascending () const;

	static uint8_t constexpr frontier_req_only_confirmed = 1;
	bool frontier_req_is_only_confirmed_present () const;

	static uint8_t constexpr confirm_v2_flag = 0;
	bool confirm_is_v2 () const;
	void confirm_set_v2 (bool);

	// Vote version of a confirm_req or confirm_ack, held where older nodes write the block type not_a_block, which reads as version 1; a confirm_ack with zero there reads as version 1 too
	nano::vote_version vote_version () const;
	void vote_version_set (nano::vote_version);

	/** Size of the payload in bytes. For some messages, the payload size is based on header flags. */
	std::size_t payload_length_bytes () const;
	bool is_valid_message_type () const;

	static extensions_bitset_t constexpr block_type_mask{ 0x0f00 };
	static extensions_bitset_t constexpr vote_version_mask{ 0x0f00 };
	static extensions_bitset_t constexpr count_mask{ 0xf000 };
	static extensions_bitset_t constexpr count_v2_mask_left{ 0xf000 };
	static extensions_bitset_t constexpr count_v2_mask_right{ 0x00f0 };
	static extensions_bitset_t constexpr telemetry_size_mask{ 0x3ff };

public: // Logging
	void operator() (nano::object_stream &) const;
};
}
