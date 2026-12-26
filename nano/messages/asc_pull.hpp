#pragma once

#include <nano/lib/numbers.hpp>
#include <nano/messages/message.hpp>
#include <nano/secure/common.hpp>

#include <cstdint>
#include <deque>
#include <memory>
#include <utility>
#include <variant>

namespace nano::messages
{
// Type of requested asc pull data
enum class asc_pull_type : uint8_t
{
	invalid = 0x0,
	blocks = 0x1,
	account_info = 0x2,
	frontiers = 0x3,
	blocks_random = 0x4,
	topo_index = 0x5,
};

/*
 * Ascending bootstrap request for one kind of data, answered by an asc_pull_ack with the same id.
 *
 * Payload:
 * [1]       type, see asc_pull_type: it picks the body, and an unknown type is refused
 * [8]       id, big endian
 * [...]     body of the type:
 *           blocks         [32] start block hash or account, [1] count, 1 to 128, [1] start type: 0 account, 1 block
 *           account_info   [32] target block hash or account, nonzero, [1] target type: 0 account, 1 block
 *           frontiers      [32] start account, [2] count, big endian, 1 to 1000
 *           blocks_random  [N x 32] block hashes, then a zero hash; at least one, and at most 128 are kept
 *           topo_index     [8] start height, big endian, [32] start block hash, [2] count, big endian, 1 to 1637
 *
 * Header extensions:
 * [0xffff]  length of the payload after type and id
 *
 * Bytes past the body are ignored, which leaves room for fields added by newer versions
 */
class asc_pull_req final : public message
{
public:
	using id_t = uint64_t;

	explicit asc_pull_req (nano::network_constants const &);
	asc_pull_req (nano::stream_reader &, message_header const &); // @throws nano::deserialization_error

	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
	void visit (message_visitor &) const override;

	static std::size_t size (message_header const &);
	std::size_t payload_size () const override;

	void serialize_payload (nano::stream_writer &) const;
	void deserialize_payload (nano::stream_reader &); // @throws nano::deserialization_error

private: // Debug
	// Asserts that payload type is consistent with actual payload
	bool verify_consistency () const;

public: // Payload definitions
	enum class hash_type : uint8_t
	{
		account = 0,
		block = 1,
	};

	struct blocks_payload
	{
		void serialize (nano::stream_writer &) const;
		void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
		std::size_t serialized_size () const;

	public: // Payload
		nano::hash_or_account start{ 0 };
		uint8_t count{ 0 };
		hash_type start_type{};

	public: // Logging
		void operator() (nano::object_stream &) const;
	};

	struct account_info_payload
	{
		void serialize (nano::stream_writer &) const;
		void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
		std::size_t serialized_size () const;

	public: // Payload
		nano::hash_or_account target{ 0 };
		hash_type target_type{};

	public: // Logging
		void operator() (nano::object_stream &) const;
	};

	struct frontiers_payload
	{
		void serialize (nano::stream_writer &) const;
		void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
		std::size_t serialized_size () const;

	public: // Payload
		nano::account start{ 0 };
		uint16_t count{ 0 };

	public: // Logging
		void operator() (nano::object_stream &) const;
	};

	struct blocks_random_payload
	{
		constexpr static std::size_t max_hashes = 128;

		void serialize (nano::stream_writer &) const;
		void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
		std::size_t serialized_size () const;

	public: // Payload
		std::deque<nano::block_hash> hashes;

	public: // Logging
		void operator() (nano::object_stream &) const;
	};

	struct topo_index_payload
	{
		void serialize (nano::stream_writer &) const;
		void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
		std::size_t serialized_size () const;

	public: // Payload
		nano::topo_key start{};
		uint16_t count{ 0 };

	public: // Logging
		void operator() (nano::object_stream &) const;
	};

	using payload_variant = std::variant<empty_payload, blocks_payload, account_info_payload, frontiers_payload, blocks_random_payload, topo_index_payload>;

public: // Payload
	asc_pull_type type{ asc_pull_type::invalid };
	id_t id{ 0 };

