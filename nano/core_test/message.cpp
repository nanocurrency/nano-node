#include <nano/crypto_lib/random_pool.hpp>
#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/constants.hpp>
#include <nano/lib/enum_util.hpp>
#include <nano/lib/node_capabilities.hpp>
#include <nano/lib/object_stream_adapters.hpp>
#include <nano/lib/stream.hpp>
#include <nano/messages/deserialize_message.hpp>
#include <nano/messages/messages.hpp>
#include <nano/node/endpoint.hpp>
#include <nano/node/network.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/network_params.hpp>
#include <nano/secure/vote.hpp>
#include <nano/test_common/random.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <boost/asio/ip/address_v6.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
std::shared_ptr<nano::block> random_block ()
{
	nano::block_builder builder;
	auto block = builder
				 .send ()
				 .previous (nano::test::random_hash ())
				 .destination (nano::keypair ().pub)
				 .balance (2)
				 .sign (nano::keypair ().prv, 4)
				 .work (5)
				 .build ();
	return block;
}

// Hex of the header a dev network message of the given type starts with; the extensions are given as their two bytes on the wire
std::string header_hex (nano::messages::message_type type, std::string_view extensions)
{
	auto const & network = nano::dev::network_params.network;
	std::array<uint8_t, 4> const fields{ network.protocol_version, network.protocol_version, network.protocol_version_min, static_cast<uint8_t> (type) };
	return "5241" + nano::test::to_hex (fields) + std::string{ extensions };
}

// Hex of the bytes that a complete message, given as hex, serializes back to once parsed; the status name if it does not parse
std::string reserialized_hex (std::string const & hex, nano::network_constants const & network = nano::dev::network_params.network)
{
	auto const bytes = nano::test::from_hex (hex);
	auto const [message, status] = nano::try_deserialize_message (bytes, network);
	if (status != nano::deserialize_message_status::success)
	{
		return std::string{ nano::to_string (status) };
	}
	return nano::test::to_hex (*message->to_bytes ());
}

// A signature of fixed bytes; signing would draw a new one each time
nano::signature fixed_signature ()
{
	return nano::signature{ nano::uint256_union{ std::string (64, 'B') }, nano::uint256_union{ std::string (64, 'C') } };
}

// Hex of fixed_signature
std::string fixed_signature_hex ()
{
	return std::string (64, 'B') + std::string (64, 'C');
}

// A vote over the given hashes and their roots in the given version, with a fixed account, packed timestamp and signature
std::shared_ptr<nano::vote> fixed_vote (std::vector<nano::qualified_hash> const & hashes, nano::vote_version version)
{
	auto vote = std::make_shared<nano::vote> (nano::account{ std::string (64, 'A') }, nano::raw_key{ 0 }, /* timestamp */ 0x0102'0304'0506'0700, /* duration */ 8, hashes, version);
	vote->signature = fixed_signature ();
	return vote;
}

// A version 1 vote over the given hashes with a fixed account, packed timestamp and signature
std::shared_ptr<nano::vote> fixed_vote (std::vector<nano::block_hash> const & hashes)
{
	return fixed_vote (nano::test::unrooted (hashes), nano::vote_version::v1);
}

// Hex of the body fixed_vote serializes to: account, signature, the packed timestamp in little endian, then the hashes
std::string fixed_vote_body_hex (std::string const & hashes_hex)
{
	return std::string (64, 'A') + fixed_signature_hex () + "0807060504030201" + hashes_hex;
}

// A send block of fixed fields
std::shared_ptr<nano::send_block> fixed_send_block ()
{
	nano::block_builder builder;
	auto block = builder
				 .send ()
				 .previous_hex (std::string (64, '1'))
				 .destination_hex (std::string (64, 'A'))
				 .balance_hex ("00000000000000000102030405060708")
				 .sign_zero ()
				 .work (0x1112'1314'1516'1718)
				 .build ();
	block->signature = fixed_signature ();
	return block;
}

// Hex of fixed_send_block: previous, destination, balance, signature, then the work in little endian
std::string fixed_send_block_hex ()
{
	return std::string (64, '1') + std::string (64, 'A') + "00000000000000000102030405060708" + fixed_signature_hex () + "1817161514131211";
}

// A state block of fixed fields
std::shared_ptr<nano::state_block> fixed_state_block ()
{
	nano::block_builder builder;
	auto block = builder
				 .state ()
				 .account_hex (std::string (64, 'A'))
				 .previous_hex (std::string (64, '1'))
				 .representative_hex (std::string (64, 'D'))
				 .balance_hex ("00000000000000000102030405060708")
				 .link_hex (std::string (64, '2'))
				 .sign_zero ()
				 .work (0x1112'1314'1516'1718)
				 .build ();
	block->signature = fixed_signature ();
	return block;
}

// Hex of fixed_state_block: account, previous, representative, balance, link, signature, then the work in big endian
std::string fixed_state_block_hex ()
{
	return std::string (64, 'A') + std::string (64, '1') + std::string (64, 'D') + "00000000000000000102030405060708" + std::string (64, '2') + fixed_signature_hex () + "1112131415161718";
}

// The two shapes a requested block's qualified root takes: the previous block's hash, and an account for a first block
std::vector<nano::qualified_hash> fixed_qualified_hashes ()
{
	nano::root const previous{ nano::uint256_union{ std::string (64, '2') } };
	nano::root const account{ nano::uint256_union{ std::string (64, '4') } };
	return {
		{ nano::block_hash{ std::string (64, '1') }, nano::qualified_root{ previous, previous.as_block_hash () } },
		{ nano::block_hash{ std::string (64, '3') }, nano::qualified_root{ account, nano::block_hash{ 0 } } },
	};
}

// Hex of fixed_qualified_hashes: each a hash, a root, and a flag byte that is 1 when the root is an account
std::string fixed_qualified_hashes_hex ()
{
	return std::string (64, '1') + std::string (64, '2') + "00" + std::string (64, '3') + std::string (64, '4') + "01";
}
}

TEST (message, header_version)
{
	// Simplest message type
	nano::messages::keepalive original{ nano::dev::network_params.network };

	// Serialize the original keepalive message
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}

	// Deserialize the byte stream back to a message header
	nano::stream_reader stream{ bytes };
	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);

	// Check header versions
	ASSERT_EQ (nano::dev::network_params.network.protocol_version_min, header.version_min);
	ASSERT_EQ (nano::dev::network_params.network.protocol_version, header.version_using);
	ASSERT_EQ (nano::dev::network_params.network.protocol_version, header.version_max);
	ASSERT_EQ (nano::messages::message_type::keepalive, header.type);
}

TEST (message, keepalive_serialization)
{
	nano::messages::keepalive request1{ nano::dev::network_params.network };
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		request1.serialize (stream);
		bytes = stream.release ();
	}
	auto error (false);
	nano::stream_reader stream{ bytes };
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	nano::messages::keepalive request2 (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (request1, request2);
}

TEST (message, keepalive_deserialize)
{
	nano::messages::keepalive message1{ nano::dev::network_params.network };
	message1.peers[0] = nano::endpoint (boost::asio::ip::address_v6::loopback (), 10000);
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		message1.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };
	auto error (false);
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::keepalive, header.type);
	nano::messages::keepalive message2 (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (message1.peers, message2.peers);
}

TEST (message, publish)
{
	// Create a random block
	auto block = random_block ();
	nano::messages::publish original{ nano::dev::network_params.network, block };
	ASSERT_FALSE (original.is_originator ());

	// Serialize the original publish message
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}

	// Deserialize the byte stream back to a publish message
	nano::stream_reader stream{ bytes };
	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	nano::messages::publish deserialized (error, stream, header);
	ASSERT_FALSE (error);

	// Assert that the original and deserialized messages are equal
	ASSERT_EQ (original, deserialized);
	ASSERT_EQ (*original.block, *deserialized.block);
	ASSERT_EQ (original.is_originator (), deserialized.is_originator ());
}

TEST (message, publish_originator_flag)
{
	// Create a random block
	auto block = random_block ();
	nano::messages::publish original{ nano::dev::network_params.network, block, /* originator */ true };
	ASSERT_TRUE (original.is_originator ());

	// Serialize the original publish message
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}

	// Deserialize the byte stream back to a publish message
	nano::stream_reader stream{ bytes };
	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	nano::messages::publish deserialized (error, stream, header);
	ASSERT_FALSE (error);

	// Assert that the originator flag is set correctly in both the original and deserialized messages
	ASSERT_TRUE (deserialized.is_originator ());
	ASSERT_EQ (original, deserialized);
	ASSERT_EQ (*original.block, *deserialized.block);
}

TEST (message, confirm_header_flags)
{
	nano::messages::message_header header_v2{ nano::dev::network_params.network, nano::messages::message_type::confirm_req };
	header_v2.confirm_set_v2 (true);

	const uint8_t value = 0b0110'1001;

	header_v2.count_v2_set (value); // Max count value

	ASSERT_TRUE (header_v2.confirm_is_v2 ());
	ASSERT_EQ (header_v2.count_v2_get (), value);

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		header_v2.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };

	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::confirm_req, header.type);

	ASSERT_TRUE (header.confirm_is_v2 ());
	ASSERT_EQ (header.count_v2_get (), value);
}

TEST (message, confirm_header_flags_max)
{
	nano::messages::message_header header_v2{ nano::dev::network_params.network, nano::messages::message_type::confirm_req };
	header_v2.confirm_set_v2 (true);
	header_v2.count_v2_set (255); // Max count value

	ASSERT_TRUE (header_v2.confirm_is_v2 ());
	ASSERT_EQ (header_v2.count_v2_get (), 255);

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		header_v2.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };

	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::confirm_req, header.type);

	ASSERT_TRUE (header.confirm_is_v2 ());
	ASSERT_EQ (header.count_v2_get (), 255);
}

TEST (message, confirm_ack_hash_serialization)
{
	std::vector<nano::block_hash> hashes;
	for (auto i (hashes.size ()); i < 15; i++)
	{
		nano::keypair key1;
		nano::block_hash previous;
		nano::random_pool::generate_block (previous.bytes.data (), previous.bytes.size ());
		nano::block_builder builder;
		auto block = builder
					 .state ()
					 .account (key1.pub)
					 .previous (previous)
					 .representative (key1.pub)
					 .balance (2)
					 .link (4)
					 .sign (key1.prv, key1.pub)
					 .work (5)
					 .build ();
		hashes.push_back (block->hash ());
	}
	nano::keypair representative1;
	auto vote = nano::test::make_vote (representative1, { hashes }, 0, 0);
	nano::messages::confirm_ack con1{ nano::dev::network_params.network, vote };
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream1;
		con1.serialize (stream1);
		bytes = stream1.release ();
	}
	nano::stream_reader stream2{ bytes };
	bool error (false);
	nano::messages::message_header header (error, stream2);
	nano::messages::confirm_ack con2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (con1, con2);
	ASSERT_EQ (hashes, nano::test::hashes_of (*con2.vote));
	ASSERT_FALSE (header.confirm_is_v2 ());
	ASSERT_EQ (header.count_get (), hashes.size ());
	ASSERT_FALSE (con2.is_rebroadcasted ());
}

TEST (message, confirm_ack_hash_serialization_v2)
{
	std::vector<nano::block_hash> hashes;
	for (auto i (hashes.size ()); i < 255; i++)
	{
		nano::keypair key1;
		nano::block_hash previous;
		nano::random_pool::generate_block (previous.bytes.data (), previous.bytes.size ());
		nano::block_builder builder;
		auto block = builder
					 .state ()
					 .account (key1.pub)
					 .previous (previous)
					 .representative (key1.pub)
					 .balance (2)
					 .link (4)
					 .sign (key1.prv, key1.pub)
					 .work (5)
					 .build ();
		hashes.push_back (block->hash ());
	}

	nano::keypair representative1;
	auto vote = nano::test::make_vote (representative1, { hashes }, 0, 0);
	nano::messages::confirm_ack con1{ nano::dev::network_params.network, vote };
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream1;
		con1.serialize (stream1);
		bytes = stream1.release ();
	}
	nano::stream_reader stream2{ bytes };
	bool error (false);
	nano::messages::message_header header (error, stream2);
	nano::messages::confirm_ack con2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (con1, con2);
	ASSERT_EQ (hashes, nano::test::hashes_of (*con2.vote));
	ASSERT_TRUE (header.confirm_is_v2 ());
	ASSERT_EQ (header.count_v2_get (), hashes.size ());
	ASSERT_FALSE (con2.is_rebroadcasted ());
}

TEST (message, confirm_ack_rebroadcasted_flag)
{
	nano::keypair representative1;
	auto vote = nano::test::make_vote (representative1, std::vector<nano::block_hash> (), 0, 0);
	nano::messages::confirm_ack con1{ nano::dev::network_params.network, vote, /* rebroadcasted */ true };
	ASSERT_TRUE (con1.is_rebroadcasted ());
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream1;
		con1.serialize (stream1);
		bytes = stream1.release ();
	}
	nano::stream_reader stream2{ bytes };
	bool error (false);
	nano::messages::message_header header (error, stream2);
	nano::messages::confirm_ack con2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (con1, con2);
	ASSERT_TRUE (con2.vote->hashes.empty ());
	ASSERT_TRUE (con2.is_rebroadcasted ());
}

TEST (message, confirm_req_hash_serialization)
{
	nano::keypair key1;
	nano::keypair key2;
	nano::block_builder builder;
	auto block = builder
				 .send ()
				 .previous (1)
				 .destination (key2.pub)
				 .balance (200)
				 .sign (nano::keypair ().prv, 2)
				 .work (3)
				 .build ();
	nano::messages::confirm_req req{ nano::dev::network_params.network, block->hash (), block->root () };
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		req.serialize (stream);
		bytes = stream.release ();
	}
	auto error (false);
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	nano::messages::confirm_req req2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (req, req2);
	ASSERT_EQ (req.roots_hashes, req2.roots_hashes);
	ASSERT_EQ (header.count_get (), req.roots_hashes.size ());
}

TEST (message, confirm_req_hash_batch_serialization)
{
	nano::keypair key;
	nano::keypair representative;
	std::vector<std::pair<nano::block_hash, nano::root>> roots_hashes;
	nano::block_builder builder;
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (representative.pub)
				.balance (2)
				.link (4)
				.sign (key.prv, key.pub)
				.work (5)
				.build ();
	roots_hashes.push_back (std::make_pair (open->hash (), open->root ()));
	for (auto i (roots_hashes.size ()); i < 7; i++)
	{
		nano::keypair key1;
		nano::block_hash previous;
		nano::random_pool::generate_block (previous.bytes.data (), previous.bytes.size ());
		auto block = builder
					 .state ()
					 .account (key1.pub)
					 .previous (previous)
					 .representative (representative.pub)
					 .balance (2)
					 .link (4)
					 .sign (key1.prv, key1.pub)
					 .work (5)
					 .build ();
		roots_hashes.push_back (std::make_pair (block->hash (), block->root ()));
	}
	roots_hashes.push_back (std::make_pair (open->hash (), open->root ()));
	nano::messages::confirm_req req{ nano::dev::network_params.network, roots_hashes };
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		req.serialize (stream);
		bytes = stream.release ();
	}
	auto error (false);
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	nano::messages::confirm_req req2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (req, req2);
	ASSERT_EQ (req.roots_hashes, req2.roots_hashes);
	ASSERT_EQ (req.roots_hashes, roots_hashes);
	ASSERT_EQ (req2.roots_hashes, roots_hashes);
	ASSERT_EQ (header.count_get (), req.roots_hashes.size ());
	ASSERT_FALSE (header.confirm_is_v2 ());
}

