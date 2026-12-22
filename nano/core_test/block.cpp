#include <nano/lib/block_uniquer.hpp>
#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/object_stream_adapters.hpp>
#include <nano/lib/stream.hpp>
#include <nano/lib/work_version.hpp>
#include <nano/messages/messages.hpp>
#include <nano/node/endpoint.hpp>
#include <nano/secure/network_params.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <boost/property_tree/json_parser.hpp>

#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace
{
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
}

TEST (transaction_block, empty)
{
	nano::keypair key1;
	nano::block_builder builder;
	auto block = builder
				 .send ()
				 .previous (0)
				 .destination (1)
				 .balance (13)
				 .sign (key1.prv, key1.pub)
				 .work (2)
				 .build ();
	auto hash (block->hash ());
	ASSERT_FALSE (nano::validate_message (key1.pub, hash, block->signature));
	block->signature.bytes[32] ^= 0x1;
	ASSERT_TRUE (nano::validate_message (key1.pub, hash, block->signature));
}

TEST (block, send_serialize)
{
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (0)
				  .destination (1)
				  .balance (2)
				  .sign (nano::keypair ().prv, 4)
				  .work (5)
				  .build ();
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream1;
		block1->serialize (stream1);
		bytes = stream1.release ();
	}
	auto data (bytes.data ());
	auto size (bytes.size ());
	ASSERT_NE (nullptr, data);
	ASSERT_NE (0, size);
	nano::stream_reader stream2{ bytes };
	nano::send_block block2 (stream2);
	ASSERT_EQ (*block1, block2);
}

TEST (block, send_serialize_json)
{
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (0)
				  .destination (1)
				  .balance (2)
				  .sign (nano::keypair ().prv, 4)
				  .work (5)
				  .build ();
	std::string string1;
	block1->serialize_json (string1);
	ASSERT_NE (0, string1.size ());
	boost::property_tree::ptree tree1;
	std::stringstream istream (string1);
	boost::property_tree::read_json (istream, tree1);
	nano::send_block block2 (tree1);
	ASSERT_EQ (*block1, block2);
}

TEST (block, receive_serialize)
{
	nano::block_builder builder;
	auto block1 = builder
				  .receive ()
				  .previous (0)
				  .source (1)
				  .sign (nano::keypair ().prv, 3)
				  .work (4)
				  .build ();
	nano::keypair key1;
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream1;
		block1->serialize (stream1);
		bytes = stream1.release ();
	}
	nano::stream_reader stream2{ bytes };
	nano::receive_block block2 (stream2);
	ASSERT_EQ (*block1, block2);
}

TEST (block, receive_serialize_json)
{
	nano::block_builder builder;
	auto block1 = builder
				  .receive ()
				  .previous (0)
				  .source (1)
				  .sign (nano::keypair ().prv, 3)
				  .work (4)
				  .build ();
	std::string string1;
	block1->serialize_json (string1);
	ASSERT_NE (0, string1.size ());
	boost::property_tree::ptree tree1;
	std::stringstream istream (string1);
	boost::property_tree::read_json (istream, tree1);
	nano::receive_block block2 (tree1);
	ASSERT_EQ (*block1, block2);
}

TEST (block, open_serialize_json)
{
	nano::block_builder builder;
	auto block1 = builder
				  .open ()
				  .source (0)
				  .representative (1)
				  .account (0)
				  .sign (nano::keypair ().prv, 0)
				  .work (0)
				  .build ();
	std::string string1;
	block1->serialize_json (string1);
	ASSERT_NE (0, string1.size ());
	boost::property_tree::ptree tree1;
	std::stringstream istream (string1);
	boost::property_tree::read_json (istream, tree1);
	nano::open_block block2 (tree1);
	ASSERT_EQ (*block1, block2);
}

TEST (block, change_serialize_json)
{
	nano::block_builder builder;
	auto block1 = builder
				  .change ()
				  .previous (0)
				  .representative (1)
				  .sign (nano::keypair ().prv, 3)
				  .work (4)
				  .build ();
	std::string string1;
	block1->serialize_json (string1);
	ASSERT_NE (0, string1.size ());
	boost::property_tree::ptree tree1;
	std::stringstream istream (string1);
	boost::property_tree::read_json (istream, tree1);
	nano::change_block block2 (tree1);
	ASSERT_EQ (*block1, block2);
}

TEST (send_block, deserialize)
{
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (0)
				  .destination (1)
				  .balance (2)
				  .sign (nano::keypair ().prv, 4)
				  .work (5)
				  .build ();
	ASSERT_EQ (block1->hash (), block1->hash ());
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream1;
		block1->serialize (stream1);
		bytes = stream1.release ();
	}
	ASSERT_EQ (nano::send_block::size, bytes.size ());
	nano::stream_reader stream2{ bytes };
	nano::send_block block2 (stream2);
	ASSERT_EQ (*block1, block2);
}

TEST (receive_block, deserialize)
{
	nano::block_builder builder;
	auto block1 = builder
				  .receive ()
				  .previous (0)
				  .source (1)
				  .sign (nano::keypair ().prv, 3)
				  .work (4)
				  .build ();
	ASSERT_EQ (block1->hash (), block1->hash ());
	block1->hashables.previous = 2;
	block1->hashables.source = 4;
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream1;
		block1->serialize (stream1);
		bytes = stream1.release ();
	}
	ASSERT_EQ (nano::receive_block::size, bytes.size ());
	nano::stream_reader stream2{ bytes };
	nano::receive_block block2 (stream2);
	ASSERT_EQ (*block1, block2);
}