	// Payload depends on `asc_pull_type`
	payload_variant payload;

public:
	// Size of message without payload
	constexpr static std::size_t partial_size = sizeof (type) + sizeof (id);

public: // Logging
	void operator() (nano::object_stream &) const override;
};

/*
 * Ascending bootstrap response carrying what the asc_pull_req with the same id asked for.
 *
 * Payload:
 * [1]       type of the request; an unknown type is refused
 * [8]       id of the request, big endian
 * [...]     body of the type:
 *           blocks, blocks_random  [N x ...] blocks, each [1] block type then the block, then [1] not_a_block; an unknown block type or a block cut short is refused, at most 128 are kept
 *           account_info           [32] account, [32] open block hash, [32] head block hash, [8] block count, big endian, [32] confirmed frontier hash, [8] confirmed height, big endian
 *           frontiers              [N x 64] accounts, each followed by its head block hash, then 64 zero bytes; a zero account or hash ends the list, at most 1000 are kept
 *           topo_index             [N x 40] entries, each [8] height, big endian, then [32] block hash, then 40 zero bytes; at most 1637 are kept
 *
 * Header extensions:
 * [0xffff]  length of the payload after type and id
 *
 * Bytes past the body are ignored, which leaves room for fields added by newer versions
 */
class asc_pull_ack final : public message
{
public:
	using id_t = asc_pull_req::id_t;

	explicit asc_pull_ack (nano::network_constants const &);
	asc_pull_ack (nano::stream_reader &, message_header const &); // @throws nano::deserialization_error

	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
	void visit (message_visitor &) const override;

	static std::size_t size (message_header const &);
	std::size_t payload_size () const override;

	void serialize_payload (nano::stream_writer &) const;
	void deserialize_payload (nano::stream_reader &); // @throws nano::deserialization_error

private: // Debug
	// Asserts that payload type is consistent with actual payload
	bool verify_consistency () const;

public: // Payload definitions
	struct blocks_payload
	{
		/*
		 * Header allows for 16 bit extensions;
		 * 65536 bytes / 500 bytes (block size with some future margin) ~ 131
		 */
		constexpr static std::size_t max_blocks = 128;

		void serialize (nano::stream_writer &) const;
		void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
		std::size_t serialized_size () const;

	public: // Payload
		std::deque<std::shared_ptr<nano::block>> blocks;

	public: // Logging
		void operator() (nano::object_stream &) const;
	};

	struct account_info_payload
	{
		void serialize (nano::stream_writer &) const;
		void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
		std::size_t serialized_size () const;

	public: // Payload
		nano::account account{ 0 };
		nano::block_hash account_open{ 0 };
		nano::block_hash account_head{ 0 };
		uint64_t account_block_count{ 0 };
		nano::block_hash account_conf_frontier{ 0 };
		uint64_t account_conf_height{ 0 };

	public: // Logging
		void operator() (nano::object_stream &) const;
	};

	struct frontiers_payload
	{
		/*
		 * Header allows for 16 bit extensions;
		 * 65536 bytes / 64 bytes (account + frontier) ~ 1024,
		 * but we need some space for null frontier terminator
		 */
		constexpr static std::size_t max_frontiers = 1000;

		using frontier = std::pair<nano::account, nano::block_hash>;

		void serialize (nano::stream_writer &) const;
		void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
		std::size_t serialized_size () const;

		static void serialize_frontier (nano::stream_writer &, frontier const &);
		static frontier deserialize_frontier (nano::stream_reader &); // @throws nano::deserialization_error

	public: // Payload
		std::deque<frontier> frontiers;

	public: // Logging
		void operator() (nano::object_stream &) const;
	};

	struct topo_index_payload
	{
		/*
		 * Payload length is a 16-bit header field (<= 65535 bytes).
		 * At 40 bytes/entry (topo_height + hash) plus a 40-byte terminator: (65535 - 40) / 40 = 1637 max
		 */
		constexpr static std::size_t max_entries = 1637;

		void serialize (nano::stream_writer &) const;
		void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
		std::size_t serialized_size () const;

	public: // Payload
		std::deque<nano::topo_key> entries;

	public: // Logging
		void operator() (nano::object_stream &) const;
	};

	// Note: blocks_random response reuses blocks_payload

	using payload_variant = std::variant<empty_payload, blocks_payload, account_info_payload, frontiers_payload, topo_index_payload>;

public: // Payload
	asc_pull_type type{ asc_pull_type::invalid };
	id_t id{ 0 };

	// Payload depends on `asc_pull_type`
	payload_variant payload;

public:
	// Size of message without payload
	constexpr static std::size_t partial_size = sizeof (type) + sizeof (id);

public: // Logging
	void operator() (nano::object_stream &) const override;
};
}