TEST (message, confirm_req_hash_batch_serialization_v2)
{
	nano::keypair key;
	nano::keypair representative;
	nano::block_builder builder;
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (representative.pub)
				.balance (2)
				.link (4)
				.sign (key.prv, key.pub)
				.work (5)
				.build ();

	std::vector<std::pair<nano::block_hash, nano::root>> roots_hashes;
	roots_hashes.push_back (std::make_pair (open->hash (), open->root ()));
	for (auto i (roots_hashes.size ()); i < 255; i++)
	{
		nano::keypair key1;
		nano::block_hash previous;
		nano::random_pool::generate_block (previous.bytes.data (), previous.bytes.size ());
		auto block = builder
					 .state ()
					 .account (key1.pub)
					 .previous (previous)
					 .representative (representative.pub)
					 .balance (2)
					 .link (4)
					 .sign (key1.prv, key1.pub)
					 .work (5)
					 .build ();
		roots_hashes.push_back (std::make_pair (block->hash (), block->root ()));
	}

	nano::messages::confirm_req req{ nano::dev::network_params.network, roots_hashes };
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		req.serialize (stream);
		bytes = stream.release ();
	}
	auto error (false);
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	nano::messages::confirm_req req2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (req, req2);
	ASSERT_EQ (req.roots_hashes, req2.roots_hashes);
	ASSERT_EQ (req.roots_hashes, roots_hashes);
	ASSERT_EQ (req2.roots_hashes, roots_hashes);
	ASSERT_EQ (header.count_v2_get (), req.roots_hashes.size ());
	ASSERT_TRUE (header.confirm_is_v2 ());
}

/**
 * Test that a confirm_ack can encode an empty hash set
 */
TEST (confirm_ack, empty_vote_hashes)
{
	nano::keypair key;
	auto vote = std::make_shared<nano::vote> (key.pub, key.prv, 0, 0, std::vector<nano::qualified_hash>{} /* empty */);
	nano::messages::confirm_ack message{ nano::dev::network_params.network, vote };
}

TEST (message, bulk_pull_serialization)
{
	nano::messages::bulk_pull message_in{ nano::dev::network_params.network };
	message_in.header.flag_set (nano::messages::message_header::bulk_pull_ascending_flag);
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		message_in.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };
	bool error = false;
	nano::messages::message_header header{ error, stream };
	ASSERT_FALSE (error);
	nano::messages::bulk_pull message_out{ error, stream, header };
	ASSERT_FALSE (error);
	ASSERT_TRUE (header.bulk_pull_ascending ());
}

TEST (message, asc_pull_req_serialization_blocks)
{
	nano::messages::asc_pull_req original{ nano::dev::network_params.network };
	original.id = 7;
	original.type = nano::messages::asc_pull_type::blocks;

	nano::messages::asc_pull_req::blocks_payload original_payload{};
	original_payload.start = nano::test::random_hash ();
	original_payload.count = 111;

	original.payload = original_payload;

	// Serialize
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };

	// Header
	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::asc_pull_req, header.type);

	// Message
	nano::messages::asc_pull_req message (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (original.id, message.id);
	ASSERT_EQ (original.type, message.type);

	nano::messages::asc_pull_req::blocks_payload message_payload;
	ASSERT_NO_THROW (message_payload = std::get<nano::messages::asc_pull_req::blocks_payload> (message.payload));
	ASSERT_EQ (original_payload.start, message_payload.start);
	ASSERT_EQ (original_payload.count, message_payload.count);

	ASSERT_TRUE (stream.at_end ());
}

TEST (message, asc_pull_req_serialization_account_info)
{
	nano::messages::asc_pull_req original{ nano::dev::network_params.network };
	original.id = 7;
	original.type = nano::messages::asc_pull_type::account_info;

	nano::messages::asc_pull_req::account_info_payload original_payload{};
	original_payload.target = nano::test::random_hash ();

	original.payload = original_payload;

	// Serialize
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };

	// Header
	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::asc_pull_req, header.type);

	// Message
	nano::messages::asc_pull_req message (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (original.id, message.id);
	ASSERT_EQ (original.type, message.type);

	nano::messages::asc_pull_req::account_info_payload message_payload;
	ASSERT_NO_THROW (message_payload = std::get<nano::messages::asc_pull_req::account_info_payload> (message.payload));
	ASSERT_EQ (original_payload.target, message_payload.target);

	ASSERT_TRUE (stream.at_end ());
}

TEST (message, asc_pull_req_serialization_frontiers)
{
	nano::messages::asc_pull_req original{ nano::dev::network_params.network };
	original.id = 7;
	original.type = nano::messages::asc_pull_type::frontiers;

	nano::messages::asc_pull_req::frontiers_payload original_payload{};
	original_payload.start = nano::test::random_account ();
	original_payload.count = 123;

	original.payload = original_payload;

	// Serialize
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };

	// Header
	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::asc_pull_req, header.type);

	// Message
	nano::messages::asc_pull_req message (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (original.id, message.id);
	ASSERT_EQ (original.type, message.type);

	nano::messages::asc_pull_req::frontiers_payload message_payload;
	ASSERT_NO_THROW (message_payload = std::get<nano::messages::asc_pull_req::frontiers_payload> (message.payload));
	ASSERT_EQ (original_payload.start, message_payload.start);
	ASSERT_EQ (original_payload.count, message_payload.count);

	ASSERT_TRUE (stream.at_end ());
}

TEST (message, asc_pull_ack_serialization_blocks)
{
	nano::messages::asc_pull_ack original{ nano::dev::network_params.network };
	original.id = 11;
	original.type = nano::messages::asc_pull_type::blocks;

	nano::messages::asc_pull_ack::blocks_payload original_payload{};
	for (int n = 0; n < nano::messages::asc_pull_ack::blocks_payload::max_blocks; ++n)
	{
		original_payload.blocks.push_back (random_block ());
	}

	original.payload = original_payload;

	// Serialize
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };

	// Header
	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::asc_pull_ack, header.type);

	// Message
	nano::messages::asc_pull_ack message (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (original.id, message.id);
	ASSERT_EQ (original.type, message.type);

	nano::messages::asc_pull_ack::blocks_payload message_payload;
	ASSERT_NO_THROW (message_payload = std::get<nano::messages::asc_pull_ack::blocks_payload> (message.payload));

	// Compare blocks
	ASSERT_EQ (original_payload.blocks.size (), message_payload.blocks.size ());
	ASSERT_TRUE (std::equal (original_payload.blocks.begin (), original_payload.blocks.end (), message_payload.blocks.begin (), message_payload.blocks.end (), [] (auto a, auto b) {
		return *a == *b;
	}));

	ASSERT_TRUE (stream.at_end ());
}

TEST (message, asc_pull_ack_serialization_account_info)
{
	nano::messages::asc_pull_ack original{ nano::dev::network_params.network };
	original.id = 11;
	original.type = nano::messages::asc_pull_type::account_info;

	nano::messages::asc_pull_ack::account_info_payload original_payload{};
	original_payload.account = nano::test::random_account ();
	original_payload.account_open = nano::test::random_hash ();
	original_payload.account_head = nano::test::random_hash ();
	original_payload.account_block_count = 932932132;
	original_payload.account_conf_frontier = nano::test::random_hash ();
	original_payload.account_conf_height = 847312;

	original.payload = original_payload;

	// Serialize
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };

	// Header
	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::asc_pull_ack, header.type);

	// Message
	nano::messages::asc_pull_ack message (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (original.id, message.id);
	ASSERT_EQ (original.type, message.type);

	nano::messages::asc_pull_ack::account_info_payload message_payload;
	ASSERT_NO_THROW (message_payload = std::get<nano::messages::asc_pull_ack::account_info_payload> (message.payload));

	ASSERT_EQ (original_payload.account, message_payload.account);
	ASSERT_EQ (original_payload.account_open, message_payload.account_open);
	ASSERT_EQ (original_payload.account_head, message_payload.account_head);
	ASSERT_EQ (original_payload.account_block_count, message_payload.account_block_count);
	ASSERT_EQ (original_payload.account_conf_frontier, message_payload.account_conf_frontier);
	ASSERT_EQ (original_payload.account_conf_height, message_payload.account_conf_height);

	ASSERT_TRUE (stream.at_end ());
}

TEST (message, asc_pull_ack_serialization_frontiers)
{
	nano::messages::asc_pull_ack original{ nano::dev::network_params.network };
	original.id = 11;
	original.type = nano::messages::asc_pull_type::frontiers;

	nano::messages::asc_pull_ack::frontiers_payload original_payload{};
	for (int n = 0; n < nano::messages::asc_pull_ack::frontiers_payload::max_frontiers; ++n)
	{
		original_payload.frontiers.push_back ({ nano::test::random_account (), nano::test::random_hash () });
	}

	original.payload = original_payload;

	// Serialize
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };

	// Header
	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::asc_pull_ack, header.type);

	// Message
	nano::messages::asc_pull_ack message (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (original.id, message.id);
	ASSERT_EQ (original.type, message.type);

	nano::messages::asc_pull_ack::frontiers_payload message_payload;
	ASSERT_NO_THROW (message_payload = std::get<nano::messages::asc_pull_ack::frontiers_payload> (message.payload));

	ASSERT_EQ (original_payload.frontiers, message_payload.frontiers);

	ASSERT_TRUE (stream.at_end ());
}

TEST (message, asc_pull_req_serialization_blocks_random)
{
	nano::messages::asc_pull_req original{ nano::dev::network_params.network };
	original.id = 7;
	original.type = nano::messages::asc_pull_type::blocks_random;

	nano::messages::asc_pull_req::blocks_random_payload original_payload{};
	for (std::size_t n = 0; n < nano::messages::asc_pull_req::blocks_random_payload::max_hashes; ++n)
	{
		original_payload.hashes.push_back (nano::test::random_hash ());
	}

	original.payload = original_payload;

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };

	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::asc_pull_req, header.type);

	nano::messages::asc_pull_req message (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (original.id, message.id);
	ASSERT_EQ (original.type, message.type);

	nano::messages::asc_pull_req::blocks_random_payload message_payload;
	ASSERT_NO_THROW (message_payload = std::get<nano::messages::asc_pull_req::blocks_random_payload> (message.payload));
	ASSERT_EQ (original_payload.hashes, message_payload.hashes);

	ASSERT_TRUE (stream.at_end ());
}

TEST (message, asc_pull_req_serialization_topo_index)
{
	nano::messages::asc_pull_req original{ nano::dev::network_params.network };
	original.id = 21;
	original.type = nano::messages::asc_pull_type::topo_index;

	nano::messages::asc_pull_req::topo_index_payload original_payload{};
	original_payload.start = nano::topo_key{ 4242, nano::test::random_hash () };
	original_payload.count = 777;

	original.payload = original_payload;

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };

	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::asc_pull_req, header.type);

	nano::messages::asc_pull_req message (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (original.id, message.id);
	ASSERT_EQ (original.type, message.type);

	nano::messages::asc_pull_req::topo_index_payload message_payload;
	ASSERT_NO_THROW (message_payload = std::get<nano::messages::asc_pull_req::topo_index_payload> (message.payload));
	ASSERT_EQ (original_payload.start, message_payload.start);
	ASSERT_EQ (original_payload.count, message_payload.count);

	ASSERT_TRUE (stream.at_end ());
}

TEST (message, asc_pull_ack_serialization_topo_index)
{
	nano::messages::asc_pull_ack original{ nano::dev::network_params.network };
	original.id = 22;
	original.type = nano::messages::asc_pull_type::topo_index;

	nano::messages::asc_pull_ack::topo_index_payload original_payload{};
	for (std::size_t n = 0; n < nano::messages::asc_pull_ack::topo_index_payload::max_entries; ++n)
	{
		original_payload.entries.push_back (nano::topo_key{ n + 1, nano::test::random_hash () });
	}

	original.payload = original_payload;

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };

	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::asc_pull_ack, header.type);

	nano::messages::asc_pull_ack message (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (original.id, message.id);
	ASSERT_EQ (original.type, message.type);

	nano::messages::asc_pull_ack::topo_index_payload message_payload;
	ASSERT_NO_THROW (message_payload = std::get<nano::messages::asc_pull_ack::topo_index_payload> (message.payload));

	ASSERT_EQ (original_payload.entries.size (), message_payload.entries.size ());
	ASSERT_TRUE (std::equal (original_payload.entries.begin (), original_payload.entries.end (), message_payload.entries.begin ()));

	ASSERT_TRUE (stream.at_end ());
}

TEST (message, asc_pull_ack_serialization_topo_index_empty)
{
	nano::messages::asc_pull_ack original{ nano::dev::network_params.network };
	original.id = 23;
	original.type = nano::messages::asc_pull_type::topo_index;

	nano::messages::asc_pull_ack::topo_index_payload original_payload{};
	// Empty entries

	original.payload = original_payload;

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };

	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	nano::messages::asc_pull_ack message (error, stream, header);
	ASSERT_FALSE (error);

	auto message_payload = std::get<nano::messages::asc_pull_ack::topo_index_payload> (message.payload);
	ASSERT_TRUE (message_payload.entries.empty ());
	ASSERT_TRUE (stream.at_end ());
}

TEST (message, node_id_handshake_query_serialization)
{
	nano::messages::node_id_handshake::query_payload query{};
	query.cookie = 7;
	nano::messages::node_id_handshake original{ nano::dev::network_params.network, query };

	// Serialize
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };

	// Header
	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::node_id_handshake, header.type);

	// Message
	nano::messages::node_id_handshake message{ error, stream, header };
	ASSERT_FALSE (error);
	ASSERT_TRUE (message.query);
	ASSERT_FALSE (message.response);

	ASSERT_EQ (original.query->cookie, message.query->cookie);

	ASSERT_TRUE (stream.at_end ());
}

TEST (message, node_id_handshake_response_serialization)
{
	nano::messages::node_id_handshake::response_payload response{};
	response.node_id = nano::account{ 7 };
	response.signature = nano::signature{ 11 };
	nano::messages::node_id_handshake original{ nano::dev::network_params.network, std::nullopt, response };

	// Serialize
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };

	// Header
	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::node_id_handshake, header.type);

	// Message
	nano::messages::node_id_handshake message{ error, stream, header };
	ASSERT_FALSE (error);
	ASSERT_FALSE (message.query);
	ASSERT_TRUE (message.response);
	ASSERT_TRUE (std::holds_alternative<std::monostate> (message.response->ext));

	ASSERT_EQ (original.response->node_id, message.response->node_id);
	ASSERT_EQ (original.response->signature, message.response->signature);

	ASSERT_TRUE (stream.at_end ());
}

TEST (message, node_id_handshake_response_v2_serialization)
{
	nano::messages::node_id_handshake::response_payload response{};
	response.node_id = nano::account{ 7 };
	response.signature = nano::signature{ 11 };
	nano::messages::node_id_handshake::response_payload::v2_payload v2_pld{};
	v2_pld.salt = 17;
	v2_pld.genesis = nano::block_hash{ 13 };
	response.ext = v2_pld;

	nano::messages::node_id_handshake original{ nano::dev::network_params.network, std::nullopt, response };

	// Serialize
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };

	// Header
	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::node_id_handshake, header.type);

	// Message
	nano::messages::node_id_handshake message{ error, stream, header };
	ASSERT_FALSE (error);
	ASSERT_FALSE (message.query);
	ASSERT_TRUE (message.response);

	auto * v2_orig = std::get_if<nano::messages::node_id_handshake::response_payload::v2_payload> (&original.response->ext);
	auto * v2_msg = std::get_if<nano::messages::node_id_handshake::response_payload::v2_payload> (&message.response->ext);
	ASSERT_TRUE (v2_orig);
	ASSERT_TRUE (v2_msg);

	ASSERT_EQ (original.response->node_id, message.response->node_id);
	ASSERT_EQ (original.response->signature, message.response->signature);
	ASSERT_EQ (v2_orig->salt, v2_msg->salt);
	ASSERT_EQ (v2_orig->genesis, v2_msg->genesis);

	ASSERT_TRUE (stream.at_end ());
}

