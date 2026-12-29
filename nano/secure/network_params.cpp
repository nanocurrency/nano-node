#include <nano/lib/blocks.hpp>
#include <nano/lib/config.hpp>
#include <nano/lib/env.hpp>
#include <nano/secure/network_params.hpp>

#include <boost/property_tree/json_parser.hpp>

#include <cstdlib>
#include <iostream>
#include <limits>
#include <sstream>

#include <crypto/ed25519-donna/ed25519.h>

namespace
{
char const * dev_private_key_data = "34F0A37AAD20F4A260F0A5B3CB3D7FB50673212263E58A380BC10474BB039CE4";
char const * dev_public_key_data = "B0311EA55708D6A53C75CDBF88300259C6D018522FE3D4D0A242E431F9E8B6D0"; // xrb_3e3j5tkog48pnny9dmfzj1r16pg8t1e76dz5tmac6iq689wyjfpiij4txtdo
char const * beta_public_key_data = "259A438A8F9F9226130C84D902C237AF3E57C0981C7D709C288046B110D8C8AC"; // nano_1betagoxpxwykx4kw86dnhosc8t3s7ix8eeentwkcg1hbpez1outjrcyg4n1
char const * live_public_key_data = "E89208DD038FBB269987689621D52292AE9C35941A7484756ECCED92A65093BA"; // xrb_3t6k35gi95xu6tergt6p69ck76ogmitsa8mnijtpxm9fkcm736xtoncuohr3
std::string const test_public_key_data = nano::env::get ("NANO_TEST_GENESIS_PUB").value_or ("45C6FF9D1706D61F0821327752671BDA9F9ED2DA40326B01935AB566FB9E08ED"); // nano_1jg8zygjg3pp5w644emqcbmjqpnzmubfni3kfe1s8pooeuxsw49fdq1mco9j

char const * dev_genesis_data = R"%%%({
	"type": "open",
	"source": "B0311EA55708D6A53C75CDBF88300259C6D018522FE3D4D0A242E431F9E8B6D0",
	"representative": "xrb_3e3j5tkog48pnny9dmfzj1r16pg8t1e76dz5tmac6iq689wyjfpiij4txtdo",
	"account": "xrb_3e3j5tkog48pnny9dmfzj1r16pg8t1e76dz5tmac6iq689wyjfpiij4txtdo",
	"work": "7b42a00ee91d5810",
	"signature": "ECDA914373A2F0CA1296475BAEE40500A7F0A7AD72A5A80C81D7FAB7F6C802B2CC7DB50F5DD0FB25B2EF11761FA7344A158DD5A700B21BD47DE5BD0F63153A02"
    })%%%";

char const * beta_genesis_data = R"%%%({
	"type": "open",
	"source": "259A438A8F9F9226130C84D902C237AF3E57C0981C7D709C288046B110D8C8AC",	
	"representative": "nano_1betag7az9wk6rbis38s1d35hdsycz1bi95xg4g4j148p6afjk7embcurda4",
	"account": "nano_1betag7az9wk6rbis38s1d35hdsycz1bi95xg4g4j148p6afjk7embcurda4",	
	"work": "e87a3ce39b43b84c",
	"signature": "BC588273AC689726D129D3137653FB319B6EE6DB178F97421D11D075B46FD52B6748223C8FF4179399D35CB1A8DF36F759325BD2D3D4504904321FAFB71D7602"
	})%%%";

char const * live_genesis_data = R"%%%({
	"type": "open",
	"source": "E89208DD038FBB269987689621D52292AE9C35941A7484756ECCED92A65093BA",
	"representative": "xrb_3t6k35gi95xu6tergt6p69ck76ogmitsa8mnijtpxm9fkcm736xtoncuohr3",
	"account": "xrb_3t6k35gi95xu6tergt6p69ck76ogmitsa8mnijtpxm9fkcm736xtoncuohr3",
	"work": "62f05417dd3fb691",
	"signature": "9F0C933C8ADE004D808EA1985FA746A7E95BA2A38F867640F53EC8F180BDFE9E2C1268DEAD7C2664F356E37ABA362BC58E46DBA03E523A7B5A19E4B6EB12BB02"
    })%%%";

std::string const test_genesis_data = nano::env::get ("NANO_TEST_GENESIS_BLOCK").value_or (R"%%%({
	"type": "open",
	"source": "45C6FF9D1706D61F0821327752671BDA9F9ED2DA40326B01935AB566FB9E08ED",
	"representative": "nano_1jg8zygjg3pp5w644emqcbmjqpnzmubfni3kfe1s8pooeuxsw49fdq1mco9j",
	"account": "nano_1jg8zygjg3pp5w644emqcbmjqpnzmubfni3kfe1s8pooeuxsw49fdq1mco9j",
	"work": "bc1ef279c1a34eb1",
	"signature": "15049467CAEE3EC768639E8E35792399B6078DA763DA4EBA8ECAD33B0EDC4AF2E7403893A5A602EB89B978DABEF1D6606BB00F3C0EE11449232B143B6E07170E"
    })%%%");