TEST (open_block, deserialize)
{
	nano::block_builder builder;
	auto block1 = builder
				  .open ()
				  .source (0)
				  .representative (1)
				  .account (0)
				  .sign (nano::keypair ().prv, 0)
				  .work (0)
				  .build ();
	ASSERT_EQ (block1->hash (), block1->hash ());
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		block1->serialize (stream);
		bytes = stream.release ();
	}
	ASSERT_EQ (nano::open_block::size, bytes.size ());
	nano::stream_reader stream{ bytes };
	nano::open_block block2 (stream);
	ASSERT_EQ (*block1, block2);
}

TEST (change_block, deserialize)
{
	nano::block_builder builder;
	auto block1 = builder
				  .change ()
				  .previous (1)
				  .representative (2)
				  .sign (nano::keypair ().prv, 4)
				  .work (5)
				  .build ();
	ASSERT_EQ (block1->hash (), block1->hash ());
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream1;
		block1->serialize (stream1);
		bytes = stream1.release ();
	}
	ASSERT_EQ (nano::change_block::size, bytes.size ());
	auto data (bytes.data ());
	auto size (bytes.size ());
	ASSERT_NE (nullptr, data);
	ASSERT_NE (0, size);
	nano::stream_reader stream2{ bytes };
	nano::change_block block2 (stream2);
	ASSERT_EQ (*block1, block2);
}

TEST (frontier_req, serialization)
{
	nano::messages::frontier_req request1{ nano::dev::network_params.network };
	request1.start = 1;
	request1.age = 2;
	request1.count = 3;
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		request1.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream{ bytes };
	nano::messages::message_header header (stream);
	nano::messages::frontier_req request2 (stream, header);
	ASSERT_EQ (request1, request2);
}

TEST (block, publish_req_serialization)
{
	nano::keypair key1;
	nano::keypair key2;
	nano::block_builder builder;
	auto block = builder
				 .send ()
				 .previous (0)
				 .destination (key2.pub)
				 .balance (200)
				 .sign (nano::keypair ().prv, 2)
				 .work (3)
				 .build ();
	nano::messages::publish req{ nano::dev::network_params.network, block };
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		req.serialize (stream);
		bytes = stream.release ();
	}
	nano::stream_reader stream2{ bytes };
	nano::messages::message_header header (stream2);
	nano::messages::publish req2 (stream2, header);
	ASSERT_EQ (req, req2);
	ASSERT_EQ (*req.block, *req2.block);
}

TEST (block, difficulty)
{
	nano::block_builder builder;
	auto block = builder
				 .send ()
				 .previous (0)
				 .destination (1)
				 .balance (2)
				 .sign (nano::keypair ().prv, 4)
				 .work (5)
				 .build ();
	ASSERT_EQ (nano::dev::network_params.work.difficulty (*block), nano::dev::network_params.work.difficulty (block->work_version (), block->root (), block->block_work ()));
}

TEST (state_block, serialization)
{
	nano::keypair key1;
	nano::keypair key2;
	nano::state_block_builder builder;
	auto block1 = builder
				  .account (key1.pub)
				  .previous (1)
				  .representative (key2.pub)
				  .balance (2)
				  .link (4)
				  .sign (key1.prv, key1.pub)
				  .work (5)
				  .build ();
	ASSERT_EQ (key1.pub, block1->hashables.account);
	ASSERT_EQ (nano::block_hash (1), block1->previous ());
	ASSERT_EQ (key2.pub, block1->hashables.representative);
	ASSERT_EQ (nano::amount (2), block1->hashables.balance);
	ASSERT_EQ (nano::uint256_union (4), block1->hashables.link);
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		block1->serialize (stream);
		bytes = stream.release ();
	}
	ASSERT_EQ (0x5, bytes[215]); // Ensure work is serialized big-endian
	ASSERT_EQ (nano::state_block::size, bytes.size ());
	nano::stream_reader stream{ bytes };
	nano::state_block block2 (stream);
	ASSERT_EQ (*block1, block2);
	block2.hashables.account.clear ();
	block2.hashables.previous.clear ();
	block2.hashables.representative.clear ();
	block2.hashables.balance.clear ();
	block2.hashables.link.clear ();
	block2.signature.clear ();
	block2.work = 0;
	nano::stream_reader stream2{ bytes };
	block2.deserialize (stream2);
	ASSERT_EQ (*block1, block2);
	std::string json;
	block1->serialize_json (json);
	std::stringstream body (json);
	boost::property_tree::ptree tree;
	boost::property_tree::read_json (body, tree);
	nano::state_block block3 (tree);
	ASSERT_EQ (*block1, block3);
	block3.hashables.account.clear ();
	block3.hashables.previous.clear ();
	block3.hashables.representative.clear ();
	block3.hashables.balance.clear ();
	block3.hashables.link.clear ();
	block3.signature.clear ();
	block3.work = 0;
	block3.deserialize_json (tree);
	ASSERT_EQ (*block1, block3);
}