TEST (message, node_id_handshake_response_v3_serialization)
{
	nano::messages::node_id_handshake::response_payload response{};
	response.node_id = nano::account{ 7 };
	response.signature = nano::signature{ 11 };
	nano::messages::node_id_handshake::response_payload::v3_payload v3_pld{};
	v3_pld.salt = 17;
	v3_pld.genesis = nano::block_hash{ 13 };
	v3_pld.flags = nano::node_capabilities_flags{ nano::node_capabilities::topo_index } | nano::node_capabilities::vote_relay;
	response.ext = v3_pld;

	nano::messages::node_id_handshake original{ nano::dev::network_params.network, std::nullopt, response };

	// Serialize
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };

	// Header
	bool error = false;
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::node_id_handshake, header.type);

	// Message
	nano::messages::node_id_handshake message{ error, stream, header };
	ASSERT_FALSE (error);
	ASSERT_FALSE (message.query);
	ASSERT_TRUE (message.response);

	auto * v3_orig = std::get_if<nano::messages::node_id_handshake::response_payload::v3_payload> (&original.response->ext);
	auto * v3_msg = std::get_if<nano::messages::node_id_handshake::response_payload::v3_payload> (&message.response->ext);
	ASSERT_TRUE (v3_orig);
	ASSERT_TRUE (v3_msg);

	ASSERT_EQ (original.response->node_id, message.response->node_id);
	ASSERT_EQ (original.response->signature, message.response->signature);
	ASSERT_EQ (v3_orig->salt, v3_msg->salt);
	ASSERT_EQ (v3_orig->genesis, v3_msg->genesis);
	ASSERT_EQ (v3_orig->flags, v3_msg->flags);

	ASSERT_TRUE (stream.at_end ());
}

TEST (handshake, signature)
{
	nano::keypair node_id{};
	nano::keypair node_id_2{};
	auto cookie = nano::random_pool::generate<nano::uint256_union> ();
	auto cookie_2 = nano::random_pool::generate<nano::uint256_union> ();

	nano::messages::node_id_handshake::response_payload response{};
	response.node_id = node_id.pub;
	response.sign (cookie, node_id);
	ASSERT_TRUE (response.validate (cookie));

	// Invalid cookie
	ASSERT_FALSE (response.validate (cookie_2));

	// Invalid node id
	response.node_id = node_id_2.pub;
	ASSERT_FALSE (response.validate (cookie));
}

TEST (handshake, signature_v2)
{
	nano::keypair node_id{};
	nano::keypair node_id_2{};
	auto cookie = nano::random_pool::generate<nano::uint256_union> ();
	auto cookie_2 = nano::random_pool::generate<nano::uint256_union> ();

	nano::messages::node_id_handshake::response_payload original{};
	original.node_id = node_id.pub;
	nano::messages::node_id_handshake::response_payload::v2_payload v2{};
	v2.genesis = nano::test::random_hash ();
	v2.salt = nano::random_pool::generate<nano::uint256_union> ();
	original.ext = v2;
	original.sign (cookie, node_id);
	ASSERT_TRUE (original.validate (cookie));

	// Invalid cookie
	ASSERT_FALSE (original.validate (cookie_2));

	// Invalid node id
	{
		auto message = original;
		ASSERT_TRUE (message.validate (cookie));
		message.node_id = node_id_2.pub;
		ASSERT_FALSE (message.validate (cookie));
	}

	// Invalid genesis
	{
		auto message = original;
		ASSERT_TRUE (message.validate (cookie));
		std::get<nano::messages::node_id_handshake::response_payload::v2_payload> (message.ext).genesis = nano::test::random_hash ();
		ASSERT_FALSE (message.validate (cookie));
	}

	// Invalid salt
	{
		auto message = original;
		ASSERT_TRUE (message.validate (cookie));
		std::get<nano::messages::node_id_handshake::response_payload::v2_payload> (message.ext).salt = nano::random_pool::generate<nano::uint256_union> ();
		ASSERT_FALSE (message.validate (cookie));
	}
}

TEST (handshake, signature_v3)
{
	nano::keypair node_id{};
	auto cookie = nano::random_pool::generate<nano::uint256_union> ();

	nano::messages::node_id_handshake::response_payload original{};
	original.node_id = node_id.pub;
	nano::messages::node_id_handshake::response_payload::v3_payload v3{};
	v3.genesis = nano::test::random_hash ();
	v3.salt = nano::random_pool::generate<nano::uint256_union> ();
	v3.flags = nano::node_capabilities::topo_index;
	original.ext = v3;
	original.sign (cookie, node_id);
	ASSERT_TRUE (original.validate (cookie));

	// Mutate flags -> signature should fail
	{
		auto message = original;
		ASSERT_TRUE (message.validate (cookie));
		std::get<nano::messages::node_id_handshake::response_payload::v3_payload> (message.ext).flags = {};
		ASSERT_FALSE (message.validate (cookie));
	}

	// Mutate genesis -> signature should fail
	{
		auto message = original;
		ASSERT_TRUE (message.validate (cookie));
		std::get<nano::messages::node_id_handshake::response_payload::v3_payload> (message.ext).genesis = nano::test::random_hash ();
		ASSERT_FALSE (message.validate (cookie));
	}

	// Mutate reserved -> signature should fail
	{
		auto message = original;
		ASSERT_TRUE (message.validate (cookie));
		std::get<nano::messages::node_id_handshake::response_payload::v3_payload> (message.ext).reserved = 42;
		ASSERT_FALSE (message.validate (cookie));
	}
}

/*
 * Pairs are split by count alone: a single pair makes a batch of its own, every batch but the last holds max_hashes, and the batches keep the pairs in order
 */
TEST (message, confirm_req_batch_hashes_count)
{
	// No pairs give no batches, so no request goes out
	ASSERT_TRUE (nano::messages::confirm_req::batch_hashes ({}).empty ());

	// A single pair, far below the limit, makes one batch holding just that pair
	std::deque<std::pair<nano::block_hash, nano::root>> const single{ { nano::block_hash{ 1 }, nano::root{ 1001 } } };
	auto const one = nano::messages::confirm_req::batch_hashes (single);
	ASSERT_EQ (1, one.size ());
	ASSERT_EQ (1, one[0].size ());
	ASSERT_EQ (single.front (), one[0].front ());

	// Two full requests worth of pairs and one more
	std::deque<std::pair<nano::block_hash, nano::root>> roots_hashes;
	for (uint64_t i = 0; i < 2 * nano::messages::confirm_req::max_hashes + 1; ++i)
	{
		roots_hashes.emplace_back (nano::block_hash{ i + 1 }, nano::root{ i + 1001 });
	}

	auto const batches = nano::messages::confirm_req::batch_hashes (roots_hashes);

	// Two full batches and the remainder
	ASSERT_EQ (3, batches.size ());
	ASSERT_EQ (nano::messages::confirm_req::max_hashes, batches[0].size ());
	ASSERT_EQ (nano::messages::confirm_req::max_hashes, batches[1].size ());
	ASSERT_EQ (1, batches[2].size ());

	// Joined back together, the batches are the input in its order
	std::deque<std::pair<nano::block_hash, nano::root>> joined;
	for (auto const & batch : batches)
	{
		joined.insert (joined.end (), batch.begin (), batch.end ());
	}
	ASSERT_EQ (roots_hashes, joined);
}

/*
 * Pairs that fill a request to its last slot stay in one request, only the pair after them opens the next, and two requests filled exactly leave no empty third
 */
TEST (message, confirm_req_batch_hashes_exact_fit)
{
	// Exactly as many pairs as a request carries
	std::deque<std::pair<nano::block_hash, nano::root>> roots_hashes;
	for (uint64_t i = 0; i < nano::messages::confirm_req::max_hashes; ++i)
	{
		roots_hashes.emplace_back (nano::block_hash{ i + 1 }, nano::root{ i + 1001 });
	}

	// They make a single full batch
	auto const full = nano::messages::confirm_req::batch_hashes (roots_hashes);
	ASSERT_EQ (1, full.size ());
	ASSERT_EQ (nano::messages::confirm_req::max_hashes, full[0].size ());

	// One more pair goes alone into a second batch, the full one stays as it was
	roots_hashes.emplace_back (nano::block_hash{ 9999 }, nano::root{ 9999 });
	auto const batches = nano::messages::confirm_req::batch_hashes (roots_hashes);
	ASSERT_EQ (2, batches.size ());
	ASSERT_EQ (full[0], batches[0]);
	ASSERT_EQ (1, batches[1].size ());
	ASSERT_EQ (roots_hashes.back (), batches[1].front ());

	// Filling the second request to its last slot too gives two full batches and no empty third
	for (uint64_t i = roots_hashes.size (); i < 2 * nano::messages::confirm_req::max_hashes; ++i)
	{
		roots_hashes.emplace_back (nano::block_hash{ i + 1 }, nano::root{ i + 1001 });
	}
	auto const two = nano::messages::confirm_req::batch_hashes (roots_hashes);
	ASSERT_EQ (2, two.size ());
	ASSERT_EQ (full[0], two[0]);
	ASSERT_EQ (nano::messages::confirm_req::max_hashes, two[1].size ());
	ASSERT_EQ (roots_hashes.back (), two[1].back ());
}

/*
 * Every batch is a valid request: it serializes with its pair count in the header, the full one through the v2 count, and reads back as the next pairs of the input
 */
TEST (message, confirm_req_batch_hashes_serialization)
{
	// A full request worth of pairs and a few more, hashes and roots apart so a swap would show
	std::deque<std::pair<nano::block_hash, nano::root>> roots_hashes;
	for (uint64_t i = 0; i < nano::messages::confirm_req::max_hashes + 3; ++i)
	{
		roots_hashes.emplace_back (nano::block_hash{ i + 1 }, nano::root{ i + 1001 });
	}

	auto const batches = nano::messages::confirm_req::batch_hashes (roots_hashes);
	ASSERT_EQ (2, batches.size ());

	std::size_t next{ 0 };
	for (auto const & batch : batches)
	{
		nano::messages::confirm_req req{ nano::dev::network_params.network, batch };
		std::vector<uint8_t> bytes;
		{
			nano::stream_writer stream;
			req.serialize (stream);
			bytes = stream.release ();
		}

		// The header declares the batch's pair count, through the v2 count once it passes 15
		bool error = false;
		nano::stream_reader stream{ bytes };
		nano::messages::message_header header (error, stream);
		ASSERT_FALSE (error);
		ASSERT_EQ (batch.size () > 15, header.confirm_is_v2 ());
		ASSERT_EQ (batch.size (), header.confirm_is_v2 () ? header.count_v2_get () : header.count_get ());

		// The request reads back to its last byte, carrying the next pairs of the input
		nano::messages::confirm_req req2 (error, stream, header);
		ASSERT_FALSE (error);
		ASSERT_TRUE (stream.at_end ());
		for (auto const & root_hash : req2.roots_hashes)
		{
			ASSERT_EQ (roots_hashes[next++], root_hash);
		}
	}
	ASSERT_EQ (roots_hashes.size (), next);
}

TEST (message, vote_relay_req_serialization)
{
	// Requested blocks of both shapes, the first block of an account and blocks after an earlier one
	std::vector<nano::qualified_hash> roots_hashes;
	for (uint64_t i = 1; i <= 7; ++i)
	{
		nano::root const root{ i + 100 };
		roots_hashes.push_back ({ nano::block_hash{ i }, nano::qualified_root{ root, i % 2 == 0 ? root.as_block_hash () : nano::block_hash{ 0 } } });
	}
	std::vector<nano::account> reps;
	for (uint64_t i = 1; i <= 3; ++i)
	{
		reps.emplace_back (i * 1000);
	}
	nano::messages::vote_relay_req req{ nano::dev::network_params.network, 12345, roots_hashes, reps, nano::vote_finality::any };

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		req.serialize (stream);
		bytes = stream.release ();
	}

	bool error = false;
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::vote_relay_req, header.type);
	ASSERT_EQ (bytes.size () - nano::messages::message_header::size, header.payload_length_bytes ());
	// Version, id, flags, vote version, count, the requested blocks at 65 bytes each, count, the representatives
	ASSERT_EQ (1 + sizeof (uint64_t) + 1 + 1 + 1 + 7 * nano::qualified_hash::size + 1 + 3 * sizeof (nano::account), header.payload_length_bytes ());

	nano::messages::vote_relay_req req2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream2.at_end ());

	ASSERT_EQ (req.id, req2.id);
	ASSERT_EQ (nano::vote_finality::any, req2.finality ());
	ASSERT_EQ (req.roots_hashes, req2.roots_hashes);
	ASSERT_EQ (req.reps, req2.reps);
}

TEST (message, vote_relay_req_serialization_defaults)
{
	// A default request wants final votes only, from any representative
	nano::messages::vote_relay_req req{ nano::dev::network_params.network, 1, { { nano::block_hash{ 42 }, nano::qualified_root{ nano::root{ 42 }, nano::block_hash{ 42 } } } } };

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		req.serialize (stream);
		bytes = stream.release ();
	}

	bool error = false;
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	ASSERT_FALSE (error);

	nano::messages::vote_relay_req req2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream2.at_end ());

	ASSERT_EQ (req.id, req2.id);
	ASSERT_EQ (nano::vote_finality::final, req2.finality ());
	ASSERT_EQ (req.roots_hashes, req2.roots_hashes);
	ASSERT_TRUE (req2.reps.empty ());
}

TEST (message, vote_relay_req_invalid)
{
	// An empty request is a deserialization error
	{
		nano::messages::vote_relay_req req{ nano::dev::network_params.network };
		req.id = 1;

		std::vector<uint8_t> bytes;
		{
			nano::stream_writer stream;
			req.serialize (stream);
			bytes = stream.release ();
		}

		bool error = false;
		nano::stream_reader stream2{ bytes };
		nano::messages::message_header header (error, stream2);
		ASSERT_FALSE (error);

		nano::messages::vote_relay_req req2 (error, stream2, header);
		ASSERT_TRUE (error);
	}
	// A truncated payload is a deserialization error
	{
		nano::messages::vote_relay_req req{ nano::dev::network_params.network, 1, { { nano::block_hash{ 42 }, nano::qualified_root{ nano::root{ 42 }, nano::block_hash{ 42 } } } } };

		std::vector<uint8_t> bytes;
		{
			nano::stream_writer stream;
			req.serialize (stream);
			bytes = stream.release ();
		}
		bytes.resize (bytes.size () - 10);

		bool error = false;
		nano::stream_reader stream2{ bytes };
		nano::messages::message_header header (error, stream2);
		ASSERT_FALSE (error);

		nano::messages::vote_relay_req req2 (error, stream2, header);
		ASSERT_TRUE (error);
	}
	// A requested block whose root carries a shape byte that is neither shape is a deserialization error
	{
		nano::messages::vote_relay_req req{ nano::dev::network_params.network, 1, { { nano::block_hash{ 42 }, nano::qualified_root{ nano::root{ 42 }, nano::block_hash{ 42 } } } } };

		std::vector<uint8_t> bytes;
		{
			nano::stream_writer stream;
			req.serialize (stream);
			bytes = stream.release ();
		}
		// The shape byte follows the header, the version, the id, the flags, the vote version, the count, the hash and the root
		auto const shape = nano::messages::message_header::size + 1 + sizeof (uint64_t) + 1 + 1 + 1 + sizeof (nano::block_hash) + sizeof (nano::root);
		ASSERT_EQ (0, bytes[shape]);
		bytes[shape] = 2;

		bool error = false;
		nano::stream_reader stream2{ bytes };
		nano::messages::message_header header (error, stream2);
		ASSERT_FALSE (error);

		nano::messages::vote_relay_req req2 (error, stream2, header);
		ASSERT_TRUE (error);
	}
}

TEST (message, vote_relay_ack_oversize)
{
	// A vote count exceeding max_votes is a deserialization error
	nano::messages::vote_relay_ack ack{ nano::dev::network_params.network };
	ack.id = 1;
	auto bytes = *ack.to_bytes ();

	// The vote count follows the header, the version, the id and the flags, and ends an ack without votes
	auto const count_offset = nano::messages::message_header::size + sizeof (nano::messages::vote_message_version) + sizeof (nano::messages::vote_relay_ack::id_t) + sizeof (uint8_t);
	ASSERT_EQ (bytes.size (), count_offset + 1);
	bytes[count_offset] = nano::narrow_cast<uint8_t> (nano::messages::vote_relay_ack::max_votes + 1);

	auto [message, status] = nano::try_deserialize_message (bytes, nano::dev::network_params.network);
	ASSERT_EQ (message, nullptr);
	ASSERT_EQ (status, nano::deserialize_message_status::invalid_vote_relay_ack_message);
}