std::shared_ptr<nano::block> parse_block_from_genesis_data (std::string const & genesis_data_a)
{
	boost::property_tree::ptree tree;
	std::stringstream istream (genesis_data_a);
	boost::property_tree::read_json (istream, tree);
	return nano::deserialize_block_json (tree);
}

// Parses text that an environment variable can replace, or exits with an error that names the variable
template <typename Parser>
auto parse_or_exit (char const * variable, std::string const & text, Parser const & try_parse)
{
	auto value = try_parse (text);
	if (!value)
	{
		// Runs before main, where logging is not set up yet and an exception may go unreported
		std::cerr << "Invalid " << variable << ": " << text << std::endl;
		std::exit (1);
	}
	return value;
}
}

/*
 * nano::dev constants
 */

nano::keypair nano::dev::genesis_key{ nano::raw_key{ dev_private_key_data } };
nano::network_params nano::dev::network_params{ nano::network_type::nano_dev_network };
nano::ledger_constants & nano::dev::constants{ nano::dev::network_params.ledger };
std::shared_ptr<nano::block> & nano::dev::genesis = nano::dev::constants.genesis;

/*
 *
 */

nano::work_thresholds nano::work_thresholds_for_network (nano::network_type network_type)
{
	switch (network_type)
	{
		case nano::network_type::nano_live_network:
			return nano::work_thresholds::publish_full;
		case nano::network_type::nano_beta_network:
			return nano::work_thresholds::publish_beta;
		case nano::network_type::nano_dev_network:
			return nano::work_thresholds::publish_dev;
		case nano::network_type::nano_test_network:
			return nano::work_thresholds::publish_test;
		default:
			release_assert (false, "invalid network");
	}
}

nano::network_params::network_params (nano::network_type network_type) :
	work{ work_thresholds_for_network (network_type) },
	network{ work, network_type },
	ledger{ network_type },
	node{ network },
	portmapping{ network },
	bootstrap{ network }
{
	unsigned constexpr kdf_full_work = 64 * 1024;
	unsigned constexpr kdf_dev_work = 8;
	kdf_work = network.is_dev_network () ? kdf_dev_work : kdf_full_work;

	// A dev network has a handful of peers, one copy of the winner per election is all it ever sent
	if (network.is_dev_network ())
	{
		solicitation.election_block_broadcasts = 1;
		solicitation.election_fork_broadcasts = 1;
	}

	// A dev network runs its elections on a tighter clock
	if (network.is_dev_network ())
	{
		election.tick_interval = 20ms;
		election.passive_duration = 25ms;
		election.base_latency = 25ms;
		election.vote_broadcast_interval = 500ms;
		election.block_flood_interval = 500ms;
		election.block_broadcast_interval = 500ms;
		election.block_broadcast_delay = 125ms;
		election.request_interval = 375ms;
	}
}

/*
 *
 */