TEST (state_block, hashing)
{
	nano::keypair key;
	nano::state_block_builder builder;
	auto block = builder
				 .account (key.pub)
				 .previous (0)
				 .representative (key.pub)
				 .balance (0)
				 .link (0)
				 .sign (key.prv, key.pub)
				 .work (0)
				 .build ();
	auto hash (block->hash ());
	ASSERT_EQ (hash, block->hash ()); // check cache works
	block->hashables.account.bytes[0] ^= 0x1;
	block->refresh ();
	ASSERT_NE (hash, block->hash ());
	block->hashables.account.bytes[0] ^= 0x1;
	block->refresh ();
	ASSERT_EQ (hash, block->hash ());
	block->hashables.previous.bytes[0] ^= 0x1;
	block->refresh ();
	ASSERT_NE (hash, block->hash ());
	block->hashables.previous.bytes[0] ^= 0x1;
	block->refresh ();
	ASSERT_EQ (hash, block->hash ());
	block->hashables.representative.bytes[0] ^= 0x1;
	block->refresh ();
	ASSERT_NE (hash, block->hash ());
	block->hashables.representative.bytes[0] ^= 0x1;
	block->refresh ();
	ASSERT_EQ (hash, block->hash ());
	block->hashables.balance.bytes[0] ^= 0x1;
	block->refresh ();
	ASSERT_NE (hash, block->hash ());
	block->hashables.balance.bytes[0] ^= 0x1;
	block->refresh ();
	ASSERT_EQ (hash, block->hash ());
	block->hashables.link.bytes[0] ^= 0x1;
	block->refresh ();
	ASSERT_NE (hash, block->hash ());
	block->hashables.link.bytes[0] ^= 0x1;
	block->refresh ();
	ASSERT_EQ (hash, block->hash ());
}

TEST (blocks, work_version)
{
	ASSERT_EQ (nano::work_version::work_1, nano::send_block ().work_version ());
	ASSERT_EQ (nano::work_version::work_1, nano::receive_block ().work_version ());
	ASSERT_EQ (nano::work_version::work_1, nano::change_block ().work_version ());
	ASSERT_EQ (nano::work_version::work_1, nano::open_block ().work_version ());
	ASSERT_EQ (nano::work_version::work_1, nano::state_block ().work_version ());
}

TEST (block_uniquer, null)
{
	nano::block_uniquer uniquer;
	ASSERT_EQ (nullptr, uniquer.unique (nullptr));
}

TEST (block_uniquer, single)
{
	nano::keypair key;
	nano::state_block_builder builder;
	auto block1 = builder
				  .account (0)
				  .previous (0)
				  .representative (0)
				  .balance (0)
				  .link (0)
				  .sign (key.prv, key.pub)
				  .work (0)
				  .build ();
	auto block2 (std::make_shared<nano::state_block> (*block1));
	ASSERT_NE (block1, block2);
	ASSERT_EQ (*block1, *block2);
	std::weak_ptr<nano::state_block> block3 (block2);
	ASSERT_NE (nullptr, block3.lock ());
	nano::block_uniquer uniquer;
	auto block4 (uniquer.unique (block1));
	ASSERT_EQ (block1, block4);
	auto block5 (uniquer.unique (block2));
	ASSERT_EQ (block1, block5);
	block2.reset ();
	ASSERT_EQ (nullptr, block3.lock ());
}

TEST (block_uniquer, cleanup)
{
	nano::keypair key;
	nano::state_block_builder builder;
	auto block1 = builder
				  .account (0)
				  .previous (0)
				  .representative (0)
				  .balance (0)
				  .link (0)
				  .sign (key.prv, key.pub)
				  .work (0)
				  .build ();
	auto block2 = builder
				  .make_block ()
				  .account (0)
				  .previous (0)
				  .representative (0)
				  .balance (0)
				  .link (0)
				  .sign (key.prv, key.pub)
				  .work (1)
				  .build ();

	nano::block_uniquer uniquer;
	auto block3 = uniquer.unique (block1);
	auto block4 = uniquer.unique (block2);
	block2.reset ();
	block4.reset ();
	ASSERT_EQ (2, uniquer.size ());
	std::this_thread::sleep_for (nano::block_uniquer::cleanup_cutoff);
	auto block5 = uniquer.unique (block1);
	ASSERT_EQ (1, uniquer.size ());
}

TEST (block_builder, from)
{
	std::error_code ec;
	nano::block_builder builder;
	auto block = builder
				 .state ()
				 .account_address ("xrb_15nhh1kzw3x8ohez6s75wy3jr6dqgq65oaede1fzk5hqxk4j8ehz7iqtb3to")
				 .previous_hex ("FEFBCE274E75148AB31FF63EFB3082EF1126BF72BF3FA9C76A97FD5A9F0EBEC5")
				 .balance_dec ("2251569974100400000000000000000000")
				 .representative_address ("xrb_1stofnrxuz3cai7ze75o174bpm7scwj9jn3nxsn8ntzg784jf1gzn1jjdkou")
				 .link_hex ("E16DD58C1EFA8B521545B0A74375AA994D9FC43828A4266D75ECF57F07A7EE86")
				 .build (ec);
	ASSERT_EQ (block->hash ().to_string (), "2D243F8F92CDD0AD94A1D456A6B15F3BE7A6FCBD98D4C5831D06D15C818CD81F");

	auto block2 = builder.state ().from (*block).build (ec);
	ASSERT_EQ (block2->hash ().to_string (), "2D243F8F92CDD0AD94A1D456A6B15F3BE7A6FCBD98D4C5831D06D15C818CD81F");

	auto block3 = builder.state ().from (*block).sign_zero ().work (0).build (ec);
	ASSERT_EQ (block3->hash ().to_string (), "2D243F8F92CDD0AD94A1D456A6B15F3BE7A6FCBD98D4C5831D06D15C818CD81F");
}

