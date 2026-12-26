#pragma once

#include <nano/lib/keypair.hpp>
#include <nano/lib/node_capabilities.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/messages/message.hpp>

#include <optional>
#include <variant>
#include <vector>

namespace nano::messages
{
enum class handshake_version
{
	v1,
	v2,
	v3,
};

/*
 * Handshake in which each side proves it holds the key of the node id it claims, by signing a random cookie from the other side.
 *
 * Payload:
 * [32]      cookie for the receiver to sign, present in a query
 * [...]     answer to the receiver's query, present in a response:
 *           [32] node id
 *           [32] random salt, from v2
 *           [32] genesis block hash, from v2
 *           [8]  capabilities, big endian, see nano::node_capabilities; from v3
 *           [8]  reserved, zero; from v3
 *           [64] signature by the node id over the receiver's cookie followed by salt, genesis, capabilities and reserved as present
 *
 * Header extensions:
 * [0x0001]  query: the cookie is present
 * [0x0002]  response: the answer is present
 * [0x0004]  v2: a query takes v2 answers, an answer is v2
 * [0x0008]  v3: a query takes v3 answers, an answer is v3; takes precedence over v2
 *
 * In a message with both a query and an answer, the version flags describe the answer
 * An answer with neither version flag is v1, which this node neither sends nor accepts
 */
class node_id_handshake final : public message
{
public: // Payload definitions
	class query_payload
	{
	public:
		void serialize (nano::stream_writer &) const;
		void deserialize (nano::stream_reader &); // @throws nano::deserialization_error

		static std::size_t constexpr size = sizeof (nano::uint256_union);

	public:
		nano::uint256_union cookie;

	public: // Logging
		void operator() (nano::object_stream &) const;
	};

	class response_payload
	{
	public:
		void serialize (nano::stream_writer &) const;
		void deserialize (nano::stream_reader &, message_header const &); // @throws nano::deserialization_error

		void sign (nano::uint256_union const & cookie, nano::keypair const &);
		bool validate (nano::uint256_union const & cookie) const;

	private:
		std::vector<uint8_t> data_to_sign (nano::uint256_union const & cookie) const;

	public:
		struct v2_payload
		{
			nano::uint256_union salt;
			nano::block_hash genesis;
		};

		struct v3_payload
		{
			nano::uint256_union salt;
			nano::block_hash genesis;
			nano::node_capabilities_flags flags;
			uint64_t reserved{ 0 }; // Reserved for future use
		};

	public:
		nano::account node_id;
		nano::signature signature;
		std::variant<std::monostate, v2_payload, v3_payload> ext;

	public: // Accessors
		std::optional<nano::block_hash> genesis () const;
		nano::node_capabilities_flags flags () const;

	public:
		static std::size_t constexpr size_v1 = sizeof (nano::account) + sizeof (nano::signature);
		static std::size_t constexpr size_v2 = sizeof (nano::account) + sizeof (nano::signature) + sizeof (v2_payload);
		static std::size_t constexpr size_v3 = sizeof (nano::account) + sizeof (nano::signature) + sizeof (v3_payload);
		static std::size_t size (message_header const &);

	public: // Logging
		void operator() (nano::object_stream &) const;
	};

public:
	explicit node_id_handshake (nano::network_constants const &, std::optional<query_payload> query = std::nullopt, std::optional<response_payload> response = std::nullopt);
	node_id_handshake (nano::stream_reader &, message_header const &); // @throws nano::deserialization_error

	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error

	void visit (message_visitor &) const override;
	std::size_t size () const;
	static std::size_t size (message_header const &);

public: // Header
	static uint8_t constexpr query_flag = 0;
	static uint8_t constexpr response_flag = 1;
	static uint8_t constexpr v2_flag = 2;
	static uint8_t constexpr v3_flag = 3;

	static bool is_query (message_header const &);
	static bool is_response (message_header const &);
	static handshake_version version (message_header const &);
	handshake_version version () const;

public: // Payload
	std::optional<query_payload> query;
	std::optional<response_payload> response;

public: // Logging
	void operator() (nano::object_stream &) const override;
};
}