nano::ledger_constants::ledger_constants (nano::network_type network_type) :
	zero_key{ nano::raw_key{ 0 } },
	nano_beta_account{ beta_public_key_data },
	nano_live_account{ live_public_key_data },
	nano_test_account{ parse_or_exit ("NANO_TEST_GENESIS_PUB", test_public_key_data, nano::try_parse_public_key).value () },
	nano_dev_genesis{ parse_block_from_genesis_data (dev_genesis_data) },
	nano_beta_genesis{ parse_block_from_genesis_data (beta_genesis_data) },
	nano_live_genesis{ parse_block_from_genesis_data (live_genesis_data) },
	nano_test_genesis{ parse_or_exit ("NANO_TEST_GENESIS_BLOCK", test_genesis_data, nano::try_parse_genesis_block) },
	genesis_amount{ std::numeric_limits<nano::uint128_t>::max () },
	burn_account{ nano::account{ 0 } }
{
	nano_beta_genesis->sideband_set (nano::block_sideband{
	/* account */ nano_beta_genesis->account_field ().value (),
	/* balance (amount) */ nano::amount{ std::numeric_limits<nano::uint128_t>::max () },
	/* height */ uint64_t{ 1 },
	/* local_timestamp */ 0,
	/* epoch */ nano::epoch::epoch_0,
	/* is_send */ false,
	/* is_receive */ false,
	/* is_epoch */ false,
	/* source_epoch */ nano::epoch::epoch_0,
	/* topo_height */ 1 });

	nano_dev_genesis->sideband_set (nano::block_sideband{
	/* account */ nano_dev_genesis->account_field ().value (),
	/* balance (amount) */ nano::amount{ std::numeric_limits<nano::uint128_t>::max () },
	/* height */ uint64_t{ 1 },
	/* local_timestamp */ 0,
	/* epoch */ nano::epoch::epoch_0,
	/* is_send */ false,
	/* is_receive */ false,
	/* is_epoch */ false,
	/* source_epoch */ nano::epoch::epoch_0,
	/* topo_height */ 1 });

	nano_live_genesis->sideband_set (nano::block_sideband{
	/* account */ nano_live_genesis->account_field ().value (),
	/* balance (amount) */ nano::amount{ std::numeric_limits<nano::uint128_t>::max () },
	/* height */ uint64_t{ 1 },
	/* local_timestamp */ 0,
	/* epoch */ nano::epoch::epoch_0,
	/* is_send */ false,
	/* is_receive */ false,
	/* is_epoch */ false,
	/* source_epoch */ nano::epoch::epoch_0,
	/* topo_height */ 1 });

	nano_test_genesis->sideband_set (nano::block_sideband{
	/* account */ nano_test_genesis->account_field ().value (),
	/* balance (amount) */ nano::amount{ std::numeric_limits<nano::uint128_t>::max () },
	/* height */ uint64_t{ 1 },
	/* local_timestamp */ 0,
	/* epoch */ nano::epoch::epoch_0,
	/* is_send */ false,
	/* is_receive */ false,
	/* is_epoch */ false,
	/* source_epoch */ nano::epoch::epoch_0,
	/* topo_height */ 1 });

	nano::account epoch_v2_signer;
	switch (network_type)
	{
		case nano::network_type::nano_dev_network:
		{
			genesis = nano_dev_genesis;
			epoch_v2_signer = nano::dev::genesis_key.pub;
		}
		break;
		case nano::network_type::nano_live_network:
		{
			genesis = nano_live_genesis;
			epoch_v2_signer = nano::account::from_account ("nano_3qb6o6i1tkzr6jwr5s7eehfxwg9x6eemitdinbpi7u8bjjwsgqfj4wzser3x");
		}
		break;
		case nano::network_type::nano_beta_network:
		{
			genesis = nano_beta_genesis;
			epoch_v2_signer = nano_beta_account;
		}
		break;
		case nano::network_type::nano_test_network:
		{
			genesis = nano_test_genesis;
			epoch_v2_signer = nano_test_account;
		}
		break;
		default:
			release_assert (false, "invalid network");
			break;
	}
	release_assert (genesis != nullptr);
	release_assert (!epoch_v2_signer.is_zero ());

	nano::link const epoch_link_v1{ "epoch v1 block" };
	epochs.add (nano::epoch::epoch_1, genesis->account (), epoch_link_v1);

	nano::link const epoch_link_v2{ "epoch v2 block" };
	epochs.add (nano::epoch::epoch_2, epoch_v2_signer, epoch_link_v2);
}

/*
 *
 */

nano::node_constants::node_constants (nano::network_constants const & network_constants)
{
	backup_interval = std::chrono::minutes (5);
	search_pending_interval = network_constants.is_dev_network () ? std::chrono::seconds (1) : std::chrono::seconds (5 * 60);
	unchecked_cleaning_interval = std::chrono::minutes (30);
	weight_interval = network_constants.is_dev_network () ? std::chrono::seconds (1) : std::chrono::minutes (5);
	weight_cutoff = (network_constants.is_live_network () || network_constants.is_test_network ()) ? std::chrono::weeks (2) : std::chrono::days (1);
}

/*
 *
 */

nano::portmapping_constants::portmapping_constants (nano::network_constants const & network_constants)
{
	lease_duration = std::chrono::seconds (1787); // ~30 minutes
	health_check_period = std::chrono::seconds (53);
}

/*
 *
 */

nano::bootstrap_constants::bootstrap_constants (nano::network_constants const & network_constants)
{
	lazy_max_pull_blocks = network_constants.is_dev_network () ? 2 : 512;
	lazy_min_pull_blocks = network_constants.is_dev_network () ? 1 : 32;
	frontier_retry_limit = network_constants.is_dev_network () ? 2 : 16;
	lazy_retry_limit = network_constants.is_dev_network () ? 2 : frontier_retry_limit * 4;
	lazy_destinations_retry_limit = network_constants.is_dev_network () ? 1 : frontier_retry_limit / 4;
	gap_cache_bootstrap_start_interval = network_constants.is_dev_network () ? std::chrono::milliseconds (5) : std::chrono::milliseconds (30 * 1000);
	default_frontiers_age_seconds = network_constants.is_dev_network () ? 1 : 24 * 60 * 60; // 1 second for dev network, 24 hours for live/beta
}

/*
 *
 */

std::shared_ptr<nano::block> nano::try_parse_genesis_block (std::string const & text)
{
	try
	{
		auto block = parse_block_from_genesis_data (text);

		// The ledger starts with the account the block names
		if (block->account_field ().has_value ())
		{
			return block;
		}
	}
	catch (boost::property_tree::ptree_error const &)
	{
		// Not JSON, or not a block
	}
	return nullptr;
}