TEST (block_builder, zeroed_state_block)
{
	nano::block_builder builder;
	nano::keypair key;
	nano::state_block_builder state_builder;
	// Make sure manually- and builder constructed all-zero blocks have equal hashes, and check signature.
	auto zero_block_manual = state_builder
							 .account (0)
							 .previous (0)
							 .representative (0)
							 .balance (0)
							 .link (0)
							 .sign (key.prv, key.pub)
							 .work (0)
							 .build ();
	auto zero_block_build = builder.state ().zero ().sign (key.prv, key.pub).build ();
	ASSERT_EQ (zero_block_manual->hash (), zero_block_build->hash ());
	ASSERT_FALSE (nano::validate_message (key.pub, zero_block_build->hash (), zero_block_build->signature));
}

TEST (block_builder, state)
{
	// Test against a random hash from the live network
	std::error_code ec;
	nano::block_builder builder;
	auto block = builder
				 .state ()
				 .account_address ("xrb_15nhh1kzw3x8ohez6s75wy3jr6dqgq65oaede1fzk5hqxk4j8ehz7iqtb3to")
				 .previous_hex ("FEFBCE274E75148AB31FF63EFB3082EF1126BF72BF3FA9C76A97FD5A9F0EBEC5")
				 .balance_dec ("2251569974100400000000000000000000")
				 .representative_address ("xrb_1stofnrxuz3cai7ze75o174bpm7scwj9jn3nxsn8ntzg784jf1gzn1jjdkou")
				 .link_hex ("E16DD58C1EFA8B521545B0A74375AA994D9FC43828A4266D75ECF57F07A7EE86")
				 .build (ec);
	ASSERT_EQ (block->hash ().to_string (), "2D243F8F92CDD0AD94A1D456A6B15F3BE7A6FCBD98D4C5831D06D15C818CD81F");
	ASSERT_FALSE (block->source_field ());
	ASSERT_FALSE (block->destination_field ());
	ASSERT_EQ (block->link_field ().value ().to_string (), "E16DD58C1EFA8B521545B0A74375AA994D9FC43828A4266D75ECF57F07A7EE86");
}

TEST (block_builder, state_missing_rep)
{
	// Test against a random hash from the live network
	std::error_code ec;
	nano::block_builder builder;
	auto block = builder
				 .state ()
				 .account_address ("xrb_15nhh1kzw3x8ohez6s75wy3jr6dqgq65oaede1fzk5hqxk4j8ehz7iqtb3to")
				 .previous_hex ("FEFBCE274E75148AB31FF63EFB3082EF1126BF72BF3FA9C76A97FD5A9F0EBEC5")
				 .balance_dec ("2251569974100400000000000000000000")
				 .link_hex ("E16DD58C1EFA8B521545B0A74375AA994D9FC43828A4266D75ECF57F07A7EE86")
				 .sign_zero ()
				 .work (0)
				 .build (ec);
	ASSERT_EQ (ec, nano::error_common::missing_representative);
}

TEST (block_builder, state_equality)
{
	std::error_code ec;
	nano::block_builder builder;

	// With constructor
	nano::keypair key1, key2;
	nano::state_block block1 (key1.pub, 1, key2.pub, 2, 4, key1.prv, key1.pub, 5);

	// With builder
	auto block2 = builder
				  .state ()
				  .account (key1.pub)
				  .previous (1)
				  .representative (key2.pub)
				  .balance (2)
				  .link (4)
				  .sign (key1.prv, key1.pub)
				  .work (5)
				  .build (ec);

	ASSERT_NO_ERROR (ec);
	ASSERT_EQ (block1.hash (), block2->hash ());
	ASSERT_EQ (block1.work, block2->work);
}

TEST (block_builder, state_errors)
{
	std::error_code ec;
	nano::block_builder builder;

	// Ensure the proper error is generated
	builder.state ().account_hex ("xrb_bad").build (ec);
	ASSERT_EQ (ec, nano::error_common::bad_account_number);

	builder.state ().zero ().account_address ("xrb_1111111111111111111111111111111111111111111111111111hifc8npp").build (ec);
	ASSERT_NO_ERROR (ec);
}

TEST (block_builder, open)
{
	// Test built block's hash against the Genesis open block from the live network
	std::error_code ec;
	nano::block_builder builder;
	auto block = builder
				 .open ()
				 .account_address ("xrb_3t6k35gi95xu6tergt6p69ck76ogmitsa8mnijtpxm9fkcm736xtoncuohr3")
				 .representative_address ("xrb_3t6k35gi95xu6tergt6p69ck76ogmitsa8mnijtpxm9fkcm736xtoncuohr3")
				 .source_hex ("E89208DD038FBB269987689621D52292AE9C35941A7484756ECCED92A65093BA")
				 .build (ec);
	ASSERT_EQ (block->hash ().to_string (), "991CF190094C00F0B68E2E5F75F6BEE95A2E0BD93CEAA4A6734DB9F19B728948");
	ASSERT_EQ (block->source_field ().value ().to_string (), "E89208DD038FBB269987689621D52292AE9C35941A7484756ECCED92A65093BA");
	ASSERT_FALSE (block->destination_field ());
	ASSERT_FALSE (block->link_field ());
}

TEST (block_builder, open_equality)
{
	std::error_code ec;
	nano::block_builder builder;

	// With constructor
	nano::keypair key1, key2;
	nano::open_block block1 (1, key1.pub, key2.pub, key1.prv, key1.pub, 5);

	// With builder
	auto block2 = builder
				  .open ()
				  .source (1)
				  .account (key2.pub)
				  .representative (key1.pub)
				  .sign (key1.prv, key1.pub)
				  .work (5)
				  .build (ec);

	ASSERT_NO_ERROR (ec);
	ASSERT_EQ (block1.hash (), block2->hash ());
	ASSERT_EQ (block1.work, block2->work);
}