TEST (message, vote_relay_ack_serialization)
{
	// Votes with different hash counts to exercise the per vote framing
	std::vector<std::shared_ptr<nano::vote>> votes;
	for (uint64_t i = 1; i <= 3; ++i)
	{
		nano::keypair key;
		std::vector<nano::block_hash> hashes;
		for (uint64_t j = 0; j < i; ++j)
		{
			hashes.emplace_back (i * 10 + j);
		}
		votes.push_back (std::make_shared<nano::vote> (key.pub, key.prv, nano::vote::timestamp_max, nano::vote::duration_max, nano::test::unrooted (hashes)));
	}
	nano::messages::vote_relay_ack ack{ nano::dev::network_params.network, 98765, votes };

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		ack.serialize (stream);
		bytes = stream.release ();
	}

	bool error = false;
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::vote_relay_ack, header.type);
	ASSERT_EQ (bytes.size () - nano::messages::message_header::size, header.payload_length_bytes ());

	nano::messages::vote_relay_ack ack2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream2.at_end ());

	ASSERT_EQ (ack.id, ack2.id);
	ASSERT_EQ (votes.size (), ack2.votes.size ());
	for (std::size_t i = 0; i < votes.size (); ++i)
	{
		ASSERT_EQ (*votes[i], *ack2.votes[i]);
		ASSERT_FALSE (ack2.votes[i]->validate ()); // false => valid signature
	}
}

TEST (message, vote_relay_ack_serialization_empty)
{
	// An empty ack is valid, it signals that no more votes will be sent for the request
	nano::messages::vote_relay_ack ack{ nano::dev::network_params.network, 555, {} };

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		ack.serialize (stream);
		bytes = stream.release ();
	}

	bool error = false;
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::vote_relay_ack, header.type);
	ASSERT_EQ (bytes.size () - nano::messages::message_header::size, header.payload_length_bytes ());

	nano::messages::vote_relay_ack ack2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream2.at_end ());

	ASSERT_EQ (ack.id, ack2.id);
	ASSERT_TRUE (ack2.votes.empty ());
}

TEST (message, vote_relay_req_serialization_max)
{
	// Request at maximum capacity: 255 requested blocks and 255 requested representatives
	std::vector<nano::qualified_hash> roots_hashes;
	for (uint64_t i = 1; i <= nano::messages::vote_relay_req::max_hashes; ++i)
	{
		roots_hashes.push_back ({ nano::block_hash{ i }, nano::qualified_root{ nano::root{ i }, nano::block_hash{ i } } });
	}
	std::vector<nano::account> reps;
	for (uint64_t i = 1; i <= nano::messages::vote_relay_req::max_reps; ++i)
	{
		reps.emplace_back (i);
	}
	nano::messages::vote_relay_req req{ nano::dev::network_params.network, 12345, roots_hashes, reps, nano::vote_finality::any };

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		req.serialize (stream);
		bytes = stream.release ();
	}

	bool error = false;
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	ASSERT_FALSE (error);
	// The maximum payload must fit the 16 bit length field in the header extensions
	ASSERT_EQ (bytes.size () - nano::messages::message_header::size, header.payload_length_bytes ());

	nano::messages::vote_relay_req req2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream2.at_end ());

	ASSERT_EQ (req.id, req2.id);
	ASSERT_EQ (req.roots_hashes, req2.roots_hashes);
	ASSERT_EQ (req.reps, req2.reps);
}

TEST (message, vote_relay_ack_serialization_max_votes)
{
	// Ack at the maximum vote count
	std::vector<std::shared_ptr<nano::vote>> votes;
	for (uint64_t i = 0; i < nano::messages::vote_relay_ack::max_votes; ++i)
	{
		nano::keypair key;
		votes.push_back (std::make_shared<nano::vote> (key.pub, key.prv, nano::vote::timestamp_max, nano::vote::duration_max, nano::test::unrooted ({ nano::block_hash{ i + 1 } })));
	}
	nano::messages::vote_relay_ack ack{ nano::dev::network_params.network, 98765, votes };

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		ack.serialize (stream);
		bytes = stream.release ();
	}

	bool error = false;
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	ASSERT_FALSE (error);
	ASSERT_EQ (bytes.size () - nano::messages::message_header::size, header.payload_length_bytes ());

	nano::messages::vote_relay_ack ack2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream2.at_end ());

	ASSERT_EQ (votes.size (), ack2.votes.size ());
	for (std::size_t i = 0; i < votes.size (); ++i)
	{
		ASSERT_EQ (*votes[i], *ack2.votes[i]);
	}
}

TEST (message, vote_relay_ack_serialization_max_size)
{
	// Ack with the largest votes that still fit the 16 bit payload length: 7 votes with 255 hashes each
	std::vector<std::shared_ptr<nano::vote>> votes;
	for (uint64_t i = 0; i < 7; ++i)
	{
		nano::keypair key;
		std::vector<nano::block_hash> hashes;
		for (uint64_t j = 0; j < nano::vote::max_hashes; ++j)
		{
			hashes.emplace_back (i * 1000 + j + 1);
		}
		votes.push_back (std::make_shared<nano::vote> (key.pub, key.prv, nano::vote::timestamp_max, nano::vote::duration_max, nano::test::unrooted (hashes)));
	}
	nano::messages::vote_relay_ack ack{ nano::dev::network_params.network, 98765, votes };

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		ack.serialize (stream);
		bytes = stream.release ();
	}

	bool error = false;
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	ASSERT_FALSE (error);
	ASSERT_EQ (bytes.size () - nano::messages::message_header::size, header.payload_length_bytes ());
	ASSERT_LE (header.payload_length_bytes (), nano::messages::vote_relay_ack::max_payload);

	nano::messages::vote_relay_ack ack2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream2.at_end ());

	ASSERT_EQ (votes.size (), ack2.votes.size ());
	for (std::size_t i = 0; i < votes.size (); ++i)
	{
		ASSERT_EQ (*votes[i], *ack2.votes[i]);
	}
}

/*
 * A refusal is an empty terminator with the refused flag set, the flag round-trips and a plain ack does not carry it
 */
TEST (message, vote_relay_ack_refusal)
{
	auto ack = nano::messages::vote_relay_ack::refusal (nano::dev::network_params.network, 321);
	ASSERT_TRUE (ack.refused ());
	ASSERT_TRUE (ack.votes.empty ());
	ASSERT_FALSE ((nano::messages::vote_relay_ack{ nano::dev::network_params.network, 321, {} }).refused ());

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		ack.serialize (stream);
		bytes = stream.release ();
	}

	// The flag survives the round trip and the empty payload is still the declared length
	bool error = false;
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	ASSERT_FALSE (error);
	ASSERT_EQ (bytes.size () - nano::messages::message_header::size, header.payload_length_bytes ());

	nano::messages::vote_relay_ack ack2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream2.at_end ());
	ASSERT_EQ (321, ack2.id);
	ASSERT_TRUE (ack2.refused ());
	ASSERT_TRUE (ack2.votes.empty ());
}

/*
 * The last ack of a request carries its votes with the completed flag, the flag round-trips and neither a plain ack nor a refusal carries it
 */
TEST (message, vote_relay_ack_completion)
{
	nano::keypair key;
	std::vector<std::shared_ptr<nano::vote>> votes{ nano::test::make_final_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 1 } }) };
	auto ack = nano::messages::vote_relay_ack::completion (nano::dev::network_params.network, 654, votes);
	ASSERT_TRUE (ack.completed ());
	ASSERT_FALSE (ack.refused ());
	ASSERT_EQ (1, ack.votes.size ());
	ASSERT_FALSE ((nano::messages::vote_relay_ack{ nano::dev::network_params.network, 654, votes }).completed ());
	ASSERT_FALSE (nano::messages::vote_relay_ack::refusal (nano::dev::network_params.network, 654).completed ());

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		ack.serialize (stream);
		bytes = stream.release ();
	}

	// The flag and the vote survive the round trip
	bool error = false;
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	ASSERT_FALSE (error);
	ASSERT_EQ (bytes.size () - nano::messages::message_header::size, header.payload_length_bytes ());

	nano::messages::vote_relay_ack ack2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream2.at_end ());
	ASSERT_EQ (654, ack2.id);
	ASSERT_TRUE (ack2.completed ());
	ASSERT_EQ (1, ack2.votes.size ());
	ASSERT_EQ (*votes[0], *ack2.votes[0]);
}

/*
 * Small votes are split by count alone: every batch but the last holds max_votes, and the batches keep the votes in order
 */
TEST (message, vote_relay_ack_batch_votes_count)
{
	// No votes give no batches, whether an empty ack still goes out is up to the caller
	ASSERT_TRUE (nano::messages::vote_relay_ack::batch_votes ({}).empty ());

	// Single hash votes, two full acks worth and one more, far below the payload limit
	nano::keypair key;
	std::deque<std::shared_ptr<nano::vote>> votes;
	for (uint64_t i = 0; i < 2 * nano::messages::vote_relay_ack::max_votes + 1; ++i)
	{
		votes.push_back (nano::test::make_final_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ i + 1 } }));
	}

	auto const batches = nano::messages::vote_relay_ack::batch_votes (votes);

	// Two full batches and the remainder
	ASSERT_EQ (3, batches.size ());
	ASSERT_EQ (nano::messages::vote_relay_ack::max_votes, batches[0].size ());
	ASSERT_EQ (nano::messages::vote_relay_ack::max_votes, batches[1].size ());
	ASSERT_EQ (1, batches[2].size ());

	// Joined back together, the batches are the input in its order
	std::deque<std::shared_ptr<nano::vote>> joined;
	for (auto const & batch : batches)
	{
		joined.insert (joined.end (), batch.begin (), batch.end ());
	}
	ASSERT_EQ (votes, joined);
}

/*
 * Large votes are split by payload size: each batch serializes as an ack within the 16 bit payload length, none of them had room for the vote that opens the next, and they read back as the input in its order
 */
TEST (message, vote_relay_ack_batch_votes_size)
{
	// Votes with the most hashes a vote holds, so the payload limit closes every batch long before max_votes
	nano::keypair key;
	std::deque<std::shared_ptr<nano::vote>> votes;
	for (uint64_t i = 0; i < 20; ++i)
	{
		std::vector<nano::block_hash> hashes;
		for (uint64_t j = 0; j < nano::vote::max_hashes; ++j)
		{
			hashes.emplace_back (i * 1000 + j + 1);
		}
		votes.push_back (nano::test::make_final_vote (key, hashes));
	}

	auto const batches = nano::messages::vote_relay_ack::batch_votes (votes);

	// Seven such votes fit one ack, as vote_relay_ack_serialization_max_size shows, so twenty split into 7, 7 and 6
	ASSERT_EQ (3, batches.size ());
	ASSERT_EQ (7, batches[0].size ());
	ASSERT_EQ (7, batches[1].size ());
	ASSERT_EQ (6, batches[2].size ());

	std::size_t next{ 0 };
	for (std::size_t i = 0; i < batches.size (); ++i)
	{
		nano::messages::vote_relay_ack ack{ nano::dev::network_params.network, 1, batches[i] };
		std::vector<uint8_t> bytes;
		{
			nano::stream_writer stream;
			ack.serialize (stream);
			bytes = stream.release ();
		}

		// The ack fits the payload limit, and the vote opening the next batch would not have fit with it
		auto const payload = bytes.size () - nano::messages::message_header::size;
		ASSERT_LE (payload, nano::messages::vote_relay_ack::max_payload);
		if (i + 1 < batches.size ())
		{
			ASSERT_GT (payload + batches[i + 1].front ()->serialized_size (), nano::messages::vote_relay_ack::max_payload);
		}

		// The ack reads back at the length it declares, carrying the next votes of the input
		bool error = false;
		nano::stream_reader stream2{ bytes };
		nano::messages::message_header header (error, stream2);
		ASSERT_FALSE (error);
		ASSERT_EQ (payload, header.payload_length_bytes ());
		nano::messages::vote_relay_ack ack2 (error, stream2, header);
		ASSERT_FALSE (error);
		ASSERT_TRUE (stream2.at_end ());
		for (auto const & vote : ack2.votes)
		{
			ASSERT_EQ (*votes[next++], *vote);
		}
	}
	ASSERT_EQ (votes.size (), next);
}

/*
 * Votes that fill the payload exactly stay in one ack, only the vote after them opens the next
 */
TEST (message, vote_relay_ack_batch_votes_full)
{
	// 18 votes holding 1988 hashes fill the payload exactly: 11 bytes of version, id, flags and count, 106 per vote for its hash count, version, account, signature and timestamp, 32 per hash
	nano::keypair key;
	std::deque<std::shared_ptr<nano::vote>> votes;
	uint64_t next_hash{ 1 };
	for (std::size_t i = 0; i < 18; ++i)
	{
		std::vector<nano::block_hash> hashes;
		for (std::size_t j = 0; j < (i < 8 ? 111 : 110); ++j)
		{
			hashes.emplace_back (next_hash++);
		}
		votes.push_back (nano::test::make_final_vote (key, hashes));
	}

	// The 18 votes alone serialize to exactly max_payload
	nano::messages::vote_relay_ack full{ nano::dev::network_params.network, 1, std::vector<std::shared_ptr<nano::vote>> (votes.begin (), votes.end ()) };
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		full.serialize (stream);
		bytes = stream.release ();
	}
	ASSERT_EQ (nano::messages::vote_relay_ack::max_payload, bytes.size () - nano::messages::message_header::size);

	// One more vote, as small as a vote gets
	votes.push_back (nano::test::make_final_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ next_hash } }));

	auto const batches = nano::messages::vote_relay_ack::batch_votes (votes);

	// The full ack keeps all 18 votes, the extra one goes alone into the next
	ASSERT_EQ (2, batches.size ());
	ASSERT_EQ (18, batches[0].size ());
	ASSERT_EQ (1, batches[1].size ());
	ASSERT_EQ (votes.back (), batches[1].front ());
}

/*
 * A confirm_req asks for final votes only unless told otherwise, and then leaves the non-final flag clear on the wire, as every older node sends it
 */
TEST (message, confirm_req_finality_default)
{
	// Both constructors default to final votes
	nano::messages::confirm_req const batch{ nano::dev::network_params.network, { { nano::block_hash{ 1 }, nano::root{ 2 } } } };
	nano::messages::confirm_req const single{ nano::dev::network_params.network, nano::block_hash{ 1 }, nano::root{ 2 } };
	ASSERT_EQ (nano::vote_finality::final, batch.finality ());
	ASSERT_EQ (nano::vote_finality::final, single.finality ());

	// The flag bit is clear in the header
	ASSERT_FALSE (batch.header.extensions.test (nano::messages::confirm_req::include_non_final_flag));
	ASSERT_FALSE (single.header.extensions.test (nano::messages::confirm_req::include_non_final_flag));
}

/*
 * Asking for non-final votes sets only header bit 0x0008 and survives a round trip, while the payload and the count that older nodes size it by stay as they are
 */
TEST (message, confirm_req_include_non_final)
{
	std::vector<std::pair<nano::block_hash, nano::root>> const roots_hashes{ { nano::block_hash{ 1 }, nano::root{ 2 } }, { nano::block_hash{ 3 }, nano::root{ 4 } } };
	nano::messages::confirm_req const final_req{ nano::dev::network_params.network, roots_hashes };
	nano::messages::confirm_req const any_req{ nano::dev::network_params.network, roots_hashes, nano::vote_finality::any };
	ASSERT_EQ (nano::vote_finality::any, any_req.finality ());

	// The two requests differ in exactly one header bit, 0x0008
	ASSERT_EQ (0x0008, (final_req.header.extensions ^ any_req.header.extensions).to_ulong ());
	ASSERT_EQ (final_req.header.count_get (), any_req.header.count_get ());
	ASSERT_EQ (nano::messages::confirm_req::size (final_req.header), nano::messages::confirm_req::size (any_req.header));
	ASSERT_NE (final_req, any_req);

	// A round trip keeps the flag and the pairs
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		any_req.serialize (stream);
		bytes = stream.release ();
	}
	auto error (false);
	nano::stream_reader stream{ bytes };
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	nano::messages::confirm_req const parsed (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::vote_finality::any, parsed.finality ());
	ASSERT_EQ (roots_hashes, parsed.roots_hashes);
	ASSERT_EQ (any_req, parsed);
}

