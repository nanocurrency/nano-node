#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/secure/network_params.hpp>

#include <gtest/gtest.h>

#include <boost/property_tree/json_parser.hpp>

#include <sstream>
#include <string>
#include <vector>

/*
 * A network's genesis block is read from the JSON of a block that names its account, which open and state blocks do
 */
TEST (network_params, try_parse_genesis_block)
{
	// The open block of the dev network
	std::string open_json;
	nano::dev::genesis->serialize_json (open_json);
	auto const parsed_open = nano::try_parse_genesis_block (open_json);
	ASSERT_NE (nullptr, parsed_open);
	ASSERT_EQ (*nano::dev::genesis, *parsed_open);

	// A state block that opens the same account
	nano::block_builder builder;
	auto const state = builder
					   .state ()
					   .account (nano::dev::genesis_key.pub)
					   .previous (0)
					   .representative (nano::dev::genesis_key.pub)
					   .balance (nano::dev::constants.genesis_amount)
					   .link (nano::dev::genesis_key.pub)
					   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					   .work (0)
					   .build ();
	std::string state_json;
	state->serialize_json (state_json);
	auto const parsed_state = nano::try_parse_genesis_block (state_json);
	ASSERT_NE (nullptr, parsed_state);
	ASSERT_EQ (*state, *parsed_state);
}

/*
 * The test network's genesis block can come from the environment, so its text can be anything.
 * Text that is not a block with an account gives no block.
 */
TEST (network_params, try_parse_genesis_block_malformed)
{
	// The JSON of the dev network's genesis block with one field set to another value
	auto const genesis_with = [] (std::string const & field, std::string const & value) {
		boost::property_tree::ptree tree;
		nano::dev::genesis->serialize_json (tree);
		tree.put (field, value);
		std::stringstream stream;
		boost::property_tree::write_json (stream, tree);
		return stream.str ();
	};

	// A block that is valid but has no account, only a destination
	nano::block_builder builder;
	auto const send = builder
					  .send ()
					  .previous (nano::dev::genesis->hash ())
					  .destination (nano::dev::genesis_key.pub)
					  .balance (0)
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (0)
					  .build ();
	std::string send_json;
	send->serialize_json (send_json);

	std::vector<std::string> const malformed{
		"", // Nothing at all
		"genesis", // Not JSON
		"{}", // JSON that is not a block
		genesis_with ("type", "genesis"), // A block type that does not exist
		genesis_with ("work", "-1"), // A field that does not decode
		send_json, // A block without an account
	};

	// None of them gives a block
	for (auto const & text : malformed)
	{
		ASSERT_EQ (nullptr, nano::try_parse_genesis_block (text)) << text;
	}
}