TEST (block_builder, change)
{
	std::error_code ec;
	nano::block_builder builder;
	auto block = builder
				 .change ()
				 .representative_address ("xrb_3rropjiqfxpmrrkooej4qtmm1pueu36f9ghinpho4esfdor8785a455d16nf")
				 .previous_hex ("088EE46429CA936F76C4EAA20B97F6D33E5D872971433EE0C1311BCB98764456")
				 .build (ec);
	ASSERT_EQ (block->hash ().to_string (), "13552AC3928E93B5C6C215F61879358E248D4A5246B8B3D1EEC5A566EDCEE077");
	ASSERT_FALSE (block->source_field ());
	ASSERT_FALSE (block->destination_field ());
	ASSERT_FALSE (block->link_field ());
}

TEST (block_builder, change_equality)
{
	std::error_code ec;
	nano::block_builder builder;

	// With constructor
	nano::keypair key1, key2;
	nano::change_block block1 (1, key1.pub, key1.prv, key1.pub, 5);

	// With builder
	auto block2 = builder
				  .change ()
				  .previous (1)
				  .representative (key1.pub)
				  .sign (key1.prv, key1.pub)
				  .work (5)
				  .build (ec);

	ASSERT_NO_ERROR (ec);
	ASSERT_EQ (block1.hash (), block2->hash ());
	ASSERT_EQ (block1.work, block2->work);
}

TEST (block_builder, send)
{
	std::error_code ec;
	nano::block_builder builder;
	auto block = builder
				 .send ()
				 .destination_address ("xrb_1gys8r4crpxhp94n4uho5cshaho81na6454qni5gu9n53gksoyy1wcd4udyb")
				 .previous_hex ("F685856D73A488894F7F3A62BC3A88E17E985F9969629FF3FDD4A0D4FD823F24")
				 .balance_hex ("00F035A9C7D818E7C34148C524FFFFEE")
				 .build (ec);
	ASSERT_EQ (block->hash ().to_string (), "4560E7B1F3735D082700CFC2852F5D1F378F7418FD24CEF1AD45AB69316F15CD");
	ASSERT_FALSE (block->source_field ());
	ASSERT_EQ (block->destination_field ().value ().to_account (), "nano_1gys8r4crpxhp94n4uho5cshaho81na6454qni5gu9n53gksoyy1wcd4udyb");
	ASSERT_FALSE (block->link_field ());
}

TEST (block_builder, send_equality)
{
	std::error_code ec;
	nano::block_builder builder;

	// With constructor
	nano::keypair key1, key2;
	nano::send_block block1 (1, key1.pub, 2, key1.prv, key1.pub, 5);

	// With builder
	auto block2 = builder
				  .send ()
				  .previous (1)
				  .destination (key1.pub)
				  .balance (2)
				  .sign (key1.prv, key1.pub)
				  .work (5)
				  .build (ec);

	ASSERT_NO_ERROR (ec);
	ASSERT_EQ (block1.hash (), block2->hash ());
	ASSERT_EQ (block1.work, block2->work);
}

TEST (block_builder, receive_equality)
{
	std::error_code ec;
	nano::block_builder builder;

	// With constructor
	nano::keypair key1;
	nano::receive_block block1 (1, 2, key1.prv, key1.pub, 5);

	// With builder
	auto block2 = builder
				  .receive ()
				  .previous (1)
				  .source (2)
				  .sign (key1.prv, key1.pub)
				  .work (5)
				  .build (ec);

	ASSERT_NO_ERROR (ec);
	ASSERT_EQ (block1.hash (), block2->hash ());
	ASSERT_EQ (block1.work, block2->work);
}

TEST (block_builder, receive)
{
	std::error_code ec;
	nano::block_builder builder;
	auto block = builder
				 .receive ()
				 .previous_hex ("59660153194CAC5DAC08509D87970BF86F6AEA943025E2A7ED7460930594950E")
				 .source_hex ("7B2B0A29C1B235FDF9B4DEF2984BB3573BD1A52D28246396FBB3E4C5FE662135")
				 .build (ec);
	ASSERT_EQ (block->hash ().to_string (), "6C004BF911D9CF2ED75CF6EC45E795122AD5D093FF5A83EDFBA43EC4A3EDC722");
	ASSERT_EQ (block->source_field ().value ().to_string (), "7B2B0A29C1B235FDF9B4DEF2984BB3573BD1A52D28246396FBB3E4C5FE662135");
	ASSERT_FALSE (block->destination_field ());
	ASSERT_FALSE (block->link_field ());
}

namespace
{
/*
 * Round-trips a block through the serialization entry points that take an already
 * constructed target: the standalone `deserialize` and `deserialize_json` methods, which
 * the tests above only ever reach through the constructors. Also covers
 * `clone`, `signature_set` and the object stream logging output.
 */
template <typename T>
void assert_block_roundtrip (T const & block1)
{
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		block1.serialize (stream);
		bytes = stream.release ();
	}
	ASSERT_EQ (T::size, bytes.size ());

	T block2;
	nano::stream_reader stream{ bytes };
	block2.deserialize (stream);
	ASSERT_EQ (block1, block2);