/*
 * The non-final flag sits clear of the extended count that requests of 16 pairs or more use, so both survive a round trip together
 */
TEST (message, confirm_req_include_non_final_v2)
{
	std::vector<std::pair<nano::block_hash, nano::root>> roots_hashes;
	for (uint64_t i = 1; i <= 255; ++i)
	{
		roots_hashes.emplace_back (nano::block_hash{ i }, nano::root{ i + 1000 });
	}
	nano::messages::confirm_req const request{ nano::dev::network_params.network, roots_hashes, nano::vote_finality::any };
	ASSERT_TRUE (request.header.confirm_is_v2 ());

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		request.serialize (stream);
		bytes = stream.release ();
	}
	auto error (false);
	nano::stream_reader stream{ bytes };
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);

	// The full count and the flag both read back from the same extensions
	ASSERT_EQ (255, header.count_v2_get ());
	nano::messages::confirm_req const parsed (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::vote_finality::any, parsed.finality ());
	ASSERT_EQ (roots_hashes, parsed.roots_hashes);
}

/*
 * A vote request names each block with the qualified root it sits at: blocks at roots of both shapes and the flag asking for any vote survive the round trip, at 65 bytes per block
 */
TEST (message, vote_req_serialization)
{
	// Requested blocks of both shapes, the first block of an account and blocks after an earlier one
	std::vector<nano::qualified_hash> roots_hashes;
	for (uint64_t i = 1; i <= 7; ++i)
	{
		nano::root const root{ i + 100 };
		roots_hashes.push_back ({ nano::block_hash{ i }, nano::qualified_root{ root, i % 2 == 0 ? root.as_block_hash () : nano::block_hash{ 0 } } });
	}
	nano::messages::vote_req const req{ nano::dev::network_params.network, 12345, roots_hashes, nano::vote_finality::any };

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		req.serialize (stream);
		bytes = stream.release ();
	}

	// Version, id, flags, vote version, count, the requested blocks at 65 bytes each
	bool error = false;
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::vote_req, header.type);
	ASSERT_EQ (bytes.size () - nano::messages::message_header::size, header.payload_length_bytes ());
	ASSERT_EQ (1 + sizeof (uint64_t) + 1 + 1 + 1 + 7 * nano::qualified_hash::size, header.payload_length_bytes ());

	nano::messages::vote_req const req2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream2.at_end ());
	ASSERT_EQ (12345, req2.id);
	ASSERT_EQ (nano::vote_finality::any, req2.finality ());
	ASSERT_EQ (roots_hashes, req2.roots_hashes);
}

/*
 * A vote request wants final votes only unless told otherwise, and then sets no flag on the wire
 */
TEST (message, vote_req_finality_default)
{
	nano::messages::vote_req const req{ nano::dev::network_params.network, 1, { { nano::block_hash{ 42 }, nano::qualified_root{ nano::root{ 42 }, nano::block_hash{ 42 } } } } };
	ASSERT_EQ (nano::vote_finality::final, req.finality ());
	ASSERT_EQ (0, req.flags);

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		req.serialize (stream);
		bytes = stream.release ();
	}

	// The default survives the round trip
	bool error = false;
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	ASSERT_FALSE (error);
	nano::messages::vote_req const req2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream2.at_end ());
	ASSERT_EQ (nano::vote_finality::final, req2.finality ());
	ASSERT_EQ (req.roots_hashes, req2.roots_hashes);
}

/*
 * A request that names no block, one cut short in a requested block or before its count, and one whose root carries a shape byte that is neither shape are deserialization errors
 */
TEST (message, vote_req_invalid)
{
	// A request naming no block, which the constructor never builds
	{
		nano::messages::vote_req req{ nano::dev::network_params.network };
		req.id = 1;

		std::vector<uint8_t> bytes;
		{
			nano::stream_writer stream;
			req.serialize (stream);
			bytes = stream.release ();
		}

		bool error = false;
		nano::stream_reader stream2{ bytes };
		nano::messages::message_header header (error, stream2);
		ASSERT_FALSE (error);
		nano::messages::vote_req req2 (error, stream2, header);
		ASSERT_TRUE (error);
	}
	// A payload cut short in the requested block
	{
		nano::messages::vote_req const req{ nano::dev::network_params.network, 1, { { nano::block_hash{ 42 }, nano::qualified_root{ nano::root{ 42 }, nano::block_hash{ 42 } } } } };

		std::vector<uint8_t> bytes;
		{
			nano::stream_writer stream;
			req.serialize (stream);
			bytes = stream.release ();
		}
		bytes.resize (bytes.size () - 10);

		bool error = false;
		nano::stream_reader stream2{ bytes };
		nano::messages::message_header header (error, stream2);
		ASSERT_FALSE (error);
		nano::messages::vote_req req2 (error, stream2, header);
		ASSERT_TRUE (error);
	}
	// A requested block whose root carries a shape byte that is neither shape
	{
		nano::messages::vote_req const req{ nano::dev::network_params.network, 1, { { nano::block_hash{ 42 }, nano::qualified_root{ nano::root{ 42 }, nano::block_hash{ 42 } } } } };

		std::vector<uint8_t> bytes;
		{
			nano::stream_writer stream;
			req.serialize (stream);
			bytes = stream.release ();
		}
		// The shape byte follows the header, the version, the id, the flags, the vote version, the count, the hash and the root
		auto const shape = nano::messages::message_header::size + 1 + sizeof (uint64_t) + 1 + 1 + 1 + sizeof (nano::block_hash) + sizeof (nano::root);
		ASSERT_EQ (0, bytes[shape]);
		bytes[shape] = 2;

		bool error = false;
		nano::stream_reader stream2{ bytes };
		nano::messages::message_header header (error, stream2);
		ASSERT_FALSE (error);
		nano::messages::vote_req req2 (error, stream2, header);
		ASSERT_TRUE (error);
	}
	// A payload that ends inside the id, before the flags, the vote version and the count
	{
		nano::messages::vote_req const req{ nano::dev::network_params.network, 1, { { nano::block_hash{ 42 }, nano::qualified_root{ nano::root{ 42 }, nano::block_hash{ 42 } } } } };

		std::vector<uint8_t> bytes;
		{
			nano::stream_writer stream;
			req.serialize (stream);
			bytes = stream.release ();
		}
		bytes.resize (nano::messages::message_header::size + 1 + sizeof (uint64_t) / 2);

		bool error = false;
		nano::stream_reader stream2{ bytes };
		nano::messages::message_header header (error, stream2);
		ASSERT_FALSE (error);
		nano::messages::vote_req req2 (error, stream2, header);
		ASSERT_TRUE (error);
	}
}

/*
 * A request naming the most blocks it holds fits the 16 bit payload length and reads back whole
 */
TEST (message, vote_req_serialization_max)
{
	std::vector<nano::qualified_hash> roots_hashes;
	for (uint64_t i = 1; i <= nano::messages::vote_req::max_hashes; ++i)
	{
		roots_hashes.push_back ({ nano::block_hash{ i }, nano::qualified_root{ nano::root{ i }, nano::block_hash{ i } } });
	}
	nano::messages::vote_req const req{ nano::dev::network_params.network, 12345, roots_hashes };

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		req.serialize (stream);
		bytes = stream.release ();
	}

	bool error = false;
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	ASSERT_FALSE (error);
	ASSERT_EQ (bytes.size () - nano::messages::message_header::size, header.payload_length_bytes ());

	nano::messages::vote_req const req2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream2.at_end ());
	ASSERT_EQ (roots_hashes, req2.roots_hashes);
}

/*
 * An ack carries the votes the node gives for the requested blocks: a normal vote and a final vote survive the round trip
 */
TEST (message, vote_ack_serialization)
{
	nano::keypair key;
	std::vector<std::shared_ptr<nano::vote>> const votes{ nano::test::make_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 1 }, nano::block_hash{ 2 } }), nano::test::make_final_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 3 } }) };
	nano::messages::vote_ack const ack{ nano::dev::network_params.network, 77, votes };

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		ack.serialize (stream);
		bytes = stream.release ();
	}

	// Version, id, flags, vote count, the votes in their frames
	bool error = false;
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::vote_ack, header.type);
	ASSERT_EQ (bytes.size () - nano::messages::message_header::size, header.payload_length_bytes ());
	ASSERT_EQ (1 + sizeof (uint64_t) + 1 + 1 + votes[0]->serialized_size () + votes[1]->serialized_size (), header.payload_length_bytes ());

	nano::messages::vote_ack const ack2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream2.at_end ());
	ASSERT_EQ (77, ack2.id);
	ASSERT_FALSE (ack2.refused ());
	ASSERT_EQ (2, ack2.votes.size ());
	ASSERT_EQ (*votes[0], *ack2.votes[0]);
	ASSERT_FALSE (ack2.votes[0]->is_final ());
	ASSERT_EQ (*votes[1], *ack2.votes[1]);
	ASSERT_TRUE (ack2.votes[1]->is_final ());
}

/*
 * An answer may carry no votes at all, when the node gives none for the requested blocks, and stays an answer rather than a refusal
 */
TEST (message, vote_ack_without_votes)
{
	nano::messages::vote_ack const ack{ nano::dev::network_params.network, 88, {} };

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		ack.serialize (stream);
		bytes = stream.release ();
	}

	// Version, id, flags and a vote count of zero
	bool error = false;
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	ASSERT_FALSE (error);
	ASSERT_EQ (1 + sizeof (uint64_t) + 1 + 1, header.payload_length_bytes ());
	nano::messages::vote_ack const ack2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream2.at_end ());
	ASSERT_EQ (88, ack2.id);
	ASSERT_FALSE (ack2.refused ());
	ASSERT_TRUE (ack2.votes.empty ());
}

/*
 * A refusal carries the request id and the refused flag and no votes, the flag round-trips and an answer never carries it
 */
TEST (message, vote_ack_refusal)
{
	auto const ack = nano::messages::vote_ack::refusal (nano::dev::network_params.network, 321);
	ASSERT_TRUE (ack.refused ());
	ASSERT_TRUE (ack.votes.empty ());
	ASSERT_FALSE ((nano::messages::vote_ack{ nano::dev::network_params.network, 321, {} }).refused ());

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		ack.serialize (stream);
		bytes = stream.release ();
	}

	// Version, id, flags and a vote count of zero
	bool error = false;
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	ASSERT_FALSE (error);
	ASSERT_EQ (bytes.size () - nano::messages::message_header::size, header.payload_length_bytes ());
	ASSERT_EQ (1 + sizeof (uint64_t) + 1 + 1, header.payload_length_bytes ());

	nano::messages::vote_ack const ack2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream2.at_end ());
	ASSERT_EQ (321, ack2.id);
	ASSERT_TRUE (ack2.refused ());
	ASSERT_TRUE (ack2.votes.empty ());
}

/*
 * A refusal that carries votes contradicts itself and is malformed
 */
TEST (message, vote_ack_inconsistent)
{
	// A refusal given a vote after the fact, which the factory never builds
	nano::keypair key;
	auto refusal_with_vote = nano::messages::vote_ack::refusal (nano::dev::network_params.network, 1);
	refusal_with_vote.votes.push_back (nano::test::make_final_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 1 } }));

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		refusal_with_vote.serialize (stream);
		bytes = stream.release ();
	}

	bool error = false;
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	ASSERT_FALSE (error);
	nano::messages::vote_ack ack2 (error, stream2, header);
	ASSERT_TRUE (error);
}

/*
 * An ack cut short, before its vote count or inside a vote, is a deserialization error
 */
TEST (message, vote_ack_invalid)
{
	nano::keypair key;
	nano::messages::vote_ack const ack{ nano::dev::network_params.network, 1, { nano::test::make_final_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 1 } }) } };

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		ack.serialize (stream);
		bytes = stream.release ();
	}

	// Reads the first length bytes as an ack, returning true on error
	auto fails = [&bytes] (std::size_t length) {
		bool error = false;
		nano::stream_reader stream2{ std::span{ bytes }.first (length) };
		nano::messages::message_header header (error, stream2);
		EXPECT_FALSE (error);
		nano::messages::vote_ack ack2 (error, stream2, header);
		return error;
	};

	// The whole ack reads, cut after the flags or inside the vote it does not
	ASSERT_FALSE (fails (bytes.size ()));
	ASSERT_TRUE (fails (nano::messages::message_header::size + 1 + sizeof (uint64_t) + 1));
	ASSERT_TRUE (fails (bytes.size () - 10));
}

/*
 * An ack holds as many votes as fit: seven votes holding the most hashes a vote holds fill its 16 bit payload length, so an eighth is left out, while a smaller vote after it still goes in
 * Past the 255 votes its count names, the rest are left out as well
 */
TEST (message, vote_ack_serialization_max_size)
{
	// Eight votes holding the most hashes a vote holds, then a vote of one hash
	std::vector<std::shared_ptr<nano::vote>> votes;
	for (uint64_t i = 0; i < 8; ++i)
	{
		nano::keypair key;
		std::vector<nano::block_hash> hashes;
		for (uint64_t j = 0; j < nano::vote::max_hashes; ++j)
		{
			hashes.emplace_back (i * 1000 + j + 1);
		}
		votes.push_back (nano::test::make_final_vote (key, hashes));
	}
	nano::keypair key;
	votes.push_back (nano::test::make_final_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 1 } }));
	nano::messages::vote_ack const ack{ nano::dev::network_params.network, 98765, votes };

	// The first seven and the small vote go in, the eighth would overflow the payload length
	std::vector<std::shared_ptr<nano::vote>> expected (votes.begin (), votes.begin () + 7);
	expected.push_back (votes.back ());
	ASSERT_EQ (expected, ack.votes);

	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		ack.serialize (stream);
		bytes = stream.release ();
	}

	// The payload fits its length field, an eighth vote of the most hashes would not
	bool error = false;
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (error, stream2);
	ASSERT_FALSE (error);
	ASSERT_EQ (bytes.size () - nano::messages::message_header::size, header.payload_length_bytes ());
	ASSERT_LE (header.payload_length_bytes (), nano::messages::vote_ack::max_payload);
	ASSERT_GT (header.payload_length_bytes () + votes.front ()->serialized_size (), nano::messages::vote_ack::max_payload);

	nano::messages::vote_ack const ack2 (error, stream2, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream2.at_end ());
	ASSERT_EQ (expected.size (), ack2.votes.size ());
	for (std::size_t i = 0; i < expected.size (); ++i)
	{
		ASSERT_EQ (*expected[i], *ack2.votes[i]);
	}

	// Votes past the 255 the count names are left out too, even though their bytes would fit
	std::vector<std::shared_ptr<nano::vote>> many;
	for (uint64_t i = 0; i < nano::messages::vote_ack::max_votes + 1; ++i)
	{
		many.push_back (nano::test::make_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ i + 1 } }));
	}
	nano::messages::vote_ack const counted{ nano::dev::network_params.network, 1, many };
	ASSERT_EQ (nano::messages::vote_ack::max_votes, counted.votes.size ());
	ASSERT_EQ (many[nano::messages::vote_ack::max_votes - 1], counted.votes.back ());
	ASSERT_LT (counted.payload_size (), nano::messages::vote_ack::max_payload);
}

/*
 * An ack stops reading votes at the first one it cannot read: a vote framed in a version this node does not know makes the ack malformed, even when the bytes after that frame would read as a valid vote
 */
TEST (message, vote_ack_unreadable_vote)
{
	nano::keypair key;
	auto const vote = nano::test::make_final_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 1 } });
	nano::messages::vote_ack const ack{ nano::dev::network_params.network, 1, { vote } };
	auto const bytes = ack.to_bytes ();

	// The payload up to its vote count, then the vote's frame
	std::vector<uint8_t> prefix (bytes->begin () + nano::messages::message_header::size, bytes->end () - vote->serialized_size ());
	std::vector<uint8_t> const frame (bytes->end () - vote->serialized_size (), bytes->end ());

	// Two votes: a frame cut to its count and version 3, which this node cannot read, then the valid frame
	prefix.back () = 2;
	std::vector<uint8_t> payload = prefix;
	payload.push_back (frame[0]);
	payload.push_back (3);
	payload.insert (payload.end (), frame.begin (), frame.end ());

	bool error = false;
	nano::stream_reader stream{ payload };
	nano::messages::vote_ack const read (error, stream, ack.header);
	ASSERT_TRUE (error);
}

