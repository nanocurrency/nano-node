#include <nano/boost/beast/core/flat_buffer.hpp>
#include <nano/boost/beast/http.hpp>
#include <nano/crypto_lib/random_pool.hpp>
#include <nano/lib/block_type.hpp>
#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/jsonconfig.hpp>
#include <nano/lib/lmdbconfig.hpp>
#include <nano/lib/node_capabilities.hpp>
#include <nano/lib/ratios.hpp>
#include <nano/lib/rpcconfig.hpp>
#include <nano/lib/thread_runner.hpp>
#include <nano/lib/threading.hpp>
#include <nano/lib/version.hpp>
#include <nano/lib/work_version.hpp>
#include <nano/node/active_elections.hpp>
#include <nano/node/backlog_scan.hpp>
#include <nano/node/block_processor.hpp>
#include <nano/node/bootstrap/bootstrap_service.hpp>
#include <nano/node/cementing_set.hpp>
#include <nano/node/election.hpp>
#include <nano/node/http_callbacks.hpp>
#include <nano/node/ipc/ipc_config.hpp>
#include <nano/node/ipc/ipc_server.hpp>
#include <nano/node/json_handler.hpp>
#include <nano/node/network.hpp>
#include <nano/node/node_observers.hpp>
#include <nano/node/node_rpc_config.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/online_reps.hpp>
#include <nano/node/scheduler/component.hpp>
#include <nano/node/scheduler/manual.hpp>
#include <nano/node/scheduler/priority.hpp>
#include <nano/node/telemetry.hpp>
#include <nano/node/unchecked_map.hpp>
#include <nano/node/vote_processor.hpp>
#include <nano/node/wallet.hpp>
#include <nano/node/work_generator.hpp>
#include <nano/rpc/rpc_host.hpp>
#include <nano/rpc/rpc_request_processor.hpp>
#include <nano/rpc_test/common.hpp>
#include <nano/rpc_test/rpc_context.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/secure/ledger_set_cemented.hpp>
#include <nano/secure/network_params.hpp>
#include <nano/secure/vote.hpp>
#include <nano/store/ledger/account.hpp>
#include <nano/store/ledger/confirmation_height.hpp>
#include <nano/store/ledger/peer.hpp>
#include <nano/store/ledger/version.hpp>
#include <nano/test_common/chains.hpp>
#include <nano/test_common/network.hpp>
#include <nano/test_common/random.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/telemetry.hpp>
#include <nano/test_common/test_response.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <boost/format.hpp>
#include <boost/property_tree/json_parser.hpp>

#include <algorithm>
#include <map>
#include <ranges>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>

#include <lmdb/libraries/liblmdb/lmdb.h>

using namespace std::chrono_literals;
using namespace nano::test;
using namespace nano;

TEST (rpc, creation)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	ASSERT_NO_THROW (add_rpc (system, node));
}

TEST (rpc, wrapped_task)
{
	nano::test::system system;
	auto & node = *add_ipc_enabled_node (system);
	nano::node_rpc_config node_rpc_config;
	std::atomic<bool> response (false);
	auto response_handler_l ([&response] (std::string const & response_a) {
		std::stringstream istream (response_a);
		boost::property_tree::ptree json_l;
		ASSERT_NO_THROW (boost::property_tree::read_json (istream, json_l));
		ASSERT_EQ (1, json_l.count ("error"));
		ASSERT_EQ ("Unable to parse JSON", json_l.get<std::string> ("error"));
		response = true;
	});
	auto handler_l (std::make_shared<nano::json_handler> (node, node_rpc_config, "", response_handler_l));
	auto task (handler_l->create_worker_task ([] (std::shared_ptr<nano::json_handler> const &) {
		// Exception should get caught
		throw std::runtime_error ("");
	}));
	system.nodes[0]->workers.post (task);
	ASSERT_TIMELY_EQ (5s, response, true);
}

TEST (rpc, account_balance)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);

	// Add a send block (which will add a pending entry too) for the genesis account
	nano::state_block_builder builder;

	auto send1 = builder.make_block ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();

	ASSERT_EQ (nano::block_status::progress, node->process (send1));
	ASSERT_TIMELY (5s, !node->active.active (*send1));

	auto const rpc_ctx = add_rpc (system, node);

	boost::property_tree::ptree request;
	request.put ("action", "account_balance");
	request.put ("account", nano::dev::genesis_key.pub.to_account ());

	// The send and pending should be unconfirmed
	{
		auto response (wait_response (system, rpc_ctx, request));
		std::string balance_text (response.get<std::string> ("balance"));
		ASSERT_EQ ("340282366920938463463374607431768211455", balance_text);
		std::string pending_text (response.get<std::string> ("pending"));
		ASSERT_EQ ("0", pending_text);
	}

	request.put ("include_only_confirmed", false);
	{
		auto response (wait_response (system, rpc_ctx, request));
		std::string balance_text (response.get<std::string> ("balance"));
		ASSERT_EQ ("340282366920938463463374607431768211454", balance_text);
		std::string pending_text (response.get<std::string> ("pending"));
		ASSERT_EQ ("1", pending_text);
	}
}

TEST (rpc, account_block_count)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "account_block_count");
	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	auto response (wait_response (system, rpc_ctx, request));
	std::string block_count_text (response.get<std::string> ("block_count"));
	ASSERT_EQ ("1", block_count_text);
}

TEST (rpc, account_create)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "account_create");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	auto response0 (wait_response (system, rpc_ctx, request));
	auto account_text0 (response0.get<std::string> ("account"));
	nano::account account0;
	ASSERT_FALSE (account0.decode_account (account_text0));
	ASSERT_TRUE (system.wallet (0)->exists (account0));
	constexpr uint64_t max_index (std::numeric_limits<uint32_t>::max ());
	request.put ("index", max_index);
	auto response1 (wait_response (system, rpc_ctx, request, 10s));
	auto account_text1 (response1.get<std::string> ("account"));
	nano::account account1;
	ASSERT_FALSE (account1.decode_account (account_text1));
	ASSERT_TRUE (system.wallet (0)->exists (account1));
	request.put ("index", max_index + 1);
	auto response2 (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (std::error_code (nano::error_common::invalid_index).message (), response2.get<std::string> ("error"));
}

TEST (rpc, account_weight)
{
	nano::keypair key;
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	nano::block_hash latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto block = builder
				 .change ()
				 .previous (latest)
				 .representative (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*node1->work_generate_blocking (latest))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (block));
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request;
	request.put ("action", "account_weight");
	request.put ("account", key.pub.to_account ());
	auto response (wait_response (system, rpc_ctx, request));
	std::string balance_text (response.get<std::string> ("weight"));
	ASSERT_EQ ("340282366920938463463374607431768211455", balance_text);
}

TEST (rpc, wallet_contains)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("action", "wallet_contains");
	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	auto response (wait_response (system, rpc_ctx, request));
	std::string exists_text (response.get<std::string> ("exists"));
	ASSERT_EQ ("1", exists_text);
}

TEST (rpc, wallet_doesnt_contain)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("action", "wallet_contains");
	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	auto response (wait_response (system, rpc_ctx, request));
	std::string exists_text (response.get<std::string> ("exists"));
	ASSERT_EQ ("0", exists_text);
}

TEST (rpc, validate_account_number)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "validate_account_number");
	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	auto response (wait_response (system, rpc_ctx, request));
	std::string exists_text (response.get<std::string> ("valid"));
	ASSERT_EQ ("1", exists_text);
}

TEST (rpc, validate_account_invalid)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	std::string account = nano::dev::genesis_key.pub.to_account ();
	account[0] ^= 0x1;
	boost::property_tree::ptree request;
	request.put ("action", "validate_account_number");
	request.put ("account", account);
	auto response (wait_response (system, rpc_ctx, request));
	std::string exists_text (response.get<std::string> ("valid"));
	ASSERT_EQ ("0", exists_text);
}

TEST (rpc, send)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("action", "send");
	request.put ("source", nano::dev::genesis_key.pub.to_account ());
	request.put ("destination", nano::dev::genesis_key.pub.to_account ());
	request.put ("amount", "100");
	ASSERT_EQ (node->balance (nano::dev::genesis_key.pub), nano::dev::constants.genesis_amount);
	auto response (wait_response (system, rpc_ctx, request, 10s));
	std::string block_text (response.get<std::string> ("block"));
	nano::block_hash block;
	ASSERT_FALSE (block.decode_hex (block_text));
	ASSERT_TRUE (node->block_or_pruned_exists (block));
	ASSERT_EQ (node->latest (nano::dev::genesis_key.pub), block);
	ASSERT_NE (node->balance (nano::dev::genesis_key.pub), nano::dev::constants.genesis_amount);
}

TEST (rpc, send_fail)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("action", "send");
	request.put ("source", nano::dev::genesis_key.pub.to_account ());
	request.put ("destination", nano::dev::genesis_key.pub.to_account ());
	request.put ("amount", "100");
	auto response (wait_response (system, rpc_ctx, request, 10s));
	ASSERT_EQ (std::error_code (nano::error_wallet::account_not_found).message (), response.get<std::string> ("error"));

	// A watched source has no key to sign with, which is the reason given, and the account keeps its head
	ASSERT_TRUE (system.wallet (0)->insert_watch (nano::dev::genesis_key.pub));
	auto watched = wait_response (system, rpc_ctx, request);
	ASSERT_EQ (std::error_code (nano::error_wallet::account_watch_only).message (), watched.get<std::string> ("error"));
	ASSERT_EQ (nano::dev::genesis->hash (), node->latest (nano::dev::genesis_key.pub));
}

TEST (rpc, send_work)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("action", "send");
	request.put ("source", nano::dev::genesis_key.pub.to_account ());
	request.put ("destination", nano::dev::genesis_key.pub.to_account ());
	request.put ("amount", "100");
	request.put ("work", "1");
	auto response (wait_response (system, rpc_ctx, request, 10s));
	ASSERT_EQ (std::error_code (nano::error_common::invalid_work).message (), response.get<std::string> ("error"));
	request.erase ("work");
	request.put ("work", nano::to_string_hex (*node->work_generate_blocking (node->latest (nano::dev::genesis_key.pub))));
	auto response2 (wait_response (system, rpc_ctx, request, 10s));
	std::string block_text (response2.get<std::string> ("block"));
	nano::block_hash block;
	ASSERT_FALSE (block.decode_hex (block_text));
	ASSERT_TRUE (node->block_or_pruned_exists (block));
	ASSERT_EQ (node->latest (nano::dev::genesis_key.pub), block);
}

TEST (rpc, send_work_disabled)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.work_threads = 0;
	auto node = add_ipc_enabled_node (system, node_config);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("action", "send");
	request.put ("source", nano::dev::genesis_key.pub.to_account ());
	request.put ("destination", nano::dev::genesis_key.pub.to_account ());
	request.put ("amount", "100");
	auto response (wait_response (system, rpc_ctx, request, 10s));
	ASSERT_EQ (std::error_code (nano::error_common::disabled_work_generation).message (), response.get<std::string> ("error"));
}

TEST (rpc, send_idempotent)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("action", "send");
	request.put ("source", nano::dev::genesis_key.pub.to_account ());
	request.put ("destination", nano::account{}.to_account ());
	request.put ("amount", (nano::dev::constants.genesis_amount - (nano::dev::constants.genesis_amount / 4)).convert_to<std::string> ());
	request.put ("id", "123abc");
	auto response (wait_response (system, rpc_ctx, request));
	std::string block_text (response.get<std::string> ("block"));
	nano::block_hash block;
	ASSERT_FALSE (block.decode_hex (block_text));
	ASSERT_TRUE (node->block_or_pruned_exists (block));
	ASSERT_EQ (node->balance (nano::dev::genesis_key.pub), nano::dev::constants.genesis_amount / 4);
	auto response2 (wait_response (system, rpc_ctx, request));
	ASSERT_EQ ("", response2.get<std::string> ("error", ""));
	ASSERT_EQ (block_text, response2.get<std::string> ("block"));
	ASSERT_EQ (node->balance (nano::dev::genesis_key.pub), nano::dev::constants.genesis_amount / 4);
	request.erase ("id");
	request.put ("id", "456def");
	auto response3 (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (std::error_code (nano::error_common::insufficient_balance).message (), response3.get<std::string> ("error"));
}

TEST (rpc, send_epoch_2)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);

	// Upgrade the genesis account to epoch 2
	std::shared_ptr<nano::block> epoch1, epoch2;
	ASSERT_TRUE (epoch1 = system.upgrade_genesis_epoch (*node, nano::epoch::epoch_1));
	ASSERT_TRUE (epoch2 = system.upgrade_genesis_epoch (*node, nano::epoch::epoch_2));
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv, nano::wallet::next_work::on_demand);
	ASSERT_TIMELY (5s, nano::test::confirmed (*node, { epoch1, epoch2 }));

	auto target_difficulty = nano::dev::network_params.work.threshold (nano::work_version::work_1, nano::block_details (nano::epoch::epoch_2, true, false, false));
	ASSERT_LT (node->network_params.work.entry, target_difficulty);
	auto min_difficulty = node->network_params.work.entry;

	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("action", "send");
	request.put ("source", nano::dev::genesis_key.pub.to_account ());
	request.put ("destination", nano::keypair ().pub.to_account ());
	request.put ("amount", "1");

	// Test that the correct error is given if there is insufficient work
	auto latest = node->ledger.any.account_head (node->ledger.tx_begin_read (), nano::dev::genesis_key.pub);
	auto insufficient = system.work_generate_limited (latest, min_difficulty, target_difficulty);
	request.put ("work", nano::to_string_hex (insufficient));
	{
		auto response (wait_response (system, rpc_ctx, request));
		std::error_code ec (nano::error_common::invalid_work);
		ASSERT_EQ (1, response.count ("error"));
		ASSERT_EQ (response.get<std::string> ("error"), ec.message ());
	}
}

TEST (rpc, send_ipc_random_id)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	std::atomic<bool> got_request{ false };
	rpc_ctx.node_rpc_config->set_request_callback ([&got_request] (boost::property_tree::ptree const & request_a) {
		EXPECT_TRUE (request_a.count ("id"));
		got_request = true;
	});
	boost::property_tree::ptree request;
	request.put ("action", "send");
	auto response (wait_response (system, rpc_ctx, request, 10s));
	ASSERT_EQ (1, response.count ("error"));
	ASSERT_EQ ("Unable to parse JSON", response.get<std::string> ("error"));
	ASSERT_TRUE (got_request);
}

TEST (rpc, stop)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "stop");
	auto response (wait_response (system, rpc_ctx, request));
}

TEST (rpc, wallet_add)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	nano::keypair key1;
	std::string key_text = key1.prv.to_string ();
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("action", "wallet_add");
	request.put ("key", key_text);
	auto response (wait_response (system, rpc_ctx, request));
	std::string account_text1 (response.get<std::string> ("account"));
	ASSERT_EQ (account_text1, key1.pub.to_account ());
	ASSERT_TRUE (system.wallet (0)->exists (key1.pub));
}

TEST (rpc, wallet_password_valid)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("action", "password_valid");
	auto response (wait_response (system, rpc_ctx, request));
	std::string account_text1 (response.get<std::string> ("valid"));
	ASSERT_EQ (account_text1, "1");
}

TEST (rpc, wallet_password_change)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("action", "password_change");
	request.put ("password", "test");
	auto response (wait_response (system, rpc_ctx, request));
	std::string account_text1 (response.get<std::string> ("changed"));
	ASSERT_EQ (account_text1, "1");
	ASSERT_FALSE (system.wallet (0)->is_locked ());
	ASSERT_FALSE (system.wallet (0)->enter_password (""));
	ASSERT_TRUE (system.wallet (0)->is_locked ());
	ASSERT_TRUE (system.wallet (0)->enter_password ("test"));
	ASSERT_FALSE (system.wallet (0)->is_locked ());
}

TEST (rpc, wallet_password_enter)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	nano::raw_key password_l;
	password_l.clear ();
	system.deadline_set (10s);
	while (password_l == 0)
	{
		ASSERT_NO_ERROR (system.poll ());
		system.wallet (0)->store.password.value (password_l);
	}
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("action", "password_enter");
	request.put ("password", "");
	auto response (wait_response (system, rpc_ctx, request));
	std::string account_text1 (response.get<std::string> ("valid"));
	ASSERT_EQ (account_text1, "1");
}

TEST (rpc, wallet_representative)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("action", "wallet_representative");
	auto response (wait_response (system, rpc_ctx, request));
	std::string account_text1 (response.get<std::string> ("representative"));
	ASSERT_EQ (account_text1, nano::dev::genesis_key.pub.to_account ());
}

TEST (rpc, wallet_representative_set)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	nano::keypair key;
	request.put ("action", "wallet_representative_set");
	request.put ("representative", key.pub.to_account ());
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (key.pub, system.wallet (0)->get_representative ());
}

TEST (rpc, wallet_representative_set_force)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	nano::keypair key;
	request.put ("action", "wallet_representative_set");
	request.put ("representative", key.pub.to_account ());
	request.put ("update_existing_accounts", true);
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (key.pub, system.wallet (0)->get_representative ());
	nano::account representative{};
	while (representative != key.pub)
	{
		auto transaction = node->ledger.tx_begin_read ();
		auto info = node->ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
		if (info)
		{
			representative = info->representative;
		}
		ASSERT_NO_ERROR (system.poll ());
	}
}

TEST (rpc, account_list)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	nano::keypair key2;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	system.wallet (0)->insert_adhoc (key2.prv);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("action", "account_list");
	auto response (wait_response (system, rpc_ctx, request));
	auto & accounts_node (response.get_child ("accounts"));
	std::vector<nano::account> accounts;
	for (auto i (accounts_node.begin ()), j (accounts_node.end ()); i != j; ++i)
	{
		auto account (i->second.get<std::string> (""));
		nano::account number;
		ASSERT_FALSE (number.decode_account (account));
		accounts.push_back (number);
	}
	ASSERT_EQ (2, accounts.size ());
	for (auto i (accounts.begin ()), j (accounts.end ()); i != j; ++i)
	{
		ASSERT_TRUE (system.wallet (0)->exists (*i));
	}
}

TEST (rpc, wallet_key_valid)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("action", "wallet_key_valid");
	auto response (wait_response (system, rpc_ctx, request));
	std::string exists_text (response.get<std::string> ("valid"));
	ASSERT_EQ ("1", exists_text);
}

TEST (rpc, wallet_create)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "wallet_create");
	auto response (wait_response (system, rpc_ctx, request));
	std::string wallet_text (response.get<std::string> ("wallet"));
	nano::wallet_id wallet_id;
	ASSERT_FALSE (wallet_id.decode_hex (wallet_text));
	ASSERT_NE (nullptr, node->wallets.open (wallet_id));
}

TEST (rpc, wallet_create_seed)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	nano::raw_key seed;
	nano::random_pool::generate_block (seed.bytes.data (), seed.bytes.size ());
	auto prv = nano::deterministic_key (seed, 0);
	auto pub (nano::pub_key (prv));
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "wallet_create");
	request.put ("seed", seed.to_string ());
	auto response (wait_response (system, rpc_ctx, request, 10s));
	std::string wallet_text (response.get<std::string> ("wallet"));
	nano::wallet_id wallet_id;
	ASSERT_FALSE (wallet_id.decode_hex (wallet_text));
	auto existing (node->wallets.open (wallet_id));
	ASSERT_NE (nullptr, existing);
	{
		auto seed0 = existing->get_seed ();
		ASSERT_TRUE (seed0);
		ASSERT_EQ (seed, seed0.value ());
	}
	auto account_text (response.get<std::string> ("last_restored_account"));
	nano::account account;
	ASSERT_FALSE (account.decode_account (account_text));
	ASSERT_TRUE (existing->exists (account));
	ASSERT_EQ (pub, account);
	ASSERT_EQ ("1", response.get<std::string> ("restored_count"));
}

TEST (rpc, wallet_export)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "wallet_export");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	std::string wallet_json (response.get<std::string> ("json"));
	// Verify exported JSON is valid by importing it into a new wallet
	auto new_wallet = node->wallets.create (nano::random_wallet_id ()).value ();
	ASSERT_TRUE (new_wallet->import (wallet_json, ""));
	ASSERT_TRUE (new_wallet->exists (nano::dev::genesis_key.pub));
}

TEST (rpc, wallet_destroy)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto const rpc_ctx = add_rpc (system, node);
	auto wallet_id (node->wallets.wallet_ids ().front ());
	boost::property_tree::ptree request;
	request.put ("action", "wallet_destroy");
	request.put ("wallet", wallet_id.to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (nullptr, node->wallets.open (wallet_id));
}

TEST (rpc, account_move)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto wallet_id (node->wallets.wallet_ids ().front ());
	auto destination (system.wallet (0));
	destination->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key;
	auto source_id = nano::random_wallet_id ();
	auto source = node->wallets.create (source_id).value ();
	source->insert_adhoc (key.prv);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "account_move");
	request.put ("wallet", wallet_id.to_string ());
	request.put ("source", source_id.to_string ());
	boost::property_tree::ptree keys;
	boost::property_tree::ptree entry;
	entry.put ("", key.pub.to_account ());
	keys.push_back (std::make_pair ("", entry));
	request.add_child ("accounts", keys);
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ ("1", response.get<std::string> ("moved"));
	ASSERT_TRUE (destination->exists (key.pub));
	ASSERT_TRUE (destination->exists (nano::dev::genesis_key.pub));
	ASSERT_TRUE (source->accounts ().empty ());

	// Moving keys into the wallet that already holds them keeps the imported and the seed entry intact
	auto deterministic = destination->insert_deterministic (nano::wallet::next_work::on_demand);
	ASSERT_TRUE (deterministic);
	entry.put ("", deterministic.value ().to_account ());
	request.get_child ("accounts").push_back (std::make_pair ("", entry));
	request.put ("source", wallet_id.to_string ());
	auto same_wallet = wait_response (system, rpc_ctx, request);
	ASSERT_EQ ("1", same_wallet.get<std::string> ("moved"));
	auto retained_key = destination->fetch_prv (key.pub);
	ASSERT_TRUE (retained_key);
	ASSERT_EQ (key.prv, retained_key.value ());
	ASSERT_EQ (nano::wallet::key_type::deterministic, destination->key_type (deterministic.value ()));
	ASSERT_TRUE (destination->fetch_prv (deterministic.value ()));

	// Within the emptied source wallet nothing moves, and a watch-only entry stays where it is
	request.put_child ("accounts", keys);
	request.put ("wallet", source_id.to_string ());
	request.put ("source", source_id.to_string ());
	ASSERT_EQ ("0", wait_response (system, rpc_ctx, request).get<std::string> ("moved"));
	ASSERT_TRUE (source->insert_watch (key.pub));
	ASSERT_EQ ("0", wait_response (system, rpc_ctx, request).get<std::string> ("moved"));
	ASSERT_TRUE (source->exists (key.pub));
}

/*
 * An unparseable account in the list rejects the whole request.
 */
TEST (rpc, account_move_invalid_account)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto wallet_id (node->wallets.wallet_ids ().front ());
	auto destination (system.wallet (0));
	nano::keypair key;
	auto source_id = nano::random_wallet_id ();
	auto source = node->wallets.create (source_id).value ();
	source->insert_adhoc (key.prv);

	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "account_move");
	request.put ("wallet", wallet_id.to_string ());
	request.put ("source", source_id.to_string ());
	boost::property_tree::ptree keys;
	boost::property_tree::ptree entry, bad_entry;
	entry.put ("", key.pub.to_account ());
	keys.push_back (std::make_pair ("", entry));
	bad_entry.put ("", "not_an_account");
	keys.push_back (std::make_pair ("", bad_entry));
	request.add_child ("accounts", keys);
	auto response = wait_response (system, rpc_ctx, request);

	auto error = response.get_optional<std::string> ("error");
	ASSERT_TRUE (error);
	ASSERT_EQ (std::error_code (nano::error_common::bad_account_number).message (), error.value ());
	// The valid key must stay where it was
	ASSERT_TRUE (source->exists (key.pub));
	ASSERT_FALSE (destination->exists (key.pub));
}

TEST (rpc, account_move_locked)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto wallet_id (node->wallets.wallet_ids ().front ());
	auto destination (system.wallet (0));
	nano::keypair key;
	auto source_id = nano::random_wallet_id ();
	auto source = node->wallets.create (source_id).value ();
	source->insert_adhoc (key.prv);

	// Lock destination wallet
	ASSERT_TRUE (destination->rekey ("password"));
	ASSERT_FALSE (destination->enter_password (""));
	ASSERT_TRUE (destination->is_locked ());

	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "account_move");
	request.put ("wallet", wallet_id.to_string ());
	request.put ("source", source_id.to_string ());
	boost::property_tree::ptree keys;
	boost::property_tree::ptree entry;
	entry.put ("", key.pub.to_account ());
	keys.push_back (std::make_pair ("", entry));
	request.add_child ("accounts", keys);
	auto response (wait_response (system, rpc_ctx, request));

	// Should return wallet_locked error
	auto error = response.get_optional<std::string> ("error");
	ASSERT_TRUE (error);
	ASSERT_EQ ("Wallet is locked", error.value ());
	// Key should not have been moved
	ASSERT_TRUE (source->exists (key.pub));

	// A move within the locked wallet is rejected the same way
	request.put ("source", wallet_id.to_string ());
	ASSERT_EQ ("Wallet is locked", wait_response (system, rpc_ctx, request).get<std::string> ("error"));
}

TEST (rpc, block)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "block");
	request.put ("hash", node->latest (nano::dev::genesis_key.pub).to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	auto contents (response.get<std::string> ("contents"));
	ASSERT_FALSE (contents.empty ());
	ASSERT_TRUE (response.get<bool> ("confirmed")); // Genesis block is confirmed by default
}

TEST (rpc, block_account)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "block_account");
	request.put ("hash", nano::dev::genesis->hash ().to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	std::string account_text (response.get<std::string> ("account"));
	nano::account account;
	ASSERT_FALSE (account.decode_account (account_text));
}

TEST (rpc, chain)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key;
	auto genesis (node->latest (nano::dev::genesis_key.pub));
	ASSERT_FALSE (genesis.is_zero ());
	auto block (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = 1 }).value ());
	ASSERT_NE (nullptr, block);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "chain");
	request.put ("block", block->hash ().to_string ());
	request.put ("count", std::to_string (std::numeric_limits<uint64_t>::max ()));
	auto response (wait_response (system, rpc_ctx, request));
	auto & blocks_node (response.get_child ("blocks"));
	std::vector<nano::block_hash> blocks;
	for (auto i (blocks_node.begin ()), n (blocks_node.end ()); i != n; ++i)
	{
		blocks.push_back (nano::block_hash (i->second.get<std::string> ("")));
	}
	ASSERT_EQ (2, blocks.size ());
	ASSERT_EQ (block->hash (), blocks[0]);
	ASSERT_EQ (genesis, blocks[1]);
}

TEST (rpc, chain_limit)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key;
	auto genesis (node->latest (nano::dev::genesis_key.pub));
	ASSERT_FALSE (genesis.is_zero ());
	auto block (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = 1 }).value ());
	ASSERT_NE (nullptr, block);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "chain");
	request.put ("block", block->hash ().to_string ());
	request.put ("count", 1);
	auto response (wait_response (system, rpc_ctx, request));
	auto & blocks_node (response.get_child ("blocks"));
	std::vector<nano::block_hash> blocks;
	for (auto i (blocks_node.begin ()), n (blocks_node.end ()); i != n; ++i)
	{
		blocks.push_back (nano::block_hash (i->second.get<std::string> ("")));
	}
	ASSERT_EQ (1, blocks.size ());
	ASSERT_EQ (block->hash (), blocks[0]);
}

TEST (rpc, chain_offset)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key;
	auto genesis (node->latest (nano::dev::genesis_key.pub));
	ASSERT_FALSE (genesis.is_zero ());
	auto block (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = 1 }).value ());
	ASSERT_NE (nullptr, block);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "chain");
	request.put ("block", block->hash ().to_string ());
	request.put ("count", std::to_string (std::numeric_limits<uint64_t>::max ()));
	request.put ("offset", 1);
	auto response (wait_response (system, rpc_ctx, request));
	auto & blocks_node (response.get_child ("blocks"));
	std::vector<nano::block_hash> blocks;
	for (auto i (blocks_node.begin ()), n (blocks_node.end ()); i != n; ++i)
	{
		blocks.push_back (nano::block_hash (i->second.get<std::string> ("")));
	}
	ASSERT_EQ (1, blocks.size ());
	ASSERT_EQ (genesis, blocks[0]);
}

TEST (rpc, frontier)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	std::unordered_map<nano::account, nano::block_hash> source;
	{
		auto transaction (node->store.tx_begin_write ());
		for (auto i (0); i < 1000; ++i)
		{
			nano::keypair key;
			nano::block_hash hash;
			nano::random_pool::generate_block (hash.bytes.data (), hash.bytes.size ());
			source[key.pub] = hash;
			node->store.account.put (transaction, key.pub, nano::account_info (hash, 0, 0, 0, 0, 0, nano::epoch::epoch_0));
		}
	}
	nano::keypair key;
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "frontiers");
	request.put ("account", nano::account{}.to_account ());
	request.put ("count", std::to_string (std::numeric_limits<uint64_t>::max ()));
	auto response (wait_response (system, rpc_ctx, request));
	auto & frontiers_node (response.get_child ("frontiers"));
	std::unordered_map<nano::account, nano::block_hash> frontiers;
	for (auto i (frontiers_node.begin ()), j (frontiers_node.end ()); i != j; ++i)
	{
		nano::account account;
		account.decode_account (i->first);
		nano::block_hash frontier;
		frontier.decode_hex (i->second.get<std::string> (""));
		frontiers[account] = frontier;
	}
	ASSERT_EQ (1, frontiers.erase (nano::dev::genesis_key.pub));
	ASSERT_EQ (source, frontiers);
}

TEST (rpc, frontier_limited)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	std::unordered_map<nano::account, nano::block_hash> source;
	{
		auto transaction (node->store.tx_begin_write ());
		for (auto i (0); i < 1000; ++i)
		{
			nano::keypair key;
			nano::block_hash hash;
			nano::random_pool::generate_block (hash.bytes.data (), hash.bytes.size ());
			source[key.pub] = hash;
			node->store.account.put (transaction, key.pub, nano::account_info (hash, 0, 0, 0, 0, 0, nano::epoch::epoch_0));
		}
	}
	nano::keypair key;
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "frontiers");
	request.put ("account", nano::account{}.to_account ());
	request.put ("count", std::to_string (100));
	auto response (wait_response (system, rpc_ctx, request));
	auto & frontiers_node (response.get_child ("frontiers"));
	ASSERT_EQ (100, frontiers_node.size ());
}

TEST (rpc, frontier_startpoint)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	std::unordered_map<nano::account, nano::block_hash> source;
	{
		auto transaction (node->store.tx_begin_write ());
		for (auto i (0); i < 1000; ++i)
		{
			nano::keypair key;
			nano::block_hash hash;
			nano::random_pool::generate_block (hash.bytes.data (), hash.bytes.size ());
			source[key.pub] = hash;
			node->store.account.put (transaction, key.pub, nano::account_info (hash, 0, 0, 0, 0, 0, nano::epoch::epoch_0));
		}
	}
	nano::keypair key;
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "frontiers");
	request.put ("account", source.begin ()->first.to_account ());
	request.put ("count", std::to_string (1));
	auto response (wait_response (system, rpc_ctx, request));
	auto & frontiers_node (response.get_child ("frontiers"));
	ASSERT_EQ (1, frontiers_node.size ());
	ASSERT_EQ (source.begin ()->first.to_account (), frontiers_node.begin ()->first);
}

TEST (rpc, history)
{
	nano::test::system system;
	auto node0 = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto change (system.wallet (0)->change ({ .account = nano::dev::genesis_key.pub, .representative = nano::dev::genesis_key.pub }).value ());
	ASSERT_NE (nullptr, change);
	auto send (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = nano::dev::genesis_key.pub, .amount = node0->config.receive_minimum.number () }).value ());
	ASSERT_NE (nullptr, send);
	auto receive (system.wallet (0)->receive ({ .account = send->destination (), .send_hash = send->hash (), .amount = node0->config.receive_minimum.number (), .representative = nano::dev::genesis_key.pub }).value ());
	ASSERT_NE (nullptr, receive);
	nano::block_builder builder;
	auto usend = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (node0->latest (nano::dev::genesis_key.pub))
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*node0->work_generate_blocking (node0->latest (nano::dev::genesis_key.pub)))
				 .build ();
	auto ureceive = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (usend->hash ())
					.representative (nano::dev::genesis_key.pub)
					.balance (nano::dev::constants.genesis_amount)
					.link (usend->hash ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*node0->work_generate_blocking (usend->hash ()))
					.build ();
	auto uchange = builder
				   .state ()
				   .account (nano::dev::genesis_key.pub)
				   .previous (ureceive->hash ())
				   .representative (nano::keypair ().pub)
				   .balance (nano::dev::constants.genesis_amount)
				   .link (0)
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*node0->work_generate_blocking (ureceive->hash ()))
				   .build ();
	{
		auto transaction = node0->ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, node0->ledger.process (transaction, usend));
		ASSERT_EQ (nano::block_status::progress, node0->ledger.process (transaction, ureceive));
		ASSERT_EQ (nano::block_status::progress, node0->ledger.process (transaction, uchange));
	}
	auto const rpc_ctx = add_rpc (system, node0);
	boost::property_tree::ptree request;
	request.put ("action", "history");
	request.put ("hash", uchange->hash ().to_string ());
	request.put ("count", 100);
	auto response (wait_response (system, rpc_ctx, request));
	std::vector<std::tuple<std::string, std::string, std::string, std::string>> history_l;
	auto & history_node (response.get_child ("history"));
	for (auto i (history_node.begin ()), n (history_node.end ()); i != n; ++i)
	{
		history_l.push_back (std::make_tuple (i->second.get<std::string> ("type"), i->second.get<std::string> ("account"), i->second.get<std::string> ("amount"), i->second.get<std::string> ("hash")));
	}
	ASSERT_EQ (5, history_l.size ());
	ASSERT_EQ ("receive", std::get<0> (history_l[0]));
	ASSERT_EQ (ureceive->hash ().to_string (), std::get<3> (history_l[0]));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), std::get<1> (history_l[0]));
	ASSERT_EQ (nano::Knano_ratio.convert_to<std::string> (), std::get<2> (history_l[0]));
	ASSERT_EQ (5, history_l.size ());
	ASSERT_EQ ("send", std::get<0> (history_l[1]));
	ASSERT_EQ (usend->hash ().to_string (), std::get<3> (history_l[1]));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), std::get<1> (history_l[1]));
	ASSERT_EQ (nano::Knano_ratio.convert_to<std::string> (), std::get<2> (history_l[1]));
	ASSERT_EQ ("receive", std::get<0> (history_l[2]));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), std::get<1> (history_l[2]));
	ASSERT_EQ (node0->config.receive_minimum.to_string_dec (), std::get<2> (history_l[2]));
	ASSERT_EQ (receive->hash ().to_string (), std::get<3> (history_l[2]));
	ASSERT_EQ ("send", std::get<0> (history_l[3]));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), std::get<1> (history_l[3]));
	ASSERT_EQ (node0->config.receive_minimum.to_string_dec (), std::get<2> (history_l[3]));
	ASSERT_EQ (send->hash ().to_string (), std::get<3> (history_l[3]));
	ASSERT_EQ ("receive", std::get<0> (history_l[4]));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), std::get<1> (history_l[4]));
	ASSERT_EQ (nano::dev::constants.genesis_amount.convert_to<std::string> (), std::get<2> (history_l[4]));
	ASSERT_EQ (nano::dev::genesis->hash ().to_string (), std::get<3> (history_l[4]));
}

TEST (rpc, account_history)
{
	nano::test::system system;
	auto node0 = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto change (system.wallet (0)->change ({ .account = nano::dev::genesis_key.pub, .representative = nano::dev::genesis_key.pub }).value ());
	ASSERT_NE (nullptr, change);
	auto send (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = nano::dev::genesis_key.pub, .amount = node0->config.receive_minimum.number () }).value ());
	ASSERT_NE (nullptr, send);
	auto receive (system.wallet (0)->receive ({ .account = send->destination (), .send_hash = send->hash (), .amount = node0->config.receive_minimum.number (), .representative = nano::dev::genesis_key.pub }).value ());
	ASSERT_NE (nullptr, receive);
	nano::block_builder builder;
	auto usend = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (node0->latest (nano::dev::genesis_key.pub))
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*node0->work_generate_blocking (node0->latest (nano::dev::genesis_key.pub)))
				 .build ();
	auto ureceive = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (usend->hash ())
					.representative (nano::dev::genesis_key.pub)
					.balance (nano::dev::constants.genesis_amount)
					.link (usend->hash ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*node0->work_generate_blocking (usend->hash ()))
					.build ();
	auto uchange = builder
				   .state ()
				   .account (nano::dev::genesis_key.pub)
				   .previous (ureceive->hash ())
				   .representative (nano::keypair ().pub)
				   .balance (nano::dev::constants.genesis_amount)
				   .link (0)
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*node0->work_generate_blocking (ureceive->hash ()))
				   .build ();
	{
		auto transaction = node0->ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, node0->ledger.process (transaction, usend));
		ASSERT_EQ (nano::block_status::progress, node0->ledger.process (transaction, ureceive));
		ASSERT_EQ (nano::block_status::progress, node0->ledger.process (transaction, uchange));
	}
	auto const rpc_ctx = add_rpc (system, node0);
	{
		boost::property_tree::ptree request;
		request.put ("action", "account_history");
		request.put ("account", nano::dev::genesis_key.pub.to_account ());
		request.put ("count", 100);
		auto response (wait_response (system, rpc_ctx, request, 10s));
		std::vector<std::tuple<std::string, std::string, std::string, std::string, std::string, bool>> history_l;
		auto & history_node (response.get_child ("history"));
		for (auto i (history_node.begin ()), n (history_node.end ()); i != n; ++i)
		{
			history_l.push_back (std::make_tuple (i->second.get<std::string> ("type"), i->second.get<std::string> ("account"), i->second.get<std::string> ("amount"), i->second.get<std::string> ("hash"), i->second.get<std::string> ("height"), i->second.get<bool> ("confirmed")));
		}

		ASSERT_EQ (5, history_l.size ());
		ASSERT_EQ ("receive", std::get<0> (history_l[0]));
		ASSERT_EQ (ureceive->hash ().to_string (), std::get<3> (history_l[0]));
		ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), std::get<1> (history_l[0]));
		ASSERT_EQ (nano::Knano_ratio.convert_to<std::string> (), std::get<2> (history_l[0]));
		ASSERT_EQ ("6", std::get<4> (history_l[0])); // change block (height 7) is skipped by account_history since "raw" is not set
		ASSERT_FALSE (std::get<5> (history_l[0]));
		ASSERT_EQ ("send", std::get<0> (history_l[1]));
		ASSERT_EQ (usend->hash ().to_string (), std::get<3> (history_l[1]));
		ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), std::get<1> (history_l[1]));
		ASSERT_EQ (nano::Knano_ratio.convert_to<std::string> (), std::get<2> (history_l[1]));
		ASSERT_EQ ("5", std::get<4> (history_l[1]));
		ASSERT_FALSE (std::get<5> (history_l[1]));
		ASSERT_EQ ("receive", std::get<0> (history_l[2]));
		ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), std::get<1> (history_l[2]));
		ASSERT_EQ (node0->config.receive_minimum.to_string_dec (), std::get<2> (history_l[2]));
		ASSERT_EQ (receive->hash ().to_string (), std::get<3> (history_l[2]));
		ASSERT_EQ ("4", std::get<4> (history_l[2]));
		ASSERT_FALSE (std::get<5> (history_l[2]));
		ASSERT_EQ ("send", std::get<0> (history_l[3]));
		ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), std::get<1> (history_l[3]));
		ASSERT_EQ (node0->config.receive_minimum.to_string_dec (), std::get<2> (history_l[3]));
		ASSERT_EQ (send->hash ().to_string (), std::get<3> (history_l[3]));
		ASSERT_EQ ("3", std::get<4> (history_l[3]));
		ASSERT_FALSE (std::get<5> (history_l[3]));
		ASSERT_EQ ("receive", std::get<0> (history_l[4]));
		ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), std::get<1> (history_l[4]));
		ASSERT_EQ (nano::dev::constants.genesis_amount.convert_to<std::string> (), std::get<2> (history_l[4]));
		ASSERT_EQ (nano::dev::genesis->hash ().to_string (), std::get<3> (history_l[4]));
		ASSERT_EQ ("1", std::get<4> (history_l[4])); // change block (height 2) is skipped
		ASSERT_TRUE (std::get<5> (history_l[4]));
	}
	// Test count and reverse
	{
		boost::property_tree::ptree request;
		request.put ("action", "account_history");
		request.put ("account", nano::dev::genesis_key.pub.to_account ());
		request.put ("reverse", true);
		request.put ("count", 1);
		auto response (wait_response (system, rpc_ctx, request, 10s));
		auto & history_node (response.get_child ("history"));
		ASSERT_EQ (1, history_node.size ());
		ASSERT_EQ ("1", history_node.begin ()->second.get<std::string> ("height"));
		ASSERT_EQ (change->hash ().to_string (), response.get<std::string> ("next"));
	}
	// Overflowing offsets saturate and yield an empty history instead of wrapping to a valid height
	{
		boost::property_tree::ptree request;
		request.put ("action", "account_history");
		request.put ("account", nano::dev::genesis_key.pub.to_account ());
		request.put ("reverse", true);
		request.put ("count", 100);
		request.put ("offset", "18446744073709551615");
		auto response (wait_response (system, rpc_ctx, request, 10s));
		ASSERT_EQ (0, response.get_child ("history").size ());
	}
	{
		boost::property_tree::ptree request;
		request.put ("action", "account_history");
		request.put ("account", nano::dev::genesis_key.pub.to_account ());
		request.put ("count", 100);
		request.put ("offset", "18446744073709551615");
		auto response (wait_response (system, rpc_ctx, request, 10s));
		ASSERT_EQ (0, response.get_child ("history").size ());
	}
	// Test include_linked_account
	{
		boost::property_tree::ptree request;
		request.put ("action", "account_history");
		request.put ("account", nano::dev::genesis_key.pub.to_account ());
		request.put ("include_linked_account", true);
		request.put ("count", 2);
		auto response (wait_response (system, rpc_ctx, request, 10s));
		std::vector<std::tuple<std::string, std::string, std::string>> history_l;
		auto & history_node (response.get_child ("history"));
		for (auto i (history_node.begin ()), n (history_node.end ()); i != n; ++i)
		{
			history_l.push_back (std::make_tuple (i->second.get<std::string> ("type"), i->second.get<std::string> ("hash"), i->second.get<std::string> ("linked_account")));
		}
		ASSERT_EQ (2, history_node.size ());
		ASSERT_EQ ("receive", std::get<0> (history_l[0]));
		ASSERT_EQ (ureceive->hash ().to_string (), std::get<1> (history_l[0]));
		ASSERT_EQ (usend->account ().to_account (), std::get<2> (history_l[0]));
		ASSERT_EQ ("send", std::get<0> (history_l[1]));
		ASSERT_EQ (usend->hash ().to_string (), std::get<1> (history_l[1]));
		ASSERT_EQ (ureceive->account ().to_account (), std::get<2> (history_l[1]));
	}

	// Test filtering
	auto account2 = system.wallet (0)->insert_deterministic ().value ();
	auto send2 (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = account2, .amount = node0->config.receive_minimum.number () }).value ());
	ASSERT_NE (nullptr, send2);
	auto receive2 (system.wallet (0)->receive ({ .account = send2->destination (), .send_hash = send2->hash (), .amount = node0->config.receive_minimum.number (), .representative = account2 }).value ());
	// Test filter for send state blocks
	ASSERT_NE (nullptr, receive2);
	{
		boost::property_tree::ptree request;
		request.put ("action", "account_history");
		request.put ("account", nano::dev::genesis_key.pub.to_account ());
		boost::property_tree::ptree other_account;
		other_account.put ("", account2.to_account ());
		boost::property_tree::ptree filtered_accounts;
		filtered_accounts.push_back (std::make_pair ("", other_account));
		request.add_child ("account_filter", filtered_accounts);
		request.put ("count", 100);
		auto response (wait_response (system, rpc_ctx, request));
		auto history_node (response.get_child ("history"));
		ASSERT_EQ (history_node.size (), 2);
	}
	// Test filter for receive state blocks
	{
		boost::property_tree::ptree request;
		request.put ("action", "account_history");
		request.put ("account", account2.to_account ());
		boost::property_tree::ptree other_account;
		other_account.put ("", nano::dev::genesis_key.pub.to_account ());
		boost::property_tree::ptree filtered_accounts;
		filtered_accounts.push_back (std::make_pair ("", other_account));
		request.add_child ("account_filter", filtered_accounts);
		request.put ("count", 100);
		auto response (wait_response (system, rpc_ctx, request));
		auto history_node (response.get_child ("history"));
		ASSERT_EQ (history_node.size (), 1);
	}
}

TEST (rpc, history_count)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto change (system.wallet (0)->change ({ .account = nano::dev::genesis_key.pub, .representative = nano::dev::genesis_key.pub }).value ());
	ASSERT_NE (nullptr, change);
	auto send (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = nano::dev::genesis_key.pub, .amount = node->config.receive_minimum.number () }).value ());
	ASSERT_NE (nullptr, send);
	auto receive (system.wallet (0)->receive ({ .account = send->destination (), .send_hash = send->hash (), .amount = node->config.receive_minimum.number (), .representative = nano::dev::genesis_key.pub }).value ());
	ASSERT_NE (nullptr, receive);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "history");
	request.put ("hash", receive->hash ().to_string ());
	request.put ("count", 1);
	auto response (wait_response (system, rpc_ctx, request));
	auto & history_node (response.get_child ("history"));
	ASSERT_EQ (1, history_node.size ());
}

TEST (rpc, history_pruning)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.enable_voting = false; // Remove after allowing pruned voting
	nano::node_flags node_flags;
	node_flags.enable_pruning = true;
	node_flags.disable_topo_index = true; // Topo index is incompatible with pruning
	auto node0 = add_ipc_enabled_node (system, node_config, node_flags);
	std::vector<std::shared_ptr<nano::block>> blocks;

	nano::block_builder builder;

	// noop change block
	auto change = builder
				  .change ()
				  .previous (nano::dev::genesis->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*node0->work.generate (nano::dev::genesis->hash ()))
				  .build ();
	blocks.push_back (change);

	// legacy send to itself
	auto send = builder
				.send ()
				.previous (change->hash ())
				.destination (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - node0->config.receive_minimum.number ())
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node0->work.generate (change->hash ()))
				.build ();
	blocks.push_back (send);

	// legacy receive the legacy self send
	auto receive = builder
				   .receive ()
				   .previous (send->hash ())
				   .source (send->hash ())
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*node0->work.generate (send->hash ()))
				   .build ();
	blocks.push_back (receive);

	// non legacy self send
	auto usend = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (receive->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*node0->work_generate_blocking (receive->hash ()))
				 .build ();
	blocks.push_back (usend);

	// non legacy receive of the non legacy self send
	auto ureceive = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (usend->hash ())
					.representative (nano::dev::genesis_key.pub)
					.balance (nano::dev::constants.genesis_amount)
					.link (usend->hash ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*node0->work_generate_blocking (usend->hash ()))
					.build ();
	blocks.push_back (ureceive);

	// change genesis to a random rep
	auto uchange = builder
				   .state ()
				   .account (nano::dev::genesis_key.pub)
				   .previous (ureceive->hash ())
				   .representative (nano::keypair ().pub)
				   .balance (nano::dev::constants.genesis_amount)
				   .link (0)
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*node0->work_generate_blocking (ureceive->hash ()))
				   .build ();
	blocks.push_back (uchange);

	nano::test::process_live (*node0, blocks);
	ASSERT_TIMELY (5s, nano::test::exists (*node0, blocks));
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);

	nano::test::confirm (node0->ledger, blocks);

	// Prune block "change"
	{
		auto transaction = node0->ledger.tx_begin_write ();
		ASSERT_EQ (1, node0->ledger.pruning_action (transaction, change->hash (), 1));
	}

	auto const rpc_ctx = add_rpc (system, node0);
	boost::property_tree::ptree request;
	request.put ("action", "history");
	request.put ("hash", send->hash ().to_string ());
	request.put ("count", 100);
	auto response = wait_response (system, rpc_ctx, request);
	auto history_node = response.get_child ("history");
	ASSERT_EQ (history_node.size (), 1);
	auto entry = (*history_node.begin ()).second;
	ASSERT_EQ ("send", entry.get<std::string> ("type"));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), entry.get<std::string> ("account", "N/A"));
	ASSERT_EQ ("N/A", entry.get<std::string> ("amount", "N/A"));
	ASSERT_EQ (send->hash ().to_string (), entry.get<std::string> ("hash"));

	// Prune block "send"
	{
		auto transaction = node0->ledger.tx_begin_write ();
		ASSERT_EQ (1, node0->ledger.pruning_action (transaction, send->hash (), 1));
	}

	boost::property_tree::ptree request2;
	request2.put ("action", "history");
	request2.put ("hash", receive->hash ().to_string ());
	request2.put ("count", 100);
	response = wait_response (system, rpc_ctx, request2);
	history_node = response.get_child ("history");
	ASSERT_EQ (history_node.size (), 1);
	entry = (*history_node.begin ()).second;
	ASSERT_EQ ("receive", entry.get<std::string> ("type"));
	ASSERT_EQ ("N/A", entry.get<std::string> ("account", "N/A"));
	ASSERT_EQ ("N/A", entry.get<std::string> ("amount", "N/A"));
	ASSERT_EQ (receive->hash ().to_string (), entry.get<std::string> ("hash"));

	// Prune block "receive"
	{
		auto transaction = node0->ledger.tx_begin_write ();
		ASSERT_EQ (1, node0->ledger.pruning_action (transaction, receive->hash (), 1));
	}

	boost::property_tree::ptree request3;
	request3.put ("action", "history");
	request3.put ("hash", uchange->hash ().to_string ());
	request3.put ("count", 100);
	response = wait_response (system, rpc_ctx, request3);
	history_node = response.get_child ("history");
	ASSERT_EQ (history_node.size (), 2);

	// first array element
	entry = (*history_node.begin ()).second;
	ASSERT_EQ ("receive", entry.get<std::string> ("type"));
	ASSERT_EQ (ureceive->hash ().to_string (), entry.get<std::string> ("hash"));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), entry.get<std::string> ("account", "N/A"));
	ASSERT_EQ (nano::Knano_ratio.convert_to<std::string> (), entry.get<std::string> ("amount", "N/A"));

	// second array element
	entry = (*(++history_node.begin ())).second;
	ASSERT_EQ ("unknown", entry.get<std::string> ("type"));
	ASSERT_EQ ("N/A", entry.get<std::string> ("account", "N/A"));
	ASSERT_EQ ("N/A", entry.get<std::string> ("amount", "N/A"));
	ASSERT_EQ (usend->hash ().to_string (), entry.get<std::string> ("hash"));
}

TEST (rpc, account_history_state_open)
{
	nano::test::system system;
	nano::keypair key;
	auto node0 = add_ipc_enabled_node (system);
	auto blocks = nano::test::setup_new_account (system, *node0, 1, nano::dev::genesis_key, key, key.pub, true);
	auto const rpc_ctx = add_rpc (system, node0);
	boost::property_tree::ptree request;
	request.put ("action", "account_history");
	request.put ("account", key.pub.to_account ());
	request.put ("count", 1);
	auto response (wait_response (system, rpc_ctx, request, 10s));
	auto & history_node (response.get_child ("history"));
	ASSERT_EQ (1, history_node.size ());
	auto history0 = *history_node.begin ();
	ASSERT_EQ ("1", history0.second.get<std::string> ("height"));
	ASSERT_EQ ("receive", history0.second.get<std::string> ("type"));
	ASSERT_EQ (blocks.second->hash ().to_string (), history0.second.get<std::string> ("hash"));
}

TEST (rpc, process_block)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);
	nano::keypair key;
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node1->work_generate_blocking (latest))
				.build ();
	boost::property_tree::ptree request;
	request.put ("action", "process");
	std::string json;
	send->serialize_json (json);
	request.put ("block", json);
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_TIMELY_EQ (10s, node1->latest (nano::dev::genesis_key.pub), send->hash ());
		std::string send_hash (response.get<std::string> ("hash"));
		ASSERT_EQ (send->hash ().to_string (), send_hash);
	}
	request.put ("json_block", true);
	{
		auto response (wait_response (system, rpc_ctx, request));
		std::error_code ec (nano::error_blocks::invalid_block);
		ASSERT_EQ (ec.message (), response.get<std::string> ("error"));
	}
}

TEST (rpc, process_json_block)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);
	nano::keypair key;
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node1->work_generate_blocking (latest))
				.build ();
	boost::property_tree::ptree request;
	request.put ("action", "process");
	boost::property_tree::ptree block_node;
	send->serialize_json (block_node);
	request.add_child ("block", block_node);
	{
		auto response (wait_response (system, rpc_ctx, request));
		std::error_code ec (nano::error_blocks::invalid_block);
		ASSERT_EQ (ec.message (), response.get<std::string> ("error"));
	}
	request.put ("json_block", true);
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_TIMELY_EQ (10s, node1->latest (nano::dev::genesis_key.pub), send->hash ());
		std::string send_hash (response.get<std::string> ("hash"));
		ASSERT_EQ (send->hash ().to_string (), send_hash);
	}
}

TEST (rpc, process_block_async)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);
	nano::keypair key;
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node1->work_generate_blocking (latest))
				.build ();
	boost::property_tree::ptree request;
	request.put ("action", "process");
	request.put ("async", "true");
	std::string json;
	send->serialize_json (json);
	request.put ("block", json);
	request.put ("json_block", true);
	{
		auto response (wait_response (system, rpc_ctx, request));
		std::error_code ec (nano::error_blocks::invalid_block);
		ASSERT_EQ (ec.message (), response.get<std::string> ("error"));
	}
	request.put ("json_block", false);
	{
		auto response (wait_response (system, rpc_ctx, request));
		std::error_code ec (nano::error_common::is_not_state_block);
		ASSERT_EQ (ec.message (), response.get<std::string> ("error"));
	}

	auto state_send = builder
					  .state ()
					  .account (nano::dev::genesis_key.pub)
					  .previous (latest)
					  .representative (nano::dev::genesis_key.pub)
					  .balance (nano::dev::constants.genesis_amount - 100)
					  .link (nano::dev::genesis_key.pub)
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (*system.work.generate (latest))
					  .build ();
	std::string json1;
	state_send->serialize_json (json1);
	request.put ("block", json1);
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ ("1", response.get<std::string> ("started"));
		ASSERT_TIMELY_EQ (10s, node1->latest (nano::dev::genesis_key.pub), state_send->hash ());
	}
}

TEST (rpc, process_block_no_work)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);
	nano::keypair key;
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node1->work_generate_blocking (latest))
				.build ();
	send->block_work_set (0);
	boost::property_tree::ptree request;
	request.put ("action", "process");
	std::string json;
	send->serialize_json (json);
	request.put ("block", json);
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_FALSE (response.get<std::string> ("error", "").empty ());
}

TEST (rpc, process_republish)
{
	nano::test::system system (2);
	auto & node1 (*system.nodes[0]);
	auto & node2 (*system.nodes[1]);
	auto node3 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node3);
	nano::keypair key;
	auto latest (node1.latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node3->work_generate_blocking (latest))
				.build ();
	boost::property_tree::ptree request;
	request.put ("action", "process");
	std::string json;
	send->serialize_json (json);
	request.put ("block", json);
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_TIMELY_EQ (10s, node2.latest (nano::dev::genesis_key.pub), send->hash ());
}

TEST (rpc, process_subtype_send)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	system.add_node ();
	auto const rpc_ctx = add_rpc (system, node1);
	nano::keypair key;
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (latest)
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node1->work_generate_blocking (latest))
				.build ();
	boost::property_tree::ptree request;
	request.put ("action", "process");
	std::string json;
	send->serialize_json (json);
	request.put ("block", json);
	request.put ("subtype", "receive");
	auto response (wait_response (system, rpc_ctx, request));
	std::error_code ec (nano::error_rpc::invalid_subtype_balance);
	ASSERT_EQ (response.get<std::string> ("error"), ec.message ());
	request.put ("subtype", "change");
	auto response2 (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (response2.get<std::string> ("error"), ec.message ());
	request.put ("subtype", "send");
	auto response3 (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (send->hash ().to_string (), response3.get<std::string> ("hash"));
	ASSERT_TIMELY_EQ (10s, system.nodes[1]->latest (nano::dev::genesis_key.pub), send->hash ());
}

TEST (rpc, process_subtype_open)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto & node2 = *system.add_node ();
	nano::keypair key;
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (latest)
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node1->work_generate_blocking (latest))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (send));
	ASSERT_EQ (nano::block_status::progress, node2.process (send));
	auto const rpc_ctx = add_rpc (system, node1);
	node1->scheduler.manual.push (send);
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (nano::Knano_ratio)
				.link (send->hash ())
				.sign (key.prv, key.pub)
				.work (*node1->work_generate_blocking (key.pub))
				.build ();
	boost::property_tree::ptree request;
	request.put ("action", "process");
	std::string json;
	open->serialize_json (json);
	request.put ("block", json);
	request.put ("subtype", "send");
	auto response (wait_response (system, rpc_ctx, request));
	std::error_code ec (nano::error_rpc::invalid_subtype_balance);
	ASSERT_EQ (response.get<std::string> ("error"), ec.message ());
	request.put ("subtype", "epoch");
	auto response2 (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (response2.get<std::string> ("error"), ec.message ());
	request.put ("subtype", "open");
	auto response3 (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (open->hash ().to_string (), response3.get<std::string> ("hash"));
	ASSERT_TIMELY_EQ (10s, node2.latest (key.pub), open->hash ());
}

TEST (rpc, process_subtype_receive)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto & node2 = *system.add_node ();
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (latest)
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.link (nano::dev::genesis_key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node1->work_generate_blocking (latest))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (send));
	ASSERT_EQ (nano::block_status::progress, node2.process (send));
	auto const rpc_ctx = add_rpc (system, node1);
	node1->scheduler.manual.push (send);
	auto receive = builder
				   .state ()
				   .account (nano::dev::genesis_key.pub)
				   .previous (send->hash ())
				   .representative (nano::dev::genesis_key.pub)
				   .balance (nano::dev::constants.genesis_amount)
				   .link (send->hash ())
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*node1->work_generate_blocking (send->hash ()))
				   .build ();
	boost::property_tree::ptree request;
	request.put ("action", "process");
	std::string json;
	receive->serialize_json (json);
	request.put ("block", json);
	request.put ("subtype", "send");
	auto response (wait_response (system, rpc_ctx, request));
	std::error_code ec (nano::error_rpc::invalid_subtype_balance);
	ASSERT_EQ (response.get<std::string> ("error"), ec.message ());
	request.put ("subtype", "open");
	auto response2 (wait_response (system, rpc_ctx, request));
	ec = nano::error_rpc::invalid_subtype_previous;
	ASSERT_EQ (response2.get<std::string> ("error"), ec.message ());
	request.put ("subtype", "receive");
	auto response3 (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (receive->hash ().to_string (), response3.get<std::string> ("hash"));
	ASSERT_TIMELY_EQ (10s, node2.latest (nano::dev::genesis_key.pub), receive->hash ());
}

TEST (rpc, process_ledger_insufficient_work)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	ASSERT_LT (node->network_params.work.entry, node->network_params.work.epoch_1);
	auto latest (node->latest (nano::dev::genesis_key.pub));
	auto min_difficulty = node->network_params.work.entry;
	auto max_difficulty = node->network_params.work.epoch_1;
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (latest)
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.link (nano::dev::genesis_key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (system.work_generate_limited (latest, min_difficulty, max_difficulty))
				.build ();
	ASSERT_LT (nano::dev::network_params.work.difficulty (*send), max_difficulty);
	ASSERT_GE (nano::dev::network_params.work.difficulty (*send), min_difficulty);
	boost::property_tree::ptree request;
	request.put ("action", "process");
	std::string json;
	send->serialize_json (json);
	request.put ("block", json);
	request.put ("subtype", "send");
	auto response (wait_response (system, rpc_ctx, request));
	std::error_code ec (nano::error_process::insufficient_work);
	ASSERT_EQ (1, response.count ("error"));
	ASSERT_EQ (response.get<std::string> ("error"), ec.message ());
}

TEST (rpc, keepalive)
{
	nano::test::system system;
	auto node0 = add_ipc_enabled_node (system);
	auto node1 (std::make_shared<nano::node> (system.get_available_port (), nano::unique_path (), system.work, nano::node_flags{}));
	node1->start ();
	system.nodes.push_back (node1);
	auto const rpc_ctx = add_rpc (system, node0);
	boost::property_tree::ptree request;
	request.put ("action", "keepalive");
	auto address (boost::str (boost::format ("%1%") % node1->network.endpoint ().address ()));
	auto port (boost::str (boost::format ("%1%") % node1->network.endpoint ().port ()));
	request.put ("address", address);
	request.put ("port", port);
	ASSERT_EQ (nullptr, node0->network.tcp_channels.find_node_id (node1->get_node_id ()));
	ASSERT_EQ (0, node0->network.size ());
	auto response (wait_response (system, rpc_ctx, request));
	system.deadline_set (10s);
	while (node0->network.find_node_id (node1->get_node_id ()) == nullptr)
	{
		ASSERT_EQ (0, node0->network.size ());
		ASSERT_NO_ERROR (system.poll ());
	}
}

TEST (rpc, peers)
{
	nano::test::system system;
	// Add node2 first to avoid peers with ephemeral ports
	auto const node2 = system.add_node ();
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "peers");
	auto response (wait_response (system, rpc_ctx, request));
	auto & peers_node (response.get_child ("peers"));
	ASSERT_EQ (1, peers_node.size ());

	auto peer = peers_node.begin ();
	ASSERT_EQ (peer->first, boost::lexical_cast<std::string> (node2->network.endpoint ()));
	ASSERT_EQ (std::to_string (node->network_params.network.protocol_version), peers_node.get<std::string> (peer->first));
	// The previous version of this test had an UDP connection to an arbitrary IP address, so it could check for two peers. This doesn't work with TCP.
}

TEST (rpc, peers_node_id)
{
	nano::test::system system;
	// Add node2 first to avoid peers with ephemeral ports
	auto const node2 = system.add_node ();
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "peers");
	request.put ("peer_details", true);
	auto response (wait_response (system, rpc_ctx, request));
	auto & peers_node (response.get_child ("peers"));
	ASSERT_EQ (1, peers_node.size ());

	auto peer = peers_node.begin ();
	ASSERT_EQ (peer->first, boost::lexical_cast<std::string> (node2->network.endpoint ()));

	auto tree1 = peer->second;
	ASSERT_EQ (std::to_string (node->network_params.network.protocol_version), tree1.get<std::string> ("protocol_version"));
	ASSERT_EQ (node2->get_node_id ().to_node_id (), tree1.get<std::string> ("node_id"));
	// The previous version of this test had an UDP connection to an arbitrary IP address, so it could check for two peers. This doesn't work with TCP.
}

TEST (rpc, peers_peering_endpoint)
{
	nano::test::system system;
	// Add node first, so that node2 will connect to node from ephemeral port
	auto node = add_ipc_enabled_node (system);
	auto const node2 = system.add_node ();
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "peers");
	request.put ("peer_details", true);
	auto response (wait_response (system, rpc_ctx, request));
	auto & peers_node (response.get_child ("peers"));
	ASSERT_EQ (1, peers_node.size ());

	auto peer = peers_node.begin ();
	ASSERT_NE (peer->first, boost::lexical_cast<std::string> (node2->network.endpoint ()));
	ASSERT_EQ (peer->second.get<std::string> ("peering"), boost::lexical_cast<std::string> (node2->network.endpoint ()));
}

TEST (rpc, peers_capabilities)
{
	nano::test::system system;
	// Peer advertises the topo_index capability during the handshake
	nano::node_flags node_flags;
	node_flags.capabilities_override = nano::node_capabilities_flags{ nano::node_capabilities::topo_index };
	auto const node2 = system.add_node (node_flags);
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "peers");
	request.put ("peer_details", true);
	auto response (wait_response (system, rpc_ctx, request));
	auto & peers_node (response.get_child ("peers"));
	ASSERT_EQ (1, peers_node.size ());

	auto peer = peers_node.begin ();
	ASSERT_EQ (peer->first, boost::lexical_cast<std::string> (node2->network.endpoint ()));

	auto tree1 = peer->second;
	std::vector<std::string> capabilities;
	for (auto const & [key, value] : tree1.get_child ("capabilities"))
	{
		capabilities.push_back (value.get_value<std::string> ());
	}
	ASSERT_EQ (1, capabilities.size ());
	ASSERT_EQ ("topo_index", capabilities.front ());
}

TEST (rpc, version)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request1;
	request1.put ("action", "version");
	auto response1 = test_response::send (request1, rpc_ctx.host->listening_port (), *system.io_ctx);
	ASSERT_TIMELY (5s, response1->status != 0);
	ASSERT_EQ (200, response1->status);
	ASSERT_EQ ("1", response1->json.get<std::string> ("rpc_version"));
	{
		auto transaction (node1->store.tx_begin_read ());
		ASSERT_EQ (std::to_string (node1->store.meta.get_version (transaction)), response1->json.get<std::string> ("store_version"));
	}
	ASSERT_EQ (std::to_string (node1->network_params.network.protocol_version), response1->json.get<std::string> ("protocol_version"));
	ASSERT_EQ (boost::str (boost::format ("Nano %1%") % NANO_VERSION_STRING), response1->json.get<std::string> ("node_vendor"));
	ASSERT_EQ (node1->store.get_vendor (), response1->json.get<std::string> ("store_vendor"));
	auto network_label (node1->network_params.network.get_current_network_as_string ());
	ASSERT_EQ (network_label, response1->json.get<std::string> ("network"));
	auto genesis_open (node1->latest (nano::dev::genesis_key.pub));
	ASSERT_EQ (genesis_open.to_string (), response1->json.get<std::string> ("network_identifier"));
	ASSERT_EQ (BUILD_INFO, response1->json.get<std::string> ("build_info"));
	auto headers (response1->resp.base ());
	auto allow (headers.at ("Allow"));
	auto content_type (headers.at ("Content-Type"));
	auto access_control_allow_origin (headers.at ("Access-Control-Allow-Origin"));
	auto access_control_allow_methods (headers.at ("Access-Control-Allow-Methods"));
	auto access_control_allow_headers (headers.at ("Access-Control-Allow-Headers"));
	auto connection (headers.at ("Connection"));
	ASSERT_EQ ("POST, OPTIONS", allow);
	ASSERT_EQ ("application/json", content_type);
	ASSERT_EQ ("*", access_control_allow_origin);
	ASSERT_EQ (allow, access_control_allow_methods);
	ASSERT_EQ ("Accept, Accept-Language, Content-Language, Content-Type", access_control_allow_headers);
	ASSERT_EQ ("close", connection);
}

TEST (rpc, work_generate)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	nano::block_hash hash (1);
	boost::property_tree::ptree request;
	request.put ("action", "work_generate");
	request.put ("hash", hash.to_string ());
	auto verify_response = [&node, &rpc_ctx, &system] (auto & request, auto & hash) {
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (hash.to_string (), response.template get<std::string> ("hash"));
		auto work_text (response.template get<std::string> ("work"));
		uint64_t work;
		ASSERT_FALSE (nano::from_string_hex (work_text, work));
		auto result_difficulty (nano::dev::network_params.work.difficulty (nano::work_version::work_1, hash, work));
		auto response_difficulty_text (response.template get<std::string> ("difficulty"));
		uint64_t response_difficulty;
		ASSERT_FALSE (nano::from_string_hex (response_difficulty_text, response_difficulty));
		ASSERT_EQ (result_difficulty, response_difficulty);
		auto multiplier = response.template get<double> ("multiplier");
		ASSERT_NEAR (nano::difficulty::to_multiplier (result_difficulty, node->default_difficulty (nano::work_version::work_1)), multiplier, 1e-6);
	};
	verify_response (request, hash);
	request.put ("use_peers", "true");
	verify_response (request, hash);
}

// When work_peers are configured, use_peers defaults to true and work is generated via the remote peer
TEST (rpc, work_generate_with_peers_defaults_distributed)
{
	nano::test::system system;

	// Set up peer node (node1) with RPC to serve work_generate requests
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx_peer = add_rpc (system, node1);

	// Set up requesting node (node2) with local work generation disabled and work_peers pointing to node1's RPC
	nano::node_config config2 = system.default_config ();
	config2.work_threads = 0;
	config2.work_peers.emplace_back ("::1", rpc_ctx_peer.host->listening_port ());
	auto node2 = add_ipc_enabled_node (system, config2);
	auto const rpc_ctx = add_rpc (system, node2);
	ASSERT_FALSE (node2->local_work_generation_enabled ());
	ASSERT_FALSE (node2->config.work_peers.empty ());

	nano::block_hash hash (1);
	boost::property_tree::ptree request;
	request.put ("action", "work_generate");
	request.put ("hash", hash.to_string ());

	// Work must come from the remote peer since local generation is disabled
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (hash.to_string (), response.get<std::string> ("hash"));
	auto work_text (response.get<std::string> ("work"));
	uint64_t work;
	ASSERT_FALSE (nano::from_string_hex (work_text, work));
	ASSERT_GE (nano::dev::network_params.work.difficulty (nano::work_version::work_1, hash, work), nano::dev::network_params.work.threshold_base (nano::work_version::work_1));
}

TEST (rpc, work_generate_difficulty)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.max_work_generate_multiplier = 1000;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	nano::block_hash hash (1);
	boost::property_tree::ptree request;
	request.put ("action", "work_generate");
	request.put ("hash", hash.to_string ());
	{
		uint64_t difficulty (0xfff0000000000000);
		request.put ("difficulty", nano::to_string_hex (difficulty));
		auto response (wait_response (system, rpc_ctx, request, 10s));
		auto work_text (response.get<std::string> ("work"));
		uint64_t work;
		ASSERT_FALSE (nano::from_string_hex (work_text, work));
		auto result_difficulty (nano::dev::network_params.work.difficulty (nano::work_version::work_1, hash, work));
		auto response_difficulty_text (response.get<std::string> ("difficulty"));
		uint64_t response_difficulty;
		ASSERT_FALSE (nano::from_string_hex (response_difficulty_text, response_difficulty));
		ASSERT_EQ (result_difficulty, response_difficulty);
		auto multiplier = response.get<double> ("multiplier");
		// Expected multiplier from base threshold, not from the given difficulty
		ASSERT_NEAR (nano::difficulty::to_multiplier (result_difficulty, node->default_difficulty (nano::work_version::work_1)), multiplier, 1e-10);
		ASSERT_GE (result_difficulty, difficulty);
	}
	{
		uint64_t difficulty (0xffff000000000000);
		request.put ("difficulty", nano::to_string_hex (difficulty));
		auto response (wait_response (system, rpc_ctx, request));
		auto work_text (response.get<std::string> ("work"));
		uint64_t work;
		ASSERT_FALSE (nano::from_string_hex (work_text, work));
		auto result_difficulty (nano::dev::network_params.work.difficulty (nano::work_version::work_1, hash, work));
		ASSERT_GE (result_difficulty, difficulty);
	}
	{
		uint64_t difficulty (node->max_work_generate_difficulty (nano::work_version::work_1) + 1);
		request.put ("difficulty", nano::to_string_hex (difficulty));
		auto response (wait_response (system, rpc_ctx, request));
		std::error_code ec (nano::error_rpc::difficulty_limit);
		ASSERT_EQ (response.get<std::string> ("error"), ec.message ());
	}
}

TEST (rpc, work_generate_multiplier)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.max_work_generate_multiplier = 100;
	auto node = add_ipc_enabled_node (system, node_config);
	auto const rpc_ctx = add_rpc (system, node);
	nano::block_hash hash (1);
	boost::property_tree::ptree request;
	request.put ("action", "work_generate");
	request.put ("hash", hash.to_string ());
	{
		// When both difficulty and multiplier are given, should use multiplier
		// Give base difficulty and very high multiplier to test
		request.put ("difficulty", nano::to_string_hex (static_cast<uint64_t> (0xff00000000000000)));
		double multiplier{ 100.0 };
		request.put ("multiplier", multiplier);
		auto response (wait_response (system, rpc_ctx, request, 10s));
		auto work_text (response.get_optional<std::string> ("work"));
		ASSERT_TRUE (work_text.has_value ());
		uint64_t work;
		ASSERT_FALSE (nano::from_string_hex (*work_text, work));
		auto result_difficulty (nano::dev::network_params.work.difficulty (nano::work_version::work_1, hash, work));
		auto response_difficulty_text (response.get<std::string> ("difficulty"));
		uint64_t response_difficulty;
		ASSERT_FALSE (nano::from_string_hex (response_difficulty_text, response_difficulty));
		ASSERT_EQ (result_difficulty, response_difficulty);
		auto result_multiplier = response.get<double> ("multiplier");
		ASSERT_GE (result_multiplier, multiplier);
	}
	{
		request.put ("multiplier", -1.5);
		auto response (wait_response (system, rpc_ctx, request));
		std::error_code ec (nano::error_rpc::bad_multiplier_format);
		ASSERT_EQ (response.get<std::string> ("error"), ec.message ());
	}
	{
		double max_multiplier (nano::difficulty::to_multiplier (node->max_work_generate_difficulty (nano::work_version::work_1), node->default_difficulty (nano::work_version::work_1)));
		request.put ("multiplier", max_multiplier + 1);
		auto response (wait_response (system, rpc_ctx, request));
		std::error_code ec (nano::error_rpc::difficulty_limit);
		ASSERT_EQ (response.get<std::string> ("error"), ec.message ());
	}
}

TEST (rpc, work_generate_block_high)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	nano::keypair key;
	nano::block_builder builder;
	auto block = builder
				 .state ()
				 .account (key.pub)
				 .previous (0)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::Knano_ratio)
				 .link (123)
				 .sign (key.prv, key.pub)
				 .work (*node->work_generate_blocking (key.pub))
				 .build ();
	nano::block_hash hash (block->root ().as_block_hash ());
	auto block_difficulty (nano::dev::network_params.work.difficulty (nano::work_version::work_1, hash, block->block_work ()));
	boost::property_tree::ptree request;
	request.put ("action", "work_generate");
	request.put ("hash", hash.to_string ());
	request.put ("json_block", "true");
	boost::property_tree::ptree json;
	block->serialize_json (json);
	request.add_child ("block", json);
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (1, response.count ("error"));
		ASSERT_EQ (std::error_code (nano::error_rpc::block_work_enough).message (), response.get<std::string> ("error"));
	}
}

TEST (rpc, work_generate_block_low)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	nano::keypair key;
	nano::block_builder builder;
	auto block = builder
				 .state ()
				 .account (key.pub)
				 .previous (0)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::Knano_ratio)
				 .link (123)
				 .sign (key.prv, key.pub)
				 .work (0)
				 .build ();
	auto threshold (node->default_difficulty (block->work_version ()));
	block->block_work_set (system.work_generate_limited (block->root ().as_block_hash (), threshold, nano::difficulty::from_multiplier (node->config.max_work_generate_multiplier / 10, threshold)));
	nano::block_hash hash (block->root ().as_block_hash ());
	auto block_difficulty (nano::dev::network_params.work.difficulty (*block));
	boost::property_tree::ptree request;
	request.put ("action", "work_generate");
	request.put ("hash", hash.to_string ());
	request.put ("difficulty", nano::to_string_hex (block_difficulty + 1));
	request.put ("json_block", "false");
	std::string json;
	block->serialize_json (json);
	request.put ("block", json);
	{
		auto response (wait_response (system, rpc_ctx, request, 10s));
		auto work_text (response.get_optional<std::string> ("work"));
		ASSERT_TRUE (work_text.has_value ());
		uint64_t work;
		ASSERT_FALSE (nano::from_string_hex (*work_text, work));
		ASSERT_NE (block->block_work (), work);
		auto result_difficulty (nano::dev::network_params.work.difficulty (nano::work_version::work_1, hash, work));
		auto response_difficulty_text (response.get<std::string> ("difficulty"));
		uint64_t response_difficulty;
		ASSERT_FALSE (nano::from_string_hex (response_difficulty_text, response_difficulty));
		ASSERT_EQ (result_difficulty, response_difficulty);
		ASSERT_LT (block_difficulty, result_difficulty);
	}
}

TEST (rpc, work_generate_block_root_mismatch)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	nano::keypair key;
	nano::block_builder builder;
	auto block = builder
				 .state ()
				 .account (key.pub)
				 .previous (0)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::Knano_ratio)
				 .link (123)
				 .sign (key.prv, key.pub)
				 .work (*node->work_generate_blocking (key.pub))
				 .build ();
	nano::block_hash hash (1);
	boost::property_tree::ptree request;
	request.put ("action", "work_generate");
	request.put ("hash", hash.to_string ());
	request.put ("json_block", "false");
	std::string json;
	block->serialize_json (json);
	request.put ("block", json);
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (1, response.count ("error"));
		ASSERT_EQ (std::error_code (nano::error_rpc::block_root_mismatch).message (), response.get<std::string> ("error"));
	}
}

TEST (rpc, work_generate_block_ledger_epoch_2)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto epoch1 = system.upgrade_genesis_epoch (*node, nano::epoch::epoch_1);
	ASSERT_NE (nullptr, epoch1);
	auto epoch2 = system.upgrade_genesis_epoch (*node, nano::epoch::epoch_2);
	ASSERT_NE (nullptr, epoch2);
	nano::keypair key;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto send_block (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = nano::Knano_ratio }).value ());
	ASSERT_NE (nullptr, send_block);
	nano::block_builder builder;
	auto block = builder
				 .state ()
				 .account (key.pub)
				 .previous (0)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::Knano_ratio)
				 .link (send_block->hash ())
				 .sign (key.prv, key.pub)
				 .work (0)
				 .build ();
	auto threshold (nano::dev::network_params.work.threshold (block->work_version (), nano::block_details (nano::epoch::epoch_2, false, true, false)));
	block->block_work_set (system.work_generate_limited (block->root ().as_block_hash (), 1, threshold - 1));
	nano::block_hash hash (block->root ().as_block_hash ());
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "work_generate");
	request.put ("hash", hash.to_string ());
	request.put ("json_block", "false");
	std::string json;
	block->serialize_json (json);
	request.put ("block", json);
	bool finished (false);
	auto iteration (0);
	while (!finished)
	{
		auto response (wait_response (system, rpc_ctx, request, 10s));
		auto work_text (response.get_optional<std::string> ("work"));
		ASSERT_TRUE (work_text.has_value ());
		uint64_t work;
		ASSERT_FALSE (nano::from_string_hex (*work_text, work));
		auto result_difficulty (nano::dev::network_params.work.difficulty (nano::work_version::work_1, hash, work));
		auto response_difficulty_text (response.get<std::string> ("difficulty"));
		uint64_t response_difficulty;
		ASSERT_FALSE (nano::from_string_hex (response_difficulty_text, response_difficulty));
		ASSERT_EQ (result_difficulty, response_difficulty);
		ASSERT_GE (result_difficulty, node->network_params.work.epoch_2_receive);
		finished = result_difficulty < node->network_params.work.epoch_1;
		ASSERT_LT (++iteration, 200);
	}
}

TEST (rpc, work_cancel)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);
	nano::block_hash hash1 (1);
	boost::property_tree::ptree request1;
	request1.put ("action", "work_cancel");
	request1.put ("hash", hash1.to_string ());
	std::atomic<bool> done (false);
	system.deadline_set (10s);
	while (!done)
	{
		system.work.generate (nano::work_version::work_1, hash1, node1->network_params.work.base, [&done] (std::optional<uint64_t> work_a) {
			done = !work_a;
		});
		auto response1 (wait_response (system, rpc_ctx, request1));
		std::error_code ec;
		ASSERT_NO_ERROR (ec);
		std::string success (response1.get<std::string> ("success"));
		ASSERT_TRUE (success.empty ());
	}
}

/*
 * A node whose only work peer cannot be connected to.
 * The request falls back to the node's own work generation and still delivers
 */
TEST (rpc, work_peer_bad)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto & node2 = *system.add_node ();
	auto const rpc_ctx = add_rpc (system, node1);

	// An address nothing can be connected to
	node2.work_generator.add_peer (nano::work_peer{ boost::asio::ip::address_v6::any ().to_string (), /* port */ 0 });

	// Ask for work
	nano::block_hash hash1 (1);
	nano::test::shared_result<nano::work_result> result;
	node2.work_generator.generate (nano::work_request{ .root = hash1, .difficulty = node2.network_params.work.base }, [result] (nano::work_result const & generated) {
		result.set (generated);
	});

	// The work arrives and reaches the difficulty
	ASSERT_TIMELY (5s, result.is_set ());
	auto const [generated] = result.get ();
	ASSERT_EQ (nano::work_status::success, generated.status);
	ASSERT_GE (nano::dev::network_params.work.difficulty (nano::work_version::work_1, hash1, generated.work), nano::dev::network_params.work.threshold_base (nano::work_version::work_1));
}

/*
 * A node with another node's RPC as its work peer.
 * The request is answered with work that reaches the difficulty
 */
TEST (rpc, work_peer_one)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto & node2 = *system.add_node ();
	auto const rpc_ctx = add_rpc (system, node1);

	// The first node's RPC is the second node's work peer
	node2.work_generator.add_peer (nano::work_peer{ node1->network.endpoint ().address ().to_string (), rpc_ctx.host->listening_port () });

	// Ask for work
	nano::keypair key1;
	nano::test::shared_result<nano::work_result> result;
	node2.work_generator.generate (nano::work_request{ .root = key1.pub, .difficulty = node1->network_params.work.base }, [result] (nano::work_result const & generated) {
		result.set (generated);
	});

	// The work arrives and reaches the difficulty
	ASSERT_TIMELY (5s, result.is_set ());
	auto const [generated] = result.get ();
	ASSERT_EQ (nano::work_status::success, generated.status);
	ASSERT_GE (nano::dev::network_params.work.difficulty (nano::work_version::work_1, key1.pub, generated.work), nano::dev::network_params.work.threshold_base (nano::work_version::work_1));

	// The work peer delivered it, the node did not generate it itself
	ASSERT_EQ (1, node2.stats.count (nano::stat::type::work_generator_peer, nano::stat::detail::success));
	ASSERT_EQ (0, node2.stats.count (nano::stat::type::work_generator, nano::stat::detail::local));
}

/*
 * A node with the RPC of three other nodes as its work peers, asked for work ten times in a row.
 * Every request is answered with work that reaches the difficulty, whichever peer delivers first
 */
TEST (rpc, work_peer_many)
{
	nano::test::system system1 (1);
	nano::test::system system2;
	nano::test::system system3 (1);
	nano::test::system system4 (1);
	auto & node1 (*system1.nodes[0]);
	auto node2 = add_ipc_enabled_node (system2);
	auto node3 = add_ipc_enabled_node (system3);
	auto node4 = add_ipc_enabled_node (system4);
	const auto rpc_ctx_2 = add_rpc (system2, node2);
	const auto rpc_ctx_3 = add_rpc (system3, node3);
	const auto rpc_ctx_4 = add_rpc (system4, node4);

	// The other three nodes are the first node's work peers
	node1.work_generator.add_peer (nano::work_peer{ node2->network.endpoint ().address ().to_string (), rpc_ctx_2.host->listening_port () });
	node1.work_generator.add_peer (nano::work_peer{ node3->network.endpoint ().address ().to_string (), rpc_ctx_3.host->listening_port () });
	node1.work_generator.add_peer (nano::work_peer{ node4->network.endpoint ().address ().to_string (), rpc_ctx_4.host->listening_port () });

	// Ask for work for ten different roots, one after the other
	for (int request = 0; request < 10; ++request)
	{
		nano::keypair key1;
		nano::test::shared_result<nano::work_result> result;
		node1.work_generator.generate (nano::work_request{ .root = key1.pub, .difficulty = node1.network_params.work.base }, [result] (nano::work_result const & generated) {
			result.set (generated);
		});

		// The work arrives and reaches the difficulty
		system1.deadline_set (10s);
		while (!result.is_set ())
		{
			ASSERT_NO_ERROR (system1.poll ());
			system2.poll ();
			system3.poll ();
			system4.poll ();
		}
		auto const [generated] = result.get ();
		ASSERT_EQ (nano::work_status::success, generated.status);
		ASSERT_GE (nano::dev::network_params.work.difficulty (nano::work_version::work_1, key1.pub, generated.work), nano::dev::network_params.work.threshold_base (nano::work_version::work_1));
	}

	// The work peers delivered every one of them, the node did not generate any itself
	ASSERT_GE (node1.stats.count (nano::stat::type::work_generator_peer, nano::stat::detail::success), 10);
	ASSERT_EQ (0, node1.stats.count (nano::stat::type::work_generator, nano::stat::detail::local));
	node1.stop ();
}

// Test disabled because it's failing intermittently.
// PR in which it got disabled: https://github.com/nanocurrency/nano-node/pull/3629
// Issue for investigating it: https://github.com/nanocurrency/nano-node/issues/3637
TEST (rpc, DISABLED_work_version_invalid)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	nano::block_hash hash (1);
	boost::property_tree::ptree request;
	request.put ("action", "work_generate");
	request.put ("hash", hash.to_string ());
	request.put ("version", "work_invalid");
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (1, response.count ("error"));
		ASSERT_EQ (std::error_code (nano::error_rpc::bad_work_version).message (), response.get<std::string> ("error"));
	}
	request.put ("action", "work_validate");
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (1, response.count ("error"));
		ASSERT_EQ (std::error_code (nano::error_rpc::bad_work_version).message (), response.get<std::string> ("error"));
	}
}

TEST (rpc, block_count)
{
	{
		nano::test::system system;
		auto node1 = add_ipc_enabled_node (system);
		auto const rpc_ctx = add_rpc (system, node1);
		boost::property_tree::ptree request1;
		request1.put ("action", "block_count");
		{
			auto response1 (wait_response (system, rpc_ctx, request1));
			ASSERT_EQ ("1", response1.get<std::string> ("count"));
			ASSERT_EQ ("0", response1.get<std::string> ("unchecked"));
			ASSERT_EQ ("1", response1.get<std::string> ("cemented"));
		}
	}

	// Should be able to get all counts even when enable_control is false.
	{
		nano::test::system system;
		auto node1 = add_ipc_enabled_node (system);
		auto const rpc_ctx = add_rpc (system, node1);
		boost::property_tree::ptree request1;
		request1.put ("action", "block_count");
		{
			auto response1 (wait_response (system, rpc_ctx, request1));
			ASSERT_EQ ("1", response1.get<std::string> ("count"));
			ASSERT_EQ ("0", response1.get<std::string> ("unchecked"));
			ASSERT_EQ ("1", response1.get<std::string> ("cemented"));
		}
	}
}

TEST (rpc, block_count_pruning)
{
	nano::test::system system;
	nano::node_config node_config0 = system.default_config ();
	node_config0.receive_minimum = nano::dev::constants.genesis_amount; // Prevent auto-receive & receive1 block conflicts
	auto & node0 = *system.add_node (node_config0);
	nano::node_config node_config = system.default_config ();
	node_config.enable_voting = false; // Remove after allowing pruned voting
	nano::node_flags node_flags;
	node_flags.enable_pruning = true;
	node_flags.disable_topo_index = true; // Topo index is incompatible with pruning
	auto node1 = add_ipc_enabled_node (system, node_config, node_flags);
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (latest)
				 .destination (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*node1->work_generate_blocking (latest))
				 .build ();
	node1->process_local (send1);
	auto receive1 = builder
					.receive ()
					.previous (send1->hash ())
					.source (send1->hash ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*node1->work_generate_blocking (send1->hash ()))
					.build ();
	node1->process_local (receive1);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	ASSERT_TIMELY (5s, node1->block_confirmed (receive1->hash ()));
	// Pruning action
	{
		auto transaction = node1->ledger.tx_begin_write ();
		ASSERT_EQ (1, node1->ledger.pruning_action (transaction, send1->hash (), 1));
	}
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request1;
	request1.put ("action", "block_count");
	{
		auto response1 (wait_response (system, rpc_ctx, request1));
		ASSERT_EQ ("3", response1.get<std::string> ("count"));
		ASSERT_EQ ("0", response1.get<std::string> ("unchecked"));
		ASSERT_EQ ("3", response1.get<std::string> ("cemented"));
		ASSERT_EQ ("2", response1.get<std::string> ("full"));
		ASSERT_EQ ("1", response1.get<std::string> ("pruned"));
	}
}

TEST (rpc, frontier_count)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request1;
	request1.put ("action", "frontier_count");
	auto response1 (wait_response (system, rpc_ctx, request1));
	ASSERT_EQ ("1", response1.get<std::string> ("count"));
}

TEST (rpc, account_count)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request1;
	request1.put ("action", "account_count");
	auto response1 (wait_response (system, rpc_ctx, request1));
	ASSERT_EQ ("1", response1.get<std::string> ("count"));
}

TEST (rpc, available_supply)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request1;
	request1.put ("action", "available_supply");
	auto response1 (wait_response (system, rpc_ctx, request1));
	ASSERT_EQ ("0", response1.get<std::string> ("available"));
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key;
	auto block (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = 1 }).value ());
	auto response2 (wait_response (system, rpc_ctx, request1));
	ASSERT_EQ ("1", response2.get<std::string> ("available"));
	auto block2 (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = 0, .amount = 100 }).value ()); // Sending to burning 0 account
	auto response3 (wait_response (system, rpc_ctx, request1, 10s));
	ASSERT_EQ ("1", response3.get<std::string> ("available"));
}

TEST (rpc, nano_to_raw)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request1;
	request1.put ("action", "nano_to_raw");
	request1.put ("amount", "1");
	auto response1 (wait_response (system, rpc_ctx, request1));
	ASSERT_EQ (nano::nano_ratio.convert_to<std::string> (), response1.get<std::string> ("amount"));
}

TEST (rpc, raw_to_nano)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request1;
	request1.put ("action", "raw_to_nano");
	request1.put ("amount", nano::nano_ratio.convert_to<std::string> ());
	auto response1 (wait_response (system, rpc_ctx, request1));
	ASSERT_EQ ("1", response1.get<std::string> ("amount"));
}

TEST (rpc, account_representative)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	request.put ("action", "account_representative");
	auto response (wait_response (system, rpc_ctx, request));
	std::string account_text1 (response.get<std::string> ("representative"));
	ASSERT_EQ (account_text1, nano::dev::genesis_key.pub.to_account ());
}

TEST (rpc, account_representative_set)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto & wallet = *system.wallet (0);
	wallet.insert_adhoc (nano::dev::genesis_key.prv);

	// create a 2nd account and send it some nano
	nano::keypair key2;
	wallet.insert_adhoc (key2.prv);
	auto key2_open_block_hash = wallet.send ({ .source = nano::dev::genesis_key.pub, .destination = key2.pub, .amount = node->config.receive_minimum.number () }).value ()->hash ();
	ASSERT_TIMELY (5s, node->ledger.cemented.block_exists_or_pruned (node->ledger.tx_begin_read (), key2_open_block_hash));
	auto key2_open_block = node->ledger.any.block_get (node->ledger.tx_begin_read (), key2_open_block_hash);
	ASSERT_EQ (nano::dev::genesis_key.pub, key2_open_block->representative_field ().value ());

	// now change the representative of key2 to be genesis
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("account", key2.pub.to_account ());
	request.put ("representative", key2.pub.to_account ());
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("action", "account_representative_set");
	auto response (wait_response (system, rpc_ctx, request));
	std::string block_text1 (response.get<std::string> ("block"));

	// check that the rep change succeeded
	nano::block_hash hash;
	ASSERT_FALSE (hash.decode_hex (block_text1));
	ASSERT_FALSE (hash.is_zero ());
	auto block = node->ledger.any.block_get (node->ledger.tx_begin_read (), hash);
	ASSERT_NE (block, nullptr);
	ASSERT_TIMELY (5s, node->ledger.cemented.block_exists_or_pruned (node->ledger.tx_begin_read (), hash));
	ASSERT_EQ (key2.pub, block->representative_field ().value ());
}

TEST (rpc, account_representative_set_work_disabled)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.work_threads = 0;
	auto node = add_ipc_enabled_node (system, node_config);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	nano::keypair rep;
	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	request.put ("representative", rep.pub.to_account ());
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("action", "account_representative_set");
	{
		auto response (wait_response (system, rpc_ctx, request, 10s));
		ASSERT_EQ (std::error_code (nano::error_common::disabled_work_generation).message (), response.get<std::string> ("error"));
	}
}

TEST (rpc, account_representative_set_epoch_2_insufficient_work)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv, nano::wallet::next_work::on_demand);

	// Upgrade the genesis account to epoch 2
	std::shared_ptr<nano::block> head;
	ASSERT_NE (nullptr, system.upgrade_genesis_epoch (*node, nano::epoch::epoch_1));
	ASSERT_NE (nullptr, (head = system.upgrade_genesis_epoch (*node, nano::epoch::epoch_2)));
	ASSERT_TIMELY (5s, node->block_confirmed (head->hash ()));

	auto target_difficulty = nano::dev::network_params.work.threshold (nano::work_version::work_1, nano::block_details (nano::epoch::epoch_2, false, false, false));
	ASSERT_LT (node->network_params.work.entry, target_difficulty);
	auto min_difficulty = node->network_params.work.entry;

	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("action", "account_representative_set");
	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	request.put ("representative", nano::keypair ().pub.to_account ());

	// Test that the correct error is given if there is insufficient work
	auto latest = node->ledger.any.account_head (node->ledger.tx_begin_read (), nano::dev::genesis_key.pub);
	auto insufficient = system.work_generate_limited (latest, min_difficulty, target_difficulty);
	request.put ("work", nano::to_string_hex (insufficient));
	{
		auto response (wait_response (system, rpc_ctx, request));
		std::error_code ec (nano::error_common::invalid_work);
		ASSERT_EQ (1, response.count ("error"));
		ASSERT_EQ (response.get<std::string> ("error"), ec.message ());
	}
}

TEST (rpc, account_remove)
{
	nano::test::system system0;
	auto node = add_ipc_enabled_node (system0);
	auto key1 = system0.wallet (0)->insert_deterministic ().value ();
	ASSERT_TRUE (system0.wallet (0)->exists (key1));
	auto const rpc_ctx = add_rpc (system0, node);
	boost::property_tree::ptree request;
	request.put ("action", "account_remove");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("account", key1.to_account ());
	auto response (wait_response (system0, rpc_ctx, request));
	ASSERT_FALSE (system0.wallet (0)->exists (key1));
}

TEST (rpc, representatives)
{
	nano::test::system system0;
	auto node = add_ipc_enabled_node (system0);
	auto const rpc_ctx = add_rpc (system0, node);
	boost::property_tree::ptree request;
	request.put ("action", "representatives");
	auto response (wait_response (system0, rpc_ctx, request));
	auto & representatives_node (response.get_child ("representatives"));
	std::vector<nano::account> representatives;
	for (auto i (representatives_node.begin ()), n (representatives_node.end ()); i != n; ++i)
	{
		nano::account account;
		ASSERT_FALSE (account.decode_account (i->first));
		representatives.push_back (account);
	}
	ASSERT_EQ (1, representatives.size ());
	ASSERT_EQ (nano::dev::genesis_key.pub, representatives[0]);
}

TEST (rpc, representatives_threshold)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto & wallet = *system.wallet (0);
	wallet.insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair rep2;
	nano::keypair rep3;
	wallet.insert_adhoc (rep2.prv);
	wallet.insert_adhoc (rep3.prv);
	wallet.send ({ .source = nano::dev::genesis_key.pub, .destination = rep2.pub, .amount = 100 * nano::Knano_ratio });
	wallet.send ({ .source = nano::dev::genesis_key.pub, .destination = rep3.pub, .amount = 200 * nano::Knano_ratio });
	ASSERT_TIMELY (5s, node->balance (rep2.pub) == 100 * nano::Knano_ratio);
	ASSERT_TIMELY (5s, node->balance (rep3.pub) == 200 * nano::Knano_ratio);
	wallet.change ({ .account = rep2.pub, .representative = rep2.pub });
	wallet.change ({ .account = rep3.pub, .representative = rep3.pub });
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "representatives");
	request.put ("threshold", (150 * nano::Knano_ratio).convert_to<std::string> ());
	auto response (wait_response (system, rpc_ctx, request));
	auto & representatives_node (response.get_child ("representatives"));
	std::vector<nano::account> representatives;
	for (auto i (representatives_node.begin ()), n (representatives_node.end ()); i != n; ++i)
	{
		nano::account account;
		ASSERT_FALSE (account.decode_account (i->first));
		representatives.push_back (account);
	}
	ASSERT_EQ (2, representatives.size ());
	ASSERT_NE (std::find (representatives.begin (), representatives.end (), rep3.pub), representatives.end ());
	ASSERT_EQ (std::find (representatives.begin (), representatives.end (), rep2.pub), representatives.end ());
}

TEST (rpc, representatives_threshold_bad_threshold)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto & wallet = *system.wallet (0);
	wallet.insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair rep2;
	nano::keypair rep3;
	wallet.insert_adhoc (rep2.prv);
	wallet.insert_adhoc (rep3.prv);
	wallet.send ({ .source = nano::dev::genesis_key.pub, .destination = rep2.pub, .amount = 100 * nano::Knano_ratio });
	wallet.send ({ .source = nano::dev::genesis_key.pub, .destination = rep3.pub, .amount = 200 * nano::Knano_ratio });
	ASSERT_TIMELY (5s, node->balance (rep2.pub) == 100 * nano::Knano_ratio);
	ASSERT_TIMELY (5s, node->balance (rep3.pub) == 200 * nano::Knano_ratio);
	wallet.change ({ .account = rep2.pub, .representative = rep2.pub });
	wallet.change ({ .account = rep3.pub, .representative = rep3.pub });
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "representatives");
	request.put ("threshold", "not_a_number");
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (std::error_code (nano::error_common::bad_threshold).message (), response.get<std::string> ("error"));
}

TEST (rpc, representatives_count_limit)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto & wallet = *system.wallet (0);
	wallet.insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair rep2;
	nano::keypair rep3;
	wallet.insert_adhoc (rep2.prv);
	wallet.insert_adhoc (rep3.prv);
	wallet.send ({ .source = nano::dev::genesis_key.pub, .destination = rep2.pub, .amount = 100 * nano::Knano_ratio });
	wallet.send ({ .source = nano::dev::genesis_key.pub, .destination = rep3.pub, .amount = 200 * nano::Knano_ratio });
	ASSERT_TIMELY (5s, node->balance (rep2.pub) == 100 * nano::Knano_ratio);
	ASSERT_TIMELY (5s, node->balance (rep3.pub) == 200 * nano::Knano_ratio);
	wallet.change ({ .account = rep2.pub, .representative = rep2.pub });
	wallet.change ({ .account = rep3.pub, .representative = rep3.pub });
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "representatives");
	request.put ("count", "2");
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (2, response.get_child ("representatives").size ());
}

TEST (rpc, representative_count)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto & wallet = *system.wallet (0);
	wallet.insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair rep2;
	nano::keypair rep3;
	wallet.insert_adhoc (rep2.prv);
	wallet.insert_adhoc (rep3.prv);
	wallet.send ({ .source = nano::dev::genesis_key.pub, .destination = rep2.pub, .amount = 100 * nano::Knano_ratio });
	wallet.send ({ .source = nano::dev::genesis_key.pub, .destination = rep3.pub, .amount = 200 * nano::Knano_ratio });
	ASSERT_TIMELY (5s, node->balance (rep2.pub) == 100 * nano::Knano_ratio);
	ASSERT_TIMELY (5s, node->balance (rep3.pub) == 200 * nano::Knano_ratio);
	wallet.change ({ .account = rep2.pub, .representative = rep2.pub });
	wallet.change ({ .account = rep3.pub, .representative = rep3.pub });
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "representative_count");
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ ("3", response.get<std::string> ("count"));
}

TEST (rpc, representative_count_threshold)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto & wallet = *system.wallet (0);
	wallet.insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair rep2;
	nano::keypair rep3;
	wallet.insert_adhoc (rep2.prv);
	wallet.insert_adhoc (rep3.prv);
	wallet.send ({ .source = nano::dev::genesis_key.pub, .destination = rep2.pub, .amount = 100 * nano::Knano_ratio });
	wallet.send ({ .source = nano::dev::genesis_key.pub, .destination = rep3.pub, .amount = 200 * nano::Knano_ratio });
	ASSERT_TIMELY (5s, node->balance (rep2.pub) == 100 * nano::Knano_ratio);
	ASSERT_TIMELY (5s, node->balance (rep3.pub) == 200 * nano::Knano_ratio);
	wallet.change ({ .account = rep2.pub, .representative = rep2.pub });
	wallet.change ({ .account = rep3.pub, .representative = rep3.pub });
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "representative_count");
	request.put ("threshold", (150 * nano::Knano_ratio).convert_to<std::string> ());
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ ("2", response.get<std::string> ("count"));
}

TEST (rpc, representative_count_bad_threshold)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto & wallet = *system.wallet (0);
	wallet.insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair rep2;
	nano::keypair rep3;
	wallet.insert_adhoc (rep2.prv);
	wallet.insert_adhoc (rep3.prv);
	wallet.send ({ .source = nano::dev::genesis_key.pub, .destination = rep2.pub, .amount = 100 * nano::Knano_ratio });
	wallet.send ({ .source = nano::dev::genesis_key.pub, .destination = rep3.pub, .amount = 200 * nano::Knano_ratio });
	ASSERT_TIMELY (5s, node->balance (rep2.pub) == 100 * nano::Knano_ratio);
	ASSERT_TIMELY (5s, node->balance (rep3.pub) == 200 * nano::Knano_ratio);
	wallet.change ({ .account = rep2.pub, .representative = rep2.pub });
	wallet.change ({ .account = rep3.pub, .representative = rep3.pub });
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "representative_count");
	request.put ("threshold", "not_a_number");
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (std::error_code (nano::error_common::bad_threshold).message (), response.get<std::string> ("error"));
}

// wallet_seed is only available over IPC's unsafe encoding, and when running on test network
TEST (rpc, wallet_seed)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto seed = system.wallet (0)->get_seed ();
	ASSERT_TRUE (seed);
	boost::property_tree::ptree request;
	request.put ("action", "wallet_seed");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	{
		std::string seed_text (response.get<std::string> ("seed"));
		ASSERT_EQ (seed.value ().to_string (), seed_text);
	}
}

TEST (rpc, wallet_change_seed)
{
	nano::test::system system0;
	auto node = add_ipc_enabled_node (system0);
	auto const rpc_ctx = add_rpc (system0, node);
	nano::raw_key seed;
	nano::random_pool::generate_block (seed.bytes.data (), seed.bytes.size ());
	{
		auto seed0 = system0.wallet (0)->get_seed ();
		ASSERT_TRUE (seed0);
		ASSERT_NE (seed, seed0.value ());
	}
	auto prv = nano::deterministic_key (seed, 0);
	auto pub (nano::pub_key (prv));
	boost::property_tree::ptree request;
	request.put ("action", "wallet_change_seed");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("seed", seed.to_string ());
	auto response (wait_response (system0, rpc_ctx, request));
	{
		auto seed0 = system0.wallet (0)->get_seed ();
		ASSERT_TRUE (seed0);
		ASSERT_EQ (seed, seed0.value ());
	}
	auto account_text (response.get<std::string> ("last_restored_account"));
	nano::account account;
	ASSERT_FALSE (account.decode_account (account_text));
	ASSERT_TRUE (system0.wallet (0)->exists (account));
	ASSERT_EQ (pub, account);
	ASSERT_EQ ("1", response.get<std::string> ("restored_count"));
}

/*
 * Counts that do not fit a 32 bit index and counts that do not parse are rejected.
 * A rejected request must leave the existing seed in place
 */
TEST (rpc, wallet_change_seed_count_rejected)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto seed_before = system.wallet (0)->get_seed ();
	ASSERT_TRUE (seed_before);

	nano::raw_key seed;
	nano::random_pool::generate_block (seed.bytes.data (), seed.bytes.size ());
	boost::property_tree::ptree request;
	request.put ("action", "wallet_change_seed");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("seed", seed.to_string ());
	// 2^32 truncated to zero and silently restored by ledger scan; the trailing garbage parses as 12 before failing, which restored 12 accounts
	for (auto const * count : { "4294967296", "12abc" })
	{
		request.put ("count", count);
		auto response = wait_response (system, rpc_ctx, request);
		auto error = response.get_optional<std::string> ("error");
		ASSERT_TRUE (error) << "count " << count << " was accepted";
		ASSERT_EQ (std::error_code (nano::error_common::invalid_count).message (), error.value ());
	}

	auto seed_after = system.wallet (0)->get_seed ();
	ASSERT_TRUE (seed_after);
	ASSERT_EQ (seed_before.value (), seed_after.value ());
}

TEST (rpc, wallet_frontiers)
{
	nano::test::system system0;
	auto node = add_ipc_enabled_node (system0);
	system0.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto const rpc_ctx = add_rpc (system0, node);
	boost::property_tree::ptree request;
	request.put ("action", "wallet_frontiers");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	auto response (wait_response (system0, rpc_ctx, request));
	auto & frontiers_node (response.get_child ("frontiers"));
	std::vector<nano::account> frontiers;
	for (auto i (frontiers_node.begin ()), n (frontiers_node.end ()); i != n; ++i)
	{
		frontiers.push_back (nano::account (i->second.get<std::string> ("")));
	}
	ASSERT_EQ (1, frontiers.size ());
	ASSERT_EQ (node->latest (nano::dev::genesis_key.pub), frontiers[0].as_union ());
}

TEST (rpc, work_validate)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);
	nano::block_hash hash (1);
	uint64_t work1 (*node1->work_generate_blocking (hash));
	boost::property_tree::ptree request;
	request.put ("action", "work_validate");
	request.put ("hash", hash.to_string ());
	request.put ("work", nano::to_string_hex (work1));
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (0, response.count ("valid"));
		ASSERT_TRUE (response.get<bool> ("valid_all"));
		ASSERT_TRUE (response.get<bool> ("valid_receive"));
		std::string difficulty_text (response.get<std::string> ("difficulty"));
		uint64_t difficulty;
		ASSERT_FALSE (nano::from_string_hex (difficulty_text, difficulty));
		ASSERT_GE (difficulty, node1->default_difficulty (nano::work_version::work_1));
		double multiplier (response.get<double> ("multiplier"));
		ASSERT_NEAR (multiplier, nano::difficulty::to_multiplier (difficulty, node1->default_difficulty (nano::work_version::work_1)), 1e-6);
	}
	uint64_t work2 (0);
	request.put ("work", nano::to_string_hex (work2));
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (0, response.count ("valid"));
		ASSERT_FALSE (response.get<bool> ("valid_all"));
		ASSERT_FALSE (response.get<bool> ("valid_receive"));
		std::string difficulty_text (response.get<std::string> ("difficulty"));
		uint64_t difficulty;
		ASSERT_FALSE (nano::from_string_hex (difficulty_text, difficulty));
		ASSERT_GE (node1->default_difficulty (nano::work_version::work_1), difficulty);
		double multiplier (response.get<double> ("multiplier"));
		ASSERT_NEAR (multiplier, nano::difficulty::to_multiplier (difficulty, node1->default_difficulty (nano::work_version::work_1)), 1e-6);
	}
	auto result_difficulty (nano::dev::network_params.work.difficulty (nano::work_version::work_1, hash, work1));
	ASSERT_GE (result_difficulty, node1->default_difficulty (nano::work_version::work_1));
	request.put ("work", nano::to_string_hex (work1));
	request.put ("difficulty", nano::to_string_hex (result_difficulty));
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_TRUE (response.get<bool> ("valid"));
		ASSERT_TRUE (response.get<bool> ("valid_all"));
		ASSERT_TRUE (response.get<bool> ("valid_receive"));
	}
	uint64_t difficulty4 (0xfff0000000000000);
	request.put ("work", nano::to_string_hex (work1));
	request.put ("difficulty", nano::to_string_hex (difficulty4));
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (result_difficulty >= difficulty4, response.get<bool> ("valid"));
		ASSERT_EQ (result_difficulty >= node1->default_difficulty (nano::work_version::work_1), response.get<bool> ("valid_all"));
		ASSERT_EQ (result_difficulty >= node1->network_params.work.epoch_2_receive, response.get<bool> ("valid_all"));
	}
	uint64_t work3 (*node1->work_generate_blocking (hash, difficulty4));
	request.put ("work", nano::to_string_hex (work3));
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_TRUE (response.get<bool> ("valid"));
		ASSERT_TRUE (response.get<bool> ("valid_all"));
		ASSERT_TRUE (response.get<bool> ("valid_receive"));
	}
}

TEST (rpc, work_validate_epoch_2)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto epoch1 = system.upgrade_genesis_epoch (*node, nano::epoch::epoch_1);
	ASSERT_NE (nullptr, epoch1);
	ASSERT_EQ (node->network_params.work.epoch_2, node->network_params.work.base);
	auto work = system.work_generate_limited (epoch1->hash (), node->network_params.work.epoch_1, node->network_params.work.base);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "work_validate");
	request.put ("hash", epoch1->hash ().to_string ());
	request.put ("work", nano::to_string_hex (work));
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (0, response.count ("valid"));
		ASSERT_FALSE (response.get<bool> ("valid_all"));
		ASSERT_TRUE (response.get<bool> ("valid_receive"));
		std::string difficulty_text (response.get<std::string> ("difficulty"));
		uint64_t difficulty{ 0 };
		ASSERT_FALSE (nano::from_string_hex (difficulty_text, difficulty));
		double multiplier (response.get<double> ("multiplier"));
		ASSERT_NEAR (multiplier, nano::difficulty::to_multiplier (difficulty, node->network_params.work.epoch_2), 1e-6);
	};
	// After upgrading, the higher difficulty is used to validate and calculate the multiplier
	ASSERT_NE (nullptr, system.upgrade_genesis_epoch (*node, nano::epoch::epoch_2));
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (0, response.count ("valid"));
		ASSERT_FALSE (response.get<bool> ("valid_all"));
		ASSERT_TRUE (response.get<bool> ("valid_receive"));
		std::string difficulty_text (response.get<std::string> ("difficulty"));
		uint64_t difficulty{ 0 };
		ASSERT_FALSE (nano::from_string_hex (difficulty_text, difficulty));
		double multiplier (response.get<double> ("multiplier"));
		ASSERT_NEAR (multiplier, nano::difficulty::to_multiplier (difficulty, node->default_difficulty (nano::work_version::work_1)), 1e-6);
	};
}

TEST (rpc, successors)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key;
	auto genesis (node->latest (nano::dev::genesis_key.pub));
	ASSERT_FALSE (genesis.is_zero ());
	auto block (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = 1 }).value ());
	ASSERT_NE (nullptr, block);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "successors");
	request.put ("block", genesis.to_string ());
	request.put ("count", std::to_string (std::numeric_limits<uint64_t>::max ()));
	auto response (wait_response (system, rpc_ctx, request));
	auto & blocks_node (response.get_child ("blocks"));
	std::vector<nano::block_hash> blocks;
	for (auto i (blocks_node.begin ()), n (blocks_node.end ()); i != n; ++i)
	{
		blocks.push_back (nano::block_hash (i->second.get<std::string> ("")));
	}
	ASSERT_EQ (2, blocks.size ());
	ASSERT_EQ (genesis, blocks[0]);
	ASSERT_EQ (block->hash (), blocks[1]);
	// RPC chain "reverse" option
	request.put ("action", "chain");
	request.put ("reverse", "true");
	auto response2 (wait_response (system, rpc_ctx, request, 10s));
	ASSERT_EQ (response, response2);
}

TEST (rpc, republish)
{
	nano::test::system system;
	nano::keypair key;
	auto node1 = add_ipc_enabled_node (system);
	system.add_node ();
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node1->work_generate_blocking (latest))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (send));
	auto open = builder
				.open ()
				.source (send->hash ())
				.representative (key.pub)
				.account (key.pub)
				.sign (key.prv, key.pub)
				.work (*node1->work_generate_blocking (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (open));
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request;
	request.put ("action", "republish");
	request.put ("hash", send->hash ().to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_TIMELY (10s, system.nodes[1]->balance (nano::dev::genesis_key.pub) != nano::dev::constants.genesis_amount);
	auto & blocks_node (response.get_child ("blocks"));
	std::vector<nano::block_hash> blocks;
	for (auto i (blocks_node.begin ()), n (blocks_node.end ()); i != n; ++i)
	{
		blocks.push_back (nano::block_hash (i->second.get<std::string> ("")));
	}
	ASSERT_EQ (1, blocks.size ());
	ASSERT_EQ (send->hash (), blocks[0]);

	request.put ("hash", nano::dev::genesis->hash ().to_string ());
	request.put ("count", 1);
	auto response1 (wait_response (system, rpc_ctx, request));
	blocks_node = response1.get_child ("blocks");
	blocks.clear ();
	for (auto i (blocks_node.begin ()), n (blocks_node.end ()); i != n; ++i)
	{
		blocks.push_back (nano::block_hash (i->second.get<std::string> ("")));
	}
	ASSERT_EQ (1, blocks.size ());
	ASSERT_EQ (nano::dev::genesis->hash (), blocks[0]);

	request.put ("hash", open->hash ().to_string ());
	request.put ("sources", 2);
	auto response2 (wait_response (system, rpc_ctx, request));
	blocks_node = response2.get_child ("blocks");
	blocks.clear ();
	for (auto i (blocks_node.begin ()), n (blocks_node.end ()); i != n; ++i)
	{
		blocks.push_back (nano::block_hash (i->second.get<std::string> ("")));
	}
	ASSERT_EQ (3, blocks.size ());
	ASSERT_EQ (nano::dev::genesis->hash (), blocks[0]);
	ASSERT_EQ (send->hash (), blocks[1]);
	ASSERT_EQ (open->hash (), blocks[2]);

	request.put ("hash", open->hash ().to_string ());
	request.put ("sources", 0);
	request.put ("destinations", 2);
	auto response3 (wait_response (system, rpc_ctx, request));
	blocks_node = response3.get_child ("blocks");
	blocks.clear ();
	for (auto i (blocks_node.begin ()), n (blocks_node.end ()); i != n; ++i)
	{
		blocks.push_back (nano::block_hash (i->second.get<std::string> ("")));
	}
	ASSERT_EQ (1, blocks.size ());

	request.put ("hash", send->hash ().to_string ());
	request.put ("sources", 0);
	request.put ("destinations", 2);
	auto response4 (wait_response (system, rpc_ctx, request));
	blocks_node = response4.get_child ("blocks");
	blocks.clear ();
	for (auto i (blocks_node.begin ()), n (blocks_node.end ()); i != n; ++i)
	{
		blocks.push_back (nano::block_hash (i->second.get<std::string> ("")));
	}
	ASSERT_EQ (2, blocks.size ());
	ASSERT_EQ (send->hash (), blocks[0]);
	ASSERT_EQ (open->hash (), blocks[1]);
}

TEST (rpc, deterministic_key)
{
	nano::test::system system0;
	auto node = add_ipc_enabled_node (system0);
	auto seed = system0.wallet (0)->get_seed ();
	ASSERT_TRUE (seed);
	auto account0 = system0.wallet (0)->insert_deterministic ().value ();
	auto account1 = system0.wallet (0)->insert_deterministic ().value ();
	auto account2 = system0.wallet (0)->insert_deterministic ().value ();
	auto const rpc_ctx = add_rpc (system0, node);
	boost::property_tree::ptree request;
	request.put ("action", "deterministic_key");
	request.put ("seed", seed.value ().to_string ());
	request.put ("index", "0");
	auto response0 (wait_response (system0, rpc_ctx, request));
	std::string validate_text (response0.get<std::string> ("account"));
	ASSERT_EQ (account0.to_account (), validate_text);
	request.put ("index", "2");
	auto response1 (wait_response (system0, rpc_ctx, request));
	validate_text = response1.get<std::string> ("account");
	ASSERT_NE (account1.to_account (), validate_text);
	ASSERT_EQ (account2.to_account (), validate_text);
}

/**
 * Test the RPC accounts_balances with 3 accounts, one good one, one with an invalid account ID and one with
 * an account that does not exist.
 */
TEST (rpc, accounts_balances)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "accounts_balances");
	boost::property_tree::ptree accounts_l;

	// Adds a valid account present in the ledger.
	boost::property_tree::ptree entry1;
	entry1.put ("", nano::dev::genesis_key.pub.to_account ());
	accounts_l.push_back (std::make_pair ("", entry1));

	// Adds a valid account string that isn't on the ledger for getting an error response.
	boost::property_tree::ptree entry2;
	auto const account_not_found = "nano_1os6txqxyuesnxrtshnfb5or1hesc1647wpk9rsr84pmki6eairwha79hk3j";
	entry2.put ("", account_not_found);
	accounts_l.push_back (std::make_pair ("", entry2));

	request.add_child ("accounts", accounts_l);
	auto response (wait_response (system, rpc_ctx, request));

	// Checking the valid entry is ok.
	auto genesis_entry = response.get_child (boost::str (boost::format ("balances.%1%") % nano::dev::genesis_key.pub.to_account ()));
	auto balance_text = genesis_entry.get<std::string> ("balance");
	ASSERT_EQ ("340282366920938463463374607431768211455", balance_text);
	auto receivable_text = genesis_entry.get<std::string> ("receivable");
	ASSERT_EQ ("0", receivable_text);

	// Checking the account not found response - we do not distinguish between account not found and zero balance, zero receivables
	auto account_not_found_entry = response.get_child (boost::str (boost::format ("balances.%1%") % account_not_found));
	auto account_balance_text = account_not_found_entry.get<std::string> ("balance");
	ASSERT_EQ ("0", account_balance_text);
	auto account_receivable_text = account_not_found_entry.get<std::string> ("receivable");
	ASSERT_EQ ("0", account_receivable_text);

	auto balances = response.get_child ("balances");
	ASSERT_EQ (2, balances.size ());

	auto errors = response.get_child_optional ("errors");
	ASSERT_FALSE (errors.has_value ());
}

/**
 * Test the RPC accounts_balances with 3 accounts, one good one, one with an invalid account ID and one with
 * an account that does not exist.
 */
TEST (rpc, accounts_balances_with_errors)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "accounts_balances");
	boost::property_tree::ptree accounts_l;

	// Adds a bad account string for getting an error response (the nano_ address checksum is wrong)
	boost::property_tree::ptree entry;
	auto const bad_account_number = "nano_3e3j5tkog48pnny9dmfzj1r16pg8t1e76dz5tmac6iq689wyjfpiij4txtd1";
	entry.put ("", bad_account_number);
	accounts_l.push_back (std::make_pair ("", entry));

	request.add_child ("accounts", accounts_l);
	auto response (wait_response (system, rpc_ctx, request));

	auto balances = response.get_child_optional ("balances");
	ASSERT_FALSE (balances.has_value ());

	auto get_error_message = [] (nano::error_common error_common) -> std::string {
		std::error_code ec = error_common;
		return ec.message ();
	};

	// Checking the bad account number response
	auto errors = response.get_child ("errors");
	ASSERT_EQ (1, errors.size ());
	ASSERT_EQ (1, errors.count (bad_account_number));
	auto bad_account_number_error_text = errors.get<std::string> (bad_account_number);
	ASSERT_EQ (get_error_message (nano::error_common::bad_account_number), bad_account_number_error_text);
}

/**
 * Test the case where an account has no blocks at all (unopened) but has receivables
 * In other words, sending to an a unopened account without receiving the funds
 * It also checks the operation of the include_only_confirmed flag
 */
TEST (rpc, accounts_balances_unopened_account_with_receivables)
{
	nano::test::system system;
	nano::node_config config;
	config.backlog_scan->enable = false;
	auto node = add_ipc_enabled_node (system, config);

	// send a 1 raw to the unopened account which will have receivables
	nano::keypair unopened_account;
	auto send = nano::state_block_builder{}
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.link (unopened_account.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node->work_generate_blocking (nano::dev::genesis->hash ()))
				.build ();
	{
		auto transaction = node->ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, node->ledger.process (transaction, send));
	}
	ASSERT_TIMELY (5s, node->block (send->hash ()));
	ASSERT_TIMELY (5s, !node->active.active (*send));

	// create and send the rpc request for the unopened account and wait for the response
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	boost::property_tree::ptree accounts_l;
	boost::property_tree::ptree entry;
	entry.put ("", unopened_account.pub.to_account ());
	accounts_l.push_back (std::make_pair ("", entry));
	request.add_child ("accounts", accounts_l);
	request.put ("action", "accounts_balances");

	// Check confirmed receivable amount
	auto response = wait_response (system, rpc_ctx, request);
	auto response_entry = response.get_child ("balances." + unopened_account.pub.to_account ());
	ASSERT_EQ ("0", response_entry.get<std::string> ("balance"));
	ASSERT_EQ ("0", response_entry.get<std::string> ("receivable"));

	// check unconfirmed receivable amount
	request.put ("include_only_confirmed", "false");
	response = wait_response (system, rpc_ctx, request);
	response_entry = response.get_child ("balances." + unopened_account.pub.to_account ());
	ASSERT_EQ ("0", response_entry.get<std::string> ("balance"));
	ASSERT_EQ ("1", response_entry.get<std::string> ("receivable"));

	// check confirmed receivable amount by explicitly setting include_only_confirmed
	request.put ("include_only_confirmed", "true");
	response = wait_response (system, rpc_ctx, request);
	response_entry = response.get_child ("balances." + unopened_account.pub.to_account ());
	ASSERT_EQ ("0", response_entry.get<std::string> ("balance"));
	ASSERT_EQ ("0", response_entry.get<std::string> ("receivable"));
}

// Tests the  happy path of retrieving an account's representative
TEST (rpc, accounts_representatives)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "accounts_representatives");
	boost::property_tree::ptree entry;
	boost::property_tree::ptree accounts;
	// Adds a valid account present in the ledger.
	entry.put ("", nano::dev::genesis_key.pub.to_account ());
	accounts.push_back (std::make_pair ("", entry));
	request.add_child ("accounts", accounts);
	auto response (wait_response (system, rpc_ctx, request));
	// Ensures the response is correct.
	auto response_representative (response.get_child ("representatives").get<std::string> (nano::dev::genesis_key.pub.to_account ()));
	ASSERT_EQ (response_representative, nano::dev::genesis_key.pub.to_account ());

	ASSERT_EQ (response.count ("errors"), 0);
}

/**
 * Test the RPC accounts_frontiers with 3 accounts, one good one, one with an invalid account ID and one with an account that does not exist.
 */
TEST (rpc, accounts_representatives_with_errors)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "accounts_representatives");
	boost::property_tree::ptree entry1, entry2, entry3;
	boost::property_tree::ptree accounts_l;

	// Adds a valid account present in the ledger.
	entry1.put ("", nano::dev::genesis_key.pub.to_account ());
	accounts_l.push_back (std::make_pair ("", entry1));

	// Adds an invalid account, malformed number with a wrong checksum.
	// Got with this formula: key1.substr(0, 40) + key2.substr(40, key2.size()).
	auto const bad_account_number = "nano_36uccgpjzhjsdbj44wm1y5hyz8gefx3wjpp1jircxt84nopxkxti5bzq1rnz";
	entry2.put ("", bad_account_number);
	accounts_l.push_back (std::make_pair ("", entry2));

	// Adds a valid key but that isn't on the ledger. It won't be found.
	auto const account_not_found = "nano_1hrts7hcoozxccnffoq9hqhngnn9jz783usapejm57ejtqcyz9dpso1bibuy";
	entry3.put ("", account_not_found);
	accounts_l.push_back (std::make_pair ("", entry3));

	// Packs all the account entries.
	request.add_child ("accounts", accounts_l);
	auto response (wait_response (system, rpc_ctx, request));

	ASSERT_EQ (response.count ("representatives"), 1);
	ASSERT_EQ (response.get_child ("representatives").size (), 1);
	ASSERT_EQ (response.get_child ("representatives").count (nano::dev::genesis_key.pub.to_account ()), 1);
	auto rep_text = response.get_child ("representatives").get<std::string> (nano::dev::genesis_key.pub.to_account ());
	ASSERT_EQ (rep_text, nano::dev::genesis_key.pub.to_account ());

	ASSERT_EQ (response.count ("errors"), 1);
	ASSERT_EQ (response.get_child ("errors").size (), 2);
	ASSERT_EQ (response.get_child ("errors").count (bad_account_number), 1);
	ASSERT_EQ (response.get_child ("errors").count (account_not_found), 1);
	ASSERT_EQ (response.get_child ("errors").get<std::string> (bad_account_number), make_error_code (nano::error_common::bad_account_number).message ());
	ASSERT_EQ (response.get_child ("errors").get<std::string> (account_not_found), make_error_code (nano::error_common::account_not_found).message ());
}

TEST (rpc, accounts_frontiers)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto const rpc_ctx = add_rpc (system, node);

	boost::property_tree::ptree request;
	request.put ("action", "accounts_frontiers");
	boost::property_tree::ptree accounts_l;

	// Adds a valid account that will be found in the ledger.
	boost::property_tree::ptree entry1;
	entry1.put ("", nano::dev::genesis_key.pub.to_account ());
	accounts_l.push_back (std::make_pair ("", entry1));

	request.add_child ("accounts", accounts_l);
	auto response (wait_response (system, rpc_ctx, request));

	ASSERT_EQ (response.count ("frontiers"), 1);
	ASSERT_EQ (response.get_child ("frontiers").size (), 1);
	ASSERT_EQ (response.get_child ("frontiers").count (nano::dev::genesis_key.pub.to_account ()), 1);
	auto frontier_text = response.get_child ("frontiers").get<std::string> (nano::dev::genesis_key.pub.to_account ());
	ASSERT_EQ (nano::block_hash{ frontier_text }, node->latest (nano::dev::genesis_key.pub));

	ASSERT_EQ (response.count ("errors"), 0);
}

TEST (rpc, accounts_frontiers_with_errors)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto const rpc_ctx = add_rpc (system, node);

	boost::property_tree::ptree request;
	request.put ("action", "accounts_frontiers");
	boost::property_tree::ptree accounts_l;

	// Adds a valid account that will be found in the ledger.
	boost::property_tree::ptree entry1;
	entry1.put ("", nano::dev::genesis_key.pub.to_account ());
	accounts_l.push_back (std::make_pair ("", entry1));

	// Adds a bad account number for getting an error response.
	boost::property_tree::ptree entry2;
	auto const bad_account_number = "nano_3e3j5tkog48pnny9dmfzj1r16pg8t1e76dz5tmac6iq689wyjfpiij4txtd1";
	entry2.put ("", bad_account_number);
	accounts_l.push_back (std::make_pair ("", entry2));

	// Adds a valid account that isn't on the ledger for getting an error response.
	boost::property_tree::ptree entry3;
	auto const account_not_found = "nano_1os6txqxyuesnxrtshnfb5or1hesc1647wpk9rsr84pmki6eairwha79hk3j";
	entry3.put ("", account_not_found);
	accounts_l.push_back (std::make_pair ("", entry3));

	request.add_child ("accounts", accounts_l);
	auto response (wait_response (system, rpc_ctx, request));

	ASSERT_EQ (response.count ("frontiers"), 1);
	ASSERT_EQ (response.get_child ("frontiers").size (), 1);
	ASSERT_EQ (response.get_child ("frontiers").count (nano::dev::genesis_key.pub.to_account ()), 1);
	auto frontier_text = response.get_child ("frontiers").get<std::string> (nano::dev::genesis_key.pub.to_account ());
	ASSERT_EQ (nano::block_hash{ frontier_text }, node->latest (nano::dev::genesis_key.pub));

	ASSERT_EQ (response.count ("errors"), 1);
	ASSERT_EQ (response.get_child ("errors").size (), 2);
	ASSERT_EQ (response.get_child ("errors").count (bad_account_number), 1);
	ASSERT_EQ (response.get_child ("errors").count (account_not_found), 1);
	ASSERT_EQ (response.get_child ("errors").get<std::string> (bad_account_number), make_error_code (nano::error_common::bad_account_number).message ());
	ASSERT_EQ (response.get_child ("errors").get<std::string> (account_not_found), make_error_code (nano::error_common::account_not_found).message ());
}

TEST (rpc, blocks)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "blocks");
	boost::property_tree::ptree entry;
	boost::property_tree::ptree peers_l;
	entry.put ("", node->latest (nano::dev::genesis_key.pub).to_string ());
	peers_l.push_back (std::make_pair ("", entry));
	request.add_child ("hashes", peers_l);
	auto response (wait_response (system, rpc_ctx, request));
	for (auto & blocks : response.get_child ("blocks"))
	{
		std::string hash_text (blocks.first);
		ASSERT_EQ (node->latest (nano::dev::genesis_key.pub).to_string (), hash_text);
		std::string blocks_text (blocks.second.get<std::string> (""));
		ASSERT_FALSE (blocks_text.empty ());
	}
}

TEST (rpc, wallet_info)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.enable_voting = true;
	auto node = add_ipc_enabled_node (system, node_config);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key;
	system.wallet (0)->insert_adhoc (key.prv);

	auto send (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = nano::Knano_ratio }).value ());
	// after the send, expect 2 blocks immediately, then 2 confirmed in a timely manner,
	// and finally 3 blocks and 3 confirmed after the wallet generates the receive block for this send
	ASSERT_TIMELY (5s, node->block_confirmed (send->hash ())); // Send gets confirmed
	ASSERT_TIMELY (5s, !node->latest (key.pub).is_zero ()); // Receive gets generated
	ASSERT_TIMELY (5s, node->block_confirmed (node->latest (key.pub))); // Receive gets confirmed

	// do another send to be able to expect some "pending" down below
	auto send2 (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = 1 }).value ());
	ASSERT_TIMELY (5s, node->block_confirmed (send2->hash ()));

	auto account = system.wallet (0)->insert_deterministic ().value ();
	ASSERT_TRUE (system.wallet (0)->remove_account (account));
	account = system.wallet (0)->insert_deterministic ().value ();
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "wallet_info");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	std::string balance_text (response.get<std::string> ("balance"));
	ASSERT_EQ ("340282366920938463463374607431768211454", balance_text);
	std::string pending_text (response.get<std::string> ("pending"));
	ASSERT_EQ ("1", pending_text);
	std::string count_text (response.get<std::string> ("accounts_count"));
	ASSERT_EQ ("3", count_text);
	std::string block_count_text (response.get<std::string> ("accounts_block_count"));
	ASSERT_EQ ("4", block_count_text);
	std::string cemented_block_count_text (response.get<std::string> ("accounts_cemented_block_count"));
	ASSERT_EQ ("4", cemented_block_count_text);
	std::string adhoc_count (response.get<std::string> ("adhoc_count"));
	ASSERT_EQ ("2", adhoc_count);
	std::string deterministic_count (response.get<std::string> ("deterministic_count"));
	ASSERT_EQ ("1", deterministic_count);
	std::string index_text (response.get<std::string> ("deterministic_index"));
	ASSERT_EQ ("2", index_text);
}

TEST (rpc, wallet_balances)
{
	nano::test::system system0;
	auto node = add_ipc_enabled_node (system0);
	system0.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto const rpc_ctx = add_rpc (system0, node);
	boost::property_tree::ptree request;
	request.put ("action", "wallet_balances");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	auto response (wait_response (system0, rpc_ctx, request));
	for (auto & balances : response.get_child ("balances"))
	{
		std::string account_text (balances.first);
		ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), account_text);
		std::string balance_text (balances.second.get<std::string> ("balance"));
		ASSERT_EQ ("340282366920938463463374607431768211455", balance_text);
		std::string pending_text (balances.second.get<std::string> ("pending"));
		ASSERT_EQ ("0", pending_text);
	}
	nano::keypair key;
	system0.wallet (0)->insert_adhoc (key.prv);
	auto send (system0.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = 1 }).value ());
	request.put ("threshold", "2");
	auto response1 (wait_response (system0, rpc_ctx, request));
	for (auto & balances : response1.get_child ("balances"))
	{
		std::string account_text (balances.first);
		ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), account_text);
		std::string balance_text (balances.second.get<std::string> ("balance"));
		ASSERT_EQ ("340282366920938463463374607431768211454", balance_text);
		std::string pending_text (balances.second.get<std::string> ("pending"));
		ASSERT_EQ ("0", pending_text);
	}
}

TEST (rpc, pending_exists)
{
	nano::test::system system;
	nano::node_config config;
	config.backlog_scan->enable = false;
	auto node = add_ipc_enabled_node (system, config);
	nano::keypair key1;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto hash0 (node->latest (nano::dev::genesis_key.pub));
	auto block1 (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key1.pub, .amount = 100 }).value ());
	ASSERT_TIMELY (5s, node->block_confirmed (block1->hash ()));
	ASSERT_TIMELY (5s, !node->active.active (*block1));

	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;

	auto pending_exists = [&system, &rpc_ctx, &request] (char const * exists_a) {
		auto response0 (wait_response (system, rpc_ctx, request));
		std::string exists_text (response0.get<std::string> ("exists"));
		return exists_a == exists_text;
	};

	request.put ("action", "pending_exists");
	request.put ("hash", hash0.to_string ());
	ASSERT_TRUE (pending_exists ("0"));

	node->ledger.any.pending_get (node->ledger.tx_begin_read (), nano::pending_key{ nano::dev::genesis_key.pub, block1->hash () });
	request.put ("hash", block1->hash ().to_string ());
	ASSERT_TRUE (pending_exists ("1"));

	ASSERT_TRUE (pending_exists ("1"));
	reset_confirmation_height (node->store, block1->account ());
	ASSERT_TRUE (pending_exists ("0"));
	request.put ("include_only_confirmed", "false");
	ASSERT_TRUE (pending_exists ("1"));
}

TEST (rpc, wallet_pending)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	nano::keypair key1;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	system.wallet (0)->insert_adhoc (key1.prv);
	auto block1 = system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key1.pub, .amount = 100 }).value ();
	ASSERT_TIMELY_EQ (5s, node->ledger.cemented.account_height (node->ledger.tx_begin_read (), nano::dev::genesis_key.pub), 2);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "wallet_pending");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ ("1", response.get<std::string> ("deprecated"));
	ASSERT_EQ (1, response.get_child ("blocks").size ());
	auto pending = response.get_child ("blocks").front ();
	ASSERT_EQ (key1.pub.to_account (), pending.first);
	nano::block_hash hash1{ pending.second.begin ()->second.get<std::string> ("") };
	ASSERT_EQ (block1->hash (), hash1);
}

TEST (rpc, wallet_receivable)
{
	nano::test::system system;
	nano::node_config config;
	config.backlog_scan->enable = false;
	auto node = add_ipc_enabled_node (system, config);
	nano::keypair key1;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	system.wallet (0)->insert_adhoc (key1.prv);
	auto iterations (0);
	auto block1 (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key1.pub, .amount = 100 }).value ());
	ASSERT_TIMELY (5s, node->block_confirmed (block1->hash ()));
	ASSERT_TIMELY (5s, !node->active.active (*block1));
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "wallet_receivable");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("count", "100");
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (1, response.get_child ("blocks").size ());
	for (auto & pending : response.get_child ("blocks"))
	{
		std::string account_text (pending.first);
		ASSERT_EQ (key1.pub.to_account (), account_text);
		nano::block_hash hash1 (pending.second.begin ()->second.get<std::string> (""));
		ASSERT_EQ (block1->hash (), hash1);
	}
	request.put ("threshold", "100"); // Threshold test
	auto response0 (wait_response (system, rpc_ctx, request));
	std::unordered_map<nano::block_hash, nano::uint128_union> blocks;
	ASSERT_EQ (1, response0.get_child ("blocks").size ());
	for (auto & pending : response0.get_child ("blocks"))
	{
		std::string account_text (pending.first);
		ASSERT_EQ (key1.pub.to_account (), account_text);
		for (auto i (pending.second.begin ()), j (pending.second.end ()); i != j; ++i)
		{
			nano::block_hash hash;
			hash.decode_hex (i->first);
			nano::uint128_union amount;
			amount.decode_dec (i->second.get<std::string> (""));
			blocks[hash] = amount;
			auto source (i->second.get_optional<std::string> ("source"));
			ASSERT_FALSE (source.has_value ());
			auto min_version (i->second.get_optional<uint8_t> ("min_version"));
			ASSERT_FALSE (min_version.has_value ());
		}
	}
	ASSERT_EQ (blocks[block1->hash ()], 100);
	request.put ("threshold", "101");
	auto response1 (wait_response (system, rpc_ctx, request));
	auto & pending1 (response1.get_child ("blocks"));
	ASSERT_EQ (0, pending1.size ());
	request.put ("threshold", "0");
	request.put ("source", "true");
	request.put ("min_version", "true");
	auto response2 (wait_response (system, rpc_ctx, request));
	std::unordered_map<nano::block_hash, nano::uint128_union> amounts;
	std::unordered_map<nano::block_hash, nano::account> sources;
	ASSERT_EQ (1, response2.get_child ("blocks").size ());
	for (auto & pending : response2.get_child ("blocks"))
	{
		std::string account_text (pending.first);
		ASSERT_EQ (key1.pub.to_account (), account_text);
		for (auto i (pending.second.begin ()), j (pending.second.end ()); i != j; ++i)
		{
			nano::block_hash hash;
			hash.decode_hex (i->first);
			amounts[hash].decode_dec (i->second.get<std::string> ("amount"));
			sources[hash].decode_account (i->second.get<std::string> ("source"));
			ASSERT_EQ (i->second.get<uint8_t> ("min_version"), 0);
		}
	}
	ASSERT_EQ (amounts[block1->hash ()], 100);
	ASSERT_EQ (sources[block1->hash ()], nano::dev::genesis_key.pub);

	ASSERT_TRUE (check_block_response_count (system, rpc_ctx, request, 1));
	reset_confirmation_height (system.nodes.front ()->store, block1->account ());
	ASSERT_TRUE (check_block_response_count (system, rpc_ctx, request, 0));
	request.put ("include_only_confirmed", "false");
	ASSERT_TRUE (check_block_response_count (system, rpc_ctx, request, 1));
}

/*
 * Unconfirmed wallet queries include blocks in active elections by default, explicit include_active=false excludes them
 */
TEST (rpc, wallet_receivable_include_active)
{
	nano::test::system system;
	nano::node_config config;
	// Disable the backlog scan so the test controls election activity
	config.backlog_scan->enable = false;
	auto node = add_ipc_enabled_node (system, config);
	nano::keypair key1;
	// Only the destination key joins the wallet, so the node holds no voting weight and the election stays active
	system.wallet (0)->insert_adhoc (key1.prv);
	nano::block_builder builder;
	auto send = builder.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 100)
				.link (key1.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node->work_generate_blocking (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node->process (send));
	ASSERT_NE (nullptr, nano::test::start_election (system, *node, send->hash ()));

	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "wallet_receivable");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	ASSERT_TRUE (check_block_response_count (system, rpc_ctx, request, 0));
	request.put ("include_only_confirmed", "false");
	{
		auto response = wait_response (system, rpc_ctx, request);
		ASSERT_EQ (1, response.get_child ("blocks").size ());
		auto entry = response.get_child ("blocks").front ();
		ASSERT_EQ (key1.pub.to_account (), entry.first);
		ASSERT_EQ (send->hash ().to_string (), entry.second.begin ()->second.get<std::string> (""));
	}
	request.put ("include_active", "false");
	ASSERT_TRUE (check_block_response_count (system, rpc_ctx, request, 0));
	request.put ("include_active", "true");
	ASSERT_TRUE (check_block_response_count (system, rpc_ctx, request, 1));
}

TEST (rpc, receive_minimum)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "receive_minimum");
	auto response (wait_response (system, rpc_ctx, request));
	std::string amount (response.get<std::string> ("amount"));
	ASSERT_EQ (node->config.receive_minimum.to_string_dec (), amount);
}

/*
 * Setting the receive minimum changes the one the wallets use, which receive_minimum then reports, and leaves the configured one alone
 */
TEST (rpc, receive_minimum_set)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto const configured = node->config.receive_minimum;
	ASSERT_NE ("100", configured.to_string_dec ());

	// The wallets take the new minimum, and the config stays as it was loaded
	boost::property_tree::ptree request;
	request.put ("action", "receive_minimum_set");
	request.put ("amount", "100");
	auto response (wait_response (system, rpc_ctx, request));
	std::string success (response.get<std::string> ("success"));
	ASSERT_TRUE (success.empty ());
	ASSERT_EQ ("100", node->wallets.get_receive_minimum ().to_string_dec ());
	ASSERT_EQ (configured, node->config.receive_minimum);

	// receive_minimum reports the new one
	boost::property_tree::ptree minimum_request;
	minimum_request.put ("action", "receive_minimum");
	auto const reported = wait_response (system, rpc_ctx, minimum_request);
	ASSERT_EQ ("100", reported.get<std::string> ("amount"));
}

TEST (rpc, work_get)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	system.wallet (0)->work_cache_blocking (nano::dev::genesis_key.pub, node->latest (nano::dev::genesis_key.pub));
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "work_get");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	auto response (wait_response (system, rpc_ctx, request));
	std::string work_text (response.get<std::string> ("work"));
	auto work_result = system.wallet (0)->get_work (nano::dev::genesis_key.pub);
	ASSERT_TRUE (work_result);
	ASSERT_EQ (nano::to_string_hex (work_result.value ()), work_text);
}

TEST (rpc, wallet_work_get)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	system.wallet (0)->work_cache_blocking (nano::dev::genesis_key.pub, node->latest (nano::dev::genesis_key.pub));
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "wallet_work_get");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	for (auto & works : response.get_child ("works"))
	{
		std::string account_text (works.first);
		ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), account_text);
		std::string work_text (works.second.get<std::string> (""));
		auto work_result = system.wallet (0)->get_work (nano::dev::genesis_key.pub);
		ASSERT_TRUE (work_result);
		ASSERT_EQ (nano::to_string_hex (work_result.value ()), work_text);
	}
}

TEST (rpc, work_set)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto const rpc_ctx = add_rpc (system, node);
	uint64_t work0 (100);
	boost::property_tree::ptree request;
	request.put ("action", "work_set");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	request.put ("work", nano::to_string_hex (work0));
	auto response (wait_response (system, rpc_ctx, request));
	std::string success (response.get<std::string> ("success"));
	ASSERT_TRUE (success.empty ());
	auto work1_result = system.wallet (0)->get_work (nano::dev::genesis_key.pub);
	ASSERT_TRUE (work1_result);
	ASSERT_EQ (work1_result.value (), work0);
}

TEST (rpc, search_receivable_all)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto latest (node->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto block = builder
				 .send ()
				 .previous (latest)
				 .destination (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - node->config.receive_minimum.number ())
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*node->work_generate_blocking (latest))
				 .build ();
	{
		auto transaction = node->ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, node->ledger.process (transaction, block));
	}
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "search_receivable_all");
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_TIMELY_EQ (10s, node->balance (nano::dev::genesis_key.pub), nano::dev::constants.genesis_amount);
}

TEST (rpc, wallet_republish)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	nano::keypair key;
	while (key.pub < nano::dev::genesis_key.pub)
	{
		nano::keypair key1;
		key.pub = key1.pub;
		key.prv = key1.prv;
	}
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	system.wallet (0)->insert_adhoc (key.prv);
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node1->work_generate_blocking (latest))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (send));
	auto open = builder
				.open ()
				.source (send->hash ())
				.representative (key.pub)
				.account (key.pub)
				.sign (key.prv, key.pub)
				.work (*node1->work_generate_blocking (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (open));
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request;
	request.put ("action", "wallet_republish");
	request.put ("wallet", node1->wallets.wallet_ids ().front ().to_string ());
	request.put ("count", 1);
	auto response (wait_response (system, rpc_ctx, request));
	auto & blocks_node (response.get_child ("blocks"));
	std::vector<nano::block_hash> blocks;
	for (auto i (blocks_node.begin ()), n (blocks_node.end ()); i != n; ++i)
	{
		blocks.emplace_back (i->second.get<std::string> (""));
	}
	ASSERT_EQ (2, blocks.size ());
	ASSERT_EQ (send->hash (), blocks[0]);
	ASSERT_EQ (open->hash (), blocks[1]);
}

TEST (rpc, delegators)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	nano::keypair key;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	system.wallet (0)->insert_adhoc (key.prv);
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node1->work_generate_blocking (latest))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (send));
	auto open = builder
				.open ()
				.source (send->hash ())
				.representative (nano::dev::genesis_key.pub)
				.account (key.pub)
				.sign (key.prv, key.pub)
				.work (*node1->work_generate_blocking (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (open));
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request;
	request.put ("action", "delegators");
	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	auto response (wait_response (system, rpc_ctx, request));
	auto & delegators_node (response.get_child ("delegators"));
	boost::property_tree::ptree delegators;
	for (auto i (delegators_node.begin ()), n (delegators_node.end ()); i != n; ++i)
	{
		delegators.put ((i->first), (i->second.get<std::string> ("")));
	}
	ASSERT_EQ (2, delegators.size ());
	ASSERT_EQ ("100", delegators.get<std::string> (nano::dev::genesis_key.pub.to_account ()));
	ASSERT_EQ ("340282366920938463463374607431768211355", delegators.get<std::string> (key.pub.to_account ()));
}

TEST (rpc, delegators_parameters)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	nano::keypair key;
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node1->work_generate_blocking (latest))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (send));
	auto open = builder
				.open ()
				.source (send->hash ())
				.representative (nano::dev::genesis_key.pub)
				.account (key.pub)
				.sign (key.prv, key.pub)
				.work (*node1->work_generate_blocking (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (open));

	auto const rpc_ctx = add_rpc (system, node1);
	// Test with "count" = 2
	boost::property_tree::ptree request;
	request.put ("action", "delegators");
	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	request.put ("count", 2);
	auto response (wait_response (system, rpc_ctx, request));
	auto & delegators_node (response.get_child ("delegators"));
	boost::property_tree::ptree delegators;
	for (auto i (delegators_node.begin ()), n (delegators_node.end ()); i != n; ++i)
	{
		delegators.put ((i->first), (i->second.get<std::string> ("")));
	}
	ASSERT_EQ (2, delegators.size ());
	ASSERT_EQ ("100", delegators.get<std::string> (nano::dev::genesis_key.pub.to_account ()));
	ASSERT_EQ ("340282366920938463463374607431768211355", delegators.get<std::string> (key.pub.to_account ()));

	// Test with "count" = 1
	request.put ("count", 1);
	auto response2 (wait_response (system, rpc_ctx, request));
	auto & delegators_node2 (response2.get_child ("delegators"));
	boost::property_tree::ptree delegators2;
	for (auto i (delegators_node2.begin ()), n (delegators_node2.end ()); i != n; ++i)
	{
		delegators2.put ((i->first), (i->second.get<std::string> ("")));
	}
	ASSERT_EQ (1, delegators2.size ());
	// What is first in ledger by public key?
	if (nano::dev::genesis_key.pub.number () < key.pub.number ())
	{
		ASSERT_EQ ("100", delegators2.get<std::string> (nano::dev::genesis_key.pub.to_account ()));
	}
	else
	{
		ASSERT_EQ ("340282366920938463463374607431768211355", delegators2.get<std::string> (key.pub.to_account ()));
	}

	// Test with "threshold"
	request.put ("count", 1024);
	request.put ("threshold", 101); // higher than remaining genesis balance
	auto response3 (wait_response (system, rpc_ctx, request));
	auto & delegators_node3 (response3.get_child ("delegators"));
	boost::property_tree::ptree delegators3;
	for (auto i (delegators_node3.begin ()), n (delegators_node3.end ()); i != n; ++i)
	{
		delegators3.put ((i->first), (i->second.get<std::string> ("")));
	}
	ASSERT_EQ (1, delegators3.size ());
	ASSERT_EQ ("340282366920938463463374607431768211355", delegators3.get<std::string> (key.pub.to_account ()));

	// Test with "start" before last account
	request.put ("threshold", 0);
	auto last_account (key.pub);
	if (nano::dev::genesis_key.pub.number () > key.pub.number ())
	{
		last_account = nano::dev::genesis_key.pub;
	}
	request.put ("start", nano::account (last_account.number () - 1).to_account ());

	auto response4 (wait_response (system, rpc_ctx, request));
	auto & delegators_node4 (response4.get_child ("delegators"));
	boost::property_tree::ptree delegators4;
	for (auto i (delegators_node4.begin ()), n (delegators_node4.end ()); i != n; ++i)
	{
		delegators4.put ((i->first), (i->second.get<std::string> ("")));
	}
	ASSERT_EQ (1, delegators4.size ());
	auto balance (delegators4.get_optional<std::string> (last_account.to_account ()));
	ASSERT_TRUE (balance.has_value ());

	// Test with "start" equal to last account
	request.put ("start", last_account.to_account ());
	auto response5 (wait_response (system, rpc_ctx, request));
	auto & delegators_node5 (response5.get_child ("delegators"));
	boost::property_tree::ptree delegators5;
	for (auto i (delegators_node5.begin ()), n (delegators_node5.end ()); i != n; ++i)
	{
		delegators5.put ((i->first), (i->second.get<std::string> ("")));
	}
	ASSERT_EQ (0, delegators5.size ());
}

TEST (rpc, delegators_count)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	nano::keypair key;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	system.wallet (0)->insert_adhoc (key.prv);
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node1->work_generate_blocking (latest))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (send));
	auto open = builder
				.open ()
				.source (send->hash ())
				.representative (nano::dev::genesis_key.pub)
				.account (key.pub)
				.sign (key.prv, key.pub)
				.work (*node1->work_generate_blocking (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (open));
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request;
	request.put ("action", "delegators_count");
	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	auto response (wait_response (system, rpc_ctx, request));
	std::string count (response.get<std::string> ("count"));
	ASSERT_EQ ("2", count);
}

namespace
{
// Opens one account per (key, amount) target, each delegating to rep, funded by sends from genesis; open blocks are returned through opens when given
void setup_delegators (std::shared_ptr<nano::node> const & node, nano::account const & rep, std::vector<std::pair<nano::keypair const *, nano::uint128_t>> const & targets, std::vector<std::shared_ptr<nano::block>> * opens = nullptr)
{
	nano::block_builder builder;
	auto latest = nano::dev::genesis->hash ();
	auto balance = nano::dev::constants.genesis_amount;
	for (auto const & [key, amount] : targets)
	{
		balance = balance - amount;
		auto send = builder.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (latest)
					.representative (nano::dev::genesis_key.pub)
					.balance (balance)
					.link (key->pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*node->work_generate_blocking (latest))
					.build ();
		ASSERT_EQ (nano::block_status::progress, node->process (send));
		latest = send->hash ();
		auto open = builder.state ()
					.account (key->pub)
					.previous (0)
					.representative (rep)
					.balance (amount)
					.link (send->hash ())
					.sign (key->prv, key->pub)
					.work (*node->work_generate_blocking (key->pub))
					.build ();
		ASSERT_EQ (nano::block_status::progress, node->process (open));
		if (opens != nullptr)
		{
			opens->push_back (open);
		}
	}
}

// Reads a delegators response into (account, weight) pairs preserving response order
std::vector<std::pair<std::string, std::string>> delegators_of (boost::property_tree::ptree const & response)
{
	std::vector<std::pair<std::string, std::string>> result;
	for (auto const & entry : response.get_child ("delegators"))
	{
		result.emplace_back (entry.first, entry.second.get<std::string> (""));
	}
	return result;
}
}

/*
 * Legacy delegators behaviour without the extended index:
 * account-ascending enumeration bounded by count, "start" is an account iteration point which does not need to exist
 */
TEST (rpc, delegators_legacy_order)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	ASSERT_FALSE (node->ledger.flags.account_delegator_by_weight_index);

	nano::keypair rep, key1, key2, key3, key4;
	std::vector<std::pair<nano::keypair const *, nano::uint128_t>> targets{ { &key1, 100 }, { &key2, 300 }, { &key3, 300 }, { &key4, 200 } };
	ASSERT_NO_FATAL_FAILURE (setup_delegators (node, rep.pub, targets));

	// Expected enumeration is by ascending account number
	std::vector<std::pair<std::string, std::string>> expected;
	{
		auto sorted = targets;
		std::sort (sorted.begin (), sorted.end (), [] (auto const & lhs, auto const & rhs) {
			return lhs.first->pub.number () < rhs.first->pub.number ();
		});
		for (auto const & [key, amount] : sorted)
		{
			expected.emplace_back (key->pub.to_account (), nano::amount{ amount }.to_string_dec ());
		}
	}

	auto const rpc_ctx = add_rpc (system, node);

	// Full enumeration in account order
	{
		boost::property_tree::ptree request;
		request.put ("action", "delegators");
		request.put ("account", rep.pub.to_account ());
		ASSERT_EQ (expected, delegators_of (wait_response (system, rpc_ctx, request)));
	}
	// count bounds the scan in account order
	{
		boost::property_tree::ptree request;
		request.put ("action", "delegators");
		request.put ("account", rep.pub.to_account ());
		request.put ("count", 2);
		std::vector<std::pair<std::string, std::string>> head{ expected[0], expected[1] };
		ASSERT_EQ (head, delegators_of (wait_response (system, rpc_ctx, request)));
	}
	// start resumes after the given account; the account does not need to exist
	{
		boost::property_tree::ptree request;
		request.put ("action", "delegators");
		request.put ("account", rep.pub.to_account ());
		request.put ("start", expected[1].first);
		std::vector<std::pair<std::string, std::string>> tail{ expected[2], expected[3] };
		ASSERT_EQ (tail, delegators_of (wait_response (system, rpc_ctx, request)));

		nano::account second;
		ASSERT_FALSE (second.decode_account (expected[1].first));
		request.put ("start", nano::account (second.number () - 1).to_account ());
		std::vector<std::pair<std::string, std::string>> from_second{ expected[1], expected[2], expected[3] };
		ASSERT_EQ (from_second, delegators_of (wait_response (system, rpc_ctx, request)));
	}
	// threshold filters by weight while keeping account order
	{
		boost::property_tree::ptree request;
		request.put ("action", "delegators");
		request.put ("account", rep.pub.to_account ());
		request.put ("threshold", 200);
		std::vector<std::pair<std::string, std::string>> heavy;
		for (auto const & entry : expected)
		{
			if (entry.second != "100")
			{
				heavy.push_back (entry);
			}
		}
		ASSERT_EQ (heavy, delegators_of (wait_response (system, rpc_ctx, request)));
	}
	// Cursor forms belong to the indexed API and are rejected here
	{
		boost::property_tree::ptree request;
		request.put ("action", "delegators");
		request.put ("account", rep.pub.to_account ());
		request.put ("start", "300:" + expected[0].first);
		auto response = wait_response (system, rpc_ctx, request);
		ASSERT_EQ (std::error_code (nano::error_common::bad_account_number).message (), response.get<std::string> ("error"));
	}
}

/*
 * Indexed delegators behaviour: weight-descending, account-descending on ties;
 * "start" is a pagination cursor resuming strictly below that account's weight position;
 * a cursor referencing an unknown account is an error
 */
TEST (rpc, delegators_indexed_weight_order)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.extended_ledger_index = true;
	auto node = add_ipc_enabled_node (system, config);
	ASSERT_TRUE (node->ledger.flags.account_delegator_by_weight_index);

	nano::keypair rep, key1, key2, key3, key4;
	std::vector<std::pair<nano::keypair const *, nano::uint128_t>> targets{ { &key1, 100 }, { &key2, 300 }, { &key3, 300 }, { &key4, 200 } };
	ASSERT_NO_FATAL_FAILURE (setup_delegators (node, rep.pub, targets));

	auto const tie_high = (key2.pub.number () > key3.pub.number () ? key2.pub : key3.pub).to_account ();
	auto const tie_low = (key2.pub.number () > key3.pub.number () ? key3.pub : key2.pub).to_account ();

	auto const rpc_ctx = add_rpc (system, node);

	// Cursor pagination enumerates the full set exactly once in weight-descending order
	{
		std::vector<std::vector<std::pair<std::string, std::string>>> pages;
		std::string cursor;
		while (true)
		{
			boost::property_tree::ptree request;
			request.put ("action", "delegators");
			request.put ("account", rep.pub.to_account ());
			request.put ("count", 2);
			if (!cursor.empty ())
			{
				request.put ("start", cursor);
			}
			auto page = delegators_of (wait_response (system, rpc_ctx, request));
			if (page.empty ())
			{
				break;
			}
			cursor = page.back ().first;
			pages.push_back (std::move (page));
		}
		ASSERT_EQ (2, pages.size ());
		std::vector<std::pair<std::string, std::string>> page1{ { tie_high, "300" }, { tie_low, "300" } };
		std::vector<std::pair<std::string, std::string>> page2{ { key4.pub.to_account (), "200" }, { key1.pub.to_account (), "100" } };
		ASSERT_EQ (page1, pages[0]);
		ASSERT_EQ (page2, pages[1]);
	}
	// Threshold composes with the cursor
	{
		boost::property_tree::ptree request;
		request.put ("action", "delegators");
		request.put ("account", rep.pub.to_account ());
		request.put ("threshold", 200);
		request.put ("start", tie_high);
		std::vector<std::pair<std::string, std::string>> filtered{ { tie_low, "300" }, { key4.pub.to_account (), "200" } };
		ASSERT_EQ (filtered, delegators_of (wait_response (system, rpc_ctx, request)));
	}
	// A cursor account delegating to a different representative is still a valid position; genesis outweighs every delegator, so everything follows
	{
		boost::property_tree::ptree request;
		request.put ("action", "delegators");
		request.put ("account", rep.pub.to_account ());
		request.put ("start", nano::dev::genesis_key.pub.to_account ());
		auto delegators = delegators_of (wait_response (system, rpc_ctx, request));
		std::vector<std::pair<std::string, std::string>> all{ { tie_high, "300" }, { tie_low, "300" }, { key4.pub.to_account (), "200" }, { key1.pub.to_account (), "100" } };
		ASSERT_EQ (all, delegators);
	}
	// A cursor referencing an unknown account is an error
	{
		boost::property_tree::ptree request;
		request.put ("action", "delegators");
		request.put ("account", rep.pub.to_account ());
		request.put ("start", nano::keypair ().pub.to_account ());
		auto response = wait_response (system, rpc_ctx, request);
		ASSERT_EQ (std::error_code (nano::error_common::account_not_found).message (), response.get<std::string> ("error"));
	}
}

/*
 * Indexed delegators cursor forms: full "<weight>:<account>" positions and plain accounts resume exclusively,
 * a weight-only "<weight>:" bound includes its tie group, an account-only ":<account>" equals the plain account form,
 * responses carry a "next" cursor while more entries remain,
 * and an explicit cursor stays fixed when delegator weights change between pages
 */
TEST (rpc, delegators_indexed_cursor)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.extended_ledger_index = true;
	auto node = add_ipc_enabled_node (system, config);
	ASSERT_TRUE (node->ledger.flags.account_delegator_by_weight_index);

	nano::keypair rep, key1, key2, key3, key4;
	std::vector<std::pair<nano::keypair const *, nano::uint128_t>> targets{ { &key1, 100 }, { &key2, 300 }, { &key3, 300 }, { &key4, 200 } };
	std::vector<std::shared_ptr<nano::block>> opens;
	ASSERT_NO_FATAL_FAILURE (setup_delegators (node, rep.pub, targets, &opens));

	auto & tie_high_key = key2.pub.number () > key3.pub.number () ? key2 : key3;
	auto & tie_low_key = key2.pub.number () > key3.pub.number () ? key3 : key2;
	auto const tie_high = tie_high_key.pub.to_account ();
	auto const tie_low = tie_low_key.pub.to_account ();

	auto const rpc_ctx = add_rpc (system, node);
	auto query = [&] (std::optional<std::string> const & start, uint64_t count = 2) {
		boost::property_tree::ptree request;
		request.put ("action", "delegators");
		request.put ("account", rep.pub.to_account ());
		request.put ("count", count);
		if (start.has_value ())
		{
			request.put ("start", start.value ());
		}
		return wait_response (system, rpc_ctx, request);
	};

	std::string next;
	// The first page carries a "next" cursor equal to its last row
	{
		auto response = query (std::nullopt);
		std::vector<std::pair<std::string, std::string>> page1{ { tie_high, "300" }, { tie_low, "300" } };
		ASSERT_EQ (page1, delegators_of (response));
		next = response.get<std::string> ("next");
		ASSERT_EQ ("300:" + tie_low, next);
	}
	// The final page has no "next"
	{
		auto response = query (next);
		std::vector<std::pair<std::string, std::string>> page2{ { key4.pub.to_account (), "200" }, { key1.pub.to_account (), "100" } };
		ASSERT_EQ (page2, delegators_of (response));
		ASSERT_FALSE (response.get_optional<std::string> ("next").has_value ());
	}
	// A full cursor is exclusive, resuming mid-tie strictly below the given position
	{
		std::vector<std::pair<std::string, std::string>> expected{ { tie_low, "300" }, { key4.pub.to_account (), "200" } };
		ASSERT_EQ (expected, delegators_of (query ("300:" + tie_high)));
	}
	// A weight-only bound includes its whole tie group
	{
		std::vector<std::pair<std::string, std::string>> all{ { tie_high, "300" }, { tie_low, "300" }, { key4.pub.to_account (), "200" }, { key1.pub.to_account (), "100" } };
		ASSERT_EQ (all, delegators_of (query ("300:", 1024)));
	}
	// A weight-only bound between tie groups acts as a plain upper bound
	{
		std::vector<std::pair<std::string, std::string>> expected{ { key4.pub.to_account (), "200" }, { key1.pub.to_account (), "100" } };
		ASSERT_EQ (expected, delegators_of (query ("250:")));
	}
	// An account-only cursor behaves exactly like the plain account form
	{
		auto with_colon = delegators_of (query (":" + tie_high));
		auto plain = delegators_of (query (tie_high));
		ASSERT_EQ (plain, with_colon);
		std::vector<std::pair<std::string, std::string>> expected{ { tie_low, "300" }, { key4.pub.to_account (), "200" } };
		ASSERT_EQ (expected, with_colon);
	}
	// count = 0 yields an empty page without a "next" cursor
	{
		auto response = query (std::nullopt, 0);
		ASSERT_TRUE (response.get_child ("delegators").empty ());
		ASSERT_FALSE (response.get_optional<std::string> ("next").has_value ());
	}
	// Malformed cursors are rejected
	for (auto const & bad : std::vector<std::string>{ ":", "x:" + tie_high, "300:300", "1:2:3" })
	{
		auto response = query (bad);
		ASSERT_EQ (std::error_code (nano::error_common::bad_account_number).message (), response.get<std::string> ("error")) << bad;
	}
	// An explicit cursor is a fixed position: raising a delegator's weight after a page neither repeats nor skips entries, while the account form drifts to the new weight
	{
		nano::block_builder builder;
		auto send = builder.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (node->latest (nano::dev::genesis_key.pub))
					.representative (nano::dev::genesis_key.pub)
					.balance (nano::dev::constants.genesis_amount - 1000)
					.link (tie_low_key.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*node->work_generate_blocking (node->latest (nano::dev::genesis_key.pub)))
					.build ();
		ASSERT_EQ (nano::block_status::progress, node->process (send));
		auto const & tie_low_open = (&tie_low_key == &key2) ? opens[1] : opens[2];
		auto receive = builder.state ()
					   .account (tie_low_key.pub)
					   .previous (tie_low_open->hash ())
					   .representative (rep.pub)
					   .balance (400)
					   .link (send->hash ())
					   .sign (tie_low_key.prv, tie_low_key.pub)
					   .work (*node->work_generate_blocking (tie_low_open->hash ()))
					   .build ();
		ASSERT_EQ (nano::block_status::progress, node->process (receive));

		// The explicit cursor continues exactly where the first page ended
		std::vector<std::pair<std::string, std::string>> continued{ { key4.pub.to_account (), "200" }, { key1.pub.to_account (), "100" } };
		ASSERT_EQ (continued, delegators_of (query ("300:" + tie_low)));
		// The account form re-reads the account's new weight and repeats the other tie entry
		std::vector<std::pair<std::string, std::string>> drifted{ { tie_high, "300" }, { key4.pub.to_account (), "200" } };
		ASSERT_EQ (drifted, delegators_of (query (tie_low)));
	}
}

TEST (rpc, account_info)
{
	nano::test::system system;
	nano::keypair key;

	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);

	boost::property_tree::ptree request;
	request.put ("action", "account_info");
	request.put ("account", nano::account ().to_account ());

	// Test for a non existing account
	{
		auto response (wait_response (system, rpc_ctx, request));

		auto error (response.get_optional<std::string> ("error"));
		ASSERT_TRUE (error.has_value ());
		ASSERT_EQ (error.value (), std::error_code (nano::error_common::account_not_found).message ());
	}

	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	system.wallet (0)->insert_adhoc (key.prv);
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node1->work_generate_blocking (latest))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (send));
	auto time = nano::seconds_since_epoch ();

	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	{
		auto response (wait_response (system, rpc_ctx, request));
		std::string frontier (response.get<std::string> ("frontier"));
		ASSERT_EQ (send->hash ().to_string (), frontier);
		std::string open_block (response.get<std::string> ("open_block"));
		ASSERT_EQ (nano::dev::genesis->hash ().to_string (), open_block);
		std::string representative_block (response.get<std::string> ("representative_block"));
		ASSERT_EQ (nano::dev::genesis->hash ().to_string (), representative_block);
		std::string balance (response.get<std::string> ("balance"));
		ASSERT_EQ ("100", balance);
		std::string modified_timestamp (response.get<std::string> ("modified_timestamp"));
		ASSERT_LT (std::abs ((long)time - stol (modified_timestamp)), 5);
		std::string block_count (response.get<std::string> ("block_count"));
		ASSERT_EQ ("2", block_count);
		std::string confirmation_height (response.get<std::string> ("confirmation_height"));
		ASSERT_EQ ("1", confirmation_height);
		std::string confirmation_height_frontier (response.get<std::string> ("confirmation_height_frontier"));
		ASSERT_EQ (nano::dev::genesis->hash ().to_string (), confirmation_height_frontier);
		ASSERT_EQ (0, response.get<uint8_t> ("account_version"));
		auto weight (response.get_optional<std::string> ("weight"));
		ASSERT_FALSE (weight.has_value ());
		auto receivable (response.get_optional<std::string> ("receivable"));
		ASSERT_FALSE (receivable.has_value ());
		auto representative (response.get_optional<std::string> ("representative"));
		ASSERT_FALSE (representative.has_value ());
	}

	// Test for optional values
	request.put ("weight", "true");
	request.put ("receivable", "1");
	request.put ("representative", "1");
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ ("100", response.get<std::string> ("weight"));
		ASSERT_EQ ("0", response.get<std::string> ("receivable"));
		std::string representative2 (response.get<std::string> ("representative"));
		ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), representative2);
	}

	// Test for confirmed only blocks
	nano::keypair key1;
	{
		latest = node1->latest (nano::dev::genesis_key.pub);
		auto send1 = builder
					 .send ()
					 .previous (latest)
					 .destination (key1.pub)
					 .balance (50)
					 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					 .work (*node1->work_generate_blocking (latest))
					 .build ();
		ASSERT_EQ (nano::block_status::progress, node1->process (send1));
		auto send2 = builder
					 .send ()
					 .previous (send1->hash ())
					 .destination (key1.pub)
					 .balance (25)
					 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					 .work (*node1->work_generate_blocking (send1->hash ()))
					 .build ();
		ASSERT_EQ (nano::block_status::progress, node1->process (send2));

		auto state_change = builder
							.state ()
							.account (nano::dev::genesis_key.pub)
							.previous (send2->hash ())
							.representative (key1.pub)
							.balance (25)
							.link (0)
							.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
							.work (*node1->work_generate_blocking (send2->hash ()))
							.build ();
		ASSERT_EQ (nano::block_status::progress, node1->process (state_change));

		auto open = builder
					.open ()
					.source (send1->hash ())
					.representative (nano::dev::genesis_key.pub)
					.account (key1.pub)
					.sign (key1.prv, key1.pub)
					.work (*node1->work_generate_blocking (key1.pub))
					.build ();
		ASSERT_EQ (nano::block_status::progress, node1->process (open));
		ASSERT_TIMELY (5s, !node1->active.active (*state_change));
		ASSERT_TIMELY (5s, !node1->active.active (*open));
	}

	{
		auto response (wait_response (system, rpc_ctx, request));
		std::string balance (response.get<std::string> ("balance"));
		ASSERT_EQ ("25", balance);
	}

	request.put ("include_confirmed", true);
	{
		auto response (wait_response (system, rpc_ctx, request));
		auto balance (response.get<std::string> ("balance"));
		ASSERT_EQ ("25", balance);
		auto confirmed_balance (response.get<std::string> ("confirmed_balance"));
		ASSERT_EQ ("340282366920938463463374607431768211455", confirmed_balance);

		auto representative (response.get<std::string> ("representative"));
		ASSERT_EQ (representative, key1.pub.to_account ());

		auto confirmed_representative (response.get<std::string> ("confirmed_representative"));
		ASSERT_EQ (confirmed_representative, nano::dev::genesis_key.pub.to_account ());

		auto confirmed_frontier (response.get<std::string> ("confirmed_frontier"));
		ASSERT_EQ (nano::dev::genesis->hash ().to_string (), confirmed_frontier);

		auto confirmed_height (response.get<uint64_t> ("confirmed_height"));
		ASSERT_EQ (1, confirmed_height);
	}

	request.put ("account", key1.pub.to_account ());
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ ("25", response.get<std::string> ("receivable"));
		ASSERT_EQ ("0", response.get<std::string> ("confirmed_receivable"));
	}

	request.put ("include_confirmed", false);
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ ("25", response.get<std::string> ("receivable"));

		// These fields shouldn't exist
		auto confirmed_balance (response.get_optional<std::string> ("confirmed_balance"));
		ASSERT_FALSE (confirmed_balance.has_value ());

		auto confirmed_receivable (response.get_optional<std::string> ("confirmed_receivable"));
		ASSERT_FALSE (confirmed_receivable.has_value ());

		auto confirmed_representative (response.get_optional<std::string> ("confirmed_representative"));
		ASSERT_FALSE (confirmed_representative.has_value ());

		auto confirmed_frontier (response.get_optional<std::string> ("confirmed_frontier"));
		ASSERT_FALSE (confirmed_frontier.has_value ());

		auto confirmed_height (response.get_optional<uint64_t> ("confirmed_height"));
		ASSERT_FALSE (confirmed_height.has_value ());
	}
}

/** Make sure we can use json block literals instead of string as input */
TEST (rpc, json_block_input)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	nano::keypair key;
	system.wallet (0)->insert_adhoc (key.prv);
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (node1->latest (nano::dev::genesis_key.pub))
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (0)
				.build ();
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request;
	request.put ("action", "sign");
	request.put ("json_block", "true");
	std::string wallet = node1->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("account", key.pub.to_account ());
	boost::property_tree::ptree json;
	send->serialize_json (json);
	request.add_child ("block", json);
	auto response (wait_response (system, rpc_ctx, request, 10s));

	nano::state_block block (response.get_child ("block"));

	ASSERT_FALSE (nano::validate_message (key.pub, send->hash (), block.block_signature ()));
	ASSERT_NE (block.block_signature (), send->block_signature ());
	ASSERT_EQ (block.hash (), send->hash ());
}

/** Make sure we can receive json block literals instead of string as output */
TEST (rpc, json_block_output)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	nano::keypair key;
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node1->work_generate_blocking (latest))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (send));
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request;
	request.put ("action", "block_info");
	request.put ("json_block", "true");
	request.put ("hash", send->hash ().to_string ());
	auto response (wait_response (system, rpc_ctx, request));

	// Make sure contents contains a valid JSON subtree instead of stringified json
	nano::send_block send_from_json (response.get_child ("contents"));
}

TEST (rpc, blocks_info)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto check_blocks = [node] (boost::property_tree::ptree & response) {
		for (auto & blocks : response.get_child ("blocks"))
		{
			std::string hash_text (blocks.first);
			ASSERT_EQ (node->latest (nano::dev::genesis_key.pub).to_string (), hash_text);
			std::string account_text (blocks.second.get<std::string> ("block_account"));
			ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), account_text);
			auto linked_account (blocks.second.get_optional<std::string> ("linked_account"));
			ASSERT_FALSE (linked_account.has_value ());
			std::string amount_text (blocks.second.get<std::string> ("amount"));
			ASSERT_EQ (nano::dev::constants.genesis_amount.convert_to<std::string> (), amount_text);
			std::string blocks_text (blocks.second.get<std::string> ("contents"));
			ASSERT_FALSE (blocks_text.empty ());
			auto receivable (blocks.second.get_optional<std::string> ("receivable"));
			ASSERT_FALSE (receivable.has_value ());
			auto receive_hash (blocks.second.get_optional<std::string> ("receive_hash"));
			ASSERT_FALSE (receive_hash.has_value ());
			auto source (blocks.second.get_optional<std::string> ("source_account"));
			ASSERT_FALSE (source.has_value ());
			std::string balance_text (blocks.second.get<std::string> ("balance"));
			ASSERT_EQ (nano::dev::constants.genesis_amount.convert_to<std::string> (), balance_text);
			ASSERT_TRUE (blocks.second.get<bool> ("confirmed")); // Genesis block is confirmed by default
			std::string successor_text (blocks.second.get<std::string> ("successor"));
			ASSERT_EQ (nano::block_hash (0).to_string (), successor_text); // Genesis block doesn't have successor yet
		}
	};
	boost::property_tree::ptree request;
	request.put ("action", "blocks_info");
	boost::property_tree::ptree entry;
	boost::property_tree::ptree hashes;
	entry.put ("", node->latest (nano::dev::genesis_key.pub).to_string ());
	hashes.push_back (std::make_pair ("", entry));
	request.add_child ("hashes", hashes);
	{
		auto response (wait_response (system, rpc_ctx, request));
		check_blocks (response);
	}
	std::string random_hash = nano::block_hash ().to_string ();
	entry.put ("", random_hash);
	hashes.push_back (std::make_pair ("", entry));
	request.erase ("hashes");
	request.add_child ("hashes", hashes);
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (std::error_code (nano::error_blocks::not_found).message (), response.get<std::string> ("error"));
	}
	request.put ("include_not_found", "true");
	{
		auto response (wait_response (system, rpc_ctx, request));
		check_blocks (response);
		auto & blocks_not_found (response.get_child ("blocks_not_found"));
		ASSERT_EQ (1, blocks_not_found.size ());
		ASSERT_EQ (random_hash, blocks_not_found.begin ()->second.get<std::string> (""));
	}
	request.put ("include_linked_account", "true");
	request.put ("source", "true");
	request.put ("receivable", "1");
	request.put ("receive_hash", "1");
	{
		auto response (wait_response (system, rpc_ctx, request));
		for (auto & blocks : response.get_child ("blocks"))
		{
			ASSERT_EQ ("0", blocks.second.get<std::string> ("linked_account"));
			ASSERT_EQ ("0", blocks.second.get<std::string> ("source_account"));
			ASSERT_EQ ("0", blocks.second.get<std::string> ("receivable"));
			std::string receive_hash (blocks.second.get<std::string> ("receive_hash"));
			ASSERT_EQ (nano::block_hash (0).to_string (), receive_hash);
		}
	}
}

/**
 * Test to check the receive_hash option of blocks_info rpc command.
 * The test does 4 sends from genesis to key1.
 * Then it does 4 receives, one for each send.
 * Then it issues the blocks_info RPC command and checks that the receive block of each send block is correctly found.
 */
TEST (rpc, blocks_info_receive_hash)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	nano::keypair key1;
	system.wallet (0)->insert_adhoc (key1.prv);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);

	// do 4 sends
	auto send1 = system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key1.pub, .amount = 1 }).value ();
	auto send2 = system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key1.pub, .amount = 2 }).value ();
	auto send3 = system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key1.pub, .amount = 3 }).value ();
	auto send4 = system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key1.pub, .amount = 4 }).value ();

	// do 4 receives, mix up the ordering a little
	auto recv1 (system.wallet (0)->receive ({ .account = send1->destination (), .send_hash = send1->hash (), .amount = node->config.receive_minimum.number (), .representative = key1.pub }).value ());
	auto recv4 (system.wallet (0)->receive ({ .account = send4->destination (), .send_hash = send4->hash (), .amount = node->config.receive_minimum.number (), .representative = key1.pub }).value ());
	auto recv3 (system.wallet (0)->receive ({ .account = send3->destination (), .send_hash = send3->hash (), .amount = node->config.receive_minimum.number (), .representative = key1.pub }).value ());
	auto recv2 (system.wallet (0)->receive ({ .account = send2->destination (), .send_hash = send2->hash (), .amount = node->config.receive_minimum.number (), .representative = key1.pub }).value ());

	// function to check that all 4 receive blocks are cemented
	auto all_blocks_cemented = [node, &key1] () -> bool {
		auto const info = node->store.confirmation_height.get (node->store.tx_begin_read (), key1.pub);
		if (!info)
		{
			return false;
		}
		return info.value ().height == 4;
	};

	ASSERT_TIMELY (5s, all_blocks_cemented ());
	ASSERT_EQ (node->ledger.cemented.account_balance (node->ledger.tx_begin_read (), key1.pub), 10);

	// create the RPC request
	boost::property_tree::ptree request;
	boost::property_tree::ptree hashes;
	boost::property_tree::ptree child;
	child.put ("", send1->hash ().to_string ());
	hashes.push_back (std::make_pair ("", child));
	child.put ("", send2->hash ().to_string ());
	hashes.push_back (std::make_pair ("", child));
	child.put ("", send3->hash ().to_string ());
	hashes.push_back (std::make_pair ("", child));
	child.put ("", send4->hash ().to_string ());
	hashes.push_back (std::make_pair ("", child));
	request.put ("action", "blocks_info");
	request.add_child ("hashes", hashes);
	request.put ("receive_hash", "true");
	request.put ("json_block", "true");

	// send the request
	auto const rpc_ctx = add_rpc (system, node);
	auto response = wait_response (system, rpc_ctx, request);

	// create a map of the expected receives hashes for each send hash
	std::map<std::string, std::string> send_recv_map{
		{ send1->hash ().to_string (), recv1->hash ().to_string () },
		{ send2->hash ().to_string (), recv2->hash ().to_string () },
		{ send3->hash ().to_string (), recv3->hash ().to_string () },
		{ send4->hash ().to_string (), recv4->hash ().to_string () },
	};

	for (auto & blocks : response.get_child ("blocks"))
	{
		auto hash = blocks.first;
		std::string receive_hash = blocks.second.get<std::string> ("receive_hash");
		ASSERT_EQ (receive_hash, send_recv_map[hash]);
		send_recv_map.erase (hash);
	}
	ASSERT_EQ (send_recv_map.size (), 0);
}

TEST (rpc, blocks_info_subtype)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	nano::keypair key;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	system.wallet (0)->insert_adhoc (key.prv);
	auto send (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = nano::dev::genesis_key.pub, .amount = nano::Knano_ratio }).value ());
	ASSERT_NE (nullptr, send);
	auto receive (system.wallet (0)->receive ({ .account = send->destination (), .send_hash = send->hash (), .amount = nano::Knano_ratio, .representative = key.pub }).value ());
	ASSERT_NE (nullptr, receive);
	auto change (system.wallet (0)->change ({ .account = nano::dev::genesis_key.pub, .representative = key.pub }).value ());
	ASSERT_NE (nullptr, change);
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request;
	request.put ("action", "blocks_info");
	boost::property_tree::ptree hashes;
	boost::property_tree::ptree entry;
	entry.put ("", send->hash ().to_string ());
	hashes.push_back (std::make_pair ("", entry));
	entry.put ("", receive->hash ().to_string ());
	hashes.push_back (std::make_pair ("", entry));
	entry.put ("", change->hash ().to_string ());
	hashes.push_back (std::make_pair ("", entry));
	request.add_child ("hashes", hashes);
	auto response (wait_response (system, rpc_ctx, request));
	auto & blocks (response.get_child ("blocks"));
	ASSERT_EQ (3, blocks.size ());
	auto send_subtype (blocks.get_child (send->hash ().to_string ()).get<std::string> ("subtype"));
	ASSERT_EQ (send_subtype, "send");
	auto receive_subtype (blocks.get_child (receive->hash ().to_string ()).get<std::string> ("subtype"));
	ASSERT_EQ (receive_subtype, "receive");
	auto change_subtype (blocks.get_child (change->hash ().to_string ()).get<std::string> ("subtype"));
	ASSERT_EQ (change_subtype, "change");
	// Successor fields
	auto send_successor (blocks.get_child (send->hash ().to_string ()).get<std::string> ("successor"));
	ASSERT_EQ (send_successor, receive->hash ().to_string ());
	auto receive_successor (blocks.get_child (receive->hash ().to_string ()).get<std::string> ("successor"));
	ASSERT_EQ (receive_successor, change->hash ().to_string ());
	auto change_successor (blocks.get_child (change->hash ().to_string ()).get<std::string> ("successor"));
	ASSERT_EQ (change_successor, nano::block_hash (0).to_string ()); // Change block doesn't have successor yet
}

TEST (rpc, block_info)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	nano::keypair key;
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node1->work_generate_blocking (latest))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (send));
	auto open = builder
				.open ()
				.source (send->hash ())
				.representative (nano::dev::genesis_key.pub)
				.account (key.pub)
				.sign (key.prv, key.pub)
				.work (*node1->work_generate_blocking (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (open));
	auto const rpc_ctx = add_rpc (system, node1);

	// Test successor
	{
		boost::property_tree::ptree request;
		request.put ("action", "block_info");
		request.put ("hash", latest.to_string ());
		auto response (wait_response (system, rpc_ctx, request));

		// Make sure send block is successor of genesis
		std::string successor_text (response.get<std::string> ("successor"));
		ASSERT_EQ (successor_text, send->hash ().to_string ());
		std::string account_text (response.get<std::string> ("block_account"));
		ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), account_text);
		std::string amount_text (response.get<std::string> ("amount"));
		ASSERT_EQ (nano::dev::constants.genesis_amount.convert_to<std::string> (), amount_text);
	}

	// Test include_linked_account - genesis block
	{
		boost::property_tree::ptree request;
		request.put ("action", "block_info");
		request.put ("hash", latest.to_string ());
		request.put ("include_linked_account", "true");
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (response.get<std::string> ("linked_account"), "0");
	}
	// Test include_linked_account - send block
	{
		boost::property_tree::ptree request;
		request.put ("action", "block_info");
		request.put ("hash", send->hash ().to_string ());
		request.put ("include_linked_account", "true");
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (response.get<std::string> ("linked_account"), send->destination ().to_account ());
	}
	// Test include_linked_account - receive block
	{
		boost::property_tree::ptree request;
		request.put ("action", "block_info");
		request.put ("hash", open->hash ().to_string ());
		request.put ("include_linked_account", "true");
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (response.get<std::string> ("linked_account"), send->account ().to_account ());
	}
}

TEST (rpc, block_info_pruning)
{
	nano::test::system system;
	nano::node_config node_config0 = system.default_config ();
	node_config0.receive_minimum = nano::dev::constants.genesis_amount; // Prevent auto-receive & receive1 block conflicts
	auto & node0 = *system.add_node (node_config0);
	nano::node_config node_config1 = system.default_config ();
	node_config1.enable_voting = false; // Remove after allowing pruned voting
	nano::node_flags node_flags;
	node_flags.enable_pruning = true;
	node_flags.disable_topo_index = true; // Topo index is incompatible with pruning
	auto node1 = add_ipc_enabled_node (system, node_config1, node_flags);
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (latest)
				 .destination (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*node1->work_generate_blocking (latest))
				 .build ();
	node1->process_active (send1);
	auto receive1 = builder
					.receive ()
					.previous (send1->hash ())
					.source (send1->hash ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*node1->work_generate_blocking (send1->hash ()))
					.build ();
	node1->process_active (receive1);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	ASSERT_TIMELY (5s, node1->block_confirmed (receive1->hash ()));
	// Pruning action
	{
		auto transaction = node1->ledger.tx_begin_write ();
		ASSERT_EQ (1, node1->ledger.pruning_action (transaction, send1->hash (), 1));
		ASSERT_TRUE (node1->ledger.any.block_exists (transaction, receive1->hash ()));
	}
	auto const rpc_ctx = add_rpc (system, node1);
	// Pruned block
	boost::property_tree::ptree request;
	request.put ("action", "block_info");
	request.put ("hash", send1->hash ().to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (std::error_code (nano::error_blocks::not_found).message (), response.get<std::string> ("error"));
	// Existing block with previous pruned
	boost::property_tree::ptree request2;
	request2.put ("action", "block_info");
	request2.put ("json_block", "true");
	request2.put ("hash", receive1->hash ().to_string ());
	auto response2 (wait_response (system, rpc_ctx, request2));
	std::string account_text (response2.get<std::string> ("block_account"));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), account_text);
	auto amount (response2.get_optional<std::string> ("amount"));
	ASSERT_FALSE (amount.has_value ()); // Cannot calculate amount
	nano::receive_block receive_from_json (response2.get_child ("contents"));
	ASSERT_EQ (receive1->full_hash (), receive_from_json.full_hash ());
	std::string balance_text (response2.get<std::string> ("balance"));
	ASSERT_EQ (nano::dev::constants.genesis_amount.convert_to<std::string> (), balance_text);
	ASSERT_TRUE (response2.get<bool> ("confirmed"));
	std::string successor_text (response2.get<std::string> ("successor"));
	ASSERT_EQ (successor_text, nano::block_hash (0).to_string ()); // receive1 block doesn't have successor yet
}

TEST (rpc, pruned_exists)
{
	nano::test::system system;
	nano::node_config node_config0 = system.default_config ();
	node_config0.receive_minimum = nano::dev::constants.genesis_amount; // Prevent auto-receive & receive1 block conflicts
	auto & node0 = *system.add_node (node_config0);
	nano::node_config node_config1 = system.default_config ();
	node_config1.enable_voting = false; // Remove after allowing pruned voting
	nano::node_flags node_flags;
	node_flags.enable_pruning = true;
	node_flags.disable_topo_index = true; // Topo index is incompatible with pruning
	auto node1 = add_ipc_enabled_node (system, node_config1, node_flags);
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (latest)
				 .destination (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*node1->work_generate_blocking (latest))
				 .build ();
	node1->process_active (send1);
	auto receive1 = builder
					.receive ()
					.previous (send1->hash ())
					.source (send1->hash ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*node1->work_generate_blocking (send1->hash ()))
					.build ();
	node1->process_active (receive1);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	ASSERT_TIMELY (5s, node1->block_confirmed (receive1->hash ()));
	// Pruning action
	{
		auto transaction = node1->ledger.tx_begin_write ();
		ASSERT_EQ (1, node1->ledger.pruning_action (transaction, send1->hash (), 1));
		ASSERT_TRUE (node1->ledger.any.block_exists (transaction, receive1->hash ()));
	}
	auto const rpc_ctx = add_rpc (system, node1);
	// Pruned block
	boost::property_tree::ptree request;
	request.put ("action", "pruned_exists");
	request.put ("hash", send1->hash ().to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_TRUE (response.get<bool> ("exists"));
	// Existing block with previous pruned
	boost::property_tree::ptree request2;
	request2.put ("action", "pruned_exists");
	request2.put ("hash", receive1->hash ().to_string ());
	auto response2 (wait_response (system, rpc_ctx, request2));
	ASSERT_FALSE (response2.get<bool> ("exists"));
}

TEST (rpc, work_peers_all)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request;
	request.put ("action", "work_peer_add");
	request.put ("address", "::1");
	request.put ("port", "0");
	auto response (wait_response (system, rpc_ctx, request));
	std::string success (response.get<std::string> ("success", ""));
	ASSERT_TRUE (success.empty ());
	boost::property_tree::ptree request1;
	request1.put ("action", "work_peers");
	auto response1 (wait_response (system, rpc_ctx, request1));
	auto & peers_node (response1.get_child ("work_peers"));
	std::vector<std::string> peers;
	for (auto i (peers_node.begin ()), n (peers_node.end ()); i != n; ++i)
	{
		peers.push_back (i->second.get<std::string> (""));
	}
	ASSERT_EQ (1, peers.size ());
	ASSERT_EQ ("::1:0", peers[0]);
	boost::property_tree::ptree request2;
	request2.put ("action", "work_peers_clear");
	auto response2 (wait_response (system, rpc_ctx, request2));
	success = response2.get<std::string> ("success", "");
	ASSERT_TRUE (success.empty ());
	auto response3 (wait_response (system, rpc_ctx, request1, 10s));
	peers_node = response3.get_child ("work_peers");
	ASSERT_EQ (0, peers_node.size ());
}

TEST (rpc, populate_backlog)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	// Disable automatic backlog population
	node_config.backlog_scan->enable = false;
	auto node = add_ipc_enabled_node (system, node_config);

	// Create and process a block that won't get automatically scheduled for confirmation
	nano::keypair key;
	nano::block_builder builder;
	auto latest (node->latest (nano::dev::genesis_key.pub));
	auto genesis_balance (nano::dev::constants.genesis_amount);
	auto send_amount (genesis_balance - 100);
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (genesis_balance)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node->work_generate_blocking (latest))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node->process (send));

	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "populate_backlog");
	auto response (wait_response (system, rpc_ctx, request));
	std::string success (response.get<std::string> ("success", ""));
	ASSERT_TRUE (success.empty ());

	// Ensure block got activated and election was started
	ASSERT_TIMELY (5s, node->active.active (*send));
}

TEST (rpc, ledger)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	nano::keypair key;
	auto latest (node->latest (nano::dev::genesis_key.pub));
	auto genesis_balance (nano::dev::constants.genesis_amount);
	auto send_amount (genesis_balance - 100);
	genesis_balance -= send_amount;
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (genesis_balance)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node->work_generate_blocking (latest))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node->process (send));
	auto open = builder
				.open ()
				.source (send->hash ())
				.representative (nano::dev::genesis_key.pub)
				.account (key.pub)
				.sign (key.prv, key.pub)
				.work (*node->work_generate_blocking (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node->process (open));
	auto time = nano::seconds_since_epoch ();
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "ledger");
	request.put ("sorting", true);
	request.put ("count", "1");
	{
		auto response (wait_response (system, rpc_ctx, request));
		for (auto & account : response.get_child ("accounts"))
		{
			std::string account_text (account.first);
			ASSERT_EQ (key.pub.to_account (), account_text);
			std::string frontier (account.second.get<std::string> ("frontier"));
			ASSERT_EQ (open->hash ().to_string (), frontier);
			std::string open_block (account.second.get<std::string> ("open_block"));
			ASSERT_EQ (open->hash ().to_string (), open_block);
			std::string representative_block (account.second.get<std::string> ("representative_block"));
			ASSERT_EQ (open->hash ().to_string (), representative_block);
			std::string balance_text (account.second.get<std::string> ("balance"));
			ASSERT_EQ (send_amount.convert_to<std::string> (), balance_text);
			std::string modified_timestamp (account.second.get<std::string> ("modified_timestamp"));
			ASSERT_LT (std::abs ((long)time - stol (modified_timestamp)), 5);
			std::string block_count (account.second.get<std::string> ("block_count"));
			ASSERT_EQ ("1", block_count);
			auto weight (account.second.get_optional<std::string> ("weight"));
			ASSERT_FALSE (weight.has_value ());
			auto pending (account.second.get_optional<std::string> ("pending"));
			ASSERT_FALSE (pending.has_value ());
			auto representative (account.second.get_optional<std::string> ("representative"));
			ASSERT_FALSE (representative.has_value ());
		}
	}
	// Test for optional values
	request.put ("weight", true);
	request.put ("pending", true);
	request.put ("representative", true);
	{
		auto response (wait_response (system, rpc_ctx, request));
		for (auto & account : response.get_child ("accounts"))
		{
			auto weight (account.second.get_optional<std::string> ("weight"));
			ASSERT_TRUE (weight.has_value ());
			ASSERT_EQ ("0", weight.value ());
			auto pending (account.second.get_optional<std::string> ("pending"));
			ASSERT_TRUE (pending.has_value ());
			ASSERT_EQ ("0", pending.value ());
			auto representative (account.second.get_optional<std::string> ("representative"));
			ASSERT_TRUE (representative.has_value ());
			ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), representative.value ());
		}
	}
	// Test threshold
	request.put ("count", 2);
	request.put ("threshold", genesis_balance + 1);
	{
		auto response (wait_response (system, rpc_ctx, request));
		auto & accounts (response.get_child ("accounts"));
		ASSERT_EQ (1, accounts.size ());
		auto account (accounts.begin ());
		ASSERT_EQ (key.pub.to_account (), account->first);
		std::string balance_text (account->second.get<std::string> ("balance"));
		ASSERT_EQ (send_amount.convert_to<std::string> (), balance_text);
	}
	auto send2_amount (50);
	genesis_balance -= send2_amount;
	auto send2 = builder
				 .send ()
				 .previous (send->hash ())
				 .destination (key.pub)
				 .balance (genesis_balance)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*node->work_generate_blocking (send->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, node->process (send2));
	// When asking for pending, pending amount is taken into account for threshold so the account must show up
	request.put ("count", 2);
	request.put ("threshold", (send_amount + send2_amount).convert_to<std::string> ());
	request.put ("pending", true);
	{
		auto response (wait_response (system, rpc_ctx, request));
		auto & accounts (response.get_child ("accounts"));
		ASSERT_EQ (1, accounts.size ());
		auto account (accounts.begin ());
		ASSERT_EQ (key.pub.to_account (), account->first);
		std::string balance_text (account->second.get<std::string> ("balance"));
		ASSERT_EQ (send_amount.convert_to<std::string> (), balance_text);
		std::string pending_text (account->second.get<std::string> ("pending"));
		ASSERT_EQ (std::to_string (send2_amount), pending_text);
	}
}

TEST (rpc, accounts_create)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "accounts_create");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("count", "8");
	auto response (wait_response (system, rpc_ctx, request));
	auto & accounts (response.get_child ("accounts"));
	for (auto i (accounts.begin ()), n (accounts.end ()); i != n; ++i)
	{
		std::string account_text (i->second.get<std::string> (""));
		nano::account account;
		ASSERT_FALSE (account.decode_account (account_text));
		ASSERT_TRUE (system.wallet (0)->exists (account));
	}
	ASSERT_EQ (8, accounts.size ());
}

TEST (rpc, accounts_create_locked)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);

	// Lock the wallet
	ASSERT_TRUE (system.wallet (0)->rekey ("password"));
	ASSERT_FALSE (system.wallet (0)->enter_password (""));
	ASSERT_TRUE (system.wallet (0)->is_locked ());

	boost::property_tree::ptree request;
	request.put ("action", "accounts_create");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("count", "8");
	auto response = wait_response (system, rpc_ctx, request);

	// Should return wallet_locked error
	auto error = response.get_optional<std::string> ("error");
	ASSERT_TRUE (error);
	ASSERT_EQ ("Wallet is locked", error.value ());
}

TEST (rpc, block_create)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	nano::keypair key;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	system.wallet (0)->insert_adhoc (key.prv);
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	auto send_work = *node1->work_generate_blocking (latest);
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (send_work)
				.build ();
	auto open_work = *node1->work_generate_blocking (key.pub);
	auto open = builder
				.open ()
				.source (send->hash ())
				.representative (nano::dev::genesis_key.pub)
				.account (key.pub)
				.sign (key.prv, key.pub)
				.work (open_work)
				.build ();
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request;
	request.put ("action", "block_create");
	request.put ("type", "send");
	request.put ("wallet", node1->wallets.wallet_ids ().front ().to_string ());
	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	request.put ("previous", latest.to_string ());
	request.put ("amount", "340282366920938463463374607431768211355");
	request.put ("destination", key.pub.to_account ());
	request.put ("work", nano::to_string_hex (send_work));
	auto response (wait_response (system, rpc_ctx, request));
	std::string send_hash (response.get<std::string> ("hash"));
	ASSERT_EQ (send->hash ().to_string (), send_hash);
	std::string send_difficulty (response.get<std::string> ("difficulty"));
	ASSERT_EQ (nano::to_string_hex (nano::dev::network_params.work.difficulty (*send)), send_difficulty);
	auto send_text (response.get<std::string> ("block"));
	boost::property_tree::ptree block_l;
	std::stringstream block_stream (send_text);
	boost::property_tree::read_json (block_stream, block_l);
	auto send_block (nano::deserialize_block_json (block_l));
	ASSERT_EQ (send->hash (), send_block->hash ());
	ASSERT_EQ (nano::block_status::progress, node1->process (send));
	boost::property_tree::ptree request1;
	request1.put ("action", "block_create");
	request1.put ("type", "open");
	std::string key_text = key.prv.to_string ();
	request1.put ("key", key_text);
	request1.put ("representative", nano::dev::genesis_key.pub.to_account ());
	request1.put ("source", send->hash ().to_string ());
	request1.put ("work", nano::to_string_hex (open_work));
	auto response1 (wait_response (system, rpc_ctx, request1));
	std::string open_hash (response1.get<std::string> ("hash"));
	ASSERT_EQ (open->hash ().to_string (), open_hash);
	auto open_text (response1.get<std::string> ("block"));
	std::stringstream block_stream1 (open_text);
	boost::property_tree::read_json (block_stream1, block_l);
	auto open_block (nano::deserialize_block_json (block_l));
	ASSERT_EQ (open->hash (), open_block->hash ());
	ASSERT_EQ (nano::block_status::progress, node1->process (open));
	request1.put ("representative", key.pub.to_account ());
	auto response2 (wait_response (system, rpc_ctx, request1));
	std::string open2_hash (response2.get<std::string> ("hash"));
	ASSERT_NE (open->hash ().to_string (), open2_hash); // different blocks with wrong representative
	auto change_work = *node1->work_generate_blocking (open->hash ());
	auto change = builder
				  .change ()
				  .previous (open->hash ())
				  .representative (key.pub)
				  .sign (key.prv, key.pub)
				  .work (change_work)
				  .build ();
	request1.put ("type", "change");
	request1.put ("work", nano::to_string_hex (change_work));
	auto response4 (wait_response (system, rpc_ctx, request1));
	std::string change_hash (response4.get<std::string> ("hash"));
	ASSERT_EQ (change->hash ().to_string (), change_hash);
	auto change_text (response4.get<std::string> ("block"));
	std::stringstream block_stream4 (change_text);
	boost::property_tree::read_json (block_stream4, block_l);
	auto change_block (nano::deserialize_block_json (block_l));
	ASSERT_EQ (change->hash (), change_block->hash ());
	ASSERT_EQ (nano::block_status::progress, node1->process (change));
	auto send2 = builder
				 .send ()
				 .previous (send->hash ())
				 .destination (key.pub)
				 .balance (0)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*node1->work_generate_blocking (send->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (send2));
	boost::property_tree::ptree request2;
	request2.put ("action", "block_create");
	request2.put ("type", "receive");
	request2.put ("wallet", node1->wallets.wallet_ids ().front ().to_string ());
	request2.put ("account", key.pub.to_account ());
	request2.put ("source", send2->hash ().to_string ());
	request2.put ("previous", change->hash ().to_string ());
	request2.put ("work", nano::to_string_hex (*node1->work_generate_blocking (change->hash ())));
	auto response5 (wait_response (system, rpc_ctx, request2));
	std::string receive_hash (response4.get<std::string> ("hash"));
	auto receive_text (response5.get<std::string> ("block"));
	std::stringstream block_stream5 (change_text);
	boost::property_tree::read_json (block_stream5, block_l);
	auto receive_block (nano::deserialize_block_json (block_l));
	ASSERT_EQ (receive_hash, receive_block->hash ().to_string ());
	node1->process_active (std::move (receive_block));
	latest = node1->latest (key.pub);
	ASSERT_EQ (receive_hash, latest.to_string ());
}

TEST (rpc, block_create_state)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	nano::keypair key;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "block_create");
	request.put ("type", "state");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	request.put ("previous", nano::dev::genesis->hash ().to_string ());
	request.put ("representative", nano::dev::genesis_key.pub.to_account ());
	request.put ("balance", (nano::dev::constants.genesis_amount - nano::Knano_ratio).convert_to<std::string> ());
	request.put ("link", key.pub.to_account ());
	request.put ("work", nano::to_string_hex (*node->work_generate_blocking (nano::dev::genesis->hash ())));
	auto response (wait_response (system, rpc_ctx, request));
	std::string state_hash (response.get<std::string> ("hash"));
	auto state_text (response.get<std::string> ("block"));
	std::stringstream block_stream (state_text);
	boost::property_tree::ptree block_l;
	boost::property_tree::read_json (block_stream, block_l);
	auto state_block (nano::deserialize_block_json (block_l));
	ASSERT_NE (nullptr, state_block);
	ASSERT_EQ (nano::block_type::state, state_block->type ());
	ASSERT_EQ (state_hash, state_block->hash ().to_string ());
	auto process_result (node->process (state_block));
	ASSERT_EQ (nano::block_status::progress, process_result);
}

TEST (rpc, block_create_state_open)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	nano::keypair key;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto send_block (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = nano::Knano_ratio }).value ());
	ASSERT_NE (nullptr, send_block);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "block_create");
	request.put ("type", "state");
	request.put ("key", key.prv.to_string ());
	request.put ("account", key.pub.to_account ());
	request.put ("previous", 0);
	request.put ("representative", nano::dev::genesis_key.pub.to_account ());
	request.put ("balance", nano::Knano_ratio.convert_to<std::string> ());
	request.put ("link", send_block->hash ().to_string ());
	request.put ("work", nano::to_string_hex (*node->work_generate_blocking (key.pub)));
	auto response (wait_response (system, rpc_ctx, request));
	std::string state_hash (response.get<std::string> ("hash"));
	auto state_text (response.get<std::string> ("block"));
	std::stringstream block_stream (state_text);
	boost::property_tree::ptree block_l;
	boost::property_tree::read_json (block_stream, block_l);
	auto state_block (nano::deserialize_block_json (block_l));
	ASSERT_NE (nullptr, state_block);
	ASSERT_EQ (nano::block_type::state, state_block->type ());
	ASSERT_EQ (state_hash, state_block->hash ().to_string ());
	auto difficulty (nano::dev::network_params.work.difficulty (*state_block));
	ASSERT_GT (difficulty, nano::dev::network_params.work.threshold (state_block->work_version (), nano::block_details (nano::epoch::epoch_0, false, true, false)));
	ASSERT_TRUE (node->latest (key.pub).is_zero ());
	auto process_result (node->process (state_block));
	ASSERT_EQ (nano::block_status::progress, process_result);
	ASSERT_EQ (state_block->sideband ().details.epoch, nano::epoch::epoch_0);
	ASSERT_TRUE (state_block->is_receive ());
	ASSERT_FALSE (node->latest (key.pub).is_zero ());
}

// Missing "work" parameter should cause work to be generated for us.
TEST (rpc, block_create_state_request_work)
{
	// Test work generation for state blocks both with and without previous (in the latter
	// case, the account will be used for work generation)
	std::shared_ptr<nano::state_block> epoch2;
	{
		nano::test::system system (1);
		system.upgrade_genesis_epoch (*system.nodes.front (), nano::epoch::epoch_1);
		epoch2 = system.upgrade_genesis_epoch (*system.nodes.front (), nano::epoch::epoch_2);
	}

	std::vector<std::string> previous_test_input{ epoch2->hash ().to_string (), std::string ("0") };
	for (auto previous : previous_test_input)
	{
		nano::test::system system;
		auto node = add_ipc_enabled_node (system);
		nano::keypair key;
		system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
		auto const rpc_ctx = add_rpc (system, node);
		boost::property_tree::ptree request;
		request.put ("action", "block_create");
		request.put ("type", "state");
		request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
		request.put ("account", nano::dev::genesis_key.pub.to_account ());
		request.put ("representative", nano::dev::genesis_key.pub.to_account ());
		request.put ("balance", (nano::dev::constants.genesis_amount - nano::Knano_ratio).convert_to<std::string> ());
		request.put ("link", key.pub.to_account ());
		request.put ("previous", previous);
		auto response (wait_response (system, rpc_ctx, request));
		boost::property_tree::ptree block_l;
		std::stringstream block_stream (response.get<std::string> ("block"));
		boost::property_tree::read_json (block_stream, block_l);
		auto block (nano::deserialize_block_json (block_l));
		ASSERT_NE (nullptr, block);
		ASSERT_GE (nano::dev::network_params.work.difficulty (*block), node->default_difficulty (nano::work_version::work_1));
	}
}

TEST (rpc, block_create_open_epoch_v2)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	nano::keypair key;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	ASSERT_NE (nullptr, system.upgrade_genesis_epoch (*node, nano::epoch::epoch_1));
	ASSERT_NE (nullptr, system.upgrade_genesis_epoch (*node, nano::epoch::epoch_2));
	auto send_block (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = nano::Knano_ratio }).value ());
	ASSERT_NE (nullptr, send_block);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "block_create");
	request.put ("type", "state");
	request.put ("key", key.prv.to_string ());
	request.put ("account", key.pub.to_account ());
	request.put ("previous", 0);
	request.put ("representative", nano::dev::genesis_key.pub.to_account ());
	request.put ("balance", nano::Knano_ratio.convert_to<std::string> ());
	request.put ("link", send_block->hash ().to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	std::string state_hash (response.get<std::string> ("hash"));
	auto state_text (response.get<std::string> ("block"));
	std::stringstream block_stream (state_text);
	boost::property_tree::ptree block_l;
	boost::property_tree::read_json (block_stream, block_l);
	auto state_block (nano::deserialize_block_json (block_l));
	ASSERT_NE (nullptr, state_block);
	ASSERT_EQ (nano::block_type::state, state_block->type ());
	ASSERT_EQ (state_hash, state_block->hash ().to_string ());
	auto difficulty (nano::dev::network_params.work.difficulty (*state_block));
	ASSERT_GT (difficulty, nano::dev::network_params.work.threshold (state_block->work_version (), nano::block_details (nano::epoch::epoch_2, false, true, false)));
	ASSERT_TRUE (node->latest (key.pub).is_zero ());
	auto process_result (node->process (state_block));
	ASSERT_EQ (nano::block_status::progress, process_result);
	ASSERT_EQ (state_block->sideband ().details.epoch, nano::epoch::epoch_2);
	ASSERT_TRUE (state_block->is_receive ());
	ASSERT_FALSE (node->latest (key.pub).is_zero ());
}

TEST (rpc, block_create_receive_epoch_v2)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	nano::keypair key;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	ASSERT_NE (nullptr, system.upgrade_genesis_epoch (*node, nano::epoch::epoch_1));
	auto send_block (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = nano::Knano_ratio }).value ());
	ASSERT_NE (nullptr, send_block);
	nano::block_builder builder;
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::Knano_ratio)
				.link (send_block->hash ())
				.sign (key.prv, key.pub)
				.work (*node->work_generate_blocking (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node->process (open));
	ASSERT_NE (nullptr, system.upgrade_genesis_epoch (*node, nano::epoch::epoch_2));
	auto send_block_2 (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = nano::Knano_ratio }).value ());
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "block_create");
	request.put ("type", "state");
	request.put ("key", key.prv.to_string ());
	request.put ("account", key.pub.to_account ());
	request.put ("previous", open->hash ().to_string ());
	request.put ("representative", nano::dev::genesis_key.pub.to_account ());
	request.put ("balance", (2 * nano::Knano_ratio).convert_to<std::string> ());
	request.put ("link", send_block_2->hash ().to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	std::string state_hash (response.get<std::string> ("hash"));
	auto state_text (response.get<std::string> ("block"));
	std::stringstream block_stream (state_text);
	boost::property_tree::ptree block_l;
	boost::property_tree::read_json (block_stream, block_l);
	auto state_block (nano::deserialize_block_json (block_l));
	ASSERT_NE (nullptr, state_block);
	ASSERT_EQ (nano::block_type::state, state_block->type ());
	ASSERT_EQ (state_hash, state_block->hash ().to_string ());
	auto difficulty (nano::dev::network_params.work.difficulty (*state_block));
	ASSERT_GT (difficulty, nano::dev::network_params.work.threshold (state_block->work_version (), nano::block_details (nano::epoch::epoch_2, false, true, false)));
	auto process_result (node->process (state_block));
	ASSERT_EQ (nano::block_status::progress, process_result);
	ASSERT_EQ (state_block->sideband ().details.epoch, nano::epoch::epoch_2);
	ASSERT_TRUE (state_block->is_receive ());
	ASSERT_FALSE (node->latest (key.pub).is_zero ());
}

TEST (rpc, block_create_send_epoch_v2)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	nano::keypair key;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	ASSERT_NE (nullptr, system.upgrade_genesis_epoch (*node, nano::epoch::epoch_1));
	ASSERT_NE (nullptr, system.upgrade_genesis_epoch (*node, nano::epoch::epoch_2));
	auto send_block (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = nano::Knano_ratio }).value ());
	ASSERT_NE (nullptr, send_block);
	nano::block_builder builder;
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::Knano_ratio)
				.link (send_block->hash ())
				.sign (key.prv, key.pub)
				.work (*node->work_generate_blocking (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node->process (open));
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "block_create");
	request.put ("type", "state");
	request.put ("key", key.prv.to_string ());
	request.put ("account", key.pub.to_account ());
	request.put ("previous", open->hash ().to_string ());
	request.put ("representative", nano::dev::genesis_key.pub.to_account ());
	request.put ("balance", 0);
	request.put ("link", nano::dev::genesis_key.pub.to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	std::string state_hash (response.get<std::string> ("hash"));
	auto state_text (response.get<std::string> ("block"));
	std::stringstream block_stream (state_text);
	boost::property_tree::ptree block_l;
	boost::property_tree::read_json (block_stream, block_l);
	auto state_block (nano::deserialize_block_json (block_l));
	ASSERT_NE (nullptr, state_block);
	ASSERT_EQ (nano::block_type::state, state_block->type ());
	ASSERT_EQ (state_hash, state_block->hash ().to_string ());
	auto difficulty (nano::dev::network_params.work.difficulty (*state_block));
	ASSERT_GT (difficulty, nano::dev::network_params.work.threshold (state_block->work_version (), nano::block_details (nano::epoch::epoch_2, true, false, false)));
	auto process_result (node->process (state_block));
	ASSERT_EQ (nano::block_status::progress, process_result);
	ASSERT_EQ (state_block->sideband ().details.epoch, nano::epoch::epoch_2);
	ASSERT_TRUE (state_block->is_send ());
	ASSERT_FALSE (node->latest (key.pub).is_zero ());
}

TEST (rpc, block_hash)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);
	nano::keypair key;
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node1->work_generate_blocking (latest))
				.build ();
	boost::property_tree::ptree request;
	request.put ("action", "block_hash");
	std::string json;
	send->serialize_json (json);
	request.put ("block", json);
	auto response (wait_response (system, rpc_ctx, request));
	std::string send_hash (response.get<std::string> ("hash"));
	ASSERT_EQ (send->hash ().to_string (), send_hash);
}

TEST (rpc, wallet_lock)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	ASSERT_FALSE (system.wallet (0)->is_locked ());
	request.put ("wallet", wallet);
	request.put ("action", "wallet_lock");
	auto response (wait_response (system, rpc_ctx, request));
	std::string account_text1 (response.get<std::string> ("locked"));
	ASSERT_EQ (account_text1, "1");
	ASSERT_TRUE (system.wallet (0)->is_locked ());
}

TEST (rpc, wallet_locked)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	std::string wallet = node->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("action", "wallet_locked");
	auto response (wait_response (system, rpc_ctx, request));
	std::string account_text1 (response.get<std::string> ("locked"));
	ASSERT_EQ (account_text1, "0");
}

/*
 * wallet_create on a node whose wallet store has no room for another wallet answers which setting to raise, and gives no wallet id
 */
TEST (rpc, wallet_create_fail)
{
	nano::test::system system;

	// A node with room for 31 wallets: a scan holds the lock of each, and ThreadSanitizer supports no more than 64 locks in one thread
	auto node_config = system.default_config ();
	node_config.lmdb_config->max_databases = 32;
	auto node = add_ipc_enabled_node (system, node_config);
	auto const rpc_ctx = add_rpc (system, node);

	// Fill the store
	// node.lmdb.max_databases should be removed once the wallet store is refactored to support more wallets
	nano::test::fill_wallet_store (node->wallets);

	// The request for one more wallet fails
	boost::property_tree::ptree request;
	request.put ("action", "wallet_create");
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (std::error_code (nano::error_wallet::wallet_lmdb_max_dbs).message (), response.get<std::string> ("error"));
	ASSERT_EQ (0, response.count ("wallet"));
}

TEST (rpc, wallet_ledger)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	nano::keypair key;
	system.wallet (0)->insert_adhoc (key.prv);
	auto latest (node1->latest (nano::dev::genesis_key.pub));
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node1->work_generate_blocking (latest))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (send));
	auto open = builder
				.open ()
				.source (send->hash ())
				.representative (nano::dev::genesis_key.pub)
				.account (key.pub)
				.sign (key.prv, key.pub)
				.work (*node1->work_generate_blocking (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node1->process (open));
	auto time = nano::seconds_since_epoch ();
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request;
	request.put ("action", "wallet_ledger");
	request.put ("wallet", node1->wallets.wallet_ids ().front ().to_string ());
	request.put ("sorting", "1");
	request.put ("count", "1");
	auto response (wait_response (system, rpc_ctx, request));
	for (auto & accounts : response.get_child ("accounts"))
	{
		std::string account_text (accounts.first);
		ASSERT_EQ (key.pub.to_account (), account_text);
		std::string frontier (accounts.second.get<std::string> ("frontier"));
		ASSERT_EQ (open->hash ().to_string (), frontier);
		std::string open_block (accounts.second.get<std::string> ("open_block"));
		ASSERT_EQ (open->hash ().to_string (), open_block);
		std::string representative_block (accounts.second.get<std::string> ("representative_block"));
		ASSERT_EQ (open->hash ().to_string (), representative_block);
		std::string balance_text (accounts.second.get<std::string> ("balance"));
		ASSERT_EQ ("340282366920938463463374607431768211355", balance_text);
		std::string modified_timestamp (accounts.second.get<std::string> ("modified_timestamp"));
		ASSERT_LT (std::abs ((long)time - stol (modified_timestamp)), 5);
		std::string block_count (accounts.second.get<std::string> ("block_count"));
		ASSERT_EQ ("1", block_count);
		auto weight (accounts.second.get_optional<std::string> ("weight"));
		ASSERT_FALSE (weight.has_value ());
		auto pending (accounts.second.get_optional<std::string> ("pending"));
		ASSERT_FALSE (pending.has_value ());
		auto representative (accounts.second.get_optional<std::string> ("representative"));
		ASSERT_FALSE (representative.has_value ());
	}
	// Test for optional values
	request.put ("weight", "true");
	request.put ("pending", "1");
	request.put ("representative", "false");
	auto response2 (wait_response (system, rpc_ctx, request));
	for (auto & accounts : response2.get_child ("accounts"))
	{
		auto weight (accounts.second.get_optional<std::string> ("weight"));
		ASSERT_TRUE (weight.has_value ());
		ASSERT_EQ ("0", weight.value ());
		auto pending (accounts.second.get_optional<std::string> ("pending"));
		ASSERT_TRUE (pending.has_value ());
		ASSERT_EQ ("0", pending.value ());
		auto representative (accounts.second.get_optional<std::string> ("representative"));
		ASSERT_FALSE (representative.has_value ());
	}
}

TEST (rpc, wallet_add_watch)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);

	// The wallet already owns an imported key and a seed account
	auto wallet = system.wallet (0);
	nano::keypair owned;
	ASSERT_TRUE (wallet->insert_adhoc (owned.prv, nano::wallet::next_work::on_demand));
	auto deterministic = wallet->insert_deterministic (nano::wallet::next_work::on_demand);
	ASSERT_TRUE (deterministic);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("action", "wallet_add_watch");
	boost::property_tree::ptree entry;
	boost::property_tree::ptree peers_l;

	// Watching a new account alongside the two the wallet owns
	entry.put ("", nano::dev::genesis_key.pub.to_account ());
	peers_l.push_back (std::make_pair ("", entry));
	entry.put ("", owned.pub.to_account ());
	peers_l.push_back (std::make_pair ("", entry));
	entry.put ("", deterministic.value ().to_account ());
	peers_l.push_back (std::make_pair ("", entry));
	request.add_child ("accounts", peers_l);
	auto response (wait_response (system, rpc_ctx, request));
	std::string success (response.get<std::string> ("success"));
	ASSERT_TRUE (success.empty ());
	ASSERT_TRUE (wallet->exists (nano::dev::genesis_key.pub));

	// Both owned accounts keep their signing keys and their derivation type
	ASSERT_EQ (nano::wallet::key_type::deterministic, wallet->key_type (deterministic.value ()));
	ASSERT_TRUE (wallet->fetch_prv (deterministic.value ()));
	auto retained_key = wallet->fetch_prv (owned.pub);
	ASSERT_TRUE (retained_key);
	ASSERT_EQ (owned.prv, retained_key.value ());

	// A batch with an invalid entry at its end adds none of the accounts before it
	nano::keypair fresh;
	entry.put ("", fresh.pub.to_account ());
	peers_l.push_back (std::make_pair ("", entry));
	std::pair<std::string, std::error_code> const invalid_accounts[]{
		{ nano::account{ 1 }.to_account (), nano::error_wallet::bad_public_key },
		{ "bad-address", nano::error_common::bad_account_number },
	};
	for (auto const & [bad_address, error] : invalid_accounts)
	{
		auto batch = peers_l;
		entry.put ("", bad_address);
		batch.push_back (std::make_pair ("", entry));
		request.put_child ("accounts", batch);
		auto response_error = wait_response (system, rpc_ctx, request);
		ASSERT_EQ (error.message (), response_error.get<std::string> ("error"));
		ASSERT_FALSE (wallet->exists (fresh.pub));
	}

	// A locked wallet refuses the valid batch as well
	ASSERT_TRUE (wallet->rekey ("password"));
	wallet->lock ();
	request.put_child ("accounts", peers_l);
	auto response_locked = wait_response (system, rpc_ctx, request);
	ASSERT_EQ (std::error_code (nano::error_wallet::wallet_locked).message (), response_locked.get<std::string> ("error"));
	ASSERT_FALSE (wallet->exists (fresh.pub));
}

TEST (rpc, online_reps)
{
	nano::test::system system (1);
	auto node1 (system.nodes[0]);
	auto node2 = add_ipc_enabled_node (system);
	nano::keypair key;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	ASSERT_EQ (node2->online_reps.online (), 0);
	auto send_block (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = nano::Knano_ratio }).value ());
	ASSERT_NE (nullptr, send_block);
	ASSERT_TIMELY (10s, !node2->online_reps.list ().empty ());
	ASSERT_EQ (node2->online_reps.online (), nano::dev::constants.genesis_amount - nano::Knano_ratio);
	auto const rpc_ctx = add_rpc (system, node2);
	boost::property_tree::ptree request;
	request.put ("action", "representatives_online");
	auto response (wait_response (system, rpc_ctx, request));
	auto representatives (response.get_child ("representatives"));
	auto item (representatives.begin ());
	ASSERT_NE (representatives.end (), item);
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), item->second.get<std::string> (""));
	auto weight (item->second.get_optional<std::string> ("weight"));
	ASSERT_FALSE (weight.has_value ());
	ASSERT_TIMELY (5s, node2->block (send_block->hash ()));
	// Test weight option
	request.put ("weight", "true");
	auto response2 (wait_response (system, rpc_ctx, request));
	auto representatives2 (response2.get_child ("representatives"));
	auto item2 (representatives2.begin ());
	ASSERT_NE (representatives2.end (), item2);
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), item2->first);
	auto weight2 (item2->second.get<std::string> ("weight"));
	ASSERT_EQ (node2->weight (nano::dev::genesis_key.pub).convert_to<std::string> (), weight2);
	// Test accounts filter
	auto new_rep = system.wallet (1)->insert_deterministic ().value ();
	auto send (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = new_rep, .amount = node1->config.receive_minimum.number () }).value ());
	ASSERT_NE (nullptr, send);
	ASSERT_TIMELY (10s, node2->block (send->hash ()));
	ASSERT_TIMELY (5s, !node2->ledger.any.account_head (node2->ledger.tx_begin_read (), new_rep).is_zero ());
	auto change (system.wallet (0)->change ({ .account = nano::dev::genesis_key.pub, .representative = new_rep }).value ());
	ASSERT_NE (nullptr, change);
	ASSERT_TIMELY (5s, node2->block (change->hash ()));
	ASSERT_TIMELY_EQ (5s, node2->online_reps.list ().size (), 2);
	boost::property_tree::ptree child_rep;
	child_rep.put ("", new_rep.to_account ());
	boost::property_tree::ptree filtered_accounts;
	filtered_accounts.push_back (std::make_pair ("", child_rep));
	request.add_child ("accounts", filtered_accounts);
	auto response3 (wait_response (system, rpc_ctx, request, 10s));
	auto representatives3 (response3.get_child ("representatives"));
	auto item3 (representatives3.begin ());
	ASSERT_NE (representatives3.end (), item3);
	ASSERT_EQ (new_rep.to_account (), item3->first);
	ASSERT_EQ (representatives3.size (), 1);
}

// A node hosting a representative should report it as online in its own `representatives_online` output, even while completely idle
TEST (rpc, representatives_online_local)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	ASSERT_TRUE (node->online_reps.list ().empty ());

	// Make this node a representative for the genesis account
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);

	// The local representative is observed through the loopback rep crawler query, no block activity involved
	ASSERT_TIMELY_EQ (10s, node->online_reps.list ().size (), 1);

	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "representatives_online");
	auto response (wait_response (system, rpc_ctx, request));
	auto representatives (response.get_child ("representatives"));
	ASSERT_EQ (1, representatives.size ());
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), representatives.begin ()->second.get<std::string> (""));
}

TEST (rpc, confirmation_history)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	nano::keypair key;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	ASSERT_TRUE (node->active.recently_cemented.list ().empty ());
	auto block (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = nano::Knano_ratio }).value ());
	ASSERT_TIMELY (10s, !node->active.recently_cemented.list ().empty ());
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "confirmation_history");
	auto response (wait_response (system, rpc_ctx, request));
	auto representatives (response.get_child ("confirmations"));
	auto item (representatives.begin ());
	ASSERT_NE (representatives.end (), item);
	auto hash (item->second.get<std::string> ("hash"));
	auto tally (item->second.get<std::string> ("tally"));
	auto final_tally (item->second.get<std::string> ("final"));
	ASSERT_EQ (1, item->second.count ("duration"));
	ASSERT_EQ (1, item->second.count ("time"));
	ASSERT_EQ (1, item->second.count ("request_count"));
	ASSERT_EQ (1, item->second.count ("voters"));
	ASSERT_GE (1U, item->second.get<unsigned> ("blocks"));
	ASSERT_EQ (block->hash ().to_string (), hash);
	nano::amount tally_num;
	tally_num.decode_dec (tally);
	debug_assert (tally_num == nano::dev::constants.genesis_amount || tally_num == (nano::dev::constants.genesis_amount - nano::Knano_ratio));
	system.stop ();
}

TEST (rpc, confirmation_history_hash)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	nano::keypair key;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	ASSERT_TRUE (node->active.recently_cemented.list ().empty ());
	auto send1 (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = nano::Knano_ratio }).value ());
	auto send2 (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = nano::Knano_ratio }).value ());
	auto send3 (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = nano::Knano_ratio }).value ());
	ASSERT_TIMELY_EQ (10s, node->active.recently_cemented.list ().size (), 3);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "confirmation_history");
	request.put ("hash", send2->hash ().to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	auto representatives (response.get_child ("confirmations"));
	ASSERT_EQ (representatives.size (), 1);
	auto item (representatives.begin ());
	ASSERT_NE (representatives.end (), item);
	auto hash (item->second.get<std::string> ("hash"));
	auto tally (item->second.get<std::string> ("tally"));
	ASSERT_FALSE (item->second.get<std::string> ("duration", "").empty ());
	ASSERT_FALSE (item->second.get<std::string> ("time", "").empty ());
	ASSERT_EQ (send2->hash ().to_string (), hash);
	nano::amount tally_num;
	tally_num.decode_dec (tally);
	debug_assert (tally_num == nano::dev::constants.genesis_amount || tally_num == (nano::dev::constants.genesis_amount - nano::Knano_ratio) || tally_num == (nano::dev::constants.genesis_amount - 2 * nano::Knano_ratio) || tally_num == (nano::dev::constants.genesis_amount - 3 * nano::Knano_ratio));
	system.stop ();
}

TEST (rpc, block_confirm)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*node->work_generate_blocking (nano::dev::genesis->hash ()))
				 .build ();
	{
		auto transaction = node->ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, node->ledger.process (transaction, send1));
	}
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "block_confirm");
	request.put ("hash", send1->hash ().to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ ("1", response.get<std::string> ("started"));
}

TEST (rpc, block_confirm_absent)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "block_confirm");
	request.put ("hash", "0");
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (std::error_code (nano::error_blocks::not_found).message (), response.get<std::string> ("error"));
}

TEST (rpc, block_confirm_confirmed)
{
	nano::test::system system (1);
	auto path (nano::unique_path ());
	nano::node_config config;
	config.peering_port = system.get_available_port ();
	config.http_callbacks->address = "localhost";
	config.http_callbacks->port = system.get_available_port ();
	config.http_callbacks->target = "/";
	auto node = add_ipc_enabled_node (system, config);
	{
		auto transaction = node->ledger.tx_begin_read ();
		ASSERT_TRUE (node->ledger.cemented.block_exists_or_pruned (transaction, nano::dev::genesis->hash ()));
	}
	ASSERT_EQ (0, node->stats.count (nano::stat::type::http_callbacks_ec));
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "block_confirm");
	request.put ("hash", nano::dev::genesis->hash ().to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ ("1", response.get<std::string> ("started"));
	// Check confirmation history
	auto confirmed (node->active.recently_cemented.list ());
	ASSERT_EQ (1, confirmed.size ());
	ASSERT_EQ (nano::dev::genesis->hash (), confirmed.begin ()->winner->hash ());
	// Check callback
	// Callback result is error because callback target port isn't listening
	// Check for error count greater than zero as the address goes through DNS resolution and may make multiple attempts for multiple IPs per DNS
	ASSERT_TIMELY (5s, node->stats.count (nano::stat::type::http_callbacks_ec) != 0);
}

TEST (rpc, node_id)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "node_id");
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (node->get_node_id ().to_account (), response.get<std::string> ("as_account"));
	ASSERT_EQ (node->get_node_id ().to_node_id (), response.get<std::string> ("node_id"));
}

TEST (rpc, stats_clear)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	nano::keypair key;
	node->stats.inc (nano::stat::type::ledger, nano::stat::detail::test, nano::stat::dir::in);
	ASSERT_EQ (1, node->stats.count (nano::stat::type::ledger, nano::stat::detail::test, nano::stat::dir::in));
	boost::property_tree::ptree request;
	request.put ("action", "stats_clear");
	auto response (wait_response (system, rpc_ctx, request));
	std::string success (response.get<std::string> ("success"));
	ASSERT_TRUE (success.empty ());
	ASSERT_EQ (0, node->stats.count (nano::stat::type::ledger, nano::stat::detail::test, nano::stat::dir::in));
	ASSERT_LE (node->stats.last_reset ().count (), 5);
}

// Tests the RPC command returns the correct data for the unchecked blocks
TEST (rpc, unchecked)
{
	nano::test::system system{};
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	nano::keypair key{};
	nano::block_builder builder;
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (1)
				.link (key.pub)
				.sign (key.prv, key.pub)
				.work (*system.work.generate (key.pub))
				.build ();
	auto open2 = builder
				 .state ()
				 .account (key.pub)
				 .previous (0)
				 .representative (key.pub)
				 .balance (2)
				 .link (key.pub)
				 .sign (key.prv, key.pub)
				 .work (*system.work.generate (key.pub))
				 .build ();
	node->process_active (open);
	node->process_active (open2);
	// Waits for the last block of the queue to get saved in the database
	ASSERT_TIMELY_EQ (10s, 2, node->unchecked.count ());
	boost::property_tree::ptree request;
	request.put ("action", "unchecked");
	request.put ("count", 2);
	{
		auto response (wait_response (system, rpc_ctx, request));
		auto & blocks (response.get_child ("blocks"));
		ASSERT_EQ (2, blocks.size ());
		ASSERT_EQ (1, blocks.count (open->hash ().to_string ()));
		ASSERT_EQ (1, blocks.count (open2->hash ().to_string ()));
	}
	request.put ("json_block", true);
	{
		auto response (wait_response (system, rpc_ctx, request));
		auto & blocks (response.get_child ("blocks"));
		ASSERT_EQ (2, blocks.size ());
		auto & open_block (blocks.get_child (open->hash ().to_string ()));
		ASSERT_EQ ("state", open_block.get<std::string> ("type"));
	}
}

// Tests the RPC command returns the correct data for the unchecked blocks
TEST (rpc, unchecked_get)
{
	nano::test::system system{};
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	nano::keypair key{};
	nano::block_builder builder;
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (1)
				.link (key.pub)
				.sign (key.prv, key.pub)
				.work (*system.work.generate (key.pub))
				.build ();
	node->process_active (open);
	// Waits for the open block to get saved in the database
	ASSERT_TIMELY_EQ (10s, 1, node->unchecked.count ());
	boost::property_tree::ptree request{};
	request.put ("action", "unchecked_get");
	request.put ("hash", open->hash ().to_string ());
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (1, response.count ("contents"));
		auto timestamp (response.get<nano::seconds_t> ("modified_timestamp"));
		ASSERT_LE (timestamp, nano::seconds_since_epoch ());
	}
	request.put ("json_block", true);
	{
		auto response (wait_response (system, rpc_ctx, request));
		auto & contents (response.get_child ("contents"));
		ASSERT_EQ ("state", contents.get<std::string> ("type"));
		auto timestamp (response.get<nano::seconds_t> ("modified_timestamp"));
		ASSERT_LE (timestamp, nano::seconds_since_epoch ());
	}
}

TEST (rpc, unchecked_clear)
{
	nano::test::system system{};
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	nano::keypair key{};
	nano::block_builder builder;
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (1)
				.link (key.pub)
				.sign (key.prv, key.pub)
				.work (*system.work.generate (key.pub))
				.build ();
	node->process_active (open);
	boost::property_tree::ptree request{};
	// Waits for the open block to get saved in the database
	ASSERT_TIMELY_EQ (10s, 1, node->unchecked.count ());
	request.put ("action", "unchecked_clear");
	auto response = wait_response (system, rpc_ctx, request);

	// Waits for the open block to get saved in the database
	ASSERT_TIMELY_EQ (10s, 0, node->unchecked.count ());
}

TEST (rpc, unopened)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::account account1 (1), account2 (account1.number () + 1);
	auto genesis (node->latest (nano::dev::genesis_key.pub));
	ASSERT_FALSE (genesis.is_zero ());
	auto send (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = account1, .amount = 1 }).value ());
	ASSERT_NE (nullptr, send);
	auto send2 (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = account2, .amount = 10 }).value ());
	ASSERT_NE (nullptr, send2);
	auto const rpc_ctx = add_rpc (system, node);
	{
		boost::property_tree::ptree request;
		request.put ("action", "unopened");
		auto response (wait_response (system, rpc_ctx, request));
		auto & accounts (response.get_child ("accounts"));
		ASSERT_EQ (2, accounts.size ());
		ASSERT_EQ ("1", accounts.get<std::string> (account1.to_account ()));
		ASSERT_EQ ("10", accounts.get<std::string> (account2.to_account ()));
	}
	{
		// starting at second account should get a single result
		boost::property_tree::ptree request;
		request.put ("action", "unopened");
		request.put ("account", account2.to_account ());
		auto response (wait_response (system, rpc_ctx, request));
		auto & accounts (response.get_child ("accounts"));
		ASSERT_EQ (1, accounts.size ());
		ASSERT_EQ ("10", accounts.get<std::string> (account2.to_account ()));
	}
	{
		// starting at third account should get no results
		boost::property_tree::ptree request;
		request.put ("action", "unopened");
		request.put ("account", nano::account (account2.number () + 1).to_account ());
		auto response (wait_response (system, rpc_ctx, request));
		auto & accounts (response.get_child ("accounts"));
		ASSERT_EQ (0, accounts.size ());
	}
	{
		// using count=1 should get a single result
		boost::property_tree::ptree request;
		request.put ("action", "unopened");
		request.put ("count", "1");
		auto response (wait_response (system, rpc_ctx, request));
		auto & accounts (response.get_child ("accounts"));
		ASSERT_EQ (1, accounts.size ());
		ASSERT_EQ ("1", accounts.get<std::string> (account1.to_account ()));
	}
	{
		// using count=1 and a known unopened account1 number should get a single result
		boost::property_tree::ptree request;
		request.put ("action", "unopened");
		request.put ("count", "1");
		request.put ("account", account1.to_account ());
		auto response (wait_response (system, rpc_ctx, request));
		auto & accounts (response.get_child ("accounts"));
		ASSERT_EQ (1, accounts.size ());
		ASSERT_EQ ("1", accounts.get<std::string> (account1.to_account ()));
	}
	{
		// using count=1 and a known unopened account2 number should get a single result
		boost::property_tree::ptree request;
		request.put ("action", "unopened");
		request.put ("count", "1");
		request.put ("account", account2.to_account ());
		auto response (wait_response (system, rpc_ctx, request));
		auto & accounts (response.get_child ("accounts"));
		ASSERT_EQ (1, accounts.size ());
		ASSERT_EQ ("10", accounts.get<std::string> (account2.to_account ()));
	}
	{
		// using threshold at 5 should get a single result
		boost::property_tree::ptree request;
		request.put ("action", "unopened");
		request.put ("threshold", 5);
		auto response (wait_response (system, rpc_ctx, request));
		auto & accounts (response.get_child ("accounts"));
		ASSERT_EQ (1, accounts.size ());
		ASSERT_EQ ("10", accounts.get<std::string> (account2.to_account ()));
	}
}

// Check that the "unopened" RPC can seek
// Request unopened for the genesis account while there in an unopened account with the max account number
TEST (rpc, unopened_seek)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::account last_account{ std::numeric_limits<nano::uint256_t>::max () };
	auto genesis (node->latest (nano::dev::genesis_key.pub));
	ASSERT_FALSE (genesis.is_zero ());
	auto send (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = last_account, .amount = 1 }).value ());
	ASSERT_NE (nullptr, send);
	auto const rpc_ctx = add_rpc (system, node);
	{
		boost::property_tree::ptree request;
		request.put ("action", "unopened");
		request.put ("count", "1");
		request.put ("account", nano::dev::genesis_key.pub.to_account ());
		auto response (wait_response (system, rpc_ctx, request));
		auto & accounts (response.get_child ("accounts"));
		ASSERT_EQ (1, accounts.size ());
		ASSERT_EQ ("1", accounts.get<std::string> (last_account.to_account ()));
	}
}

TEST (rpc, unopened_burn)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto genesis (node->latest (nano::dev::genesis_key.pub));
	ASSERT_FALSE (genesis.is_zero ());
	auto send (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = nano::dev::constants.burn_account, .amount = 1 }).value ());
	ASSERT_NE (nullptr, send);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "unopened");
	auto response (wait_response (system, rpc_ctx, request));
	auto & accounts (response.get_child ("accounts"));
	ASSERT_EQ (0, accounts.size ());
}

TEST (rpc, unopened_no_accounts)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "unopened");
	auto response (wait_response (system, rpc_ctx, request));
	auto & accounts (response.get_child ("accounts"));
	ASSERT_EQ (0, accounts.size ());
}

TEST (rpc, uptime)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "uptime");
	std::this_thread::sleep_for (std::chrono::seconds (1));
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_LE (1, response.get<int> ("seconds"));
}

TEST (rpc, wallet_history)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.enable_voting = false;
	auto node = add_ipc_enabled_node (system, node_config);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	uint64_t timestamp = nano::seconds_since_epoch ();
	auto send (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = nano::dev::genesis_key.pub, .amount = node->config.receive_minimum.number () }).value ());
	ASSERT_NE (nullptr, send);
	auto receive (system.wallet (0)->receive ({ .account = send->destination (), .send_hash = send->hash (), .amount = node->config.receive_minimum.number (), .representative = nano::dev::genesis_key.pub }).value ());
	ASSERT_NE (nullptr, receive);
	nano::keypair key;
	auto send2 (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = node->config.receive_minimum.number () }).value ());
	ASSERT_NE (nullptr, send2);
	system.deadline_set (10s);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "wallet_history");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	std::vector<std::tuple<std::string, std::string, std::string, std::string, std::string, std::string>> history_l;
	auto & history_node (response.get_child ("history"));
	for (auto i (history_node.begin ()), n (history_node.end ()); i != n; ++i)
	{
		history_l.emplace_back (i->second.get<std::string> ("type"), i->second.get<std::string> ("account"), i->second.get<std::string> ("amount"), i->second.get<std::string> ("hash"), i->second.get<std::string> ("block_account"), i->second.get<std::string> ("local_timestamp"));
	}
	ASSERT_EQ (4, history_l.size ());
	ASSERT_EQ ("send", std::get<0> (history_l[0]));
	ASSERT_EQ (key.pub.to_account (), std::get<1> (history_l[0]));
	ASSERT_EQ (node->config.receive_minimum.to_string_dec (), std::get<2> (history_l[0]));
	ASSERT_EQ (send2->hash ().to_string (), std::get<3> (history_l[0]));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), std::get<4> (history_l[0]));
	ASSERT_LE (timestamp, std::stoull (std::get<5> (history_l[0])));
	ASSERT_GT (timestamp + 5, std::stoull (std::get<5> (history_l[0])));
	ASSERT_EQ ("receive", std::get<0> (history_l[1]));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), std::get<1> (history_l[1]));
	ASSERT_EQ (node->config.receive_minimum.to_string_dec (), std::get<2> (history_l[1]));
	ASSERT_EQ (receive->hash ().to_string (), std::get<3> (history_l[1]));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), std::get<4> (history_l[1]));
	ASSERT_LE (timestamp, std::stoull (std::get<5> (history_l[1])));
	ASSERT_GT (timestamp + 5, std::stoull (std::get<5> (history_l[1])));
	ASSERT_EQ ("send", std::get<0> (history_l[2]));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), std::get<1> (history_l[2]));
	ASSERT_EQ (node->config.receive_minimum.to_string_dec (), std::get<2> (history_l[2]));
	ASSERT_EQ (send->hash ().to_string (), std::get<3> (history_l[2]));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), std::get<4> (history_l[2]));
	ASSERT_LE (timestamp, std::stoull (std::get<5> (history_l[2])));
	ASSERT_GT (timestamp + 5, std::stoull (std::get<5> (history_l[2])));
	// Genesis block
	ASSERT_EQ ("receive", std::get<0> (history_l[3]));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), std::get<1> (history_l[3]));
	ASSERT_EQ (nano::dev::constants.genesis_amount.convert_to<std::string> (), std::get<2> (history_l[3]));
	ASSERT_EQ (nano::dev::genesis->hash ().to_string (), std::get<3> (history_l[3]));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), std::get<4> (history_l[3]));
}

TEST (rpc, sign_hash)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	nano::keypair key;
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (node1->latest (nano::dev::genesis_key.pub))
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (0)
				.build ();
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request;
	request.put ("action", "sign");
	request.put ("hash", send->hash ().to_string ());
	request.put ("key", key.prv.to_string ());
	auto response (wait_response (system, rpc_ctx, request, 10s));
	std::error_code ec (nano::error_rpc::sign_hash_disabled);
	ASSERT_EQ (response.get<std::string> ("error"), ec.message ());
	rpc_ctx.node_rpc_config->enable_sign_hash = true;
	auto response2 (wait_response (system, rpc_ctx, request, 10s));
	nano::signature signature;
	std::string signature_text (response2.get<std::string> ("signature"));
	ASSERT_FALSE (signature.decode_hex (signature_text));
	ASSERT_FALSE (nano::validate_message (key.pub, send->hash (), signature));
}

TEST (rpc, sign_block)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	nano::keypair key;
	system.wallet (0)->insert_adhoc (key.prv);
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (node1->latest (nano::dev::genesis_key.pub))
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (0)
				.build ();
	auto const rpc_ctx = add_rpc (system, node1);
	boost::property_tree::ptree request;
	request.put ("action", "sign");
	std::string wallet = node1->wallets.wallet_ids ().front ().to_string ();
	request.put ("wallet", wallet);
	request.put ("account", key.pub.to_account ());
	std::string json;
	send->serialize_json (json);
	request.put ("block", json);
	auto response (wait_response (system, rpc_ctx, request, 10s));
	auto contents (response.get<std::string> ("block"));
	boost::property_tree::ptree block_l;
	std::stringstream block_stream (contents);
	boost::property_tree::read_json (block_stream, block_l);
	auto block (nano::deserialize_block_json (block_l));
	ASSERT_FALSE (nano::validate_message (key.pub, send->hash (), block->block_signature ()));
	ASSERT_NE (block->block_signature (), send->block_signature ());
	ASSERT_EQ (block->hash (), send->hash ());
}

TEST (rpc, memory_stats)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);

	// Preliminary test adding to the vote uniquer and checking json output is correct
	nano::keypair key;
	nano::block_builder builder;
	auto block = builder
				 .state ()
				 .account (0)
				 .previous (0)
				 .representative (0)
				 .balance (0)
				 .link (0)
				 .sign (key.prv, key.pub)
				 .work (0)
				 .build ();
	std::vector<nano::block_hash> hashes;
	hashes.push_back (block->hash ());
	auto vote = nano::test::make_vote (key, { hashes }, 0, 0);
	node->vote_uniquer.unique (vote);
	boost::property_tree::ptree request;
	request.put ("action", "stats");
	request.put ("type", "objects");
	{
		auto response (wait_response (system, rpc_ctx, request));

		ASSERT_EQ (response.get_child ("node").get_child ("vote_uniquer").get_child ("cache").get<std::string> ("count"), "1");
	}
}

TEST (rpc, stats_samples)
{
	nano::test::system system;
	nano::node_config config;
	config.backlog_scan->enable = false; // Keeps its batch duration samples out of the response
	auto node = add_ipc_enabled_node (system, config);
	auto const rpc_ctx = add_rpc (system, node);

	node->stats.sample (nano::stat::sample::active_election_duration, 1, { 0, 10 });
	node->stats.sample (nano::stat::sample::active_election_duration, 2, { 0, 10 });
	node->stats.sample (nano::stat::sample::active_election_duration, 3, { 0, 10 });
	node->stats.sample (nano::stat::sample::active_election_duration, 4, { 0, 10 });

	node->stats.sample (nano::stat::sample::bootstrap_tag_duration, 5, { 0, 999 });
	node->stats.sample (nano::stat::sample::bootstrap_tag_duration, 5, { 0, 999 });

	boost::property_tree::ptree request;
	request.put ("action", "stats");
	request.put ("type", "samples");

	auto response (wait_response (system, rpc_ctx, request));

	std::vector<boost::property_tree::ptree> entries;
	for (auto & entry : response.get_child ("entries"))
	{
		entries.push_back (entry.second);
	}
	ASSERT_EQ (entries.size (), 2);
	{
		auto entry = entries[0];
		ASSERT_EQ ("active_election_duration", entry.get<std::string> ("sample"));
		ASSERT_EQ ("0", entry.get<std::string> ("min"));
		ASSERT_EQ ("10", entry.get<std::string> ("max"));

		std::vector<std::string> expected_values = { "1", "2", "3", "4" };
		auto values = entry.get_child ("values") | std::views::transform ([] (auto const & v) { return v.second.template get_value<std::string> (); });

		ASSERT_TRUE (std::ranges::equal (expected_values, values));
	}
	{
		auto entry = entries[1];
		ASSERT_EQ ("bootstrap_tag_duration", entry.get<std::string> ("sample"));
		ASSERT_EQ ("0", entry.get<std::string> ("min"));
		ASSERT_EQ ("999", entry.get<std::string> ("max"));

		std::vector<std::string> expected_values = { "5", "5" };
		auto values = entry.get_child ("values") | std::views::transform ([] (auto const & v) { return v.second.template get_value<std::string> (); });

		ASSERT_TRUE (std::ranges::equal (expected_values, values));
	}
}

TEST (rpc, block_confirmed)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "block_info");
	request.put ("hash", "bad_hash1337");
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (std::error_code (nano::error_blocks::invalid_block_hash).message (), response.get<std::string> ("error"));

	request.put ("hash", "0");
	auto response1 (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (std::error_code (nano::error_blocks::not_found).message (), response1.get<std::string> ("error"));

	nano::keypair key;
	nano::block_builder builder;

	// Open an account directly in the ledger
	{
		auto transaction = node->ledger.tx_begin_write ();
		nano::block_hash latest (node->ledger.any.account_head (transaction, nano::dev::genesis_key.pub));
		auto send1 = builder
					 .send ()
					 .previous (latest)
					 .destination (key.pub)
					 .balance (300)
					 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					 .work (*system.work.generate (latest))
					 .build ();
		ASSERT_EQ (nano::block_status::progress, node->ledger.process (transaction, send1));

		auto open1 = builder
					 .open ()
					 .source (send1->hash ())
					 .representative (nano::dev::genesis_key.pub)
					 .account (key.pub)
					 .sign (key.prv, key.pub)
					 .work (*system.work.generate (key.pub))
					 .build ();
		ASSERT_EQ (nano::block_status::progress, node->ledger.process (transaction, open1));
	}

	// This should not be confirmed
	nano::block_hash latest (node->latest (nano::dev::genesis_key.pub));
	request.put ("hash", latest.to_string ());
	auto response2 (wait_response (system, rpc_ctx, request));
	ASSERT_FALSE (response2.get<bool> ("confirmed"));

	// Create and process a new send block
	auto send = builder
				.send ()
				.previous (latest)
				.destination (key.pub)
				.balance (10)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (latest))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node->ledger.process (node->ledger.tx_begin_write (), send));
	nano::test::confirm (node->ledger, send);

	// Requesting confirmation for this should now succeed
	request.put ("hash", send->hash ().to_string ());
	auto response3 (wait_response (system, rpc_ctx, request));
	ASSERT_TRUE (response3.get<bool> ("confirmed"));
}

TEST (rpc, database_txn_tracker)
{
	// First try when database tracking is disabled
	{
		nano::test::system system;
		auto node = add_ipc_enabled_node (system);
		auto const rpc_ctx = add_rpc (system, node);

		boost::property_tree::ptree request;
		request.put ("action", "database_txn_tracker");
		{
			auto response (wait_response (system, rpc_ctx, request));
			std::error_code ec (nano::error_common::tracking_not_enabled);
			ASSERT_EQ (response.get<std::string> ("error"), ec.message ());
		}
	}

	// Now try enabling it but with invalid amounts
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.txn_tracking->enable = true;
	auto node = add_ipc_enabled_node (system, node_config);
	auto const rpc_ctx = add_rpc (system, node);

	boost::property_tree::ptree request;
	auto check_not_correct_amount = [&system, &rpc_ctx, &request] () {
		auto response (wait_response (system, rpc_ctx, request));
		std::error_code ec (nano::error_common::invalid_amount);
		ASSERT_EQ (response.get<std::string> ("error"), ec.message ());
	};

	request.put ("action", "database_txn_tracker");
	request.put ("min_read_time", "not a time");
	check_not_correct_amount ();

	// Read is valid now, but write isn't
	request.put ("min_read_time", "1000");
	request.put ("min_write_time", "bad time");
	check_not_correct_amount ();

	// Now try where times are large unattainable numbers
	request.put ("min_read_time", "1000000");
	request.put ("min_write_time", "1000000");

	std::promise<void> keep_txn_alive_promise;
	std::promise<void> txn_created_promise;
	std::thread thread ([&store = node->store, &keep_txn_alive_promise, &txn_created_promise] () {
		// Use rpc_process_container as a placeholder as this thread is only instantiated by the daemon so won't be used
		nano::thread_role::set (nano::thread_role::name::rpc_process_container);

		// Create a read transaction to test
		auto read_tx = store.tx_begin_read ();
		// Sleep so that the read transaction has been alive for at least 1 seconds. A write lock is not used in this test as it can cause a deadlock with
		// other writes done in the background
		std::this_thread::sleep_for (1s);
		txn_created_promise.set_value ();
		keep_txn_alive_promise.get_future ().wait ();
	});

	txn_created_promise.get_future ().wait ();

	// Adjust minimum read time so that it can detect the read transaction being opened
	request.put ("min_read_time", "1000");
	// It can take a long time to generate stack traces
	auto response (wait_response (system, rpc_ctx, request, 60s));
	keep_txn_alive_promise.set_value ();
	std::vector<std::tuple<std::string, std::string, std::string, std::vector<std::tuple<std::string, std::string, std::string, std::string>>>> json_l;
	auto & json_node (response.get_child ("txn_tracking"));
	for (auto & stat : json_node)
	{
		auto & stack_trace = stat.second.get_child ("stacktrace");
		std::vector<std::tuple<std::string, std::string, std::string, std::string>> frames_json_l;
		for (auto & frame : stack_trace)
		{
			frames_json_l.emplace_back (frame.second.get<std::string> ("name"), frame.second.get<std::string> ("address"), frame.second.get<std::string> ("source_file"), frame.second.get<std::string> ("source_line"));
		}

		json_l.emplace_back (stat.second.get<std::string> ("thread"), stat.second.get<std::string> ("time_held_open"), stat.second.get<std::string> ("write"), std::move (frames_json_l));
	}

	ASSERT_EQ (1, json_l.size ());
	auto thread_name = nano::thread_role::get_string (nano::thread_role::name::rpc_process_container);
	// Should only have a read transaction
	ASSERT_EQ (thread_name, std::get<0> (json_l.front ()));
	ASSERT_LE (1000u, boost::lexical_cast<unsigned> (std::get<1> (json_l.front ())));
	ASSERT_EQ ("false", std::get<2> (json_l.front ()));
	// Due to results being different for different compilers/build options we cannot reliably check the contents.
	// The best we can do is just check that there are entries.
	ASSERT_TRUE (!std::get<3> (json_l.front ()).empty ());
	thread.join ();
}

TEST (rpc, database_stats)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);

	boost::property_tree::ptree request;
	request.put ("action", "stats");
	request.put ("type", "database");
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_TRUE (!response.empty ());
	}
}

TEST (rpc, active_difficulty)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	ASSERT_EQ (node->default_difficulty (nano::work_version::work_1), node->network_params.work.epoch_2);
	boost::property_tree::ptree request;
	request.put ("action", "active_difficulty");
	auto expected_multiplier{ 1.0 };
	{
		auto response (wait_response (system, rpc_ctx, request));
		auto network_minimum_text (response.get<std::string> ("network_minimum"));
		uint64_t network_minimum;
		ASSERT_FALSE (nano::from_string_hex (network_minimum_text, network_minimum));
		ASSERT_EQ (node->default_difficulty (nano::work_version::work_1), network_minimum);
		auto network_receive_minimum_text (response.get<std::string> ("network_receive_minimum"));
		uint64_t network_receive_minimum;
		ASSERT_FALSE (nano::from_string_hex (network_receive_minimum_text, network_receive_minimum));
		ASSERT_EQ (node->default_receive_difficulty (nano::work_version::work_1), network_receive_minimum);
		auto multiplier (response.get<double> ("multiplier"));
		ASSERT_NEAR (expected_multiplier, multiplier, 1e-6);
		auto network_current_text (response.get<std::string> ("network_current"));
		uint64_t network_current;
		ASSERT_FALSE (nano::from_string_hex (network_current_text, network_current));
		ASSERT_EQ (nano::difficulty::from_multiplier (expected_multiplier, node->default_difficulty (nano::work_version::work_1)), network_current);
		auto network_receive_current_text (response.get<std::string> ("network_receive_current"));
		uint64_t network_receive_current;
		ASSERT_FALSE (nano::from_string_hex (network_receive_current_text, network_receive_current));
		auto network_receive_current_multiplier (nano::difficulty::to_multiplier (network_receive_current, network_receive_minimum));
		auto network_receive_current_normalized_multiplier (nano::dev::network_params.work.normalized_multiplier (network_receive_current_multiplier, network_receive_minimum));
		ASSERT_NEAR (network_receive_current_normalized_multiplier, multiplier, 1e-6);
		ASSERT_EQ (response.not_found (), response.find ("difficulty_trend"));
	}
	// Test include_trend optional
	request.put ("include_trend", true);
	{
		auto response (wait_response (system, rpc_ctx, request));
		auto trend_opt (response.get_child_optional ("difficulty_trend"));
		ASSERT_TRUE (trend_opt.has_value ());
		auto & trend (trend_opt.value ());
		ASSERT_EQ (1, trend.size ());
	}
}

// This is mainly to check for threading issues with TSAN
TEST (rpc, simultaneous_calls)
{
	// This tests simultaneous calls to the same node in different threads
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node, { .num_ipc_connections = 8 });

	boost::property_tree::ptree request;
	request.put ("action", "account_block_count");
	request.put ("account", nano::dev::genesis_key.pub.to_account ());

	constexpr auto num = 100;
	std::array<std::shared_ptr<test_response>, num> test_responses;
	for (int i = 0; i < num; ++i)
	{
		test_responses[i] = test_response::prepare (request, *system.io_ctx);
	}

	std::promise<void> promise;
	std::atomic<int> count{ num };
	nano::test::join_guard threads;
	for (int i = 0; i < num; ++i)
	{
		threads.spawn ([&test_responses, &promise, &count, i, port = rpc_ctx.host->listening_port ()] () {
			test_responses[i]->run (port);
			if (--count == 0)
			{
				promise.set_value ();
			}
		});
	}

	auto future = promise.get_future ();
	ASSERT_TIMELY (5s, future.wait_for (0s) == std::future_status::ready);
	ASSERT_TIMELY (60s, std::all_of (test_responses.begin (), test_responses.end (), [] (auto const & test_response) { return test_response->status != 0; }));

	for (int i = 0; i < num; ++i)
	{
		ASSERT_EQ (200, test_responses[i]->status);
		std::string block_count_text (test_responses[i]->json.get<std::string> ("block_count"));
		ASSERT_EQ ("1", block_count_text);
	}
}

// This tests that the inprocess RPC (i.e without using IPC) works correctly
TEST (rpc, in_process)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "account_balance");
	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	auto response (wait_response (system, rpc_ctx, request));
	std::string balance_text (response.get<std::string> ("balance"));
	ASSERT_EQ ("340282366920938463463374607431768211455", balance_text);
	std::string pending_text (response.get<std::string> ("pending"));
	ASSERT_EQ ("0", pending_text);
}

TEST (rpc, deprecated_account_format)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "account_info");
	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	auto response (wait_response (system, rpc_ctx, request));
	auto deprecated_account_format (response.get_optional<std::string> ("deprecated_account_format"));
	ASSERT_FALSE (deprecated_account_format.has_value ());
	std::string account_text (nano::dev::genesis_key.pub.to_account ());
	account_text[4] = '-';
	request.put ("account", account_text);
	auto response2 (wait_response (system, rpc_ctx, request));
	std::string frontier (response2.get<std::string> ("frontier"));
	ASSERT_EQ (nano::dev::genesis->hash ().to_string (), frontier);
	auto deprecated_account_format2 (response2.get_optional<std::string> ("deprecated_account_format"));
	ASSERT_TRUE (deprecated_account_format2.has_value ());
}

/*
 * A count that does not parse rejects the request instead of starting the upgrade.
 * The response cannot distinguish the two, an error discards the response body either way, so the ledger is the only observable
 */
TEST (rpc, epoch_upgrade_invalid_count)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	nano::keypair epoch_signer (nano::dev::genesis_key);
	auto block_count = node->ledger.block_count ();

	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "epoch_upgrade");
	request.put ("epoch", 1);
	request.put ("key", epoch_signer.prv.to_string ());
	request.put ("count", "12abc");
	auto response = wait_response (system, rpc_ctx, request);

	auto error = response.get_optional<std::string> ("error");
	ASSERT_TRUE (error);
	ASSERT_EQ (std::error_code (nano::error_common::invalid_count).message (), error.value ());
	// No epoch block may appear, a started upgrade would produce one for the genesis account
	ASSERT_NEVER (1s, node->ledger.block_count () != block_count);
}

TEST (rpc, epoch_upgrade)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	nano::keypair key1, key2, key3;
	nano::keypair epoch_signer (nano::dev::genesis_key);
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build (); // to opened account
	ASSERT_EQ (nano::block_status::progress, node->process (send1));
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 2)
				 .link (key2.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send1->hash ()))
				 .build (); // to unopened account (pending)
	ASSERT_EQ (nano::block_status::progress, node->process (send2));
	auto send3 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send2->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 3)
				 .link (0)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send2->hash ()))
				 .build (); // to burn (0)
	ASSERT_EQ (nano::block_status::progress, node->process (send3));
	nano::account max_account (std::numeric_limits<nano::uint256_t>::max ());
	auto send4 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send3->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 4)
				 .link (max_account)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send3->hash ()))
				 .build (); // to max account
	ASSERT_EQ (nano::block_status::progress, node->process (send4));
	auto open = builder
				.state ()
				.account (key1.pub)
				.previous (0)
				.representative (key1.pub)
				.balance (1)
				.link (send1->hash ())
				.sign (key1.prv, key1.pub)
				.work (*system.work.generate (key1.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node->process (open));
	// Check accounts epochs
	{
		auto transaction (node->ledger.tx_begin_read ());
		ASSERT_EQ (2, node->store.account.count (transaction));
		for (auto i (node->store.account.begin (transaction)); i != node->store.account.end (transaction); ++i)
		{
			nano::account_info info (i->second);
			ASSERT_EQ (info.epoch (), nano::epoch::epoch_0);
		}
	}
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "epoch_upgrade");
	request.put ("epoch", 1);
	request.put ("key", epoch_signer.prv.to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ ("1", response.get<std::string> ("started"));
	ASSERT_TIMELY_EQ (10s, 4, node->store.account.count (node->store.tx_begin_read ()));
	// Check upgrade
	{
		auto transaction (node->ledger.tx_begin_read ());
		ASSERT_EQ (4, node->store.account.count (transaction));
		for (auto i (node->store.account.begin (transaction)); i != node->store.account.end (transaction); ++i)
		{
			nano::account_info info (i->second);
			ASSERT_EQ (info.epoch (), nano::epoch::epoch_1);
		}
		ASSERT_TRUE (node->store.account.exists (transaction, key1.pub));
		ASSERT_TRUE (node->store.account.exists (transaction, key2.pub));
		ASSERT_TRUE (node->store.account.exists (transaction, std::numeric_limits<nano::uint256_t>::max ()));
		ASSERT_FALSE (node->store.account.exists (transaction, 0));
	}

	// Epoch 2 upgrade
	auto genesis_latest (node->latest (nano::dev::genesis_key.pub));
	auto send5 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (genesis_latest)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 5)
				 .link (0)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (genesis_latest))
				 .build (); // to burn (0)
	ASSERT_EQ (nano::block_status::progress, node->process (send5));
	auto send6 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send5->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 6)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send5->hash ()))
				 .build (); // to key1 (again)
	ASSERT_EQ (nano::block_status::progress, node->process (send6));
	auto key1_latest (node->latest (key1.pub));
	auto send7 = builder
				 .state ()
				 .account (key1.pub)
				 .previous (key1_latest)
				 .representative (key1.pub)
				 .balance (0)
				 .link (key3.pub)
				 .sign (key1.prv, key1.pub)
				 .work (*system.work.generate (key1_latest))
				 .build (); // to key3
	ASSERT_EQ (nano::block_status::progress, node->process (send7));
	{
		// Check pending entry
		auto transaction = node->ledger.tx_begin_read ();
		auto info = node->ledger.any.pending_get (transaction, nano::pending_key (key3.pub, send7->hash ()));
		ASSERT_TRUE (info);
		ASSERT_EQ (nano::epoch::epoch_1, info->epoch);
	}

	request.put ("epoch", 2);
	auto response2 (wait_response (system, rpc_ctx, request));
	ASSERT_EQ ("1", response2.get<std::string> ("started"));
	ASSERT_TIMELY_EQ (10s, 5, node->store.account.count (node->store.tx_begin_read ()));
	// Check upgrade
	{
		auto transaction (node->ledger.tx_begin_read ());
		ASSERT_EQ (5, node->store.account.count (transaction));
		for (auto i (node->store.account.begin (transaction)); i != node->store.account.end (transaction); ++i)
		{
			nano::account_info info (i->second);
			ASSERT_EQ (info.epoch (), nano::epoch::epoch_2);
		}
		ASSERT_TRUE (node->store.account.exists (transaction, key1.pub));
		ASSERT_TRUE (node->store.account.exists (transaction, key2.pub));
		ASSERT_TRUE (node->store.account.exists (transaction, key3.pub));
		ASSERT_TRUE (node->store.account.exists (transaction, std::numeric_limits<nano::uint256_t>::max ()));
		ASSERT_FALSE (node->store.account.exists (transaction, 0));
	}
}

TEST (rpc, epoch_upgrade_multithreaded)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.work_threads = 4;
	auto node = add_ipc_enabled_node (system, node_config);
	nano::keypair key1, key2, key3;
	nano::keypair epoch_signer (nano::dev::genesis_key);
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build (); // to opened account
	ASSERT_EQ (nano::block_status::progress, node->process (send1));
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 2)
				 .link (key2.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send1->hash ()))
				 .build (); // to unopened account (pending)
	ASSERT_EQ (nano::block_status::progress, node->process (send2));
	auto send3 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send2->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 3)
				 .link (0)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send2->hash ()))
				 .build (); // to burn (0)
	ASSERT_EQ (nano::block_status::progress, node->process (send3));
	nano::account max_account (std::numeric_limits<nano::uint256_t>::max ());
	auto send4 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send3->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 4)
				 .link (max_account)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send3->hash ()))
				 .build (); // to max account
	ASSERT_EQ (nano::block_status::progress, node->process (send4));
	auto open = builder
				.state ()
				.account (key1.pub)
				.previous (0)
				.representative (key1.pub)
				.balance (1)
				.link (send1->hash ())
				.sign (key1.prv, key1.pub)
				.work (*system.work.generate (key1.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node->process (open));
	// Check accounts epochs
	{
		auto transaction (node->ledger.tx_begin_read ());
		ASSERT_EQ (2, node->store.account.count (transaction));
		for (auto i (node->store.account.begin (transaction)); i != node->store.account.end (transaction); ++i)
		{
			nano::account_info info (i->second);
			ASSERT_EQ (info.epoch (), nano::epoch::epoch_0);
		}
	}
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "epoch_upgrade");
	request.put ("threads", 2);
	request.put ("epoch", 1);
	request.put ("key", epoch_signer.prv.to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ ("1", response.get<std::string> ("started"));
	ASSERT_TIMELY_EQ (5s, 4, node->store.account.count (node->store.tx_begin_read ()));
	// Check upgrade
	{
		auto transaction (node->ledger.tx_begin_read ());
		ASSERT_EQ (4, node->store.account.count (transaction));
		for (auto i (node->store.account.begin (transaction)); i != node->store.account.end (transaction); ++i)
		{
			nano::account_info info (i->second);
			ASSERT_EQ (info.epoch (), nano::epoch::epoch_1);
		}
		ASSERT_TRUE (node->store.account.exists (transaction, key1.pub));
		ASSERT_TRUE (node->store.account.exists (transaction, key2.pub));
		ASSERT_TRUE (node->store.account.exists (transaction, std::numeric_limits<nano::uint256_t>::max ()));
		ASSERT_FALSE (node->store.account.exists (transaction, 0));
	}

	// Epoch 2 upgrade
	auto genesis_latest (node->latest (nano::dev::genesis_key.pub));
	auto send5 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (genesis_latest)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 5)
				 .link (0)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (genesis_latest))
				 .build (); // to burn (0)
	ASSERT_EQ (nano::block_status::progress, node->process (send5));
	auto send6 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send5->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 6)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send5->hash ()))
				 .build (); // to key1 (again)
	ASSERT_EQ (nano::block_status::progress, node->process (send6));
	auto key1_latest (node->latest (key1.pub));
	auto send7 = builder
				 .state ()
				 .account (key1.pub)
				 .previous (key1_latest)
				 .representative (key1.pub)
				 .balance (0)
				 .link (key3.pub)
				 .sign (key1.prv, key1.pub)
				 .work (*system.work.generate (key1_latest))
				 .build (); // to key3
	ASSERT_EQ (nano::block_status::progress, node->process (send7));
	{
		// Check pending entry
		auto transaction = node->ledger.tx_begin_read ();
		auto info = node->ledger.any.pending_get (transaction, nano::pending_key (key3.pub, send7->hash ()));
		ASSERT_TRUE (info);
		ASSERT_EQ (nano::epoch::epoch_1, info->epoch);
	}

	request.put ("epoch", 2);
	auto response2 (wait_response (system, rpc_ctx, request));
	ASSERT_EQ ("1", response2.get<std::string> ("started"));
	ASSERT_TIMELY_EQ (5s, 5, node->store.account.count (node->store.tx_begin_read ()));
	// Check upgrade
	{
		auto transaction (node->ledger.tx_begin_read ());
		ASSERT_EQ (5, node->store.account.count (transaction));
		for (auto i (node->store.account.begin (transaction)); i != node->store.account.end (transaction); ++i)
		{
			nano::account_info info (i->second);
			ASSERT_EQ (info.epoch (), nano::epoch::epoch_2);
		}
		ASSERT_TRUE (node->store.account.exists (transaction, key1.pub));
		ASSERT_TRUE (node->store.account.exists (transaction, key2.pub));
		ASSERT_TRUE (node->store.account.exists (transaction, key3.pub));
		ASSERT_TRUE (node->store.account.exists (transaction, std::numeric_limits<nano::uint256_t>::max ()));
		ASSERT_FALSE (node->store.account.exists (transaction, 0));
	}
}

TEST (rpc, receive)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto wallet = system.wallet (0);
	std::string wallet_text = node->wallets.wallet_ids ().front ().to_string ();
	wallet->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key1;
	wallet->insert_adhoc (key1.prv);
	auto send1 (wallet->send ({ .source = nano::dev::genesis_key.pub, .destination = key1.pub, .amount = node->config.receive_minimum.number (), .work = *node->work_generate_blocking (nano::dev::genesis->hash ()) }).value ());
	ASSERT_TIMELY (5s, node->balance (nano::dev::genesis_key.pub) != nano::dev::constants.genesis_amount);
	ASSERT_TIMELY (10s, !node->store.account.exists (node->store.tx_begin_read (), key1.pub));
	// Send below minimum receive amount
	auto send2 (wallet->send ({ .source = nano::dev::genesis_key.pub, .destination = key1.pub, .amount = node->config.receive_minimum.number () - 1, .work = *node->work_generate_blocking (send1->hash ()) }).value ());
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "receive");
	request.put ("wallet", wallet_text);
	request.put ("account", key1.pub.to_account ());
	request.put ("block", send2->hash ().to_string ());
	{
		auto response (wait_response (system, rpc_ctx, request));
		auto receive_text (response.get<std::string> ("block"));
		auto info = node->ledger.any.account_get (node->ledger.tx_begin_read (), key1.pub);
		ASSERT_TRUE (info);
		ASSERT_EQ (info->head, nano::block_hash{ receive_text });
	}
	// Trying to receive the same block should fail with unreceivable
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (std::error_code (nano::error_process::unreceivable).message (), response.get<std::string> ("error"));
	}
	// Trying to receive a non-existing block should fail
	request.put ("block", nano::block_hash (send2->hash ().number () + 1).to_string ());
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (std::error_code (nano::error_blocks::not_found).message (), response.get<std::string> ("error"));
	}
}

TEST (rpc, receive_unopened)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto wallet = system.wallet (0);
	std::string wallet_text = node->wallets.wallet_ids ().front ().to_string ();
	wallet->insert_adhoc (nano::dev::genesis_key.prv);
	// Test receiving for unopened account
	nano::keypair key1;
	auto send1 (wallet->send ({ .source = nano::dev::genesis_key.pub, .destination = key1.pub, .amount = node->config.receive_minimum.number () - 1, .work = *node->work_generate_blocking (nano::dev::genesis->hash ()) }).value ());
	ASSERT_TIMELY (5s, !node->balance (nano::dev::genesis_key.pub) != nano::dev::constants.genesis_amount);
	ASSERT_FALSE (node->store.account.exists (node->ledger.tx_begin_read (), key1.pub));
	ASSERT_TRUE (node->ledger.any.block_exists (node->ledger.tx_begin_read (), send1->hash ()));
	wallet->insert_adhoc (key1.prv); // should not auto receive, amount sent was lower than minimum
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "receive");
	request.put ("wallet", wallet_text);
	request.put ("account", key1.pub.to_account ());
	request.put ("block", send1->hash ().to_string ());
	{
		auto response (wait_response (system, rpc_ctx, request));
		auto receive_text (response.get<std::string> ("block"));
		auto info = node->ledger.any.account_get (node->ledger.tx_begin_read (), key1.pub);
		ASSERT_TRUE (info);
		ASSERT_EQ (info->head, info->open_block);
		ASSERT_EQ (info->head.to_string (), receive_text);
		ASSERT_EQ (info->representative, nano::dev::genesis_key.pub);
	}

	// Test receiving for an unopened with a different wallet representative
	nano::keypair key2;
	auto prev_amount (node->balance (nano::dev::genesis_key.pub));
	auto send2 (wallet->send ({ .source = nano::dev::genesis_key.pub, .destination = key2.pub, .amount = node->config.receive_minimum.number () - 1, .work = *node->work_generate_blocking (send1->hash ()) }).value ());
	ASSERT_TIMELY (5s, !node->balance (nano::dev::genesis_key.pub) != prev_amount);
	ASSERT_FALSE (node->store.account.exists (node->ledger.tx_begin_read (), key2.pub));
	ASSERT_TRUE (node->ledger.any.block_exists (node->ledger.tx_begin_read (), send2->hash ()));
	nano::public_key rep;
	ASSERT_TRUE (wallet->set_representative (rep));
	wallet->insert_adhoc (key2.prv); // should not auto receive, amount sent was lower than minimum
	request.put ("account", key2.pub.to_account ());
	request.put ("block", send2->hash ().to_string ());
	{
		auto response (wait_response (system, rpc_ctx, request));
		auto receive_text (response.get<std::string> ("block"));
		auto info = node->ledger.any.account_get (node->ledger.tx_begin_read (), key2.pub);
		ASSERT_TRUE (info);
		ASSERT_EQ (info->head, info->open_block);
		ASSERT_EQ (info->head.to_string (), receive_text);
		ASSERT_EQ (info->representative, rep);
	}
}

TEST (rpc, receive_work_disabled)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	auto & worker_node = *system.add_node (config);
	config.peering_port = system.get_available_port ();
	config.work_threads = 0;
	auto node = add_ipc_enabled_node (system, config);
	auto wallet = system.wallet (1);
	std::string wallet_text = node->wallets.wallet_ids ().front ().to_string ();
	wallet->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key1;
	ASSERT_TRUE (worker_node.work_generation_enabled ());
	auto send1 (wallet->send ({ .source = nano::dev::genesis_key.pub, .destination = key1.pub, .amount = node->config.receive_minimum.number () - 1, .work = *worker_node.work_generate_blocking (nano::dev::genesis->hash ()) }, nano::wallet::next_work::on_demand).value ());
	ASSERT_NE (send1, nullptr);
	ASSERT_TIMELY (5s, node->balance (nano::dev::genesis_key.pub) != nano::dev::constants.genesis_amount);
	ASSERT_FALSE (node->store.account.exists (node->ledger.tx_begin_read (), key1.pub));
	ASSERT_TRUE (node->ledger.any.block_exists (node->ledger.tx_begin_read (), send1->hash ()));
	wallet->insert_adhoc (key1.prv);
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "receive");
	request.put ("wallet", wallet_text);
	request.put ("account", key1.pub.to_account ());
	request.put ("block", send1->hash ().to_string ());
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (std::error_code (nano::error_common::disabled_work_generation).message (), response.get<std::string> ("error"));
	}
}

TEST (rpc, receive_pruned)
{
	nano::test::system system;
	auto & node1 = *system.add_node ();
	nano::node_config node_config = system.default_config ();
	node_config.enable_voting = false; // Remove after allowing pruned voting
	nano::node_flags node_flags;
	node_flags.enable_pruning = true;
	node_flags.disable_topo_index = true; // Topo index is incompatible with pruning
	auto node2 = add_ipc_enabled_node (system, node_config, node_flags);
	auto wallet1 = system.wallet (0);
	auto wallet2 = system.wallet (1);
	std::string wallet_text = node2->wallets.wallet_ids ().front ().to_string ();
	wallet1->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key1;
	wallet2->insert_adhoc (key1.prv);
	auto send1 (wallet1->send ({ .source = nano::dev::genesis_key.pub, .destination = key1.pub, .amount = node2->config.receive_minimum.number (), .work = *node2->work_generate_blocking (nano::dev::genesis->hash ()) }).value ());
	ASSERT_TIMELY (5s, node2->balance (nano::dev::genesis_key.pub) != nano::dev::constants.genesis_amount);
	ASSERT_TIMELY (10s, node2->store.account.exists (node2->store.tx_begin_read (), key1.pub));
	// Send below minimum receive amount
	auto send2 (wallet1->send ({ .source = nano::dev::genesis_key.pub, .destination = key1.pub, .amount = node2->config.receive_minimum.number () - 1, .work = *node2->work_generate_blocking (send1->hash ()) }).value ());
	// Extra send frontier
	auto send3 (wallet1->send ({ .source = nano::dev::genesis_key.pub, .destination = key1.pub, .amount = node2->config.receive_minimum.number (), .work = *node2->work_generate_blocking (send1->hash ()) }).value ());
	// Pruning
	ASSERT_TIMELY (5s, node2->block_confirmed (send3->hash ()));
	{
		auto transaction = node2->ledger.tx_begin_write ();
		ASSERT_EQ (2, node2->ledger.pruning_action (transaction, send2->hash (), 1));
	}
	ASSERT_EQ (2, node2->ledger.pruned_count ());
	ASSERT_TRUE (node2->block_or_pruned_exists (send1->hash ()));
	ASSERT_FALSE (node2->ledger.any.block_exists (node2->ledger.tx_begin_read (), send1->hash ()));
	ASSERT_TRUE (node2->block_or_pruned_exists (send2->hash ()));
	ASSERT_FALSE (node2->ledger.any.block_exists (node2->ledger.tx_begin_read (), send2->hash ()));
	ASSERT_TRUE (node2->block_or_pruned_exists (send3->hash ()));

	auto const rpc_ctx = add_rpc (system, node2);
	boost::property_tree::ptree request;
	request.put ("action", "receive");
	request.put ("wallet", wallet_text);
	request.put ("account", key1.pub.to_account ());
	request.put ("block", send2->hash ().to_string ());
	{
		auto response (wait_response (system, rpc_ctx, request));
		auto receive_text (response.get<std::string> ("block"));
		auto info = node2->ledger.any.account_get (node2->ledger.tx_begin_read (), key1.pub);
		ASSERT_TRUE (info);
		ASSERT_EQ (info->head, nano::block_hash{ receive_text });
	}
	// Trying to receive the same block should fail with unreceivable
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (std::error_code (nano::error_process::unreceivable).message (), response.get<std::string> ("error"));
	}
	// Trying to receive a non-existing block should fail
	request.put ("block", nano::block_hash (send2->hash ().number () + 1).to_string ());
	{
		auto response (wait_response (system, rpc_ctx, request));
		ASSERT_EQ (std::error_code (nano::error_blocks::not_found).message (), response.get<std::string> ("error"));
	}
}

TEST (rpc, telemetry_single)
{
	nano::test::system system (1);
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);

	// Wait until peers are stored as they are done in the background
	auto peers_stored = false;
	ASSERT_TIMELY (10s, node1->store.peer.count (node1->store.tx_begin_read ()) != 0);

	// Missing port
	boost::property_tree::ptree request;
	auto node = system.nodes.front ();
	request.put ("action", "telemetry");
	request.put ("address", "not_a_valid_address");

	{
		auto response (wait_response (system, rpc_ctx, request, 10s));
		ASSERT_EQ (std::error_code (nano::error_rpc::requires_port_and_address).message (), response.get<std::string> ("error"));
	}

	// Missing address
	request.erase ("address");
	request.put ("port", 65);

	{
		auto response (wait_response (system, rpc_ctx, request, 10s));
		ASSERT_EQ (std::error_code (nano::error_rpc::requires_port_and_address).message (), response.get<std::string> ("error"));
	}

	// Try with invalid address
	request.put ("address", "not_a_valid_address");
	request.put ("port", 65);

	{
		auto response (wait_response (system, rpc_ctx, request, 10s));
		ASSERT_EQ (std::error_code (nano::error_common::invalid_ip_address).message (), response.get<std::string> ("error"));
	}

	// Then invalid port
	request.put ("address", (boost::format ("%1%") % node->network.endpoint ().address ()).str ());
	request.put ("port", "invalid port");
	{
		auto response (wait_response (system, rpc_ctx, request, 10s));
		ASSERT_EQ (std::error_code (nano::error_common::invalid_port).message (), response.get<std::string> ("error"));
	}

	// Use correctly formed address and port
	request.put ("port", node->network.endpoint ().port ());
	{
		auto response (wait_response (system, rpc_ctx, request, 10s));

		nano::jsonconfig config (response);
		nano::messages::telemetry_data telemetry_data;
		auto const should_ignore_identification_metrics = false;
		ASSERT_FALSE (telemetry_data.deserialize_json (config, should_ignore_identification_metrics));
		ASSERT_TRUE (nano::test::compare_telemetry (telemetry_data, *node));
	}
}

TEST (rpc, telemetry_all)
{
	nano::test::system system (1);
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);

	// Wait until peers are stored as they are done in the background
	ASSERT_TIMELY (10s, node1->store.peer.count (node1->store.tx_begin_read ()) != 0);

	// First need to set up the cached data
	auto node = system.nodes.front ();

	auto channel = node1->network.find_node_id (node->get_node_id ());
	ASSERT_TRUE (channel);
	ASSERT_TIMELY (10s, node1->telemetry.get_telemetry (channel->get_remote_endpoint ()));

	boost::property_tree::ptree request;
	request.put ("action", "telemetry");
	{
		auto response (wait_response (system, rpc_ctx, request, 10s));
		nano::jsonconfig config (response);
		nano::messages::telemetry_data telemetry_data;
		auto const should_ignore_identification_metrics = true;
		ASSERT_FALSE (telemetry_data.deserialize_json (config, should_ignore_identification_metrics));
		ASSERT_TRUE (nano::test::compare_telemetry_data (telemetry_data, node->local_telemetry ()));
	}

	request.put ("raw", "true");
	auto response (wait_response (system, rpc_ctx, request, 10s));

	// This may fail if the response has taken longer than the cache cutoff time.
	auto & all_metrics = response.get_child ("metrics");
	auto & metrics = all_metrics.front ().second;
	ASSERT_EQ (1, all_metrics.size ());

	nano::jsonconfig config (metrics);
	nano::messages::telemetry_data data;
	auto const should_ignore_identification_metrics = false;
	ASSERT_FALSE (data.deserialize_json (config, should_ignore_identification_metrics));
	ASSERT_TRUE (nano::test::compare_telemetry (data, *node));

	ASSERT_EQ (node->network.endpoint ().address ().to_string (), metrics.get<std::string> ("address"));
	ASSERT_EQ (node->network.endpoint ().port (), metrics.get<uint16_t> ("port"));
	ASSERT_TRUE (node1->network.find_node_id (data.node_id));
}

// Also tests all forms of ipv4/ipv6
TEST (rpc, telemetry_self)
{
	nano::test::system system{ 1 };
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);

	auto outer_node = system.nodes[0];
	nano::test::establish_tcp (system, *node1, outer_node->network.endpoint ());

	boost::property_tree::ptree request;
	request.put ("action", "telemetry");
	request.put ("address", "::1");
	request.put ("port", node1->network.endpoint ().port ());
	auto const should_ignore_identification_metrics = false;
	{
		auto response (wait_response (system, rpc_ctx, request, 10s));
		nano::messages::telemetry_data data;
		nano::jsonconfig config (response);
		ASSERT_FALSE (data.deserialize_json (config, should_ignore_identification_metrics));
		ASSERT_TRUE (nano::test::compare_telemetry (data, *node1));
	}

	request.put ("address", "[::1]");
	{
		auto response (wait_response (system, rpc_ctx, request, 10s));
		nano::messages::telemetry_data data;
		nano::jsonconfig config (response);
		ASSERT_FALSE (data.deserialize_json (config, should_ignore_identification_metrics));
		ASSERT_TRUE (nano::test::compare_telemetry (data, *node1));
	}

	request.put ("address", "127.0.0.1");
	{
		auto response (wait_response (system, rpc_ctx, request, 10s));
		nano::messages::telemetry_data data;
		nano::jsonconfig config (response);
		ASSERT_FALSE (data.deserialize_json (config, should_ignore_identification_metrics));
		ASSERT_TRUE (nano::test::compare_telemetry (data, *node1));
	}

	// Incorrect port should fail
	request.put ("port", "0");
	{
		auto response (wait_response (system, rpc_ctx, request, 10s));
		ASSERT_EQ (std::error_code (nano::error_rpc::peer_not_found).message (), response.get<std::string> ("error"));
	}
}

// Verify that telemetry JSON response contains string representations of enum fields
TEST (rpc, telemetry_json_serialization)
{
	nano::test::system system{ 1 };
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);

	auto outer_node = system.nodes[0];
	nano::test::establish_tcp (system, *node1, outer_node->network.endpoint ());

	boost::property_tree::ptree request;
	request.put ("action", "telemetry");
	request.put ("address", "::1");
	request.put ("port", node1->network.endpoint ().port ());

	auto response (wait_response (system, rpc_ctx, request, 10s));

	// Verify enum fields are serialized as human-readable strings, not raw integers
	auto maker_str = response.get<std::string> ("maker");
	ASSERT_TRUE (maker_str == "nf_node");

	auto database_backend_str = response.get<std::string> ("database_backend");
	ASSERT_TRUE (database_backend_str == "lmdb" || database_backend_str == "rocksdb");

	auto bootstrap_status_str = response.get<std::string> ("bootstrap_status");
	ASSERT_TRUE (bootstrap_status_str == "syncing" || bootstrap_status_str == "synced");
}

TEST (rpc, confirmation_active)
{
	nano::test::system system;
	nano::node_config node_config;
	node_config.ipc_config->transport_tcp.enabled = true;
	node_config.ipc_config->transport_tcp.port = system.get_available_port ();
	nano::node_flags node_flags;
	node_flags.disable_request_loop = true;
	auto node1 (system.add_node (node_config, node_flags));
	auto const rpc_ctx = add_rpc (system, node1);

	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (nano::public_key ())
				 .balance (nano::dev::constants.genesis_amount - 100)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder
				 .send ()
				 .previous (send1->hash ())
				 .destination (nano::public_key ())
				 .balance (nano::dev::constants.genesis_amount - 200)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send1->hash ()))
				 .build ();
	nano::test::process (*node1, { send1, send2 });
	ASSERT_TRUE (nano::test::start_elections (system, *node1, { send1, send2 }));
	ASSERT_EQ (2, node1->active.size ());
	auto election (node1->active.election (send1->qualified_root ()));
	ASSERT_NE (nullptr, election);
	election->force_confirm ();
	ASSERT_TIMELY (5s, election->confirmed ());

	boost::property_tree::ptree request;
	request.put ("action", "confirmation_active");
	{
		auto response (wait_response (system, rpc_ctx, request));
		auto & confirmations (response.get_child ("confirmations"));
		ASSERT_EQ (1, confirmations.size ());
		ASSERT_EQ (send2->qualified_root ().to_string (), confirmations.front ().second.get<std::string> (""));
		ASSERT_EQ (1, response.get<unsigned> ("unconfirmed"));
		ASSERT_EQ (1, response.get<unsigned> ("confirmed"));
	}
}

/*
 * confirmation_info reports an active election's voters and weights: the winner's tally and final tally, and for every competing block its own tally, final tally and backing representatives.
 * Five reps vote for one block, two of them with final votes and one with zero weight, so the final weights differ from the totals and a zero-weight voter still shows up.
 * A sixth rep votes for a fork the election never received, which is listed as unheld, with its weights and voter but without contents.
 */
TEST (rpc, confirmation_info)
{
	nano::test::system system;
	nano::node_config node_config;
	node_config.backlog_scan->enable = false; // Disable backlog scan to avoid unwanted elections
	auto node = add_ipc_enabled_node (system, node_config);
	auto const rpc_ctx = add_rpc (system, node);

	// Reps whose weights sum to distinct totals for normal and final votes
	auto rep1 = nano::test::setup_rep (system, *node, 100 * nano::Knano_ratio);
	auto rep2 = nano::test::setup_rep (system, *node, 1000 * nano::Knano_ratio);
	auto rep3 = nano::test::setup_rep (system, *node, 2000 * nano::Knano_ratio);
	auto rep4 = nano::keypair{}; // Representative with zero weight
	auto rep5 = nano::test::setup_rep (system, *node, 1500 * nano::Knano_ratio); // Additional final representative
	auto rep6 = nano::test::setup_rep (system, *node, 500 * nano::Knano_ratio); // Votes for a fork the election does not hold

	// Start an election for a fresh send
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (node->latest (nano::dev::genesis_key.pub))
				.link (nano::public_key{})
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 10000 * nano::Knano_ratio)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (node->latest (nano::dev::genesis_key.pub)))
				.build ();
	node->process_active (send);

	ASSERT_TIMELY (5s, !node->active.empty ());

	auto election = node->active.election (send->qualified_root ());
	ASSERT_NE (nullptr, election);

	// Every rep votes for the send, rep3 and rep5 with final votes
	auto vote1 = nano::test::make_vote (rep1, { send });
	auto vote2 = nano::test::make_vote (rep2, { send });
	auto vote3 = nano::test::make_final_vote (rep3, { send });
	auto vote4 = nano::test::make_vote (rep4, { send }); // Add vote from zero-weight representative
	auto vote5 = nano::test::make_final_vote (rep5, { send }); // Add another final vote

	node->vote_processor.vote_blocking (vote1, nano::test::fake_channel (*node));
	node->vote_processor.vote_blocking (vote2, nano::test::fake_channel (*node));
	node->vote_processor.vote_blocking (vote3, nano::test::fake_channel (*node));
	node->vote_processor.vote_blocking (vote4, nano::test::fake_channel (*node));
	node->vote_processor.vote_blocking (vote5, nano::test::fake_channel (*node));

	// rep6 casts a final vote for a fork of the send that the election never receives
	auto fork = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (send->previous ())
				.link (nano::public_key{})
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 20000 * nano::Knano_ratio)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (0)
				.build ();
	node->online_reps.observe (rep6.pub); // The vote router marks a voter online before its vote reaches an election, voting on the election directly skips it
	ASSERT_EQ (nano::vote_code::vote, election->vote (rep6.pub, nano::vote::timestamp_final, fork->hash (), nano::vote_source::live));

	// Ask for the election with representatives and blocks as JSON
	boost::property_tree::ptree request;
	request.put ("action", "confirmation_info");
	request.put ("root", send->qualified_root ().to_string ());
	request.put ("representatives", "true");
	request.put ("json_block", "true");
	{
		auto response (wait_response (system, rpc_ctx, request));

		// The winner is backed by five of the six votes, its final tally counts only rep3 and rep5, and the total includes the fork's weight
		ASSERT_EQ (0, response.get<unsigned> ("announcements"));
		ASSERT_EQ (6, response.get<unsigned> ("voters"));
		ASSERT_EQ (send->hash ().to_string (), response.get<std::string> ("last_winner"));
		ASSERT_EQ ("5100000000000000000000000000000000000", response.get<std::string> ("total_tally"));
		ASSERT_EQ ("4600000000000000000000000000000000000", response.get<std::string> ("tally"));
		ASSERT_EQ ("3500000000000000000000000000000000000", response.get<std::string> ("final_tally"));

		auto & blocks (response.get_child ("blocks"));
		ASSERT_EQ (2, blocks.size ());

		auto block_info = blocks.find (send->hash ().to_string ());
		ASSERT_NE (block_info, blocks.not_found ());

		// The send is held and carries the same weights as the winner
		ASSERT_TRUE (block_info->second.get<bool> ("held"));
		ASSERT_EQ ("4600000000000000000000000000000000000", block_info->second.get<std::string> ("tally"));
		ASSERT_EQ ("3500000000000000000000000000000000000", block_info->second.get<std::string> ("final_tally"));

		// Every voter is listed with its weight, the zero-weight rep included
		auto & representatives = block_info->second.get_child ("representatives");
		ASSERT_EQ (5, representatives.size ());
		ASSERT_EQ ("100000000000000000000000000000000000", representatives.get<std::string> (rep1.pub.to_account ()));
		ASSERT_EQ ("1000000000000000000000000000000000000", representatives.get<std::string> (rep2.pub.to_account ()));
		ASSERT_EQ ("2000000000000000000000000000000000000", representatives.get<std::string> (rep3.pub.to_account ()));
		ASSERT_EQ ("0", representatives.get<std::string> (rep4.pub.to_account ()));
		ASSERT_EQ ("1500000000000000000000000000000000000", representatives.get<std::string> (rep5.pub.to_account ()));

		// Only the final voters are listed as final
		auto & representatives_final = block_info->second.get_child ("representatives_final");
		ASSERT_EQ (2, representatives_final.size ());
		ASSERT_EQ ("2000000000000000000000000000000000000", representatives_final.get<std::string> (rep3.pub.to_account ()));
		ASSERT_EQ ("1500000000000000000000000000000000000", representatives_final.get<std::string> (rep5.pub.to_account ()));

		// Verify the contents field exists
		ASSERT_TRUE (block_info->second.get_child_optional ("contents").has_value ());

		// The fork is listed as unheld with rep6's weight and vote, but has no contents to show
		auto fork_info = blocks.find (fork->hash ().to_string ());
		ASSERT_NE (fork_info, blocks.not_found ());
		ASSERT_FALSE (fork_info->second.get<bool> ("held"));
		ASSERT_EQ ("500000000000000000000000000000000000", fork_info->second.get<std::string> ("tally"));
		ASSERT_EQ ("500000000000000000000000000000000000", fork_info->second.get<std::string> ("final_tally"));
		ASSERT_FALSE (fork_info->second.get_child_optional ("contents").has_value ());
		auto & fork_representatives = fork_info->second.get_child ("representatives");
		ASSERT_EQ (1, fork_representatives.size ());
		ASSERT_EQ ("500000000000000000000000000000000000", fork_representatives.get<std::string> (rep6.pub.to_account ()));
		auto & fork_representatives_final = fork_info->second.get_child ("representatives_final");
		ASSERT_EQ (1, fork_representatives_final.size ());
		ASSERT_EQ ("500000000000000000000000000000000000", fork_representatives_final.get<std::string> (rep6.pub.to_account ()));
	}
}

/*
 * confirmation_info on an election that has no votes yet still lists the block, with every tally at zero and no representatives.
 */
TEST (rpc, confirmation_info_empty)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);

	// Start an election that no rep votes in
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (nano::dev::genesis->hash ())
				.destination (nano::public_key ())
				.balance (nano::dev::constants.genesis_amount - 100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();
	node1->process_active (send);
	ASSERT_TIMELY (5s, !node1->active.empty ());

	// Ask for the election with representatives and blocks as JSON
	boost::property_tree::ptree request;
	request.put ("action", "confirmation_info");
	request.put ("root", send->qualified_root ().to_string ());
	request.put ("representatives", "true");
	request.put ("json_block", "true");
	{
		auto response (wait_response (system, rpc_ctx, request));

		// The send is the winner without a single voter
		ASSERT_EQ (1, response.count ("announcements"));
		ASSERT_EQ (0, response.get<unsigned> ("voters"));
		ASSERT_EQ (send->hash ().to_string (), response.get<std::string> ("last_winner"));

		// The block is listed as held with zero tallies and no representatives
		auto & blocks (response.get_child ("blocks"));
		ASSERT_EQ (1, blocks.size ());
		ASSERT_TRUE (blocks.front ().second.get<bool> ("held"));
		ASSERT_EQ (0, blocks.front ().second.get<unsigned> ("tally"));
		ASSERT_EQ (0, blocks.front ().second.get<unsigned> ("final_tally"));
		auto & representatives (blocks.front ().second.get_child ("representatives"));
		ASSERT_EQ (0, representatives.size ());
		auto & representatives_final (blocks.front ().second.get_child ("representatives_final"));
		ASSERT_EQ (0, representatives_final.size ());

		// Every election-wide tally is zero too
		ASSERT_EQ (0, response.get<unsigned> ("total_tally"));
		ASSERT_EQ (0, response.get<unsigned> ("tally"));
		ASSERT_EQ (0, response.get<unsigned> ("final_tally"));
	}
}

TEST (rpc, election_statistics)
{
	nano::test::system system;
	auto node1 = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node1);

	// process block and wait for election to start, the election will not be completed because there are no voters on the network
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (nano::public_key ())
				 .balance (nano::dev::constants.genesis_amount - 100)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();
	node1->process_active (send1);
	ASSERT_TIMELY_EQ (5s, node1->active.size (), 1);

	// delay to ensure returned age is not rounded down to zero
	system.delay_ms (20ms);

	boost::property_tree::ptree request;
	request.put ("action", "election_statistics");

	auto response = wait_response (system, rpc_ctx, request);
	ASSERT_EQ ("1", response.get<std::string> ("priority"));
	ASSERT_EQ ("0", response.get<std::string> ("hinted"));
	ASSERT_EQ ("0", response.get<std::string> ("optimistic"));
	ASSERT_EQ ("1", response.get<std::string> ("total"));
	ASSERT_NE ("0.00", response.get<std::string> ("aec_utilization_percentage"));
	ASSERT_GT (response.get<int> ("max_election_age"), 0);
	ASSERT_GT (response.get<int> ("average_election_age"), 0);
	ASSERT_LT (response.get<int> ("max_election_age"), 5000);
	ASSERT_LT (response.get<int> ("average_election_age"), 5000);
}

namespace
{
// Contents of the bootstrap account sets, in the string form the RPCs report them
struct bootstrap_sets
{
	std::set<std::string> priorities; // Prioritized accounts
	std::map<std::string, std::string> blocking; // Blocked accounts and the hash of the send each waits on
};

// Prioritizes two accounts next to genesis, which the bootstrap seeds at startup, and blocks two more on sends the node does not have; returns what the sets hold once the blocking opens are processed
bootstrap_sets fill_bootstrap_sets (nano::test::system & system, nano::node & node)
{
	bootstrap_sets sets{ .priorities = { nano::dev::genesis_key.pub.to_account () } };
	for (auto i = 0; i < 2; ++i)
	{
		auto const account = nano::test::random_account ();
		node.bootstrap.prioritize (account);
		sets.priorities.insert (account.to_account ());
	}
	for (auto i = 0; i < 2; ++i)
	{
		nano::keypair key;
		auto const missing_send = nano::test::random_hash ();
		nano::block_builder builder;
		auto open = builder
					.state ()
					.account (key.pub)
					.previous (0)
					.representative (key.pub)
					.balance (nano::Knano_ratio)
					.link (missing_send)
					.sign (key.prv, key.pub)
					.work (*system.work.generate (key.pub))
					.build ();
		// A gap source from bootstrap traffic moves the account from the priorities to the blocking set
		node.bootstrap.prioritize (key.pub);
		node.block_processor.add (open, nano::block_source::bootstrap);
		sets.blocking.emplace (key.pub.to_account (), missing_send.to_string ());
	}
	return sets;
}
}

/*
 * bootstrap_priorities lists the accounts the bootstrap prioritizes and the accounts it holds back until a dependency arrives.
 * The node has no peers, so no response drains either set and both hold exactly what the test puts there.
 */
TEST (rpc, bootstrap_priorities)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);

	// Three prioritized accounts with genesis, two blocked on sends the node does not have
	auto const expected = fill_bootstrap_sets (system, *node);
	ASSERT_TIMELY_EQ (5s, node->bootstrap.blocked_size (), expected.blocking.size ());

	boost::property_tree::ptree request;
	request.put ("action", "bootstrap_priorities");
	auto response = wait_response (system, rpc_ctx, request);

	// Exactly the prioritized accounts are listed, each once
	std::set<std::string> priorities;
	for (auto const & [key, value] : response.get_child ("bootstrap.priorities"))
	{
		ASSERT_TRUE (priorities.insert (value.get<std::string> ("account")).second);
	}
	ASSERT_EQ (expected.priorities, priorities);

	// Exactly the blocked accounts are listed, each once and with the send it waits on
	std::map<std::string, std::string> blocking;
	for (auto const & [key, value] : response.get_child ("bootstrap.blocking"))
	{
		ASSERT_TRUE (blocking.emplace (value.get<std::string> ("account"), value.get<std::string> ("dependency")).second);
	}
	ASSERT_EQ (expected.blocking, blocking);
}

/*
 * bootstrap_reset clears the bootstrap state, the prioritized and the blocked accounts alike, and leaves only the genesis account to start over from.
 * The node has no peers, so nothing else refills either set after the reset.
 */
TEST (rpc, bootstrap_reset)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);

	// Three prioritized accounts with genesis, two blocked on sends the node does not have
	auto const expected = fill_bootstrap_sets (system, *node);
	ASSERT_TIMELY_EQ (5s, node->bootstrap.blocked_size (), expected.blocking.size ());
	ASSERT_EQ (expected.priorities.size (), node->bootstrap.priority_size ());

	boost::property_tree::ptree request;
	request.put ("action", "bootstrap_reset");
	auto response = wait_response (system, rpc_ctx, request);
	ASSERT_TRUE (response.get<std::string> ("success").empty ());

	// Only the genesis account is prioritized by the time the reset is answered, and nothing is blocked
	ASSERT_EQ (1, node->bootstrap.priority_size ());
	ASSERT_TRUE (node->bootstrap.prioritized (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, node->bootstrap.blocked_size ());
}

/*
 * bootstrap_status counts the prioritized and the blocked accounts.
 * The node has no peers, so no response drains either set and both counts are exact.
 */
TEST (rpc, bootstrap_status)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);

	// Three prioritized accounts with genesis, two blocked on sends the node does not have
	auto const expected = fill_bootstrap_sets (system, *node);
	ASSERT_TIMELY_EQ (5s, node->bootstrap.blocked_size (), expected.blocking.size ());

	boost::property_tree::ptree request;
	request.put ("action", "bootstrap_status");
	auto response = wait_response (system, rpc_ctx, request);

	// Each count matches its own set, the sizes differ so swapped counts would fail
	ASSERT_EQ (expected.priorities.size (), response.get<std::size_t> ("priorities"));
	ASSERT_EQ (expected.blocking.size (), response.get<std::size_t> ("blocking"));
}

/*
 * account_get gives the account of a public key written as 64 hex digits.
 */
TEST (rpc, account_get)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);

	// The genesis public key names the genesis account
	boost::property_tree::ptree request;
	request.put ("action", "account_get");
	request.put ("key", nano::dev::genesis_key.pub.to_string ());
	auto response = wait_response (system, rpc_ctx, request);
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), response.get<std::string> ("account"));
}

/*
 * key_expand gives the public key and account of a private key written as 64 hex digits.
 */
TEST (rpc, key_expand)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);

	// The genesis private key expands to the genesis public key and account
	boost::property_tree::ptree request;
	request.put ("action", "key_expand");
	request.put ("key", nano::dev::genesis_key.prv.to_string ());
	auto response = wait_response (system, rpc_ctx, request);
	ASSERT_EQ (nano::dev::genesis_key.prv.to_string (), response.get<std::string> ("private"));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_string (), response.get<std::string> ("public"));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), response.get<std::string> ("account"));
}

/*
 * Every action that takes a seed or a key refuses text other than exactly 64 hex digits.
 * A seed missing a digit would otherwise decode as a different seed, so none of the refused requests may change the wallet.
 */
TEST (rpc, malformed_seed_or_key)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	// The wallet holds an account of its seed, which the wallet actions must leave alone
	auto wallet = system.wallet (0);
	auto account = wallet->insert_deterministic ().value ();
	auto seed = wallet->get_seed ().value ();
	auto const wallet_id = node->wallets.wallet_ids ().front ().to_string ();
	// A block for sign, which reads the key only once it has something to sign
	std::string block;
	nano::dev::genesis->serialize_json (block);

	// Each action, its field taking the seed or key, the other fields it requires and the error it reports
	struct action_case
	{
		std::string action;
		std::string field;
		std::vector<std::pair<std::string, std::string>> other_fields;
		std::error_code error;
	};
	std::vector<action_case> const cases{
		{ "account_get", "key", {}, nano::error_common::bad_public_key },
		{ "key_expand", "key", {}, nano::error_common::bad_private_key },
		{ "deterministic_key", "seed", { { "index", "0" } }, nano::error_common::bad_seed },
		{ "sign", "key", { { "block", block } }, nano::error_common::bad_private_key },
		{ "block_create", "key", { { "type", "state" } }, nano::error_common::bad_private_key },
		{ "epoch_upgrade", "key", { { "epoch", "1" } }, nano::error_common::bad_private_key },
		{ "wallet_add", "key", { { "wallet", wallet_id } }, nano::error_common::bad_private_key },
		{ "wallet_change_seed", "seed", { { "wallet", wallet_id } }, nano::error_common::bad_seed },
		{ "wallet_create", "seed", {}, nano::error_common::bad_seed },
	};

	// A seed or key missing its last digit, and one with a 0x prefix in place of its first two digits
	auto const digits = nano::keypair ().prv.to_string ();
	for (auto const & text : { digits.substr (0, 63), "0x" + digits.substr (2) })
	{
		for (auto const & test_case : cases)
		{
			boost::property_tree::ptree request;
			request.put ("action", test_case.action);
			request.put (test_case.field, text);
			for (auto const & field : test_case.other_fields)
			{
				request.put (field.first, field.second);
			}
			auto response = wait_response (system, rpc_ctx, request);
			auto error = response.get_optional<std::string> ("error");
			ASSERT_TRUE (error) << test_case.action << " accepted " << text;
			ASSERT_EQ (test_case.error.message (), error.value ()) << test_case.action << " with " << text;
		}
	}

	// The wallet keeps its seed and its only account, and no wallet was created
	ASSERT_EQ (seed, wallet->get_seed ().value ());
	auto const accounts = wallet->accounts ();
	ASSERT_EQ (1, accounts.size ());
	ASSERT_EQ (account, accounts.front ());
	ASSERT_EQ (1, node->wallets.wallet_count ());
}

/*
 * On a pruned ledger the wallet history lists each account's retained blocks and ends where an account's older blocks were pruned
 */
TEST (rpc, wallet_history_pruning)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.enable_voting = false;
	nano::node_flags flags;
	flags.enable_pruning = true;
	flags.disable_topo_index = true;
	auto node = add_ipc_enabled_node (system, config, flags);

	// Genesis funds a new account and sends once more, then the funding send is pruned
	nano::keypair recipient;
	auto [funding, open] = nano::test::setup_new_account (system, *node, 1, nano::dev::genesis_key, recipient, recipient.pub, true);
	auto frontier = nano::test::setup_chain (system, *node, 1, nano::dev::genesis_key, true).front ();
	{
		auto tx = node->ledger.tx_begin_write ();
		ASSERT_EQ (1, node->ledger.pruning_action (tx, funding->hash (), 1));
	}

	// The wallet holds both accounts
	auto wallet = system.wallet (0);
	ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv, nano::wallet::next_work::on_demand));
	ASSERT_TRUE (wallet->insert_adhoc (recipient.prv, nano::wallet::next_work::on_demand));

	// The history holds the retained genesis frontier and the recipient's open block
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "wallet_history");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	auto response = wait_response (system, rpc_ctx, request);
	auto const & history = response.get_child ("history");
	ASSERT_EQ (2, history.size ());
	std::set<std::string> hashes;
	for (auto const & entry : history)
	{
		hashes.insert (entry.second.get<std::string> ("hash"));
	}
	ASSERT_TRUE (hashes.contains (frontier->hash ().to_string ()));
	ASSERT_TRUE (hashes.contains (open->hash ().to_string ()));
}

/*
 * On a pruned ledger the wallet republishes the retained part of each account chain, oldest block first
 */
TEST (rpc, wallet_republish_pruned)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.enable_voting = false;
	nano::node_flags flags;
	flags.enable_pruning = true;
	flags.disable_topo_index = true;
	auto node = add_ipc_enabled_node (system, config, flags);

	// Genesis sends three times and the oldest send is pruned
	auto chain = nano::test::setup_chain (system, *node, 3);
	{
		auto tx = node->ledger.tx_begin_write ();
		ASSERT_EQ (1, node->ledger.pruning_action (tx, chain[0]->hash (), 1));
	}
	ASSERT_TRUE (system.wallet (0)->insert_watch (nano::dev::genesis_key.pub));

	// A request covering all three sends returns the two retained ones in ledger order
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "wallet_republish");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("count", 3);
	auto response = wait_response (system, rpc_ctx, request);
	auto const & blocks = response.get_child ("blocks");
	ASSERT_EQ (2, blocks.size ());
	ASSERT_EQ (chain[1]->hash ().to_string (), blocks.front ().second.get_value<std::string> ());
	ASSERT_EQ (chain[2]->hash ().to_string (), blocks.back ().second.get_value<std::string> ());
}

/*
 * Wallet receivable queries asking only for min_version return the amount and epoch of each entry, not a bare hash
 * Covers both wallet_receivable and its wallet_pending alias
 */
TEST (rpc, wallet_receivable_min_version)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);

	// An epoch 1 send to an account the wallet watches
	ASSERT_NE (nullptr, system.upgrade_genesis_epoch (*node, nano::epoch::epoch_1));
	auto send = nano::test::setup_chain (system, *node, 1).front ();
	ASSERT_TRUE (system.wallet (0)->insert_watch (send->destination ()));

	// Each action reports the send with its amount and epoch, and without a source
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("min_version", true);
	for (auto const * action : { "wallet_receivable", "wallet_pending" })
	{
		request.put ("action", action);
		auto response = wait_response (system, rpc_ctx, request);
		auto const & entries = response.get_child ("blocks." + send->destination ().to_account ());
		ASSERT_EQ (1, entries.size ());
		auto const & [hash, details] = entries.front ();
		EXPECT_EQ (send->hash ().to_string (), hash);
		EXPECT_EQ ("1", details.get<std::string> ("amount", ""));
		EXPECT_EQ ("1", details.get<std::string> ("min_version", ""));
		EXPECT_FALSE (details.get_optional<std::string> ("source"));
	}
}

/*
 * deterministic_key accepts every 32-bit index and rejects anything else instead of wrapping or truncating it
 */
TEST (rpc, deterministic_key_index)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	nano::raw_key seed{ 0 };
	boost::property_tree::ptree request;
	request.put ("action", "deterministic_key");
	request.put ("seed", seed.to_string ());

	// The largest index derives its own account
	auto const max = std::numeric_limits<uint32_t>::max ();
	request.put ("index", max);
	ASSERT_EQ (nano::pub_key (nano::deterministic_key (seed, max)).to_account (), wait_response (system, rpc_ctx, request).get<std::string> ("account"));

	// Out of range, fractional and negative indexes are errors without an account
	for (auto index : { "4294967296", "1.5", "-1", "-18446744073709551615" })
	{
		request.put ("index", index);
		auto response = wait_response (system, rpc_ctx, request);
		EXPECT_EQ (std::error_code (nano::error_common::invalid_index).message (), response.get<std::string> ("error", "")) << index;
		EXPECT_EQ (0, response.count ("account")) << index;
	}
}

/*
 * A send retried with the id of a completed send returns the original block hash, also after that block was pruned
 * Concurrent retries create no second send: the account's head, block count and balance stay as they were
 */
TEST (rpc, send_idempotent_pruned)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.enable_voting = false;
	nano::node_flags flags;
	flags.enable_pruning = true;
	flags.disable_topo_index = true;
	auto node = add_ipc_enabled_node (system, config, flags);
	auto wallet = system.wallet (0);
	auto const & source = nano::dev::genesis_key.pub;
	ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv, nano::wallet::next_work::on_demand));
	auto const rpc_ctx = add_rpc (system, node, { .num_ipc_connections = 2 });

	// The first send with the id creates the original block
	boost::property_tree::ptree request;
	request.put ("action", "send");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("source", source.to_account ());
	request.put ("destination", nano::account{}.to_account ());
	request.put ("amount", "100");
	request.put ("id", "payment-1");
	auto response = wait_response (system, rpc_ctx, request);
	nano::block_hash original;
	ASSERT_FALSE (original.decode_hex (response.get<std::string> ("block")));

	// A cemented successor lets the ledger prune the original send
	auto successor = wallet->send ({ .source = source, .destination = nano::account{}, .amount = 1 }).value ();
	ASSERT_NE (nullptr, successor);
	{
		auto transaction = node->ledger.tx_begin_write ();
		node->ledger.cement (transaction, successor->hash ());
		ASSERT_EQ (1, node->ledger.pruning_action (transaction, original, 1));
		ASSERT_TRUE (node->ledger.any.block_pruned (transaction, original));
	}
	auto before = node->ledger.any.account_get (node->ledger.tx_begin_read (), source);
	ASSERT_TRUE (before);

	// Two concurrent retries both answer with the original hash
	std::vector<boost::property_tree::ptree> retries (2, request);
	auto replies = wait_responses (system, rpc_ctx, retries);
	ASSERT_EQ (retries.size (), replies.size ());
	for (auto const & reply : replies)
	{
		EXPECT_EQ (original.to_string (), reply.get<std::string> ("block", ""));
	}

	// Neither retry sent again
	auto after = node->ledger.any.account_get (node->ledger.tx_begin_read (), source);
	ASSERT_TRUE (after);
	EXPECT_EQ (before->head, after->head);
	EXPECT_EQ (before->block_count, after->block_count);
	EXPECT_EQ (before->balance, after->balance);
}

/*
 * account_create rejects an index that is negative or not a whole number instead of deriving an account from it
 * The longest negative value wraps to index 1 when read as an unsigned number, so only an explicit sign check rejects it
 */
TEST (rpc, account_create_index)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto wallet = system.wallet (0);
	auto const accounts = wallet->accounts ().size ();
	boost::property_tree::ptree request;
	request.put ("action", "account_create");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());

	// Each index is rejected with an error and without an account
	for (auto index : { "-18446744073709551615", "-1", "1.5" })
	{
		request.put ("index", index);
		auto response = wait_response (system, rpc_ctx, request);
		EXPECT_EQ (std::error_code (nano::error_common::invalid_index).message (), response.get<std::string> ("error", "")) << index;
		EXPECT_EQ (0, response.count ("account")) << index;
	}

	// The wallet holds no new account
	EXPECT_EQ (accounts, wallet->accounts ().size ());
}

/*
 * work_set answers with an error for an account the wallet cannot cache work for, one it only watches and one it
 * does not hold, and leaves the wallet as it was
 */
TEST (rpc, work_set_refused)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto wallet = system.wallet (0);
	boost::property_tree::ptree request;
	request.put ("action", "work_set");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("work", nano::to_string_hex (uint64_t{ 100 }));

	// A watch-only account has no key to cache work for, it stays watch-only and without work
	nano::keypair watched;
	ASSERT_TRUE (wallet->insert_watch (watched.pub));
	request.put ("account", watched.pub.to_account ());
	auto response_watched = wait_response (system, rpc_ctx, request);
	ASSERT_EQ ("Account is watch-only", response_watched.get<std::string> ("error", ""));
	ASSERT_EQ (0, response_watched.count ("success"));
	ASSERT_EQ (nano::wallet::key_type::watch, wallet->key_type (watched.pub));
	{
		auto const transaction = wallet->store.tx_begin_read ();
		ASSERT_TRUE (transaction);
		ASSERT_EQ (0, wallet->store.entry_get_raw (transaction.value (), watched.pub).work);
	}

	// An account the wallet does not hold is not added to it
	nano::keypair absent;
	request.put ("account", absent.pub.to_account ());
	auto response_absent = wait_response (system, rpc_ctx, request);
	ASSERT_EQ ("Account not found in wallet", response_absent.get<std::string> ("error", ""));
	ASSERT_EQ (0, response_absent.count ("success"));
	ASSERT_FALSE (wallet->exists (absent.pub));
}

/*
 * account_remove answers with an error for an account the wallet does not hold, and for any account while the
 * wallet is locked, which it reports ahead of the account. The wallet keeps its accounts in each case
 */
TEST (rpc, account_remove_refused)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto wallet = system.wallet (0);
	auto const held = wallet->insert_deterministic (nano::wallet::next_work::on_demand).value ();
	boost::property_tree::ptree request;
	request.put ("action", "account_remove");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());

	// An account the wallet does not hold is reported as not found
	nano::keypair absent;
	request.put ("account", absent.pub.to_account ());
	auto response_absent = wait_response (system, rpc_ctx, request);
	ASSERT_EQ ("Account not found in wallet", response_absent.get<std::string> ("error", ""));
	ASSERT_EQ (0, response_absent.count ("removed"));

	// A locked wallet keeps an account it holds
	wallet->lock ();
	ASSERT_TRUE (wallet->is_locked ());
	request.put ("account", held.to_account ());
	auto response_locked = wait_response (system, rpc_ctx, request);
	ASSERT_EQ ("Wallet is locked", response_locked.get<std::string> ("error", ""));
	ASSERT_EQ (0, response_locked.count ("removed"));
	ASSERT_TRUE (wallet->exists (held));

	// The lock is reported ahead of an account the wallet does not hold
	request.put ("account", absent.pub.to_account ());
	auto response_locked_absent = wait_response (system, rpc_ctx, request);
	ASSERT_EQ ("Wallet is locked", response_locked_absent.get<std::string> ("error", ""));
}

/*
 * password_change answers with an error for a locked wallet, which keeps the password it had
 */
TEST (rpc, wallet_password_change_locked)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto wallet = system.wallet (0);

	// The wallet has a password of its own and is locked
	ASSERT_TRUE (wallet->rekey ("old"));
	wallet->lock ();
	ASSERT_TRUE (wallet->is_locked ());

	// The change is refused
	boost::property_tree::ptree request;
	request.put ("action", "password_change");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("password", "new");
	auto response = wait_response (system, rpc_ctx, request);
	ASSERT_EQ ("Wallet is locked", response.get<std::string> ("error", ""));
	ASSERT_EQ (0, response.count ("changed"));

	// Only the old password unlocks the wallet
	ASSERT_FALSE (wallet->enter_password ("new"));
	ASSERT_TRUE (wallet->enter_password ("old"));
	ASSERT_FALSE (wallet->is_locked ());
}

/*
 * password_enter answers valid: 0 for a wrong password, which leaves the wallet locked, and valid: 1 for the
 * right one
 */
TEST (rpc, wallet_password_enter_invalid)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto wallet = system.wallet (0);
	ASSERT_TRUE (wallet->rekey ("secret"));
	boost::property_tree::ptree request;
	request.put ("action", "password_enter");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());

	// A wrong password is not valid and locks the wallet
	request.put ("password", "wrong");
	ASSERT_EQ ("0", wait_response (system, rpc_ctx, request).get<std::string> ("valid"));
	ASSERT_TRUE (wallet->is_locked ());

	// The right one unlocks it again
	request.put ("password", "secret");
	ASSERT_EQ ("1", wait_response (system, rpc_ctx, request).get<std::string> ("valid"));
	ASSERT_FALSE (wallet->is_locked ());
}

/*
 * wallet_seed and wallet_change_seed answer with an error for a locked wallet, which keeps the seed it had
 */
TEST (rpc, wallet_seed_locked)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto wallet = system.wallet (0);
	auto const seed_before = wallet->get_seed ().value ();
	wallet->lock ();
	ASSERT_TRUE (wallet->is_locked ());

	// The seed is not given out
	boost::property_tree::ptree request_seed;
	request_seed.put ("action", "wallet_seed");
	request_seed.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	auto response_seed = wait_response (system, rpc_ctx, request_seed);
	ASSERT_EQ ("Wallet is locked", response_seed.get<std::string> ("error", ""));
	ASSERT_EQ (0, response_seed.count ("seed"));

	// And it is not replaced
	nano::raw_key seed;
	nano::random_pool::generate_block (seed.bytes.data (), seed.bytes.size ());
	boost::property_tree::ptree request_change;
	request_change.put ("action", "wallet_change_seed");
	request_change.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request_change.put ("seed", seed.to_string ());
	auto response_change = wait_response (system, rpc_ctx, request_change);
	ASSERT_EQ ("Wallet is locked", response_change.get<std::string> ("error", ""));
	ASSERT_EQ (0, response_change.count ("success"));
	ASSERT_EQ (0, response_change.count ("last_restored_account"));

	// Unlocked again, the wallet still has the seed it had
	ASSERT_TRUE (wallet->enter_password (""));
	ASSERT_EQ (seed_before, wallet->get_seed ().value ());
}

/*
 * work_get answers with zero work for an account the wallet only watches, which has none cached, and with an error
 * for an account the wallet does not hold
 */
TEST (rpc, work_get_watch_only)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto wallet = system.wallet (0);
	boost::property_tree::ptree request;
	request.put ("action", "work_get");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());

	// A watch-only account has no work cached
	nano::keypair watched;
	ASSERT_TRUE (wallet->insert_watch (watched.pub));
	request.put ("account", watched.pub.to_account ());
	auto response_watched = wait_response (system, rpc_ctx, request);
	ASSERT_EQ (nano::to_string_hex (uint64_t{ 0 }), response_watched.get<std::string> ("work", ""));
	ASSERT_EQ (0, response_watched.count ("error"));

	// An account the wallet does not hold is refused
	nano::keypair absent;
	request.put ("account", absent.pub.to_account ());
	auto response_absent = wait_response (system, rpc_ctx, request);
	ASSERT_EQ ("Account not found in wallet", response_absent.get<std::string> ("error", ""));
	ASSERT_EQ (0, response_absent.count ("work"));
}

/*
 * sign and block_create answer that an account is watch-only when the wallet holds it without a key to sign with
 */
TEST (rpc, sign_watch_only)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto const wallet_id = node->wallets.wallet_ids ().front ().to_string ();
	nano::keypair watched;
	ASSERT_TRUE (system.wallet (0)->insert_watch (watched.pub));

	// A block of the watched account is not signed
	nano::block_builder builder;
	auto block = builder
				 .state ()
				 .account (watched.pub)
				 .previous (0)
				 .representative (watched.pub)
				 .balance (1)
				 .link (0)
				 .sign (watched.prv, watched.pub)
				 .work (0)
				 .build ();
	std::string json;
	block->serialize_json (json);
	boost::property_tree::ptree request_sign;
	request_sign.put ("action", "sign");
	request_sign.put ("wallet", wallet_id);
	request_sign.put ("account", watched.pub.to_account ());
	request_sign.put ("block", json);
	auto response_sign = wait_response (system, rpc_ctx, request_sign);
	ASSERT_EQ ("Account is watch-only", response_sign.get<std::string> ("error", ""));
	ASSERT_EQ (0, response_sign.count ("signature"));
	ASSERT_EQ (0, response_sign.count ("block"));

	// And none is created for it
	boost::property_tree::ptree request_create;
	request_create.put ("action", "block_create");
	request_create.put ("type", "state");
	request_create.put ("wallet", wallet_id);
	request_create.put ("account", watched.pub.to_account ());
	request_create.put ("previous", nano::block_hash{ 0 }.to_string ());
	request_create.put ("representative", watched.pub.to_account ());
	request_create.put ("balance", "1");
	request_create.put ("link", nano::block_hash{ 0 }.to_string ());
	request_create.put ("work", nano::to_string_hex (uint64_t{ 1 }));
	auto response_create = wait_response (system, rpc_ctx, request_create);
	ASSERT_EQ ("Account is watch-only", response_create.get<std::string> ("error", ""));
	ASSERT_EQ (0, response_create.count ("block"));
}

/*
 * search_receivable answers whether the search started, which it does not for a locked wallet
 */
TEST (rpc, search_receivable_started)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto wallet = system.wallet (0);
	boost::property_tree::ptree request;
	request.put ("action", "search_receivable");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());

	// An unlocked wallet searches
	ASSERT_TRUE (wait_response (system, rpc_ctx, request).get<bool> ("started"));

	// A locked one does not
	wallet->lock ();
	ASSERT_TRUE (wallet->is_locked ());
	ASSERT_FALSE (wait_response (system, rpc_ctx, request).get<bool> ("started"));
}

/*
 * wallet_representative_set gives a locked wallet a new representative, which needs no key, but refuses to update
 * the accounts the wallet holds, which does
 */
TEST (rpc, wallet_representative_set_locked)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto wallet = system.wallet (0);
	auto const representative_before = wallet->get_representative ();
	wallet->lock ();
	ASSERT_TRUE (wallet->is_locked ());
	nano::keypair key;
	boost::property_tree::ptree request;
	request.put ("action", "wallet_representative_set");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("representative", key.pub.to_account ());

	// A request that also updates the existing accounts is refused and changes nothing
	request.put ("update_existing_accounts", true);
	auto response_update = wait_response (system, rpc_ctx, request);
	ASSERT_EQ ("Wallet is locked", response_update.get<std::string> ("error", ""));
	ASSERT_EQ (0, response_update.count ("set"));
	ASSERT_EQ (representative_before, wallet->get_representative ());

	// The representative alone is set
	request.put ("update_existing_accounts", false);
	auto response_set = wait_response (system, rpc_ctx, request);
	ASSERT_EQ ("1", response_set.get<std::string> ("set"));
	ASSERT_EQ (key.pub, wallet->get_representative ());
}

/*
 * On a pruned node, block_confirm reports a cemented state send whose predecessor was pruned as a send
 * Without the predecessor its amount is unknown and is reported as zero
 */
TEST (rpc, block_confirm_pruned_send)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.enable_voting = false;
	nano::node_flags flags;
	flags.enable_pruning = true;
	flags.disable_topo_index = true;
	auto node = add_ipc_enabled_node (system, config, flags);

	// Two cemented sends from genesis, the first one pruned
	// The testing writer keeps this clear of the writer the node's own pruning thread takes
	auto chain = nano::test::setup_chain (system, *node, 2);
	{
		auto transaction = node->ledger.tx_begin_write (nano::store::writer::testing);
		ASSERT_EQ (1, node->ledger.pruning_action (transaction, chain[0]->hash (), /* batch size */ 1));
	}

	// Collects every confirmation the observers are told about
	nano::test::shared_locked<std::deque<nano::block_confirmation_info>> reported;
	node->observers.block_confirmed.add ([reported] (nano::block_confirmation_info const & confirmation) {
		reported->push_back (confirmation);
	});

	// block_confirm is asked about the second send, which is already cemented
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "block_confirm");
	request.put ("hash", chain[1]->hash ().to_string ());
	ASSERT_EQ ("1", wait_response (system, rpc_ctx, request).get<std::string> ("started"));

	// It is reported once, as a state send of the genesis account with an amount of zero
	auto const confirmations = *reported.lock ();
	ASSERT_EQ (1, confirmations.size ());
	auto const & confirmation = confirmations.front ();
	ASSERT_EQ (chain[1]->hash (), confirmation.status.winner->hash ());
	ASSERT_EQ (nano::dev::genesis_key.pub, confirmation.account);
	ASSERT_EQ (nano::amount{ 0 }, confirmation.amount);
	ASSERT_TRUE (confirmation.is_state_send);
	ASSERT_FALSE (confirmation.is_state_epoch);
}

/*
 * On a pruned node, block_confirm reports a cemented epoch block whose predecessor was pruned as an epoch block
 */
TEST (rpc, block_confirm_pruned_epoch)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.enable_voting = false;
	nano::node_flags flags;
	flags.enable_pruning = true;
	flags.disable_topo_index = true;
	auto node = add_ipc_enabled_node (system, config, flags);

	// A send from genesis and an epoch 1 upgrade after it, both cemented, the send pruned
	// The testing writer keeps this clear of the writer the node's own pruning thread takes
	auto send = nano::test::setup_chain (system, *node, 1).front ();
	auto epoch = system.upgrade_genesis_epoch (*node, nano::epoch::epoch_1);
	ASSERT_NE (nullptr, epoch);
	nano::test::confirm (node->ledger, epoch);
	{
		auto transaction = node->ledger.tx_begin_write (nano::store::writer::testing);
		ASSERT_EQ (1, node->ledger.pruning_action (transaction, send->hash (), /* batch size */ 1));
	}

	// Collects every confirmation the observers are told about
	nano::test::shared_locked<std::deque<nano::block_confirmation_info>> reported;
	node->observers.block_confirmed.add ([reported] (nano::block_confirmation_info const & confirmation) {
		reported->push_back (confirmation);
	});

	// block_confirm is asked about the epoch block, which is already cemented
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "block_confirm");
	request.put ("hash", epoch->hash ().to_string ());
	ASSERT_EQ ("1", wait_response (system, rpc_ctx, request).get<std::string> ("started"));

	// It is reported once, as a state epoch of the genesis account and not as a send
	auto const confirmations = *reported.lock ();
	ASSERT_EQ (1, confirmations.size ());
	auto const & confirmation = confirmations.front ();
	ASSERT_EQ (epoch->hash (), confirmation.status.winner->hash ());
	ASSERT_EQ (nano::dev::genesis_key.pub, confirmation.account);
	ASSERT_EQ (nano::amount{ 0 }, confirmation.amount);
	ASSERT_FALSE (confirmation.is_state_send);
	ASSERT_TRUE (confirmation.is_state_epoch);
}

/*
 * block_confirm reports a cemented legacy send with its amount and without the state send flag, which only state blocks carry
 */
TEST (rpc, block_confirm_legacy_send)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);

	// A cemented legacy send of one raw from genesis
	nano::keypair key;
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (nano::dev::genesis->hash ())
				.destination (key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_TRUE (nano::test::process (*node, { send }));
	nano::test::confirm (node->ledger, send);

	// Collects every confirmation the observers are told about
	nano::test::shared_locked<std::deque<nano::block_confirmation_info>> reported;
	node->observers.block_confirmed.add ([reported] (nano::block_confirmation_info const & confirmation) {
		reported->push_back (confirmation);
	});

	// block_confirm is asked about the send, which is already cemented
	auto const rpc_ctx = add_rpc (system, node);
	boost::property_tree::ptree request;
	request.put ("action", "block_confirm");
	request.put ("hash", send->hash ().to_string ());
	ASSERT_EQ ("1", wait_response (system, rpc_ctx, request).get<std::string> ("started"));

	// It is reported once, as a send of one raw from the genesis account without the state send flag
	auto const confirmations = *reported.lock ();
	ASSERT_EQ (1, confirmations.size ());
	auto const & confirmation = confirmations.front ();
	ASSERT_EQ (send->hash (), confirmation.status.winner->hash ());
	ASSERT_EQ (nano::dev::genesis_key.pub, confirmation.account);
	ASSERT_EQ (nano::amount{ 1 }, confirmation.amount);
	ASSERT_FALSE (confirmation.is_state_send);
	ASSERT_FALSE (confirmation.is_state_epoch);
}

/*
 * A legacy send needs a destination other than the zero account, so a request that leaves the destination out is refused like one that names the zero account
 */
TEST (rpc, block_create_send_zero_destination)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);

	// Everything a legacy send from the genesis account needs, except the destination
	boost::property_tree::ptree request;
	request.put ("action", "block_create");
	request.put ("type", "send");
	request.put ("json_block", true);
	request.put ("key", nano::dev::genesis_key.prv.to_string ());
	request.put ("previous", node->latest (nano::dev::genesis_key.pub).to_string ());
	request.put ("balance", nano::dev::constants.genesis_amount.convert_to<std::string> ());
	request.put ("amount", "1");
	request.put ("work", "1");

	// No destination
	{
		auto response = wait_response (system, rpc_ctx, request);
		ASSERT_EQ (std::error_code (nano::error_rpc::block_create_requirements_send).message (), response.get<std::string> ("error"));
	}

	// The zero account as the destination
	{
		request.put ("destination", nano::account{}.to_account ());
		auto response = wait_response (system, rpc_ctx, request);
		ASSERT_EQ (std::error_code (nano::error_rpc::block_create_requirements_send).message (), response.get<std::string> ("error"));
	}

	// Any other destination builds the send
	{
		nano::keypair key;
		request.put ("destination", key.pub.to_account ());
		auto response = wait_response (system, rpc_ctx, request);
		ASSERT_EQ (0, response.count ("error"));
		auto block = nano::deserialize_block_json (response.get_child ("block"));
		ASSERT_NE (nullptr, block);
		ASSERT_EQ (key.pub, block->destination_field ().value ());
	}
}

/*
 * A legacy open needs a representative other than the zero account, so a request that leaves the representative out is refused like one that names the zero account
 */
TEST (rpc, block_create_open_zero_representative)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);

	// Everything a legacy open needs, except the representative
	nano::keypair key;
	boost::property_tree::ptree request;
	request.put ("action", "block_create");
	request.put ("type", "open");
	request.put ("json_block", true);
	request.put ("key", key.prv.to_string ());
	request.put ("source", nano::dev::genesis->hash ().to_string ());
	request.put ("work", "1");

	// No representative
	{
		auto response = wait_response (system, rpc_ctx, request);
		ASSERT_EQ (std::error_code (nano::error_rpc::block_create_requirements_open).message (), response.get<std::string> ("error"));
	}

	// The zero account as the representative
	{
		request.put ("representative", nano::account{}.to_account ());
		auto response = wait_response (system, rpc_ctx, request);
		ASSERT_EQ (std::error_code (nano::error_rpc::block_create_requirements_open).message (), response.get<std::string> ("error"));
	}

	// Any other representative builds the open
	{
		request.put ("representative", nano::dev::genesis_key.pub.to_account ());
		auto response = wait_response (system, rpc_ctx, request);
		ASSERT_EQ (0, response.count ("error"));
		auto block = nano::deserialize_block_json (response.get_child ("block"));
		ASSERT_NE (nullptr, block);
		ASSERT_EQ (nano::dev::genesis_key.pub, block->representative_field ().value ());
	}
}

/*
 * A legacy change needs a representative other than the zero account, so a request that leaves the representative out is refused like one that names the zero account
 */
TEST (rpc, block_create_change_zero_representative)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);

	// Everything a legacy change of the genesis account needs, except the representative
	boost::property_tree::ptree request;
	request.put ("action", "block_create");
	request.put ("type", "change");
	request.put ("json_block", true);
	request.put ("key", nano::dev::genesis_key.prv.to_string ());
	request.put ("previous", node->latest (nano::dev::genesis_key.pub).to_string ());
	request.put ("work", "1");

	// No representative
	{
		auto response = wait_response (system, rpc_ctx, request);
		ASSERT_EQ (std::error_code (nano::error_rpc::block_create_requirements_change).message (), response.get<std::string> ("error"));
	}

	// The zero account as the representative
	{
		request.put ("representative", nano::account{}.to_account ());
		auto response = wait_response (system, rpc_ctx, request);
		ASSERT_EQ (std::error_code (nano::error_rpc::block_create_requirements_change).message (), response.get<std::string> ("error"));
	}

	// Any other representative builds the change
	{
		nano::keypair key;
		request.put ("representative", key.pub.to_account ());
		auto response = wait_response (system, rpc_ctx, request);
		ASSERT_EQ (0, response.count ("error"));
		auto block = nano::deserialize_block_json (response.get_child ("block"));
		ASSERT_NE (nullptr, block);
		ASSERT_EQ (key.pub, block->representative_field ().value ());
	}
}

/*
 * A wallet is searched for a key only when the request names an account other than the zero account, so without one the key has to come with the request
 */
TEST (rpc, block_create_wallet_zero_account)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);

	// A legacy change of the genesis account that names the wallet holding its key, but no account
	nano::keypair key;
	boost::property_tree::ptree request;
	request.put ("action", "block_create");
	request.put ("type", "change");
	request.put ("json_block", true);
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("previous", node->latest (nano::dev::genesis_key.pub).to_string ());
	request.put ("representative", key.pub.to_account ());
	request.put ("work", "1");

	// No account, so no key is found
	{
		auto response = wait_response (system, rpc_ctx, request);
		ASSERT_EQ (std::error_code (nano::error_rpc::block_create_key_required).message (), response.get<std::string> ("error"));
	}

	// A key in the request signs the block without the wallet
	{
		auto with_key = request;
		with_key.put ("key", nano::dev::genesis_key.prv.to_string ());
		auto response = wait_response (system, rpc_ctx, with_key);
		ASSERT_EQ (0, response.count ("error"));
		auto block = nano::deserialize_block_json (response.get_child ("block"));
		ASSERT_NE (nullptr, block);
		ASSERT_EQ (key.pub, block->representative_field ().value ());
	}

	// The zero account names no wallet entry either
	{
		request.put ("account", nano::account{}.to_account ());
		auto response = wait_response (system, rpc_ctx, request);
		ASSERT_EQ (std::error_code (nano::error_rpc::block_create_key_required).message (), response.get<std::string> ("error"));
	}

	// The account of a key the wallet holds is found there
	{
		request.put ("account", nano::dev::genesis_key.pub.to_account ());
		auto response = wait_response (system, rpc_ctx, request);
		ASSERT_EQ (0, response.count ("error"));
		auto block = nano::deserialize_block_json (response.get_child ("block"));
		ASSERT_NE (nullptr, block);
		ASSERT_EQ (key.pub, block->representative_field ().value ());
	}
}

/*
 * account_representative_set answers with the reason the wallet made no block: a locked wallet, an account the
 * wallet does not hold or only watches, or an account that has no block yet, with and without work in the request
 */
TEST (rpc, account_representative_set_refused)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto wallet = system.wallet (0);
	auto const & genesis = nano::dev::genesis_key;
	ASSERT_TRUE (wallet->insert_adhoc (genesis.prv, nano::wallet::next_work::on_demand));
	boost::property_tree::ptree request;
	request.put ("action", "account_representative_set");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("representative", nano::keypair ().pub.to_account ());
	auto const refused = [&] (nano::account const & account) {
		request.put ("account", account.to_account ());
		auto response = wait_response (system, rpc_ctx, request);
		EXPECT_EQ (0, response.count ("block"));
		return response.get<std::string> ("error", "");
	};

	// An account the wallet does not hold
	nano::keypair absent;
	ASSERT_EQ ("Account not found in wallet", refused (absent.pub));

	// An account it only watches
	nano::keypair watched;
	ASSERT_TRUE (wallet->insert_watch (watched.pub));
	ASSERT_EQ ("Account is watch-only", refused (watched.pub));

	// An account it holds the key of, which has no block yet
	nano::keypair unopened;
	ASSERT_TRUE (wallet->insert_adhoc (unopened.prv, nano::wallet::next_work::on_demand));
	ASSERT_EQ ("Account not found", refused (unopened.pub));

	// Work in the request is checked against the account's frontier, which the unopened account does not have
	request.put ("work", nano::to_string_hex (uint64_t{ 1 }));
	ASSERT_EQ ("Account not found", refused (unopened.pub));
	request.erase ("work");

	// A locked wallet
	wallet->lock ();
	ASSERT_EQ ("Wallet is locked", refused (genesis.pub));
	ASSERT_EQ (nano::dev::genesis->hash (), node->latest (genesis.pub));
}

/*
 * receive takes work for the block it makes. Work that is not valid for that block is refused, valid work ends up
 * in the block, and a block that cannot be received is refused whatever the work
 */
TEST (rpc, receive_work)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto wallet = system.wallet (0);
	auto const & genesis = nano::dev::genesis_key;
	nano::keypair key;
	ASSERT_TRUE (wallet->insert_adhoc (genesis.prv, nano::wallet::next_work::on_demand));
	ASSERT_TRUE (wallet->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));

	// A send below the receive minimum, which the wallet leaves for the request to receive
	auto const send = wallet->send ({ .source = genesis.pub, .destination = key.pub, .amount = node->config.receive_minimum.number () - 1 }).value ();
	ASSERT_NE (nullptr, send);
	boost::property_tree::ptree request;
	request.put ("action", "receive");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("account", key.pub.to_account ());
	request.put ("block", send->hash ().to_string ());

	// Work that is not valid for the block that opens the account
	nano::block_details const details{ nano::epoch::epoch_0, /* is send */ false, /* is receive */ true, /* is epoch */ false };
	uint64_t invalid_work = 1;
	while (nano::dev::network_params.work.difficulty (nano::work_version::work_1, key.pub, invalid_work) >= nano::dev::network_params.work.threshold (nano::work_version::work_1, details))
	{
		++invalid_work;
	}
	request.put ("work", nano::to_string_hex (invalid_work));
	ASSERT_EQ (std::error_code (nano::error_common::invalid_work).message (), wait_response (system, rpc_ctx, request).get<std::string> ("error", ""));
	ASSERT_TRUE (node->latest (key.pub).is_zero ());

	// A block the ledger does not have is refused whatever the work
	request.put ("block", nano::block_hash{ 1 }.to_string ());
	ASSERT_EQ ("Block not found", wait_response (system, rpc_ctx, request).get<std::string> ("error", ""));
	request.put ("block", send->hash ().to_string ());

	// Valid work ends up in the block
	auto const valid_work = node->work_generate_blocking (nano::root{ key.pub }).value ();
	request.put ("work", nano::to_string_hex (valid_work));
	auto const response = wait_response (system, rpc_ctx, request);
	ASSERT_EQ (node->latest (key.pub).to_string (), response.get<std::string> ("block", ""));
	ASSERT_EQ (valid_work, node->block (node->latest (key.pub))->block_work ());

	// Received once, the block has nothing left for the account
	ASSERT_EQ ("Unreceivable", wait_response (system, rpc_ctx, request).get<std::string> ("error", ""));
}

/*
 * receive answers with the reason the wallet made no block: a locked wallet, or an account the wallet does not
 * hold or only watches
 */
TEST (rpc, receive_refused)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto wallet = system.wallet (0);
	auto const & genesis = nano::dev::genesis_key;
	ASSERT_TRUE (wallet->insert_adhoc (genesis.prv, nano::wallet::next_work::on_demand));

	// A send to an account the wallet only watches
	nano::keypair watched;
	ASSERT_TRUE (wallet->insert_watch (watched.pub));
	auto const send = wallet->send ({ .source = genesis.pub, .destination = watched.pub, .amount = node->config.receive_minimum.number () }).value ();
	ASSERT_NE (nullptr, send);
	boost::property_tree::ptree request;
	request.put ("action", "receive");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("block", send->hash ().to_string ());
	auto const refused = [&] (nano::account const & account) {
		request.put ("account", account.to_account ());
		auto response = wait_response (system, rpc_ctx, request);
		EXPECT_EQ (0, response.count ("block"));
		return response.get<std::string> ("error", "");
	};

	// The watched account has no key to receive with
	ASSERT_EQ ("Account is watch-only", refused (watched.pub));

	// An account the wallet does not hold, with a send of its own to receive
	nano::keypair absent;
	auto const to_absent = wallet->send ({ .source = genesis.pub, .destination = absent.pub, .amount = node->config.receive_minimum.number () }).value ();
	request.put ("block", to_absent->hash ().to_string ());
	ASSERT_EQ ("Account not found in wallet", refused (absent.pub));

	// A locked wallet
	request.put ("block", send->hash ().to_string ());
	wallet->lock ();
	ASSERT_EQ ("Wallet is locked", refused (watched.pub));
	ASSERT_TRUE (node->latest (watched.pub).is_zero ());
}

/*
 * send answers with the reason the wallet made no block: an account that has no block yet, an id that cannot be
 * stored, and a locked wallet, which refuses also the send it made earlier under the same id
 */
TEST (rpc, send_refused)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);
	auto wallet = system.wallet (0);
	auto const & genesis = nano::dev::genesis_key;
	ASSERT_TRUE (wallet->insert_adhoc (genesis.prv, nano::wallet::next_work::on_demand));
	boost::property_tree::ptree request;
	request.put ("action", "send");
	request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
	request.put ("source", genesis.pub.to_account ());
	request.put ("destination", nano::keypair ().pub.to_account ());
	request.put ("amount", "1");

	// An account the wallet holds the key of, which has no block yet
	nano::keypair unopened;
	ASSERT_TRUE (wallet->insert_adhoc (unopened.prv, nano::wallet::next_work::on_demand));
	request.put ("source", unopened.pub.to_account ());
	ASSERT_EQ ("Account not found", wait_response (system, rpc_ctx, request).get<std::string> ("error", ""));

	// Work in the request is checked against the account's frontier, which the unopened account does not have
	request.put ("work", nano::to_string_hex (uint64_t{ 1 }));
	ASSERT_EQ ("Account not found", wait_response (system, rpc_ctx, request).get<std::string> ("error", ""));
	request.erase ("work");
	request.put ("source", genesis.pub.to_account ());

	// An id that is too long for the wallet store to record the send under
	request.put ("id", std::string (600, 'a'));
	ASSERT_EQ ("Send id could not be stored", wait_response (system, rpc_ctx, request).get<std::string> ("error", ""));
	ASSERT_EQ (nano::dev::genesis->hash (), node->latest (genesis.pub));

	// A send under an id the store takes
	request.put ("id", "first");
	auto const block_text = wait_response (system, rpc_ctx, request).get<std::string> ("block", "");
	ASSERT_EQ (node->latest (genesis.pub).to_string (), block_text);

	// The unopened account is refused under that id as well, it does not get the send made from the other account
	request.put ("source", unopened.pub.to_account ());
	ASSERT_EQ ("Account not found", wait_response (system, rpc_ctx, request).get<std::string> ("error", ""));
	request.put ("source", genesis.pub.to_account ());

	// A locked wallet refuses a new send and the one it made under the id
	wallet->lock ();
	ASSERT_EQ ("Wallet is locked", wait_response (system, rpc_ctx, request).get<std::string> ("error", ""));
	request.put ("id", "second");
	ASSERT_EQ ("Wallet is locked", wait_response (system, rpc_ctx, request).get<std::string> ("error", ""));
	ASSERT_EQ (block_text, node->latest (genesis.pub).to_string ());
}

/*
 * A send, a receive and a representative change that the wallet cannot make at the time they are requested are
 * refused then. None of them waits in the wallet's queue, where it would run once the wallet is unlocked, holds
 * the account, or the ledger has what the request lacked
 */
TEST (rpc, block_actions_refused_when_requested)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.enable_voting = false; // Leaves the sends below unconfirmed, so the wallet does not receive them on its own
	auto node = add_ipc_enabled_node (system, config);
	auto const rpc_ctx = add_rpc (system, node);
	auto wallet = system.wallet (0);
	auto const wallet_id = node->wallets.wallet_ids ().front ();
	auto const & genesis = nano::dev::genesis_key;
	nano::keypair unopened;
	nano::keypair absent;
	ASSERT_TRUE (wallet->insert_adhoc (genesis.prv, nano::wallet::next_work::on_demand));
	ASSERT_TRUE (wallet->insert_adhoc (unopened.prv, nano::wallet::next_work::on_demand));

	// A wallet that holds no account, a send to an account no wallet holds, and one to the wallet's account without blocks
	auto const empty_id = nano::random_wallet_id ();
	ASSERT_TRUE (node->wallets.create (empty_id));
	auto const to_absent = wallet->send ({ .source = genesis.pub, .destination = absent.pub, .amount = 1 }, nano::wallet::next_work::on_demand).value ();
	auto const to_unopened = wallet->send ({ .source = genesis.pub, .destination = unopened.pub, .amount = 1 }, nano::wallet::next_work::on_demand).value ();
	auto const balance = node->balance (genesis.pub);

	// The wallet's worker is parked on a first send, so whatever is queued now waits behind it
	nano::test::shared_gate gate;
	node->observers.wallet.add ([gate] (bool active) {
		if (active)
		{
			EXPECT_TRUE (gate.wait ());
		}
	});
	nano::test::shared_result<nano::wallet::wallet_result<nano::wallet::wallet::send_result>> first;
	wallet->send_async ({ .source = genesis.pub, .destination = nano::keypair ().pub, .amount = 1 }, [first] (auto const & result) {
		first.set (result);
	});
	ASSERT_TIMELY_EQ (5s, 1, gate.waiting ());

	// The three requests, each answered with an error while the worker is still parked
	auto const send = [&] (nano::wallet_id const & id, nano::account const & source) {
		boost::property_tree::ptree request;
		request.put ("action", "send");
		request.put ("wallet", id.to_string ());
		request.put ("source", source.to_account ());
		request.put ("destination", nano::keypair ().pub.to_account ());
		request.put ("amount", "1");
		return wait_response (system, rpc_ctx, request).get<std::string> ("error", "");
	};
	auto const receive = [&] (nano::account const & account, nano::block_hash const & hash) {
		boost::property_tree::ptree request;
		request.put ("action", "receive");
		request.put ("wallet", wallet_id.to_string ());
		request.put ("account", account.to_account ());
		request.put ("block", hash.to_string ());
		return wait_response (system, rpc_ctx, request).get<std::string> ("error", "");
	};
	auto const change = [&] (nano::account const & account) {
		boost::property_tree::ptree request;
		request.put ("action", "account_representative_set");
		request.put ("wallet", wallet_id.to_string ());
		request.put ("account", account.to_account ());
		request.put ("representative", nano::keypair ().pub.to_account ());
		return wait_response (system, rpc_ctx, request).get<std::string> ("error", "");
	};

	// An account the wallet does not hold
	EXPECT_EQ ("Account not found in wallet", send (empty_id, genesis.pub));
	EXPECT_EQ ("Account not found in wallet", receive (absent.pub, to_absent->hash ()));
	EXPECT_EQ ("Account not found in wallet", change (absent.pub));

	// A send from an account without blocks, and a receive of a block the ledger does not have
	EXPECT_EQ ("Account not found", send (wallet_id, unopened.pub));
	EXPECT_EQ ("Block not found", receive (genesis.pub, nano::block_hash{ 1 }));

	// A locked wallet
	wallet->lock ();
	EXPECT_EQ ("Wallet is locked", send (wallet_id, genesis.pub));
	EXPECT_EQ ("Wallet is locked", receive (unopened.pub, to_unopened->hash ()));
	EXPECT_EQ ("Wallet is locked", change (genesis.pub));

	// None of the refused requests left an action in the queue
	{
		nano::lock_guard<nano::mutex> guard{ node->wallets.action_mutex };
		ASSERT_TRUE (node->wallets.actions.empty ());
	}

	// Unlocked again, the worker makes the first send and has no other action to run
	ASSERT_TRUE (wallet->enter_password (""));
	gate.open ();
	ASSERT_TIMELY (5s, first.is_set ());
	auto const [sent] = first.get ();
	ASSERT_TRUE (sent);
	ASSERT_TIMELY_EQ (5s, balance - 1, node->balance (genesis.pub));
	ASSERT_EQ (sent.value ().hash, node->latest (genesis.pub));
}

/*
 * The wallet generates work ahead of an account's next block unless the request turns that down
 * account_create, accounts_create and wallet_add do so with their work option, which accounts_create has off by default
 * send, receive and account_representative_set do so by bringing work for the block themselves
 */
TEST (rpc, next_work_requested)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.enable_voting = false; // Leaves the sends below unconfirmed, so the wallet does not receive them on its own
	config.wallets->work_precache_delay = 60s; // Accounts wait for their next work for longer than the test runs
	auto node = add_ipc_enabled_node (system, config);
	auto const rpc_ctx = add_rpc (system, node);
	auto const & genesis = nano::dev::genesis_key;
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (genesis.prv, nano::wallet::next_work::on_demand));

	auto const call = [&] (std::string const & action, std::map<std::string, std::string> const & fields) {
		boost::property_tree::ptree request;
		request.put ("action", action);
		request.put ("wallet", node->wallets.wallet_ids ().front ().to_string ());
		for (auto const & field : fields)
		{
			request.put (field.first, field.second);
		}
		return wait_response (system, rpc_ctx, request);
	};
	auto const parsed = [] (std::string const & text) {
		nano::account account;
		EXPECT_FALSE (account.decode_account (text));
		return account;
	};

	// account_create asks for the next work unless told not to
	auto const created = parsed (call ("account_create", {}).get<std::string> ("account"));
	EXPECT_EQ (1, node->wallets.delayed_work->count (created));
	auto const created_without = parsed (call ("account_create", { { "work", "false" } }).get<std::string> ("account"));
	EXPECT_EQ (0, node->wallets.delayed_work->count (created_without));

	// accounts_create asks for it only when told to
	auto const several = parsed (call ("accounts_create", { { "count", "1" } }).get_child ("accounts").begin ()->second.get<std::string> (""));
	EXPECT_EQ (0, node->wallets.delayed_work->count (several));
	auto const several_with = parsed (call ("accounts_create", { { "count", "1" }, { "work", "true" } }).get_child ("accounts").begin ()->second.get<std::string> (""));
	EXPECT_EQ (1, node->wallets.delayed_work->count (several_with));

	// wallet_add asks for it unless told not to
	auto const added = parsed (call ("wallet_add", { { "key", nano::keypair ().prv.to_string () } }).get<std::string> ("account"));
	EXPECT_EQ (1, node->wallets.delayed_work->count (added));
	auto const added_without = parsed (call ("wallet_add", { { "key", nano::keypair ().prv.to_string () }, { "work", "false" } }).get<std::string> ("account"));
	EXPECT_EQ (0, node->wallets.delayed_work->count (added_without));

	// Each block action asks for it when the wallet generated the block's work, and not when the request brought it
	auto const account = genesis.pub.to_account ();
	auto const own_work = [&] () {
		return nano::to_string_hex (node->work_generate_blocking (node->latest (genesis.pub)).value ());
	};
	auto const sent = call ("send", { { "source", account }, { "destination", account }, { "amount", "1" } }).get<std::string> ("block");
	EXPECT_EQ (1, node->wallets.delayed_work->count (genesis.pub));
	auto const sent_with = call ("send", { { "source", account }, { "destination", account }, { "amount", "1" }, { "work", own_work () } }).get<std::string> ("block");
	EXPECT_EQ (0, node->wallets.delayed_work->count (genesis.pub));
	EXPECT_EQ (1, call ("receive", { { "account", account }, { "block", sent } }).count ("block"));
	EXPECT_EQ (1, node->wallets.delayed_work->count (genesis.pub));
	EXPECT_EQ (1, call ("receive", { { "account", account }, { "block", sent_with }, { "work", own_work () } }).count ("block"));
	EXPECT_EQ (0, node->wallets.delayed_work->count (genesis.pub));
	EXPECT_EQ (1, call ("account_representative_set", { { "account", account }, { "representative", nano::keypair ().pub.to_account () } }).count ("block"));
	EXPECT_EQ (1, node->wallets.delayed_work->count (genesis.pub));
	EXPECT_EQ (1, call ("account_representative_set", { { "account", account }, { "representative", nano::keypair ().pub.to_account () }, { "work", own_work () } }).count ("block"));
	EXPECT_EQ (0, node->wallets.delayed_work->count (genesis.pub));
}

/*
 * wallet_create on a node whose wallet store refuses another wallet for anything but the limit on tables answers that it failed, and does not name a setting to raise
 */
TEST (rpc, wallet_create_refused)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);

	// Destroy the node's only wallet, as nothing may read one while the change to the store below is incomplete
	ASSERT_EQ (1, node->wallets.wallet_count ());
	ASSERT_TRUE (node->wallets.destroy (node->wallets.wallet_ids ().front ()));

	// Make LMDB refuse every further table in the wallet store, as it does next to a main table with integer keys
	{
		auto transaction = node->wallets_backend.tx_begin_write ();
		auto * txn = static_cast<MDB_txn *> (transaction.get_handle ());
		MDB_dbi main_table{};
		ASSERT_EQ (MDB_SUCCESS, mdb_dbi_open (txn, nullptr, MDB_INTEGERKEY, &main_table));

		// The tables that exist are still found by name, as the names go on being compared as text
		ASSERT_EQ (MDB_SUCCESS, mdb_set_compare (txn, main_table, [] (MDB_val const * left, MDB_val const * right) {
			std::string_view const left_name{ static_cast<char const *> (left->mv_data), left->mv_size };
			std::string_view const right_name{ static_cast<char const *> (right->mv_data), right->mv_size };
			return left_name.compare (right_name);
		}));
		transaction.commit ();
	}

	// The request fails with the general reason and gives no wallet id
	boost::property_tree::ptree request;
	request.put ("action", "wallet_create");
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (std::error_code (nano::error_wallet::wallet_create_failed).message (), response.get<std::string> ("error"));
	ASSERT_EQ (0, response.count ("wallet"));
}

/*
 * A wallet id is a hex number, which has no sign, so a request that gives a lone minus sign or a negative number as its wallet id is answered with a bad wallet number error
 */
TEST (rpc, wallet_id_sign)
{
	nano::test::system system;
	auto node = add_ipc_enabled_node (system);
	auto const rpc_ctx = add_rpc (system, node);

	// Neither text reaches the wallet lookup, which would answer that the wallet is not found
	for (std::string const text : { "-", "-5" })
	{
		boost::property_tree::ptree request;
		request.put ("action", "wallet_info");
		request.put ("wallet", text);
		auto const response = wait_response (system, rpc_ctx, request);
		ASSERT_EQ ("Bad wallet number", response.get<std::string> ("error", "")) << "\"" << text << "\"";
	}
}

/*
 * A node that generates no work itself and whose only work peer cannot be connected to, asked for work.
 * The request fails once its time is over, and the error is the answer
 */
TEST (rpc, work_generate_failure)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.work_threads = 0;
	config.work_peers.emplace_back (boost::asio::ip::address_v6::any ().to_string (), /* port */ 0);
	config.work_generator->work_timeout = 1s;
	auto node = add_ipc_enabled_node (system, config);
	auto const rpc_ctx = add_rpc (system, node);

	boost::property_tree::ptree request;
	request.put ("action", "work_generate");
	request.put ("hash", nano::block_hash{ 1 }.to_string ());
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (std::error_code (nano::error_common::failure_work_generation).message (), response.get<std::string> ("error"));
}

/*
 * A node that generates no work itself and whose only work peer cannot be connected to, asked to create a block without work.
 * Creating the block waits for the work, which fails once its time is over, and the error is the answer
 */
TEST (rpc, block_create_work_failure)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.work_threads = 0;
	config.work_peers.emplace_back (boost::asio::ip::address_v6::any ().to_string (), /* port */ 0);
	config.work_generator->work_timeout = 1s;
	auto node = add_ipc_enabled_node (system, config);
	auto const rpc_ctx = add_rpc (system, node);

	// A send from the genesis account, without work
	nano::keypair key;
	boost::property_tree::ptree request;
	request.put ("action", "block_create");
	request.put ("type", "state");
	request.put ("key", nano::dev::genesis_key.prv.to_string ());
	request.put ("account", nano::dev::genesis_key.pub.to_account ());
	request.put ("previous", nano::dev::genesis->hash ().to_string ());
	request.put ("representative", nano::dev::genesis_key.pub.to_account ());
	request.put ("balance", (nano::dev::constants.genesis_amount - nano::Knano_ratio).convert_to<std::string> ());
	request.put ("link", key.pub.to_account ());
	auto response (wait_response (system, rpc_ctx, request));
	ASSERT_EQ (std::error_code (nano::error_common::failure_work_generation).message (), response.get<std::string> ("error"));
}