	// A short buffer throws out of deserialize
	T block3;
	nano::stream_reader short_stream{ std::span{ bytes }.first (bytes.size () - 1) };
	ASSERT_THROW (block3.deserialize (short_stream), nano::deserialization_error);

	boost::property_tree::ptree tree;
	block1.serialize_json (tree);
	T block4;
	block4.deserialize_json (tree);
	ASSERT_EQ (block1, block4);

	// So does a tree holding nothing but the block type
	boost::property_tree::ptree partial;
	partial.put ("type", tree.get<std::string> ("type"));
	T block5;
	ASSERT_THROW (block5.deserialize_json (partial), boost::property_tree::ptree_error);

	// And one that holds every field but names another type
	auto other = tree;
	other.put ("type", "other");
	ASSERT_THROW (T{ other }, boost::property_tree::ptree_error);

	// to_json carries the same representation as serialize_json
	std::stringstream json (block1.to_json ());
	boost::property_tree::ptree parsed;
	boost::property_tree::read_json (json, parsed);
	T block6;
	block6.deserialize_json (parsed);
	ASSERT_EQ (block1, block6);

	// A clone compares equal through the base class comparison operator
	auto clone = block1.clone ();
	ASSERT_NE (nullptr, clone);
	ASSERT_EQ (block1, *clone);

	// signature_set is observable through block_signature
	T block7 = block1;
	nano::signature const replacement{ 0xdeadbeef };
	block7.signature_set (replacement);
	ASSERT_EQ (replacement, block7.block_signature ());

	// Logging output carries the common fields written by nano::block::operator()
	auto printed = nano::object_stream_adapters::to_string (block1);
	ASSERT_FALSE (printed.empty ());
	ASSERT_NE (std::string::npos, printed.find ("type"));
	ASSERT_NE (std::string::npos, printed.find ("hash"));
}
}

TEST (block, send_roundtrip)
{
	nano::keypair key;
	nano::send_block block (1, key.pub, 2, key.prv, key.pub, 5);
	assert_block_roundtrip (block);
}

TEST (block, receive_roundtrip)
{
	nano::keypair key;
	nano::receive_block block (1, 2, key.prv, key.pub, 5);
	assert_block_roundtrip (block);
}

TEST (block, open_roundtrip)
{
	nano::keypair key;
	nano::open_block block (1, key.pub, key.pub, key.prv, key.pub, 5);
	assert_block_roundtrip (block);
}

TEST (block, change_roundtrip)
{
	nano::keypair key;
	nano::change_block block (1, key.pub, key.prv, key.pub, 5);
	assert_block_roundtrip (block);
}

TEST (block, state_roundtrip)
{
	nano::keypair key;
	nano::state_block block (key.pub, 1, key.pub, 2, 3, key.prv, key.pub, 5);
	assert_block_roundtrip (block);
}

TEST (block, valid_predecessor)
{
	nano::keypair key;
	nano::send_block send (1, key.pub, 2, key.prv, key.pub, 5);
	nano::open_block open (1, key.pub, key.pub, key.prv, key.pub, 5);
	nano::state_block state (key.pub, 1, key.pub, 2, 3, key.prv, key.pub, 5);

	// Legacy blocks may only follow other legacy blocks
	ASSERT_TRUE (send.valid_predecessor (open));
	ASSERT_FALSE (send.valid_predecessor (state));

	// An open block can never have a predecessor, a state block always can
	ASSERT_FALSE (open.valid_predecessor (send));
	ASSERT_FALSE (open.valid_predecessor (state));
	ASSERT_TRUE (state.valid_predecessor (send));
	ASSERT_TRUE (state.valid_predecessor (state));
}

TEST (block, representative_field)
{
	nano::keypair key;
	nano::send_block send (1, key.pub, 2, key.prv, key.pub, 5);
	nano::receive_block receive (1, 2, key.prv, key.pub, 5);
	nano::change_block change (1, key.pub, key.prv, key.pub, 5);

	// Send and receive blocks fall through to the nano::block default
	ASSERT_FALSE (send.representative_field ().has_value ());
	ASSERT_FALSE (receive.representative_field ().has_value ());
	ASSERT_EQ (key.pub, change.representative_field ().value ());
}

/*
 * The full hash keeps its known value: the BLAKE2b-256 digest of the block hash, the signature and the work in little-endian byte order
 */
TEST (block, full_hash_known_answer)
{
	// The dev genesis block has a fixed signature, and its work, 0x7b42a00ee91d5810, has eight different bytes, so another byte order changes the digest
	auto const & genesis = *nano::dev::genesis;

	// The digest computed outside the node
	ASSERT_EQ ("CD5B9687268136AE07C9D9681423E2FFE4B9F43F30FB2ACE140FEB527A91685F", genesis.full_hash ().to_string ());
}

/*
 * A send block keeps its serialized bytes: previous, destination, the balance in big endian, the signature, then the work in little endian
 */
TEST (block, send_known_answer)
{
	// A block of fixed fields whose work has eight different bytes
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
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		block->serialize (stream);
		bytes = stream.release ();
	}

	auto const expected = std::string (64, '1') // previous
	+ std::string (64, 'A') // destination
	+ "00000000000000000102030405060708" // balance, high byte first
	+ fixed_signature_hex ()
	+ "1817161514131211"; // work, low byte first
	ASSERT_EQ (expected, nano::test::to_hex (bytes));

	// The same bytes read back as the same block
	nano::stream_reader stream{ bytes };
	auto const parsed = nano::deserialize_block (stream, nano::block_type::send);
	ASSERT_NE (nullptr, parsed);
	ASSERT_EQ (*block, *parsed);
}