/*
 * A relay ack stops reading votes at the first one it cannot read: a vote framed in a version this node does not know makes the ack malformed, even when the bytes after that frame would read as a valid vote
 */
TEST (message, vote_relay_ack_unreadable_vote)
{
	nano::keypair key;
	auto const vote = nano::test::make_final_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 1 } });
	nano::messages::vote_relay_ack const ack{ nano::dev::network_params.network, 1, { vote } };
	auto const bytes = ack.to_bytes ();

	// The payload up to its vote count, then the vote's frame
	std::vector<uint8_t> prefix (bytes->begin () + nano::messages::message_header::size, bytes->end () - vote->serialized_size ());
	std::vector<uint8_t> const frame (bytes->end () - vote->serialized_size (), bytes->end ());

	// Two votes: a frame cut to its count and version 3, which this node cannot read, then the valid frame
	prefix.back () = 2;
	std::vector<uint8_t> payload = prefix;
	payload.push_back (frame[0]);
	payload.push_back (3);
	payload.insert (payload.end (), frame.begin (), frame.end ());

	bool error = false;
	nano::stream_reader stream{ payload };
	nano::messages::vote_relay_ack const read (error, stream, ack.header);
	ASSERT_TRUE (error);
}

/*
 * A vote request names the highest vote version its sender reads in the byte after the flags: version 1 unless set otherwise, a later version survives the round trip and logs as a number, and version 0 is malformed
 */
TEST (message, vote_req_version)
{
	nano::messages::vote_req req{ nano::dev::network_params.network, 1, { { nano::block_hash{ 42 }, nano::qualified_root{ nano::root{ 42 }, nano::block_hash{ 42 } } } } };

	// Version 1 by default, after the header, the message version, the id and the flags
	auto const offset = nano::messages::message_header::size + 1 + sizeof (uint64_t) + 1;
	ASSERT_EQ (nano::vote_version::v1, req.vote_version);
	ASSERT_EQ (1, req.to_bytes ()->at (offset));

	// Reads the bytes back as a request, giving nothing on error
	auto read = [] (std::vector<uint8_t> const & bytes) -> std::optional<nano::vote_version> {
		bool error = false;
		nano::stream_reader stream{ bytes };
		nano::messages::message_header header (error, stream);
		if (error)
		{
			return std::nullopt;
		}
		nano::messages::vote_req const request (error, stream, header);
		if (error || !stream.at_end ())
		{
			return std::nullopt;
		}
		return request.vote_version;
	};

	// A version past the ones this node knows survives the round trip
	req.vote_version = static_cast<nano::vote_version> (7);
	auto bytes = *req.to_bytes ();
	ASSERT_EQ (7, bytes.at (offset));
	ASSERT_EQ (static_cast<nano::vote_version> (7), read (bytes));

	// The log writes the version as a number, which a version past the ones this node knows needs
	ASSERT_NE (std::string::npos, nano::object_stream_adapters::to_json (req).find ("\"vote_version\":7"));

	// Version 0 is malformed
	bytes[offset] = 0;
	ASSERT_FALSE (read (bytes));
}

/*
 * A relay request names the highest vote version its sender reads in the byte after the flags: version 1 unless set otherwise, a later version survives the round trip and logs as a number, and version 0 is malformed
 */
TEST (message, vote_relay_req_version)
{
	nano::messages::vote_relay_req req{ nano::dev::network_params.network, 1, { { nano::block_hash{ 42 }, nano::qualified_root{ nano::root{ 42 }, nano::block_hash{ 42 } } } } };

	// Version 1 by default, after the header, the message version, the id and the flags
	auto const offset = nano::messages::message_header::size + 1 + sizeof (uint64_t) + 1;
	ASSERT_EQ (nano::vote_version::v1, req.vote_version);
	ASSERT_EQ (1, req.to_bytes ()->at (offset));

	// Reads the bytes back as a request, giving nothing on error
	auto read = [] (std::vector<uint8_t> const & bytes) -> std::optional<nano::vote_version> {
		bool error = false;
		nano::stream_reader stream{ bytes };
		nano::messages::message_header header (error, stream);
		if (error)
		{
			return std::nullopt;
		}
		nano::messages::vote_relay_req const request (error, stream, header);
		if (error || !stream.at_end ())
		{
			return std::nullopt;
		}
		return request.vote_version;
	};

	// A version past the ones this node knows survives the round trip
	req.vote_version = static_cast<nano::vote_version> (7);
	auto bytes = *req.to_bytes ();
	ASSERT_EQ (7, bytes.at (offset));
	ASSERT_EQ (static_cast<nano::vote_version> (7), read (bytes));

	// The log writes the version as a number, which a version past the ones this node knows needs
	ASSERT_NE (std::string::npos, nano::object_stream_adapters::to_json (req).find ("\"vote_version\":7"));

	// Version 0 is malformed
	bytes[offset] = 0;
	ASSERT_FALSE (read (bytes));
}

/*
 * A confirm_req names the highest vote version its sender reads where older nodes write the block type not_a_block: version 1 leaves the bytes as older nodes send them, and a request naming a later version reads back with it and logs it as a number
 */
TEST (message, confirm_req_vote_version)
{
	// Version 1 by default, in the bits older nodes read as not_a_block
	nano::messages::confirm_req const req{ nano::dev::network_params.network, nano::block_hash{ 1 }, nano::root{ 2 } };
	ASSERT_EQ (nano::vote_version::v1, req.header.vote_version ());
	ASSERT_EQ (nano::block_type::not_a_block, req.header.block_type ());

	// The same request naming version 2
	auto later = req;
	later.header.vote_version_set (static_cast<nano::vote_version> (2));
	auto const bytes = later.to_bytes ();

	// It reads back with the version it names, equal to itself and not to the request naming version 1
	bool error = false;
	nano::stream_reader stream{ *bytes };
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	nano::messages::confirm_req const read (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream.at_end ());
	ASSERT_EQ (static_cast<nano::vote_version> (2), read.header.vote_version ());
	ASSERT_TRUE (later == read);
	ASSERT_FALSE (req == read);

	// The log writes the version as a number, which a version past the ones this node knows needs
	ASSERT_NE (std::string::npos, nano::object_stream_adapters::to_json (later).find ("\"vote_version\":2"));
}

/*
 * A confirm_ack holds the version of its vote where older nodes write the block type not_a_block: a vote of version 1 leaves the bytes as older nodes send them,
 * zero, which RsNano sends, reads as version 1, and the payload does not read under a header naming any other version
 */
TEST (message, confirm_ack_vote_version)
{
	// Version 1, in the bits older nodes read as not_a_block
	nano::keypair key;
	nano::messages::confirm_ack const ack{ nano::dev::network_params.network, nano::test::make_final_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 1 } }) };
	ASSERT_EQ (nano::vote_version::v1, ack.header.vote_version ());
	ASSERT_EQ (nano::block_type::not_a_block, ack.header.block_type ());

	// Reads the payload under a header naming the given version, returning true on error
	auto const bytes = ack.to_bytes ();
	auto fails = [&] (unsigned version) {
		auto header = ack.header;
		header.vote_version_set (static_cast<nano::vote_version> (version));
		bool error = false;
		nano::stream_reader stream{ std::span{ *bytes }.subspan (nano::messages::message_header::size) };
		nano::messages::confirm_ack const read (error, stream, header);
		return error;
	};

	// Version 1 and zero read, every other value of the four bits does not: version 2 entries are longer, and the rest name no version this node reads
	ASSERT_FALSE (fails (1));
	ASSERT_FALSE (fails (0));
	for (unsigned version = 2; version <= 0xf; ++version)
	{
		ASSERT_TRUE (fails (version)) << version;
	}
}

/*
 * A vote_publish carries its flags and one framed vote, with the payload length in the header extensions: a vote sent by its representative's node reads back equal with no flag set
 */
TEST (message, vote_publish_serialization)
{
	nano::keypair key;
	auto const vote = nano::test::make_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 1 }, nano::block_hash{ 2 }, nano::block_hash{ 3 } });
	nano::messages::vote_publish const message{ nano::dev::network_params.network, vote };
	ASSERT_FALSE (message.rebroadcasted ());
	auto const bytes = message.to_bytes ();

	// The version, the flags, then the vote exactly as it frames itself
	std::vector<uint8_t> frame;
	{
		nano::stream_writer stream;
		vote->serialize (stream);
		frame = stream.release ();
	}
	ASSERT_EQ (nano::messages::message_header::size + 2 + frame.size (), bytes->size ());
	ASSERT_EQ (1, bytes->at (nano::messages::message_header::size));
	ASSERT_EQ (0, bytes->at (nano::messages::message_header::size + 1));
	ASSERT_TRUE (std::equal (frame.begin (), frame.end (), bytes->begin () + nano::messages::message_header::size + 2));

	// The header declares the payload length and the message reads back with the same vote
	bool error = false;
	nano::stream_reader stream{ *bytes };
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::messages::message_type::vote_publish, header.type);
	ASSERT_EQ (2 + frame.size (), header.payload_length_bytes ());
	nano::messages::vote_publish const read (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream.at_end ());
	ASSERT_FALSE (read.rebroadcasted ());
	ASSERT_EQ (*vote, *read.vote);
}

/*
 * A vote a peer passes on carries the rebroadcast flag, which survives the round trip
 */
TEST (message, vote_publish_rebroadcast)
{
	nano::keypair key;
	auto const vote = nano::test::make_final_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 1 } });
	auto const message = nano::messages::vote_publish::rebroadcast (nano::dev::network_params.network, vote);
	ASSERT_TRUE (message.rebroadcasted ());
	ASSERT_EQ (nano::messages::vote_publish::flag_rebroadcasted, message.flags);
	auto const bytes = message.to_bytes ();
	ASSERT_EQ (nano::messages::vote_publish::flag_rebroadcasted, bytes->at (nano::messages::message_header::size + 1));

	bool error = false;
	nano::stream_reader stream{ *bytes };
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	nano::messages::vote_publish const read (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream.at_end ());
	ASSERT_TRUE (read.rebroadcasted ());
	ASSERT_EQ (*vote, *read.vote);
}

/*
 * A vote_publish cut short anywhere, or carrying a vote in a version this node cannot read, is malformed, while bytes past the vote are left for fields of newer versions
 */
TEST (message, vote_publish_invalid)
{
	nano::keypair key;
	nano::messages::vote_publish const message{ nano::dev::network_params.network, nano::test::make_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 1 } }) };
	auto const bytes = message.to_bytes ();
	std::vector<uint8_t> const payload (bytes->begin () + nano::messages::message_header::size, bytes->end ());

	// Reads the payload under the message's header, returning true on error
	auto fails = [&message] (std::vector<uint8_t> const & payload) {
		bool error = false;
		nano::stream_reader stream{ payload };
		nano::messages::vote_publish const read (error, stream, message.header);
		return error;
	};
	ASSERT_FALSE (fails (payload));

	// Every length short of the whole payload fails
	for (std::size_t length = 0; length < payload.size (); ++length)
	{
		ASSERT_TRUE (fails (std::vector<uint8_t> (payload.begin (), payload.begin () + length))) << length;
	}

	// A vote version this node cannot read fails, the byte after the message version, the flags and the hash count
	auto unknown = payload;
	unknown[3] = 3;
	ASSERT_TRUE (fails (unknown));

	// Bytes past the vote are ignored
	auto longer = payload;
	longer.push_back (0xab);
	ASSERT_FALSE (fails (longer));
}

/*
 * Every vote message leads its payload with the version of its layout, which is 1 for all of them so far
 */
TEST (message, vote_messages_version)
{
	auto const & network = nano::dev::network_params.network;
	nano::keypair key;
	auto const vote = nano::test::make_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 1 } });
	std::vector<nano::qualified_hash> const blocks{ { nano::block_hash{ 42 }, nano::qualified_root{ nano::root{ 42 }, nano::block_hash{ 42 } } } };

	// One message of each kind
	std::vector<std::unique_ptr<nano::messages::message>> messages;
	messages.push_back (std::make_unique<nano::messages::vote_req> (network, 1, blocks));
	messages.push_back (std::make_unique<nano::messages::vote_ack> (network, 1, std::vector<std::shared_ptr<nano::vote>>{ vote }));
	messages.push_back (std::make_unique<nano::messages::vote_publish> (network, vote));
	messages.push_back (std::make_unique<nano::messages::vote_relay_req> (network, 1, blocks));
	messages.push_back (std::make_unique<nano::messages::vote_relay_ack> (network, 1, std::vector<std::shared_ptr<nano::vote>>{ vote }));

	// The first byte after the header is the version, and the log writes it as a number
	for (auto const & message : messages)
	{
		SCOPED_TRACE (nano::messages::to_string (message->type ()));
		ASSERT_EQ (1, message->to_bytes ()->at (nano::messages::message_header::size));
		ASSERT_NE (std::string::npos, nano::object_stream_adapters::to_json (*message).find ("\"version\":1"));
	}
}

/*
 * A confirm_ack carrying a version 2 vote names version 2 in its header and holds each hash with its compact root: it reads back equal under its own header
 */
TEST (message, confirm_ack_version_2)
{
	nano::keypair key;
	auto const vote = std::make_shared<nano::vote> (key.pub, key.prv, nano::vote::timestamp_max, nano::vote::duration_max, std::vector<nano::qualified_hash>{ { nano::block_hash{ 1 }, nano::qualified_root{ nano::root{ 7 }, nano::block_hash{ 7 } } } }, nano::vote_version::v2);
	nano::messages::confirm_ack const ack{ nano::dev::network_params.network, vote };
	ASSERT_EQ (nano::vote_version::v2, ack.header.vote_version ());

	// The payload is the version 2 body, sized by the header
	auto const bytes = ack.to_bytes ();
	ASSERT_EQ (nano::messages::message_header::size + nano::vote::body_size (1, nano::vote_version::v2), bytes->size ());
	bool error = false;
	nano::stream_reader stream{ *bytes };
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	ASSERT_EQ (bytes->size () - nano::messages::message_header::size, header.payload_length_bytes ());

	nano::messages::confirm_ack const read (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream.at_end ());
	ASSERT_EQ (*vote, *read.vote);
	ASSERT_FALSE (read.vote->validate ()); // validate returns false for a valid signature
}

/*
 * The acks carry votes of both versions side by side, each in a frame naming its own version
 */
TEST (message, vote_acks_mixed_versions)
{
	auto const & network = nano::dev::network_params.network;
	nano::keypair key;
	auto const first = nano::test::make_final_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 1 } });
	auto const second = std::make_shared<nano::vote> (key.pub, key.prv, nano::vote::timestamp_max, nano::vote::duration_max, std::vector<nano::qualified_hash>{ { nano::block_hash{ 2 }, nano::qualified_root{ nano::root{ 8 }, nano::block_hash{ 0 } } } }, nano::vote_version::v2);

	// A relay ack
	{
		nano::messages::vote_relay_ack const ack{ network, 1, { first, second } };
		auto const bytes = ack.to_bytes ();
		bool error = false;
		nano::stream_reader stream{ *bytes };
		nano::messages::message_header header (error, stream);
		ASSERT_FALSE (error);
		nano::messages::vote_relay_ack const read (error, stream, header);
		ASSERT_FALSE (error);
		ASSERT_TRUE (stream.at_end ());
		ASSERT_EQ (2, read.votes.size ());
		ASSERT_EQ (*first, *read.votes[0]);
		ASSERT_EQ (*second, *read.votes[1]);
		ASSERT_EQ (nano::vote_version::v1, read.votes[0]->version);
		ASSERT_EQ (nano::vote_version::v2, read.votes[1]->version);
	}

	// A vote ack
	{
		nano::messages::vote_ack const ack{ network, 1, { first, second } };
		auto const bytes = ack.to_bytes ();
		bool error = false;
		nano::stream_reader stream{ *bytes };
		nano::messages::message_header header (error, stream);
		ASSERT_FALSE (error);
		nano::messages::vote_ack const read (error, stream, header);
		ASSERT_FALSE (error);
		ASSERT_TRUE (stream.at_end ());
		ASSERT_EQ (2, read.votes.size ());
		ASSERT_EQ (*first, *read.votes[0]);
		ASSERT_EQ (*second, *read.votes[1]);
		ASSERT_EQ (nano::vote_version::v1, read.votes[0]->version);
		ASSERT_EQ (nano::vote_version::v2, read.votes[1]->version);
	}
}

