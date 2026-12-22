#pragma once

#include <nano/lib/common.hpp>
#include <nano/lib/error.hpp>
#include <nano/lib/fwd.hpp>
#include <nano/lib/keypair.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/messages/message.hpp>

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace nano::messages
{
enum class telemetry_maker : uint8_t
{
	nf_node = 0,
	nf_pruned_node = 1,
	nf_peering_node = 2,
	rs_nano = 3
};

enum class telemetry_database_backend : uint8_t
{
	unknown = 0,
	lmdb = 1,
	rocksdb = 2
};

enum class telemetry_bootstrap_status : uint8_t
{
	unknown = 0,
	syncing = 1,
	synced = 2
};

// Tracks which set of fields are present in a telemetry payload
enum class telemetry_data_version : uint8_t
{
	v1 = 1,
	v2 = 2,
};

std::string to_string (telemetry_maker);
std::string to_string (telemetry_database_backend);
std::string to_string (telemetry_bootstrap_status);

telemetry_maker telemetry_maker_from_string (std::string const &);
telemetry_database_backend telemetry_database_backend_from_string (std::string const &);
telemetry_bootstrap_status telemetry_bootstrap_status_from_string (std::string const &);

telemetry_database_backend to_telemetry_database_backend (nano::database_backend);

class telemetry_data
{
public: // Payload
	nano::signature signature{ 0 };
	nano::account node_id{};
	uint64_t block_count{ 0 };
	uint64_t cemented_count{ 0 };
	uint64_t unchecked_count{ 0 };
	uint64_t account_count{ 0 };
	uint64_t bandwidth_cap{ 0 };
	uint64_t uptime{ 0 };
	uint32_t peer_count{ 0 };
	uint8_t protocol_version{ 0 };
	nano::block_hash genesis_block{ 0 };
	uint8_t major_version{ 0 };
	uint8_t minor_version{ 0 };
	uint8_t patch_version{ 0 };
	uint8_t pre_release_version{ 0 };
	telemetry_maker maker{ telemetry_maker::nf_node };
	std::chrono::system_clock::time_point timestamp;
	uint64_t active_difficulty{ 0 };
	telemetry_database_backend database_backend{ telemetry_database_backend::unknown };
	uint32_t confirmation_latency_ms_p50{ 0 };
	uint32_t confirmation_latency_ms_p90{ 0 };
	uint32_t confirmation_latency_ms_p99{ 0 };
	telemetry_bootstrap_status bootstrap_status{ telemetry_bootstrap_status::unknown };
	std::vector<uint8_t> unknown_data;

public:
	telemetry_data_version version{ telemetry_data_version::v2 };

public:
	void serialize (nano::stream_writer &) const;
	void deserialize (nano::stream_reader &, uint16_t); // @throws nano::deserialization_error
	nano::error serialize_json (nano::jsonconfig &, bool) const;
	nano::error deserialize_json (nano::jsonconfig &, bool);
	void sign (nano::keypair const &);
	bool validate_signature () const;
	bool operator== (telemetry_data const &) const;
	bool operator!= (telemetry_data const &) const;
	uint16_t serialized_size () const;

public:
	// Size does not include unknown_data
	static auto constexpr size_v1 = sizeof (signature) + sizeof (node_id) + sizeof (block_count) + sizeof (cemented_count) + sizeof (unchecked_count) + sizeof (account_count) + sizeof (bandwidth_cap) + sizeof (peer_count) + sizeof (protocol_version) + sizeof (uptime) + sizeof (genesis_block) + sizeof (major_version) + sizeof (minor_version) + sizeof (patch_version) + sizeof (pre_release_version) + sizeof (maker) + sizeof (uint64_t) + sizeof (active_difficulty);
	static auto constexpr size_v2 = size_v1 + sizeof (database_backend) + sizeof (confirmation_latency_ms_p50) + sizeof (confirmation_latency_ms_p90) + sizeof (confirmation_latency_ms_p99) + sizeof (bootstrap_status);
	static auto constexpr size = size_v2; // Current version size
	static auto constexpr latest_size = size; // This needs to be updated for each new telemetry version

private:
	static uint16_t size_for_version (telemetry_data_version);
	void serialize_without_signature (nano::stream_writer &) const;

public: // Logging
	void operator() (nano::object_stream &) const;
};

/*
 * Request for a peer's telemetry_ack; this node ignores it, since nodes broadcast their telemetry periodically.
 *
 * No payload
 */
class telemetry_req final : public message
{
public:
	explicit telemetry_req (nano::network_constants const & constants);
	explicit telemetry_req (message_header const &);
	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &);
	void visit (message_visitor &) const override;

public: // Logging
	void operator() (nano::object_stream &) const override;
};

/*
 * A node's signed report about itself, broadcast periodically to peers.
 *
 * Payload:
 * [64]      signature by the node id over all bytes that follow it
 * [32]      node id
 * [8]       block count, big endian
 * [8]       cemented count, big endian
 * [8]       unchecked count, big endian
 * [8]       account count, big endian
 * [8]       bandwidth cap in bytes per second, zero for none, big endian
 * [4]       peer count, big endian
 * [1]       protocol version
 * [8]       uptime in seconds, big endian
 * [32]      genesis block hash
 * [1]       major version
 * [1]       minor version
 * [1]       patch version
 * [1]       pre-release version
 * [1]       maker, see telemetry_maker
 * [8]       timestamp in milliseconds since epoch, big endian
 * [8]       active difficulty: the base work threshold, big endian
 * [1]       database backend, see telemetry_database_backend; from v2
 * [4]       confirmation latency p50 in milliseconds, big endian; from v2
 * [4]       confirmation latency p90 in milliseconds, big endian; from v2
 * [4]       confirmation latency p99 in milliseconds, big endian; from v2
 * [1]       bootstrap status, see telemetry_bootstrap_status; from v2
 * [...]     fields of newer versions, kept as they are and covered by the signature
 *
 * Header extensions:
 * [0x03ff]  payload length, zero for no payload; 202 to 215 bytes is v1, 216 or more v2, anything shorter is refused
 */
class telemetry_ack final : public message
{
public:
	explicit telemetry_ack (nano::network_constants const & constants);
	telemetry_ack (nano::stream_reader &, message_header const &); // @throws nano::deserialization_error
	telemetry_ack (nano::network_constants const & constants, telemetry_data const &);
	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
	void visit (message_visitor &) const override;
	uint16_t size () const;
	bool is_empty_payload () const;
	static uint16_t size (message_header const &);
	telemetry_data data;

public: // Logging
	void operator() (nano::object_stream &) const override;
};
}