/*
 * A receive block keeps its serialized bytes: previous, source, the signature, then the work in little endian
 */
TEST (block, receive_known_answer)
{
	// A block of fixed fields whose work has eight different bytes
	nano::block_builder builder;
	auto block = builder
				 .receive ()
				 .previous_hex (std::string (64, '1'))
				 .source_hex (std::string (64, '2'))
				 .sign_zero ()
				 .work (0x1112'1314'1516'1718)
				 .build ();
	block->signature = fixed_signature ();
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		block->serialize (stream);
		bytes = stream.release ();
	}

	auto const expected = std::string (64, '1') // previous
	+ std::string (64, '2') // source
	+ fixed_signature_hex ()
	+ "1817161514131211"; // work, low byte first
	ASSERT_EQ (expected, nano::test::to_hex (bytes));

	// The same bytes read back as the same block
	nano::stream_reader stream{ bytes };
	auto const parsed = nano::deserialize_block (stream, nano::block_type::receive);
	ASSERT_NE (nullptr, parsed);
	ASSERT_EQ (*block, *parsed);
}

/*
 * An open block keeps its serialized bytes: source, representative, account, the signature, then the work in little endian
 */
TEST (block, open_known_answer)
{
	// A block of fixed fields whose work has eight different bytes
	nano::block_builder builder;
	auto block = builder
				 .open ()
				 .source_hex (std::string (64, '1'))
				 .representative_hex (std::string (64, 'D'))
				 .account_hex (std::string (64, 'A'))
				 .sign_zero ()
				 .work (0x1112'1314'1516'1718)
				 .build ();
	block->signature = fixed_signature ();
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		block->serialize (stream);
		bytes = stream.release ();
	}

	auto const expected = std::string (64, '1') // source
	+ std::string (64, 'D') // representative
	+ std::string (64, 'A') // account
	+ fixed_signature_hex ()
	+ "1817161514131211"; // work, low byte first
	ASSERT_EQ (expected, nano::test::to_hex (bytes));

	// The same bytes read back as the same block
	nano::stream_reader stream{ bytes };
	auto const parsed = nano::deserialize_block (stream, nano::block_type::open);
	ASSERT_NE (nullptr, parsed);
	ASSERT_EQ (*block, *parsed);
}

/*
 * A change block keeps its serialized bytes: previous, representative, the signature, then the work in little endian
 */
TEST (block, change_known_answer)
{
	// A block of fixed fields whose work has eight different bytes
	nano::block_builder builder;
	auto block = builder
				 .change ()
				 .previous_hex (std::string (64, '1'))
				 .representative_hex (std::string (64, 'D'))
				 .sign_zero ()
				 .work (0x1112'1314'1516'1718)
				 .build ();
	block->signature = fixed_signature ();
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		block->serialize (stream);
		bytes = stream.release ();
	}

	auto const expected = std::string (64, '1') // previous
	+ std::string (64, 'D') // representative
	+ fixed_signature_hex ()
	+ "1817161514131211"; // work, low byte first
	ASSERT_EQ (expected, nano::test::to_hex (bytes));

	// The same bytes read back as the same block
	nano::stream_reader stream{ bytes };
	auto const parsed = nano::deserialize_block (stream, nano::block_type::change);
	ASSERT_NE (nullptr, parsed);
	ASSERT_EQ (*block, *parsed);
}

/*
 * A state block keeps its serialized bytes: account, previous, representative, the balance in big endian, link, the signature, then the work in big endian, unlike the older block types
 */
TEST (block, state_known_answer)
{
	// A block of fixed fields whose work has eight different bytes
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
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		block->serialize (stream);
		bytes = stream.release ();
	}

	auto const expected = std::string (64, 'A') // account
	+ std::string (64, '1') // previous
	+ std::string (64, 'D') // representative
	+ "00000000000000000102030405060708" // balance, high byte first
	+ std::string (64, '2') // link
	+ fixed_signature_hex ()
	+ "1112131415161718"; // work, high byte first
	ASSERT_EQ (expected, nano::test::to_hex (bytes));

	// The same bytes read back as the same block
	nano::stream_reader stream{ bytes };
	auto const parsed = nano::deserialize_block (stream, nano::block_type::state);
	ASSERT_NE (nullptr, parsed);
	ASSERT_EQ (*block, *parsed);
}

/*
 * A block body cut short anywhere does not read, for every block type, while the whole body does
 */
TEST (block, deserialize_truncated)
{
	// One block of each type
	nano::block_builder builder;
	std::vector<std::shared_ptr<nano::block>> const blocks{
		builder.send ().previous (1).destination (2).balance (3).sign_zero ().work (4).build (),
		builder.receive ().previous (1).source (2).sign_zero ().work (3).build (),
		builder.open ().source (1).representative (2).account (3).sign_zero ().work (4).build (),
		builder.change ().previous (1).representative (2).sign_zero ().work (3).build (),
		builder.state ().account (1).previous (2).representative (3).balance (4).link (5).sign_zero ().work (6).build ()
	};
	for (auto const & block : blocks)
	{
		SCOPED_TRACE (nano::to_string (block->type ()));
		std::vector<uint8_t> bytes;
		{
			nano::stream_writer stream;
			block->serialize (stream);
			bytes = stream.release ();
		}

		// Every length short of the whole body fails to read
		for (std::size_t length = 0; length < bytes.size (); ++length)
		{
			nano::stream_reader stream{ std::span{ bytes }.first (length) };
			ASSERT_THROW ((void)nano::deserialize_block (stream, block->type ()), nano::deserialization_error) << length;
		}

		// The whole body reads
		nano::stream_reader stream{ bytes };
		ASSERT_NE (nullptr, nano::deserialize_block (stream, block->type ()));
	}
}