/*
 * A vote_publish carries a version 2 vote in a frame naming version 2, and it reads back equal
 */
TEST (message, vote_publish_version_2)
{
	nano::keypair key;
	auto const vote = std::make_shared<nano::vote> (key.pub, key.prv, 0x1230, 2, std::vector<nano::qualified_hash>{ { nano::block_hash{ 1 }, nano::qualified_root{ nano::root{ 7 }, nano::block_hash{ 7 } } } }, nano::vote_version::v2);
	nano::messages::vote_publish const message{ nano::dev::network_params.network, vote };
	auto const bytes = message.to_bytes ();

	// The message version and the flags, then the frame naming one hash and version 2
	ASSERT_EQ (1, bytes->at (nano::messages::message_header::size + 2));
	ASSERT_EQ (2, bytes->at (nano::messages::message_header::size + 3));

	bool error = false;
	nano::stream_reader stream{ *bytes };
	nano::messages::message_header header (error, stream);
	ASSERT_FALSE (error);
	nano::messages::vote_publish const read (error, stream, header);
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream.at_end ());
	ASSERT_EQ (*vote, *read.vote);
}

/*
 * A message header keeps its bytes on the wire: the network in big endian, the three protocol versions, the type, and the extensions in little endian
 */
TEST (message, header_known_answer)
{
	// A header whose extensions have two different bytes, so another byte order shows
	nano::messages::message_header header{ nano::dev::network_params.network, nano::messages::message_type::keepalive };
	header.version_max = 0x18;
	header.version_using = 0x17;
	header.version_min = 0x16;
	header.extensions = 0x1234;
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		header.serialize (stream);
		bytes = stream.release ();
	}

	// 'R' 'A' names the dev network, then one byte per version and for the type, then the low byte of the extensions first
	ASSERT_EQ ("5241181716023412", nano::test::to_hex (bytes));

	// The same bytes read back as the same header
	nano::stream_reader stream{ bytes };
	auto error = false;
	nano::messages::message_header const parsed{ error, stream };
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::network_type::nano_dev_network, parsed.network);
	ASSERT_EQ (0x18, parsed.version_max);
	ASSERT_EQ (0x17, parsed.version_using);
	ASSERT_EQ (0x16, parsed.version_min);
	ASSERT_EQ (nano::messages::message_type::keepalive, parsed.type);
	ASSERT_EQ (0x1234, parsed.extensions.to_ulong ());
}

/*
 * Every message type keeps its byte on the wire, which the known-answer tests build their headers from
 */
TEST (message, type_known_answer)
{
	// The types in order, 0x09 having been retired
	ASSERT_EQ (0x00, static_cast<uint8_t> (nano::messages::message_type::invalid));
	ASSERT_EQ (0x01, static_cast<uint8_t> (nano::messages::message_type::not_a_type));
	ASSERT_EQ (0x02, static_cast<uint8_t> (nano::messages::message_type::keepalive));
	ASSERT_EQ (0x03, static_cast<uint8_t> (nano::messages::message_type::publish));
	ASSERT_EQ (0x04, static_cast<uint8_t> (nano::messages::message_type::confirm_req));
	ASSERT_EQ (0x05, static_cast<uint8_t> (nano::messages::message_type::confirm_ack));
	ASSERT_EQ (0x06, static_cast<uint8_t> (nano::messages::message_type::bulk_pull));
	ASSERT_EQ (0x07, static_cast<uint8_t> (nano::messages::message_type::bulk_push));
	ASSERT_EQ (0x08, static_cast<uint8_t> (nano::messages::message_type::frontier_req));
	ASSERT_EQ (0x0a, static_cast<uint8_t> (nano::messages::message_type::node_id_handshake));
	ASSERT_EQ (0x0b, static_cast<uint8_t> (nano::messages::message_type::bulk_pull_account));
	ASSERT_EQ (0x0c, static_cast<uint8_t> (nano::messages::message_type::telemetry_req));
	ASSERT_EQ (0x0d, static_cast<uint8_t> (nano::messages::message_type::telemetry_ack));
	ASSERT_EQ (0x0e, static_cast<uint8_t> (nano::messages::message_type::asc_pull_req));
	ASSERT_EQ (0x0f, static_cast<uint8_t> (nano::messages::message_type::asc_pull_ack));
	ASSERT_EQ (0x10, static_cast<uint8_t> (nano::messages::message_type::vote_req));
	ASSERT_EQ (0x11, static_cast<uint8_t> (nano::messages::message_type::vote_ack));
	ASSERT_EQ (0x12, static_cast<uint8_t> (nano::messages::message_type::vote_publish));
	ASSERT_EQ (0x13, static_cast<uint8_t> (nano::messages::message_type::vote_relay_req));
	ASSERT_EQ (0x14, static_cast<uint8_t> (nano::messages::message_type::vote_relay_ack));
}

/*
 * A keepalive keeps its bytes on the wire: each peer is its IPv6 address in network order followed by its port in little endian
 */
TEST (message, keepalive_known_answer)
{
	// One peer whose port has two different bytes, the other seven slots stay unspecified
	nano::messages::keepalive message{ nano::dev::network_params.network };
	message.peers[0] = nano::endpoint{ boost::asio::ip::make_address_v6 ("::ffff:10.0.0.1"), 0x1234 };

	// Eight peers of 18 bytes each
	auto const expected = header_hex (nano::messages::message_type::keepalive, "0000")
	+ "00000000000000000000FFFF0A000001" // address of the first peer
	+ "3412" // its port, low byte first
	+ std::string (7 * 36, '0'); // the unspecified peers
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * A publish keeps its bytes on the wire: the block type sits in the second byte of the header extensions and the block follows
 */
TEST (message, publish_known_answer)
{
	// Work is not checked here, so the block can carry a fixed work value
	nano::work_thresholds const no_work{ 0, 0, 0 };
	nano::network_constants const network{ no_work, nano::network_type::nano_dev_network };
	nano::messages::publish message{ network, fixed_state_block () };

	// Block type 6 is a state block
	auto const expected = header_hex (nano::messages::message_type::publish, "0006") + fixed_state_block_hex ();
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected, network));
}

/*
 * A confirm_req keeps its bytes on the wire: the header extensions hold the vote version and the pair count, and each pair is a hash followed by its root
 */
TEST (message, confirm_req_known_answer)
{
	// One pair, final votes only
	std::vector<std::pair<nano::block_hash, nano::root>> const pairs{ { nano::block_hash{ std::string (64, '1') }, nano::root{ nano::uint256_union{ std::string (64, '2') } } } };
	nano::messages::confirm_req message{ nano::dev::network_params.network, pairs };

	// Extensions 0x1100: one pair in the top four bits, vote version 1 in the four below
	auto const expected = header_hex (nano::messages::message_type::confirm_req, "0011")
	+ std::string (64, '1') // hash
	+ std::string (64, '2'); // root
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * A confirm_ack keeps its bytes on the wire: the header extensions hold the vote version and the hash count, and the vote's body follows without a frame
 */
TEST (message, confirm_ack_known_answer)
{
	// A vote over one hash
	nano::messages::confirm_ack message{ nano::dev::network_params.network, fixed_vote ({ nano::block_hash{ std::string (64, '1') } }) };

	// Extensions 0x1100: one hash in the top four bits, vote version 1 in the four below
	auto const expected = header_hex (nano::messages::message_type::confirm_ack, "0011") + fixed_vote_body_hex (std::string (64, '1'));
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * A confirm_ack with a version 2 vote keeps its bytes on the wire: the header names version 2 where it names version 1 otherwise, and the body holds each hash followed by the compact form of its root
 */
TEST (message, confirm_ack_known_answer_version_2)
{
	// A version 2 vote over one hash at another block's root, its previous block
	std::vector<nano::qualified_hash> const hashes{ { nano::block_hash{ std::string (64, '1') }, nano::qualified_root{ nano::root{ nano::uint256_union{ std::string (64, '4') } }, nano::block_hash{ std::string (64, '4') } } } };
	nano::messages::confirm_ack message{ nano::dev::network_params.network, fixed_vote (hashes, nano::vote_version::v2) };

	// Extensions 0x1200: one hash in the top four bits, vote version 2 in the four below; the hash is followed by its root with flag 0
	auto const expected = header_hex (nano::messages::message_type::confirm_ack, "0012") + fixed_vote_body_hex (std::string (64, '1') + std::string (64, '4') + "00");
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * A bulk_pull with a count keeps its bytes on the wire: the count sits in an eight byte block, after a zero byte, in little endian
 */
TEST (message, bulk_pull_known_answer)
{
	// A count of four different bytes, announced by the header flag
	nano::messages::bulk_pull message{ nano::dev::network_params.network };
	message.start = nano::hash_or_account{ nano::uint256_union{ std::string (64, '1') } };
	message.end = nano::block_hash{ std::string (64, '2') };
	message.count = 0x01020304;
	message.set_count_present (true);

	// Extensions 0x0001 is the count flag
	auto const expected = header_hex (nano::messages::message_type::bulk_pull, "0100")
	+ std::string (64, '1') // start
	+ std::string (64, '2') // end
	+ "00" // always zero
	+ "04030201" // count, low byte first
	+ "000000"; // unused
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * A bulk_pull whose count block does not start with a zero byte is refused
 */
TEST (message, bulk_pull_count_leading_byte)
{
	// A bulk_pull with a count, its count block starting with 01 where a zero byte belongs
	auto const bytes = header_hex (nano::messages::message_type::bulk_pull, "0100")
	+ std::string (64, '1') // start
	+ std::string (64, '2') // end
	+ "01" // not zero
	+ "04030201" // count, low byte first
	+ "000000"; // unused

	// The message does not parse
	ASSERT_EQ (nano::to_string (nano::deserialize_message_status::invalid_bulk_pull_message), reserialized_hex (bytes));
}

/*
 * A bulk_pull_account keeps its bytes on the wire: the account, the minimum amount in big endian and the flags
 */
TEST (message, bulk_pull_account_known_answer)
{
	// An amount of eight different bytes
	nano::messages::bulk_pull_account message{ nano::dev::network_params.network };
	message.account = nano::account{ std::string (64, 'A') };
	message.minimum_amount = nano::amount{ 0x0102'0304'0506'0708 };
	message.flags = nano::messages::bulk_pull_account_flags::pending_address_only;

	auto const expected = header_hex (nano::messages::message_type::bulk_pull_account, "0000")
	+ std::string (64, 'A') // account
	+ "00000000000000000102030405060708" // minimum amount, high byte first
	+ "01"; // flags
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * A frontier_req keeps its bytes on the wire: the start account, then the age and the count in little endian
 */
TEST (message, frontier_req_known_answer)
{
	// An age and a count of four different bytes each
	nano::messages::frontier_req message{ nano::dev::network_params.network };
	message.start = nano::account{ std::string (64, 'A') };
	message.age = 0x01020304;
	message.count = 0x05060708;

	auto const expected = header_hex (nano::messages::message_type::frontier_req, "0000")
	+ std::string (64, 'A') // start
	+ "04030201" // age, low byte first
	+ "08070605"; // count, low byte first
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * A node_id_handshake keeps its bytes on the wire: the query's cookie, then the response with its capabilities and reserved field in big endian
 */
TEST (message, node_id_handshake_known_answer)
{
	// A query together with a version 3 response of fixed fields, signature included
	nano::messages::node_id_handshake::query_payload query;
	query.cookie = nano::uint256_union{ std::string (64, '1') };
	nano::messages::node_id_handshake::response_payload response;
	response.node_id = nano::account{ std::string (64, 'A') };
	response.ext = nano::messages::node_id_handshake::response_payload::v3_payload{ nano::uint256_union{ std::string (64, '2') }, nano::block_hash{ std::string (64, '3') }, nano::node_capabilities::topo_index, /* reserved */ 0x0102'0304'0506'0708 };
	response.signature = fixed_signature ();
	nano::messages::node_id_handshake message{ nano::dev::network_params.network, query, response };

	// Extensions 0x000b: the query flag, the response flag and the version 3 flag
	auto const expected = header_hex (nano::messages::message_type::node_id_handshake, "0B00")
	+ std::string (64, '1') // cookie
	+ std::string (64, 'A') // node id
	+ std::string (64, '2') // salt
	+ std::string (64, '3') // genesis
	+ "0000000000000004" // capabilities, high byte first
	+ "0102030405060708" // reserved, high byte first
	+ fixed_signature_hex ();
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * A node_id_handshake response signs the query's cookie, then in version 2 and 3 its salt and genesis, and in version 3 its capabilities and reserved field in big endian: a signature over those bytes, put together here, is the one the response makes and the one it accepts
 */
TEST (message, node_id_handshake_signed_known_answer)
{
	// The node's key and the fields it signs, each counting up byte by byte so that a field written backwards shows
	nano::keypair const key;
	std::string const cookie_hex{ "000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F" };
	std::string const salt_hex{ "202122232425262728292A2B2C2D2E2F303132333435363738393A3B3C3D3E3F" };
	std::string const genesis_hex{ "404142434445464748494A4B4C4D4E4F505152535455565758595A5B5C5D5E5F" };
	nano::uint256_union const cookie{ cookie_hex };
	nano::uint256_union const salt{ salt_hex };
	nano::block_hash const genesis{ genesis_hex };

	// Signs a response with the given extension and checks the signature against the bytes put together here, in both directions
	auto check = [&] (auto const & ext, std::string const & signed_hex) {
		nano::messages::node_id_handshake::response_payload response;
		response.node_id = key.pub;
		response.ext = ext;
		auto const signed_bytes = nano::test::from_hex (signed_hex);

		// The signature the response makes holds over those bytes
		response.sign (cookie, key);
		ASSERT_FALSE (nano::validate_message (key.pub, signed_bytes.data (), signed_bytes.size (), response.signature)); // validate_message returns false for a valid signature

		// A signature made over those bytes is one the response accepts
		response.signature = nano::sign_message (key.prv, key.pub, signed_bytes.data (), signed_bytes.size ());
		ASSERT_TRUE (response.validate (cookie));
	};

	// Version 1 signs the cookie alone
	check (std::monostate{}, cookie_hex);

	// Version 2 adds the salt and the genesis
	check (nano::messages::node_id_handshake::response_payload::v2_payload{ salt, genesis }, cookie_hex + salt_hex + genesis_hex);

	// Version 3 adds the capabilities and the reserved field, high byte first
	auto const capabilities = nano::node_capabilities_flags{ nano::node_capabilities::topo_index } | nano::node_capabilities_flags{ nano::node_capabilities::vote_relay };
	check (nano::messages::node_id_handshake::response_payload::v3_payload{ salt, genesis, capabilities, /* reserved */ 0x1112'1314'1516'1718 }, cookie_hex + salt_hex + genesis_hex + "000000000000000C" + "1112131415161718");
}

/*
 * A telemetry_ack keeps its bytes on the wire: the header extensions hold the payload length, and every multi-byte field is big endian
 */
TEST (message, telemetry_ack_known_answer)
{
	// Version 2 data in which every field has its own bytes, followed by three bytes this node does not know
	nano::messages::telemetry_data data;
	data.signature = fixed_signature ();
	data.node_id = nano::account{ std::string (64, 'A') };
	data.block_count = 0x0102'0304'0506'0708;
	data.cemented_count = 0x1112'1314'1516'1718;
	data.unchecked_count = 0x2122'2324'2526'2728;
	data.account_count = 0x3132'3334'3536'3738;
	data.bandwidth_cap = 0x4142'4344'4546'4748;
	data.peer_count = 0x5152'5354;
	data.protocol_version = 0x61;
	data.uptime = 0x7172'7374'7576'7778;
	data.genesis_block = nano::block_hash{ std::string (64, '1') };
	data.major_version = 0x81;
	data.minor_version = 0x82;
	data.patch_version = 0x83;
	data.pre_release_version = 0x84;
	data.maker = nano::messages::telemetry_maker::rs_nano;
	data.timestamp = std::chrono::system_clock::time_point{ std::chrono::milliseconds{ 0x0000'0102'0304'0506 } };
	data.active_difficulty = 0x9192'9394'9596'9798;
	data.database_backend = nano::messages::telemetry_database_backend::lmdb;
	data.confirmation_latency_ms_p50 = 0xa1a2'a3a4;
	data.confirmation_latency_ms_p90 = 0xb1b2'b3b4;
	data.confirmation_latency_ms_p99 = 0xc1c2'c3c4;
	data.bootstrap_status = nano::messages::telemetry_bootstrap_status::synced;
	data.unknown_data = { 0xaa, 0xbb, 0xcc };
	nano::messages::telemetry_ack message{ nano::dev::network_params.network, data };

	// Extensions 0x00db: a payload of 219 bytes
	auto const expected = header_hex (nano::messages::message_type::telemetry_ack, "DB00")
	+ fixed_signature_hex ()
	+ std::string (64, 'A') // node id
	+ "0102030405060708" // block count
	+ "1112131415161718" // cemented count
	+ "2122232425262728" // unchecked count
	+ "3132333435363738" // account count
	+ "4142434445464748" // bandwidth cap
	+ "51525354" // peer count
	+ "61" // protocol version
	+ "7172737475767778" // uptime
	+ std::string (64, '1') // genesis block
	+ "81828384" // major, minor, patch and pre-release version
	+ "03" // maker
	+ "0000010203040506" // timestamp in milliseconds
	+ "9192939495969798" // active difficulty
	+ "01" // database backend
	+ "A1A2A3A4" // confirmation latency p50
	+ "B1B2B3B4" // confirmation latency p90
	+ "C1C2C3C4" // confirmation latency p99
	+ "02" // bootstrap status
	+ "AABBCC"; // unknown data
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * An asc_pull_req for blocks keeps its bytes on the wire: the header extensions hold the length of what follows the type and the id, in little endian, and the id is big endian
 */
TEST (message, asc_pull_req_known_answer_blocks)
{
	// A request for 127 blocks from a block hash
	nano::messages::asc_pull_req message{ nano::dev::network_params.network };
	message.id = 0x0102'0304'0506'0708;
	message.type = nano::messages::asc_pull_type::blocks;
	message.payload = nano::messages::asc_pull_req::blocks_payload{ .start = nano::hash_or_account{ nano::uint256_union{ std::string (64, '1') } }, .count = 0x7f, .start_type = nano::messages::asc_pull_req::hash_type::block };

	// Extensions 0x0022: 34 bytes follow the type and the id
	auto const expected = header_hex (nano::messages::message_type::asc_pull_req, "2200")
	+ "01" // type
	+ "0102030405060708" // id, high byte first
	+ std::string (64, '1') // start
	+ "7F" // count
	+ "01"; // start is a block hash
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * An asc_pull_req for account info keeps its bytes on the wire: the target and a byte saying what the target is
 */
TEST (message, asc_pull_req_known_answer_account_info)
{
	// A request naming its target by account
	nano::messages::asc_pull_req message{ nano::dev::network_params.network };
	message.id = 0x0102'0304'0506'0708;
	message.type = nano::messages::asc_pull_type::account_info;
	message.payload = nano::messages::asc_pull_req::account_info_payload{ .target = nano::hash_or_account{ nano::uint256_union{ std::string (64, 'A') } }, .target_type = nano::messages::asc_pull_req::hash_type::account };

	// Extensions 0x0021: 33 bytes follow the type and the id
	auto const expected = header_hex (nano::messages::message_type::asc_pull_req, "2100")
	+ "02" // type
	+ "0102030405060708" // id, high byte first
	+ std::string (64, 'A') // target
	+ "00"; // target is an account
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * An asc_pull_req for frontiers keeps its bytes on the wire: the start account and the count in big endian
 */
TEST (message, asc_pull_req_known_answer_frontiers)
{
	// A count of two different bytes
	nano::messages::asc_pull_req message{ nano::dev::network_params.network };
	message.id = 0x0102'0304'0506'0708;
	message.type = nano::messages::asc_pull_type::frontiers;
	message.payload = nano::messages::asc_pull_req::frontiers_payload{ .start = nano::account{ std::string (64, 'A') }, .count = 0x0102 };

	// Extensions 0x0022: 34 bytes follow the type and the id
	auto const expected = header_hex (nano::messages::message_type::asc_pull_req, "2200")
	+ "03" // type
	+ "0102030405060708" // id, high byte first
	+ std::string (64, 'A') // start
	+ "0102"; // count, high byte first
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * An asc_pull_req for random blocks keeps its bytes on the wire: the hashes, ended by a zero hash
 */
TEST (message, asc_pull_req_known_answer_blocks_random)
{
	// A request naming two blocks
	nano::messages::asc_pull_req message{ nano::dev::network_params.network };
	message.id = 0x0102'0304'0506'0708;
	message.type = nano::messages::asc_pull_type::blocks_random;
	message.payload = nano::messages::asc_pull_req::blocks_random_payload{ .hashes = { nano::block_hash{ std::string (64, '1') }, nano::block_hash{ std::string (64, '2') } } };

	// Extensions 0x0060: 96 bytes follow the type and the id
	auto const expected = header_hex (nano::messages::message_type::asc_pull_req, "6000")
	+ "04" // type
	+ "0102030405060708" // id, high byte first
	+ std::string (64, '1') // first hash
	+ std::string (64, '2') // second hash
	+ std::string (64, '0'); // terminator
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * An asc_pull_req for the topological index keeps its bytes on the wire: the start height in big endian with its hash, then the count in big endian
 */
TEST (message, asc_pull_req_known_answer_topo_index)
{
	// A start height of eight different bytes and a count of two
	nano::messages::asc_pull_req message{ nano::dev::network_params.network };
	message.id = 0x0102'0304'0506'0708;
	message.type = nano::messages::asc_pull_type::topo_index;
	message.payload = nano::messages::asc_pull_req::topo_index_payload{ .start = nano::topo_key{ 0x1112'1314'1516'1718, nano::block_hash{ std::string (64, '1') } }, .count = 0x0102 };

	// Extensions 0x002a: 42 bytes follow the type and the id
	auto const expected = header_hex (nano::messages::message_type::asc_pull_req, "2A00")
	+ "05" // type
	+ "0102030405060708" // id, high byte first
	+ "1112131415161718" // start height, high byte first
	+ std::string (64, '1') // start hash
	+ "0102"; // count, high byte first
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * An asc_pull_ack with blocks keeps its bytes on the wire: each block after its type byte, ended by the type of no block, with the length in the header extensions in little endian
 */
TEST (message, asc_pull_ack_known_answer_blocks)
{
	// A legacy block and a state block, which makes the payload longer than one byte can count
	nano::messages::asc_pull_ack message{ nano::dev::network_params.network };
	message.id = 0x0102'0304'0506'0708;
	message.type = nano::messages::asc_pull_type::blocks;
	message.payload = nano::messages::asc_pull_ack::blocks_payload{ .blocks = { fixed_send_block (), fixed_state_block () } };

	// Extensions 0x0173: 371 bytes follow the type and the id
	auto const expected = header_hex (nano::messages::message_type::asc_pull_ack, "7301")
	+ "01" // type
	+ "0102030405060708" // id, high byte first
	+ "02" // a send block follows
	+ fixed_send_block_hex ()
	+ "06" // a state block follows
	+ fixed_state_block_hex ()
	+ "01"; // no block follows
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * An asc_pull_ack with account info keeps its bytes on the wire: the block count and the confirmation height are big endian
 */
TEST (message, asc_pull_ack_known_answer_account_info)
{
	// A block count and a confirmation height of eight different bytes each
	nano::messages::asc_pull_ack message{ nano::dev::network_params.network };
	message.id = 0x0102'0304'0506'0708;
	message.type = nano::messages::asc_pull_type::account_info;
	message.payload = nano::messages::asc_pull_ack::account_info_payload{ .account = nano::account{ std::string (64, 'A') }, .account_open = nano::block_hash{ std::string (64, '1') }, .account_head = nano::block_hash{ std::string (64, '2') }, .account_block_count = 0x0102'0304'0506'0708, .account_conf_frontier = nano::block_hash{ std::string (64, '3') }, .account_conf_height = 0x1112'1314'1516'1718 };

	// Extensions 0x0090: 144 bytes follow the type and the id
	auto const expected = header_hex (nano::messages::message_type::asc_pull_ack, "9000")
	+ "02" // type
	+ "0102030405060708" // id, high byte first
	+ std::string (64, 'A') // account
	+ std::string (64, '1') // open block
	+ std::string (64, '2') // head block
	+ "0102030405060708" // block count, high byte first
	+ std::string (64, '3') // confirmed frontier
	+ "1112131415161718"; // confirmed height, high byte first
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * An asc_pull_ack with frontiers keeps its bytes on the wire: each account with its frontier hash, ended by a zero pair
 */
TEST (message, asc_pull_ack_known_answer_frontiers)
{
	// One frontier
	nano::messages::asc_pull_ack message{ nano::dev::network_params.network };
	message.id = 0x0102'0304'0506'0708;
	message.type = nano::messages::asc_pull_type::frontiers;
	message.payload = nano::messages::asc_pull_ack::frontiers_payload{ .frontiers = { { nano::account{ std::string (64, 'A') }, nano::block_hash{ std::string (64, '1') } } } };

	// Extensions 0x0080: 128 bytes follow the type and the id
	auto const expected = header_hex (nano::messages::message_type::asc_pull_ack, "8000")
	+ "03" // type
	+ "0102030405060708" // id, high byte first
	+ std::string (64, 'A') // account
	+ std::string (64, '1') // frontier
	+ std::string (128, '0'); // terminator
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * An asc_pull_ack with topological index entries keeps its bytes on the wire: each height in big endian with its hash, ended by a zero entry
 */
TEST (message, asc_pull_ack_known_answer_topo_index)
{
	// One entry whose height has eight different bytes
	nano::messages::asc_pull_ack message{ nano::dev::network_params.network };
	message.id = 0x0102'0304'0506'0708;
	message.type = nano::messages::asc_pull_type::topo_index;
	message.payload = nano::messages::asc_pull_ack::topo_index_payload{ .entries = { nano::topo_key{ 0x1112'1314'1516'1718, nano::block_hash{ std::string (64, '1') } } } };

	// Extensions 0x0050: 80 bytes follow the type and the id
	auto const expected = header_hex (nano::messages::message_type::asc_pull_ack, "5000")
	+ "05" // type
	+ "0102030405060708" // id, high byte first
	+ "1112131415161718" // height, high byte first
	+ std::string (64, '1') // hash
	+ std::string (80, '0'); // terminator
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * A vote_relay_req keeps its bytes on the wire: the id is big endian, each requested block carries its root with a flag byte, and the representatives follow their count
 */
TEST (message, vote_relay_req_known_answer)
{
	// Both root shapes and one representative, any vote wanted
	nano::messages::vote_relay_req message{ nano::dev::network_params.network, /* id */ 0x0102'0304'0506'0708, fixed_qualified_hashes (), std::vector<nano::account>{ nano::account{ std::string (64, 'A') } }, nano::vote_finality::any };

	// Extensions 0x00af: a payload of 175 bytes
	auto const expected = header_hex (nano::messages::message_type::vote_relay_req, "AF00")
	+ "01" // message version
	+ "0102030405060708" // id, high byte first
	+ "01" // flags: non-final votes included
	+ "01" // highest vote version read
	+ "02" // requested blocks
	+ fixed_qualified_hashes_hex ()
	+ "01" // representatives
	+ std::string (64, 'A');
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * A vote_relay_ack keeps its bytes on the wire: the id is big endian and each vote is framed with its hash count and version
 */
TEST (message, vote_relay_ack_known_answer)
{
	// The last ack of a request, with one vote over one hash
	auto const message = nano::messages::vote_relay_ack::completion (nano::dev::network_params.network, /* id */ 0x0102'0304'0506'0708, std::vector<std::shared_ptr<nano::vote>>{ fixed_vote ({ nano::block_hash{ std::string (64, '1') } }) });

	// Extensions 0x0095: a payload of 149 bytes
	auto const expected = header_hex (nano::messages::message_type::vote_relay_ack, "9500")
	+ "01" // message version
	+ "0102030405060708" // id, high byte first
	+ "02" // flags: last ack of the request
	+ "01" // votes
	+ "01" // hashes in the vote
	+ "01" // vote version
	+ fixed_vote_body_hex (std::string (64, '1'));
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * A vote_req keeps its bytes on the wire: the id is big endian and each requested block carries its root with a flag byte
 */
TEST (message, vote_req_known_answer)
{
	// Both root shapes, any vote wanted
	nano::messages::vote_req message{ nano::dev::network_params.network, /* id */ 0x0102'0304'0506'0708, fixed_qualified_hashes (), nano::vote_finality::any };

	// Extensions 0x008e: a payload of 142 bytes
	auto const expected = header_hex (nano::messages::message_type::vote_req, "8E00")
	+ "01" // message version
	+ "0102030405060708" // id, high byte first
	+ "01" // flags: non-final votes included
	+ "01" // highest vote version read
	+ "02" // requested blocks
	+ fixed_qualified_hashes_hex ();
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * A vote_ack keeps its bytes on the wire: the id is big endian and each vote is framed with its hash count and version
 */
TEST (message, vote_ack_known_answer)
{
	// One vote over one hash
	nano::messages::vote_ack message{ nano::dev::network_params.network, /* id */ 0x0102'0304'0506'0708, std::vector<std::shared_ptr<nano::vote>>{ fixed_vote ({ nano::block_hash{ std::string (64, '1') } }) } };

	// Extensions 0x0095: a payload of 149 bytes
	auto const expected = header_hex (nano::messages::message_type::vote_ack, "9500")
	+ "01" // message version
	+ "0102030405060708" // id, high byte first
	+ "00" // flags
	+ "01" // votes
	+ "01" // hashes in the vote
	+ "01" // vote version
	+ fixed_vote_body_hex (std::string (64, '1'));
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * A vote_publish keeps its bytes on the wire: the version and the flags, then the vote framed with its hash count and version
 */
TEST (message, vote_publish_known_answer)
{
	// A rebroadcast vote over two hashes
	auto const message = nano::messages::vote_publish::rebroadcast (nano::dev::network_params.network, fixed_vote ({ nano::block_hash{ std::string (64, '1') }, nano::block_hash{ std::string (64, '2') } }));

	// Extensions 0x00ac: a payload of 172 bytes
	auto const expected = header_hex (nano::messages::message_type::vote_publish, "AC00")
	+ "01" // message version
	+ "01" // flags: rebroadcast
	+ "02" // hashes in the vote
	+ "01" // vote version
	+ fixed_vote_body_hex (std::string (64, '1') + std::string (64, '2'));
	ASSERT_EQ (expected, nano::test::to_hex (*message.to_bytes ()));

	// The same bytes parse back into the same message
	ASSERT_EQ (expected, reserialized_hex (expected));
}

/*
 * A keepalive cut short inside a peer's address fails to read and leaves that address's bytes in the stream, without taking a port out of them
 */
TEST (message, keepalive_cut_inside_address)
{
	// The payload of a keepalive, cut four bytes into its second peer's address
	nano::messages::keepalive const original{ nano::dev::network_params.network };
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		original.serialize (stream);
		bytes = stream.release ();
	}
	auto const peer_size = 16 + 2; // A peer is its address and its port
	auto const payload = std::span{ bytes }.subspan (nano::messages::message_header::size, peer_size + 4);

	// The read fails and the four bytes of the cut address stay unread
	nano::stream_reader stream{ payload };
	nano::messages::keepalive read{ nano::dev::network_params.network };
	ASSERT_TRUE (read.deserialize (stream));
	ASSERT_EQ (4, stream.remaining ());
}