/*
 * A type that names no block is refused, whether the caller gives it or it leads the bytes, and even when a whole block's worth of bytes follows
 */
TEST (block, deserialize_unknown_type)
{
	std::vector<uint8_t> const body (nano::state_block::size, 0x11);

	// The two placeholders of the enum and a value outside it
	for (auto const type : { nano::block_type::invalid, nano::block_type::not_a_block, static_cast<nano::block_type> (0x0f) })
	{
		SCOPED_TRACE (static_cast<int> (type));

		// Given by the caller, as a publish header does
		nano::stream_reader given{ body };
		ASSERT_THROW ((void)nano::deserialize_block (given, type), nano::deserialization_error);

		// Leading the bytes, as in a block list and in the database
		auto bytes = body;
		bytes.insert (bytes.begin (), static_cast<uint8_t> (type));
		nano::stream_reader leading{ bytes };
		ASSERT_THROW ((void)nano::deserialize_block (leading), nano::deserialization_error);
	}
}

/*
 * try_deserialize_block reads the block behind a type byte and leaves the bytes after it unread, as the database keeps a block's sideband there
 * It gives null where deserialize_block throws: for bytes cut short anywhere and for a type that names no block
 */
TEST (block, try_deserialize_block)
{
	nano::block_builder builder;
	auto const block = builder.state ().account (1).previous (2).representative (3).balance (4).link (5).sign_zero ().work (6).build ();
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		nano::serialize_block (stream, *block);
		bytes = stream.release ();
	}
	auto const size = bytes.size ();
	bytes.push_back (0x11); // What follows the block

	// The whole block reads, and the byte after it stays
	nano::stream_reader stream{ bytes };
	auto const read = nano::try_deserialize_block (stream);
	ASSERT_NE (nullptr, read);
	ASSERT_EQ (*block, *read);
	ASSERT_EQ (1, stream.remaining ());

	// Every length short of the block gives nothing, the empty one without even a type included
	for (std::size_t length = 0; length < size; ++length)
	{
		nano::stream_reader cut{ std::span{ bytes }.first (length) };
		ASSERT_EQ (nullptr, nano::try_deserialize_block (cut)) << length;
	}

	// So does a type that names no block
	bytes.front () = static_cast<uint8_t> (nano::block_type::not_a_block);
	nano::stream_reader unknown{ bytes };
	ASSERT_EQ (nullptr, nano::try_deserialize_block (unknown));
}

/*
 * A block's JSON does not read when any field it is made of is missing or does not decode, nor when its type names no block, for every block type
 * deserialize_block_json throws in each case, and try_deserialize_block_json gives null
 */
TEST (block, deserialize_json_malformed)
{
	// One block of each type
	nano::block_builder builder;
	std::vector<std::shared_ptr<nano::block>> const blocks{
		builder.send ().previous (1).destination (2).balance (3).sign_zero ().work (4).build (),
		builder.receive ().previous (1).source (2).sign_zero ().work (3).build (),
		builder.open ().source (1).representative (2).account (3).sign_zero ().work (4).build (),
		builder.change ().previous (1).representative (2).sign_zero ().work (3).build (),
		builder.state ().account (1).previous (2).representative (3).balance (4).link (5).sign_zero ().work (6).build ()
	};
	for (auto const & block : blocks)
	{
		SCOPED_TRACE (nano::to_string (block->type ()));
		boost::property_tree::ptree tree;
		block->serialize_json (tree);

		// Whole, it reads back as the same block either way
		ASSERT_EQ (*block, *nano::deserialize_block_json (tree));
		auto const read = nano::try_deserialize_block_json (tree);
		ASSERT_NE (nullptr, read);
		ASSERT_EQ (*block, *read);

		for (auto const & [name, value] : tree)
		{
			SCOPED_TRACE (name);
			if (name == "link_as_account")
			{
				continue; // Shows the link a second time and is never read
			}

			// Without the field
			auto missing = tree;
			missing.erase (name);
			ASSERT_THROW ((void)nano::deserialize_block_json (missing), boost::property_tree::ptree_error);
			ASSERT_EQ (nullptr, nano::try_deserialize_block_json (missing));

			// With text that is no number, no account and no block type
			auto garbled = tree;
			garbled.put (name, "?");
			ASSERT_THROW ((void)nano::deserialize_block_json (garbled), boost::property_tree::ptree_error);
			ASSERT_EQ (nullptr, nano::try_deserialize_block_json (garbled));
		}
	}
}

/*
 * A state block's JSON may give its link as an account as well as a hash, and reads as the same block either way
 */
TEST (block, deserialize_json_link_as_account)
{
	// The link comes out as a hash, with the account it stands for in a field of its own
	nano::block_builder builder;
	auto const block = builder.state ().account (1).previous (2).representative (3).balance (4).link (5).sign_zero ().work (6).build ();
	boost::property_tree::ptree tree;
	block->serialize_json (tree);
	auto const account = tree.get<std::string> ("link_as_account");
	ASSERT_NE (account, tree.get<std::string> ("link"));

	// With the account in the link's place it is still the same block
	tree.put ("link", account);
	ASSERT_EQ (*block, *nano::deserialize_block_json (tree));
}
