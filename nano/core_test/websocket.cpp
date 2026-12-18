#include <nano/core_test/fakes/websocket_client.hpp>
#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/jsonconfig.hpp>
#include <nano/lib/thread_runner.hpp>
#include <nano/lib/work_version.hpp>
#include <nano/messages/messages.hpp>
#include <nano/node/active_elections.hpp>
#include <nano/node/election.hpp>
#include <nano/node/fork_cache.hpp>
#include <nano/node/network.hpp>
#include <nano/node/node_scope_guard.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/online_reps.hpp>
#include <nano/node/scheduler/hinted.hpp>
#include <nano/node/scheduler/optimistic.hpp>
#include <nano/node/scheduler/priority.hpp>
#include <nano/node/telemetry.hpp>
#include <nano/node/transport/fake.hpp>
#include <nano/node/transport/inproc.hpp>
#include <nano/node/vote_processor.hpp>
#include <nano/node/vote_router.hpp>
#include <nano/node/wallet.hpp>
#include <nano/node/websocket.hpp>
#include <nano/secure/election_status.hpp>
#include <nano/test_common/common.hpp>
#include <nano/test_common/network.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/telemetry.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <boost/format.hpp>
#include <boost/property_tree/json_parser.hpp>

#include <array>
#include <chrono>
#include <cstdlib>
#include <future>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace
{
/*
 * A session on a connection the test accepts itself, outside the node's listener, so that the test can hold the session and reach its socket
 * The members are declared so that the acceptor closes before the runner joins and the io_context outlives the listener, the order the node tears them down in
 */
struct standalone_session
{
	explicit standalone_session (nano::node & node) :
		io_ctx{ std::make_shared<boost::asio::io_context> () },
		listener{ std::make_shared<nano::websocket::listener> (*node.config.websocket_config, node.logger, node, node.wallets, *io_ctx, nano::endpoint{ boost::asio::ip::address_v6::loopback (), 0 }) },
		socket{ *io_ctx },
		runner{ io_ctx, node.logger, /* num_threads */ 1 },
		acceptor{ *io_ctx, nano::endpoint{ boost::asio::ip::address_v6::loopback (), 0 } },
		port{ acceptor.local_endpoint ().port () }
	{
		acceptor.async_accept (socket, [this, &node] (boost::system::error_code const & ec) {
			if (!ec)
			{
				native_socket = socket.native_handle ();
				auto accepted = std::make_shared<nano::websocket::session> (listener, std::move (socket), node.logger);
				session = accepted;
				accepted->handshake ();
			}
		});
	}

	std::shared_ptr<boost::asio::io_context> io_ctx;
	std::shared_ptr<nano::websocket::listener> listener;
	socket_type socket;
	// Set when the connection is accepted, so it can be read once the session has handled a message
	std::optional<socket_type::native_handle_type> native_socket;
	std::weak_ptr<nano::websocket::session> session;
	nano::thread_runner runner;
	boost::asio::ip::tcp::acceptor acceptor;
	std::uint16_t const port;
};
}

// Tests clients subscribing multiple times or unsubscribing without a subscription
TEST (websocket, subscription_edge)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node1 (system.add_node (config));

	ASSERT_EQ (0, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));

	auto task = ([config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": true})json");
		ASSERT_TRUE (client.await_ack ());
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
		client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": true})json");
		ASSERT_TRUE (client.await_ack ());
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
		client.send_message (R"json({"action": "unsubscribe", "topic": "confirmation", "ack": true})json");
		ASSERT_TRUE (client.await_ack ());
		EXPECT_EQ (0, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
		client.send_message (R"json({"action": "unsubscribe", "topic": "confirmation", "ack": true})json");
		ASSERT_TRUE (client.await_ack ());
		EXPECT_EQ (0, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
	});
	auto future = std::async (std::launch::async, task);

	ASSERT_TIMELY_EQ (5s, future.wait_for (0s), std::future_status::ready);
}

// Subscribes to block confirmations, confirms a block and then awaits websocket notification
TEST (websocket, confirmation)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node1 (system.add_node (config));

	std::atomic<bool> ack_ready{ false };
	std::atomic<bool> unsubscribed{ false };
	auto task = ([&ack_ready, &unsubscribed, config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": true})json");
		ASSERT_TRUE (client.await_ack ());
		ack_ready = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
		auto response = client.get_response ();
		EXPECT_TRUE (response);
		boost::property_tree::ptree event;
		std::stringstream stream;
		stream << response.value ();
		boost::property_tree::read_json (stream, event);
		EXPECT_EQ (event.get<std::string> ("topic"), "confirmation");
		client.send_message (R"json({"action": "unsubscribe", "topic": "confirmation", "ack": true})json");
		ASSERT_TRUE (client.await_ack ());
		unsubscribed = true;
		EXPECT_FALSE (client.get_response (1s));
	});
	auto future = std::async (std::launch::async, task);

	ASSERT_TIMELY (5s, ack_ready);

	nano::keypair key;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto balance = nano::dev::constants.genesis_amount;
	auto send_amount = node1->online_reps.delta () + 1;
	// Quick-confirm a block, legacy blocks should work without filtering
	{
		nano::block_hash previous (node1->latest (nano::dev::genesis_key.pub));
		balance -= send_amount;
		nano::block_builder builder;
		auto send = builder
					.send ()
					.previous (previous)
					.destination (key.pub)
					.balance (balance)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (previous))
					.build ();
		node1->process_active (send);
	}

	ASSERT_TIMELY (5s, unsubscribed);

	// Quick confirm a state block
	{
		nano::state_block_builder builder;
		nano::block_hash previous (node1->latest (nano::dev::genesis_key.pub));
		balance -= send_amount;
		auto send = builder
					.account (nano::dev::genesis_key.pub)
					.previous (previous)
					.representative (nano::dev::genesis_key.pub)
					.balance (balance)
					.link (key.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (previous))
					.build ();

		node1->process_active (send);
	}

	ASSERT_TIMELY_EQ (5s, future.wait_for (0s), std::future_status::ready);
}

// Tests getting notification of a started election
TEST (websocket, started_election)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node1 = system.add_node (config);

	std::atomic<bool> ack_ready{ false };
	auto task = ([&ack_ready, config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "started_election", "ack": "true"})json");
		EXPECT_TRUE (client.await_ack ());
		ack_ready = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::started_election));
		return client.get_response ();
	});
	auto future = std::async (std::launch::async, task);

	ASSERT_TIMELY (5s, ack_ready);

	// Create election, causing a websocket message to be emitted
	nano::keypair key1;
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key1.pub)
				 .balance (0)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();
	nano::messages::publish publish1{ nano::dev::network_params.network, send1 };
	auto channel1 = std::make_shared<nano::transport::fake::channel> (*node1);
	node1->inbound (publish1, channel1);
	ASSERT_TIMELY (5s, node1->active.election (send1->qualified_root ()));
	ASSERT_TIMELY_EQ (5s, future.wait_for (0s), std::future_status::ready);

	auto response = future.get ();
	ASSERT_TRUE (response);
	boost::property_tree::ptree event;
	std::stringstream stream;
	stream << response.value ();
	boost::property_tree::read_json (stream, event);
	ASSERT_EQ (event.get<std::string> ("topic"), "started_election");
}

// Tests getting notification of an erased election
TEST (websocket, stopped_election)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node1 (system.add_node (config));

	std::atomic<bool> ack_ready{ false };
	auto task = ([&ack_ready, config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "stopped_election", "ack": "true"})json");
		EXPECT_TRUE (client.await_ack ());
		ack_ready = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::stopped_election));
		return client.get_response ();
	});
	auto future = std::async (std::launch::async, task);

	ASSERT_TIMELY (5s, ack_ready);

	// Create election, then erase it, causing a websocket message to be emitted
	nano::keypair key1;
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key1.pub)
				 .balance (0)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();
	nano::messages::publish publish1{ nano::dev::network_params.network, send1 };
	auto channel1 = std::make_shared<nano::transport::fake::channel> (*node1);
	node1->inbound (publish1, channel1);
	ASSERT_TIMELY (5s, node1->active.election (send1->qualified_root ()));
	node1->active.erase (*send1);

	ASSERT_TIMELY_EQ (5s, future.wait_for (0s), std::future_status::ready);

	auto response = future.get ();
	ASSERT_TRUE (response);
	boost::property_tree::ptree event;
	std::stringstream stream;
	stream << response.value ();
	boost::property_tree::read_json (stream, event);
	ASSERT_EQ (event.get<std::string> ("topic"), "stopped_election");
}

// Tests the filtering options of block confirmations
TEST (websocket, confirmation_options)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node1 (system.add_node (config));

	std::atomic<bool> ack_ready{ false };
	auto task1 = ([&ack_ready, config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": "true", "options": {"confirmation_type": "active_quorum", "accounts": ["xrb_invalid"]}})json");
		ASSERT_TRUE (client.await_ack ());
		ack_ready = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
		auto response = client.get_response (1s);
		EXPECT_FALSE (response);
	});
	auto future1 = std::async (std::launch::async, task1);

	ASSERT_TIMELY (5s, ack_ready);

	// Confirm a state block for an in-wallet account
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key;
	auto balance = nano::dev::constants.genesis_amount;
	auto send_amount = node1->online_reps.delta () + 1;
	nano::block_hash previous (node1->latest (nano::dev::genesis_key.pub));
	{
		balance -= send_amount;
		nano::state_block_builder builder;
		auto send = builder
					.account (nano::dev::genesis_key.pub)
					.previous (previous)
					.representative (nano::dev::genesis_key.pub)
					.balance (balance)
					.link (key.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (previous))
					.build ();

		node1->process_active (send);
		previous = send->hash ();
	}

	ASSERT_TIMELY_EQ (5s, future1.wait_for (0s), std::future_status::ready);

	ack_ready = false;
	auto task2 = ([&ack_ready, config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": "true", "options": {"confirmation_type": "active_quorum", "all_local_accounts": "true", "include_election_info": "true"}})json");
		EXPECT_TRUE (client.await_ack ());
		ack_ready = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
		return client.get_response ();
	});
	auto future2 = std::async (std::launch::async, task2);

	ASSERT_TIMELY (10s, ack_ready);

	// Quick-confirm another block
	{
		balance -= send_amount;
		nano::state_block_builder builder;
		auto send = builder
					.account (nano::dev::genesis_key.pub)
					.previous (previous)
					.representative (nano::dev::genesis_key.pub)
					.balance (balance)
					.link (key.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (previous))
					.build ();

		node1->process_active (send);
		previous = send->hash ();
	}

	ASSERT_TIMELY_EQ (5s, future2.wait_for (0s), std::future_status::ready);

	auto response2 = future2.get ();
	ASSERT_TRUE (response2);
	boost::property_tree::ptree event;
	std::stringstream stream;
	stream << response2.value ();
	boost::property_tree::read_json (stream, event);
	ASSERT_EQ (event.get<std::string> ("topic"), "confirmation");
	try
	{
		boost::property_tree::ptree election_info = event.get_child ("message.election_info");
		auto tally (election_info.get<std::string> ("tally"));
		auto final_tally (election_info.get<std::string> ("final"));
		auto time (election_info.get<std::string> ("time"));
		// Duration and request count may be zero on devnet, so we only check that they're present
		ASSERT_EQ (1, election_info.count ("duration"));
		ASSERT_EQ (1, election_info.count ("request_count"));
		ASSERT_EQ (1, election_info.count ("voters"));
		ASSERT_GE (1U, election_info.get<unsigned> ("blocks"));
		// Make sure tally and time are non-zero.
		ASSERT_NE ("0", tally);
		ASSERT_NE ("0", time);
		auto votes_l (election_info.get_child_optional ("votes"));
		ASSERT_FALSE (votes_l.has_value ());
	}
	catch (std::runtime_error const & ex)
	{
		FAIL () << ex.what ();
	}

	ack_ready = false;
	auto task3 = ([&ack_ready, config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": "true", "options": {"confirmation_type": "active_quorum", "all_local_accounts": "true"}})json");
		ASSERT_TRUE (client.await_ack ());
		ack_ready = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
		auto response = client.get_response (1s);
		EXPECT_FALSE (response);
	});
	auto future3 = std::async (std::launch::async, task3);

	ASSERT_TIMELY (5s, ack_ready);

	// Confirm a legacy block
	// When filtering options are enabled, legacy blocks are always filtered
	{
		balance -= send_amount;
		nano::block_builder builder;
		auto send = builder
					.send ()
					.previous (previous)
					.destination (key.pub)
					.balance (balance)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (previous))
					.build ();
		node1->process_active (send);
		previous = send->hash ();
	}

	ASSERT_TIMELY_EQ (5s, future3.wait_for (0s), std::future_status::ready);
}

TEST (websocket, confirmation_options_votes)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node1 (system.add_node (config));

	std::atomic<bool> ack_ready{ false };
	auto task1 = ([&ack_ready, config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": "true", "options": {"confirmation_type": "active_quorum", "include_election_info_with_votes": "true", "include_block": "false"}})json");
		EXPECT_TRUE (client.await_ack ());
		ack_ready = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
		return client.get_response ();
	});
	auto future1 = std::async (std::launch::async, task1);

	ASSERT_TIMELY (10s, ack_ready);

	// Confirm a state block for an in-wallet account
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key;
	auto balance = nano::dev::constants.genesis_amount;
	auto send_amount = node1->config.online_weight_minimum.number () + 1;
	nano::block_hash previous (node1->latest (nano::dev::genesis_key.pub));
	{
		nano::state_block_builder builder;
		balance -= send_amount;
		auto send = builder
					.account (nano::dev::genesis_key.pub)
					.previous (previous)
					.representative (nano::dev::genesis_key.pub)
					.balance (balance)
					.link (key.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (previous))
					.build ();

		node1->process_active (send);
		previous = send->hash ();
	}

	ASSERT_TIMELY_EQ (5s, future1.wait_for (0s), std::future_status::ready);

	auto response1 = future1.get ();
	ASSERT_TRUE (response1);
	boost::property_tree::ptree event;
	std::stringstream stream;
	stream << response1.value ();
	boost::property_tree::read_json (stream, event);
	ASSERT_EQ (event.get<std::string> ("topic"), "confirmation");
	try
	{
		boost::property_tree::ptree election_info = event.get_child ("message.election_info");
		auto tally (election_info.get<std::string> ("tally"));
		auto time (election_info.get<std::string> ("time"));
		// Duration and request count may be zero on devnet, so we only check that they're present
		ASSERT_EQ (1, election_info.count ("duration"));
		ASSERT_EQ (1, election_info.count ("request_count"));
		ASSERT_EQ (1, election_info.count ("voters"));
		ASSERT_GE (1U, election_info.get<unsigned> ("blocks"));
		// Make sure tally and time are non-zero.
		ASSERT_NE ("0", tally);
		ASSERT_NE ("0", time);
		auto votes_l (election_info.get_child_optional ("votes"));
		ASSERT_TRUE (votes_l.has_value ());
		ASSERT_EQ (1, votes_l.value ().size ());
		for (auto & vote : votes_l.value ())
		{
			std::string representative (vote.second.get<std::string> ("representative"));
			ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), representative);
			std::string timestamp (vote.second.get<std::string> ("timestamp"));
			ASSERT_NE ("0", timestamp);
			std::string hash (vote.second.get<std::string> ("hash"));
			ASSERT_EQ (node1->latest (nano::dev::genesis_key.pub).to_string (), hash);
			std::string weight (vote.second.get<std::string> ("weight"));
			ASSERT_EQ (node1->balance (nano::dev::genesis_key.pub).convert_to<std::string> (), weight);
		}
	}
	catch (std::runtime_error const & ex)
	{
		FAIL () << ex.what ();
	}
}

TEST (websocket, confirmation_options_linked_account)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node1 (system.add_node (config));

	std::atomic<bool> ack_ready{ false };
	auto task1 = ([&ack_ready, config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": "true", "options": {"confirmation_type": "active_quorum", "include_block": "true", "include_linked_account": "true"}})json");
		EXPECT_TRUE (client.await_ack ());
		ack_ready = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
		return client.get_response ();
	});
	auto future1 = std::async (std::launch::async, task1);

	ASSERT_TIMELY (10s, ack_ready);

	// Confirm a state block for an in-wallet account
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key;
	auto balance = nano::dev::constants.genesis_amount;
	auto send_amount = node1->config.online_weight_minimum.number () + 1;
	nano::block_hash previous (node1->latest (nano::dev::genesis_key.pub));
	{
		nano::state_block_builder builder;
		balance -= send_amount;
		auto send = builder
					.account (nano::dev::genesis_key.pub)
					.previous (previous)
					.representative (nano::dev::genesis_key.pub)
					.balance (balance)
					.link (key.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (previous))
					.build ();

		node1->process_active (send);
		previous = send->hash ();
	}

	ASSERT_TIMELY_EQ (5s, future1.wait_for (0s), std::future_status::ready);

	auto response1 = future1.get ();
	ASSERT_TRUE (response1);
	boost::property_tree::ptree event;
	std::stringstream stream;
	stream << response1.value ();
	boost::property_tree::read_json (stream, event);
	ASSERT_EQ (event.get<std::string> ("topic"), "confirmation");
	try
	{
		boost::property_tree::ptree block_content = event.get_child ("message.block");
		// Check if linked_account is present
		ASSERT_EQ (1, block_content.count ("linked_account"));
		// Make sure linked_account is non-zero.
		ASSERT_NE ("0", block_content.get<std::string> ("linked_account"));
	}
	catch (std::runtime_error const & ex)
	{
		FAIL () << ex.what ();
	}

	ack_ready = false;
	auto task2 = ([&ack_ready, config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": "true", "options": {"confirmation_type": "active_quorum", "include_block": "true", "include_linked_account": "true"}})json");
		EXPECT_TRUE (client.await_ack ());
		ack_ready = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
		return client.get_response ();
	});
	auto future2 = std::async (std::launch::async, task2);

	ASSERT_TIMELY (10s, ack_ready);

	// Quick-confirm a receive block
	{
		nano::state_block_builder builder;
		balance = send_amount;
		auto open = builder
					.account (key.pub)
					.previous (0)
					.representative (nano::dev::genesis_key.pub)
					.balance (balance)
					.link (previous)
					.sign (key.prv, key.pub)
					.work (*system.work.generate (key.pub))
					.build ();

		node1->process_active (open);
		previous = open->hash ();
	}

	ASSERT_TIMELY_EQ (5s, future2.wait_for (0s), std::future_status::ready);

	auto response2 = future2.get ();
	ASSERT_TRUE (response2);
	boost::property_tree::ptree event2;
	std::stringstream stream2;
	stream2 << response2.value ();
	boost::property_tree::read_json (stream2, event2);
	ASSERT_EQ (event2.get<std::string> ("topic"), "confirmation");
	try
	{
		boost::property_tree::ptree block_content = event2.get_child ("message.block");
		// Check if linked_account is present
		ASSERT_EQ (1, block_content.count ("linked_account"));
		// Make sure linked_account is non-zero.
		ASSERT_NE ("0", block_content.get<std::string> ("linked_account"));
	}
	catch (std::runtime_error const & ex)
	{
		FAIL () << ex.what ();
	}

	ack_ready = false;
	auto task3 = ([&ack_ready, config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": "true", "options": {"confirmation_type": "active_quorum", "include_block": "true", "include_linked_account": "true"}})json");
		EXPECT_TRUE (client.await_ack ());
		ack_ready = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
		return client.get_response ();
	});
	auto future3 = std::async (std::launch::async, task3);

	ASSERT_TIMELY (10s, ack_ready);

	// Quick-confirm a change block
	{
		nano::state_block_builder builder;
		auto change = builder
					  .account (key.pub)
					  .previous (previous)
					  .representative (key.pub)
					  .balance (balance)
					  .link (0)
					  .sign (key.prv, key.pub)
					  .work (*system.work.generate (previous))
					  .build ();

		node1->process_active (change);
	}

	ASSERT_TIMELY_EQ (5s, future3.wait_for (0s), std::future_status::ready);

	auto response3 = future3.get ();
	ASSERT_TRUE (response3);
	boost::property_tree::ptree event3;
	std::stringstream stream3;
	stream3 << response3.value ();
	boost::property_tree::read_json (stream3, event3);
	ASSERT_EQ (event3.get<std::string> ("topic"), "confirmation");
	try
	{
		boost::property_tree::ptree block_content = event3.get_child ("message.block");
		// Check if linked_account is present
		ASSERT_EQ (1, block_content.count ("linked_account"));
		// Make sure linked_account is zero.
		ASSERT_EQ ("0", block_content.get<std::string> ("linked_account"));
	}
	catch (std::runtime_error const & ex)
	{
		FAIL () << ex.what ();
	}
}

TEST (websocket, confirmation_options_sideband)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node1 (system.add_node (config));

	std::atomic<bool> ack_ready{ false };
	auto task1 = ([&ack_ready, config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": "true", "options": {"confirmation_type": "active_quorum", "include_block": "false", "include_sideband_info": "true"}})json");
		EXPECT_TRUE (client.await_ack ());
		ack_ready = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
		return client.get_response ();
	});
	auto future1 = std::async (std::launch::async, task1);

	ASSERT_TIMELY (10s, ack_ready);

	// Confirm a state block for an in-wallet account
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key;
	auto balance = nano::dev::constants.genesis_amount;
	auto send_amount = node1->config.online_weight_minimum.number () + 1;
	nano::block_hash previous (node1->latest (nano::dev::genesis_key.pub));
	{
		nano::state_block_builder builder;
		balance -= send_amount;
		auto send = builder
					.account (nano::dev::genesis_key.pub)
					.previous (previous)
					.representative (nano::dev::genesis_key.pub)
					.balance (balance)
					.link (key.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (previous))
					.build ();

		node1->process_active (send);
		previous = send->hash ();
	}

	ASSERT_TIMELY_EQ (5s, future1.wait_for (0s), std::future_status::ready);

	auto response1 = future1.get ();
	ASSERT_TRUE (response1);
	boost::property_tree::ptree event;
	std::stringstream stream;
	stream << response1.value ();
	boost::property_tree::read_json (stream, event);
	ASSERT_EQ (event.get<std::string> ("topic"), "confirmation");
	try
	{
		boost::property_tree::ptree sideband_info = event.get_child ("message.sideband");
		// Check if height and local_timestamp are present
		ASSERT_EQ (1, sideband_info.count ("height"));
		ASSERT_EQ (1, sideband_info.count ("local_timestamp"));
		// Make sure height and local_timestamp are non-zero.
		ASSERT_NE ("0", sideband_info.get<std::string> ("height"));
		ASSERT_NE ("0", sideband_info.get<std::string> ("local_timestamp"));
	}
	catch (std::runtime_error const & ex)
	{
		FAIL () << ex.what ();
	}
}

// Tests updating options of block confirmations
TEST (websocket, confirmation_options_update)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node1 (system.add_node (config));

	std::atomic<bool> added{ false };
	std::atomic<bool> deleted{ false };
	auto task = ([&added, &deleted, config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		// Subscribe initially with empty options, everything will be filtered
		client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": "true", "options": {}})json");
		ASSERT_TRUE (client.await_ack ());
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
		// Now update filter with an account and wait for a response
		std::string add_message = boost::str (boost::format (R"json({"action": "update", "topic": "confirmation", "ack": "true", "options": {"accounts_add": ["%1%"]}})json") % nano::dev::genesis_key.pub.to_account ());
		client.send_message (add_message);
		ASSERT_TRUE (client.await_ack ());
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
		added = true;
		EXPECT_TRUE (client.get_response ());
		// Update the filter again, removing the account
		std::string delete_message = boost::str (boost::format (R"json({"action": "update", "topic": "confirmation", "ack": "true", "options": {"accounts_del": ["%1%"]}})json") % nano::dev::genesis_key.pub.to_account ());
		client.send_message (delete_message);
		ASSERT_TRUE (client.await_ack ());
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
		deleted = true;
		EXPECT_FALSE (client.get_response (1s));
	});
	auto future = std::async (std::launch::async, task);

	// Wait for update acknowledgement
	ASSERT_TIMELY (5s, added);

	// Confirm a block
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key;
	nano::state_block_builder builder;
	auto previous (node1->latest (nano::dev::genesis_key.pub));
	auto send = builder
				.account (nano::dev::genesis_key.pub)
				.previous (previous)
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (previous))
				.build ();

	node1->process_active (send);

	// Wait for delete acknowledgement
	ASSERT_TIMELY (5s, deleted);

	// Confirm another block
	previous = send->hash ();
	auto send2 = builder
				 .make_block ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (previous)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 2 * nano::Knano_ratio)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (previous))
				 .build ();

	node1->process_active (send2);

	ASSERT_TIMELY_EQ (5s, future.wait_for (0s), std::future_status::ready);
}

// Subscribes to votes, sends a block and awaits websocket notification of a vote arrival
TEST (websocket, vote)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node1 (system.add_node (config));

	std::atomic<bool> ack_ready{ false };
	auto task = ([&ack_ready, config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "vote", "ack": true})json");
		EXPECT_TRUE (client.await_ack ());
		ack_ready = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::vote));
		return client.get_response ();
	});
	auto future = std::async (std::launch::async, task);

	ASSERT_TIMELY (5s, ack_ready);

	// Quick-confirm a block
	nano::keypair key;
	nano::state_block_builder builder;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::block_hash previous (node1->latest (nano::dev::genesis_key.pub));
	auto send = builder
				.account (nano::dev::genesis_key.pub)
				.previous (previous)
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - (node1->online_reps.delta () + 1))
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (previous))
				.build ();

	node1->process_active (send);

	ASSERT_TIMELY_EQ (5s, future.wait_for (0s), std::future_status::ready);

	auto response = future.get ();
	ASSERT_TRUE (response);
	boost::property_tree::ptree event;
	std::stringstream stream;
	stream << response.value ();
	boost::property_tree::read_json (stream, event);
	ASSERT_EQ (event.get<std::string> ("topic"), "vote");
	auto message_contents = event.get_child ("message");
	ASSERT_EQ (message_contents.count ("account"), 1);
	ASSERT_EQ (message_contents.count ("signature"), 1);
	ASSERT_EQ (message_contents.count ("sequence"), 1);
	ASSERT_EQ (message_contents.count ("timestamp"), 1);
	ASSERT_EQ (message_contents.count ("duration"), 1);
	ASSERT_EQ (message_contents.count ("blocks"), 1);
	ASSERT_EQ (message_contents.count ("type"), 1);

	nano::signature signature;
	std::string signature_text (message_contents.get<std::string> ("signature"));
	ASSERT_EQ (signature_text.size (), 128);
	ASSERT_FALSE (signature.decode_hex (signature_text));
}

// Tests vote subscription options - vote type
TEST (websocket, vote_options_type)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node1 (system.add_node (config));

	std::atomic<bool> ack_ready{ false };
	auto task = ([&ack_ready, config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "vote", "ack": true, "options": {"include_replays": "true", "include_indeterminate": "false"}})json");
		EXPECT_TRUE (client.await_ack ());
		ack_ready = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::vote));
		return client.get_response ();
	});
	auto future = std::async (std::launch::async, task);

	ASSERT_TIMELY (5s, ack_ready);

	// Custom made votes for simplicity
	auto vote = nano::test::make_vote (nano::dev::genesis_key, { nano::dev::genesis }, 0, 0);
	nano::websocket::message_builder builder{ node1->ledger };
	auto msg (builder.vote_received (vote, nano::vote_code::replay));
	node1->websocket.server->broadcast (msg);

	ASSERT_TIMELY_EQ (5s, future.wait_for (0s), std::future_status::ready);

	auto response = future.get ();
	ASSERT_TRUE (response);
	boost::property_tree::ptree event;
	std::stringstream stream;
	stream << response.value ();
	boost::property_tree::read_json (stream, event);
	auto message_contents = event.get_child ("message");
	ASSERT_EQ (1, message_contents.count ("type"));
	ASSERT_EQ ("replay", message_contents.get<std::string> ("type"));
}

// Tests vote subscription options - list of representatives
TEST (websocket, vote_options_representatives)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node1 (system.add_node (config));

	std::atomic<bool> ack_ready{ false };
	auto task1 = ([&ack_ready, config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		std::string message = boost::str (boost::format (R"json({"action": "subscribe", "topic": "vote", "ack": "true", "options": {"representatives": ["%1%"]}})json") % nano::dev::genesis_key.pub.to_account ());
		client.send_message (message);
		ASSERT_TRUE (client.await_ack ());
		ack_ready = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::vote));
		auto response = client.get_response ();
		EXPECT_TRUE (response);
		boost::property_tree::ptree event;
		std::stringstream stream;
		stream << response.value ();
		boost::property_tree::read_json (stream, event);
		EXPECT_EQ (event.get<std::string> ("topic"), "vote");
	});
	auto future1 = std::async (std::launch::async, task1);

	ASSERT_TIMELY (5s, ack_ready);

	// Quick-confirm a block
	nano::keypair key;
	auto balance = nano::dev::constants.genesis_amount;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto send_amount = node1->online_reps.delta () + 1;
	auto confirm_block = [&] () {
		nano::block_hash previous (node1->latest (nano::dev::genesis_key.pub));
		balance -= send_amount;
		nano::state_block_builder builder;
		auto send = builder
					.account (nano::dev::genesis_key.pub)
					.previous (previous)
					.representative (nano::dev::genesis_key.pub)
					.balance (balance)
					.link (key.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (previous))
					.build ();
		node1->process_active (send);
	};
	confirm_block ();

	ASSERT_TIMELY_EQ (5s, future1.wait_for (0s), std::future_status::ready);

	ack_ready = false;
	auto task2 = ([&ack_ready, config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "vote", "ack": "true", "options": {"representatives": ["xrb_invalid"]}})json");
		ASSERT_TRUE (client.await_ack ());
		ack_ready = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::vote));
		auto response = client.get_response ();
		// A list of invalid representatives is the same as no filter
		EXPECT_TRUE (response);
	});
	auto future2 = std::async (std::launch::async, task2);

	// Wait for the subscription to be acknowledged
	ASSERT_TIMELY (5s, ack_ready);

	// Confirm another block
	confirm_block ();

	ASSERT_TIMELY_EQ (5s, future2.wait_for (0s), std::future_status::ready);
}

// Test client subscribing to notifications for work generation
TEST (websocket, work)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node1 (system.add_node (config));

	ASSERT_EQ (0, node1->websocket.server->subscriber_count (nano::websocket::topic::work));

	// Subscribe to work and wait for response asynchronously
	std::atomic<bool> ack_ready{ false };
	auto task = ([&ack_ready, config, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "work", "ack": true})json");
		EXPECT_TRUE (client.await_ack ());
		ack_ready = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::work));
		return client.get_response ();
	});
	auto future = std::async (std::launch::async, task);

	// Wait for acknowledge
	ASSERT_TIMELY (5s, ack_ready);
	ASSERT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::work));

	// Generate work
	nano::block_hash hash{ 1 };
	auto work (node1->work_generate_blocking (hash));
	ASSERT_TRUE (work.has_value ());

	// Wait for the work notification
	ASSERT_TIMELY_EQ (5s, future.wait_for (0s), std::future_status::ready);

	// Check the work notification message
	auto response = future.get ();
	ASSERT_TRUE (response);
	std::stringstream stream;
	stream << response.value ();
	boost::property_tree::ptree event;
	boost::property_tree::read_json (stream, event);
	ASSERT_EQ (event.get<std::string> ("topic"), "work");

	auto & contents = event.get_child ("message");
	ASSERT_EQ (contents.get<std::string> ("success"), "true");
	ASSERT_LT (contents.get<unsigned> ("duration"), 10000U);

	ASSERT_EQ (1, contents.count ("request"));
	auto & request = contents.get_child ("request");
	ASSERT_EQ (request.get<std::string> ("version"), nano::to_string (nano::work_version::work_1));
	ASSERT_EQ (request.get<std::string> ("hash"), hash.to_string ());
	ASSERT_EQ (request.get<std::string> ("difficulty"), nano::to_string_hex (node1->default_difficulty (nano::work_version::work_1)));
	ASSERT_EQ (request.get<double> ("multiplier"), 1.0);

	ASSERT_EQ (1, contents.count ("result"));
	auto & result = contents.get_child ("result");
	uint64_t result_difficulty;
	nano::from_string_hex (result.get<std::string> ("difficulty"), result_difficulty);
	ASSERT_GE (result_difficulty, node1->default_difficulty (nano::work_version::work_1));
	ASSERT_NEAR (result.get<double> ("multiplier"), nano::difficulty::to_multiplier (result_difficulty, node1->default_difficulty (nano::work_version::work_1)), 1e-6);
	ASSERT_EQ (result.get<std::string> ("work"), nano::to_string_hex (work.value ()));

	ASSERT_EQ (1, contents.count ("bad_peers"));
	auto & bad_peers = contents.get_child ("bad_peers");
	ASSERT_TRUE (bad_peers.empty ());

	ASSERT_EQ (contents.get<std::string> ("reason"), "");
}

// Tests sending keepalive
TEST (websocket, ws_keepalive)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node1 (system.add_node (config));

	auto task = ([&node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "ping"})json");
		ASSERT_TRUE (client.await_ack ());
	});
	auto future = std::async (std::launch::async, task);

	ASSERT_TIMELY_EQ (5s, future.wait_for (0s), std::future_status::ready);
}

// Tests sending telemetry
TEST (websocket, telemetry)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	nano::node_flags node_flags;
	auto node1 (system.add_node (config, node_flags));
	config.peering_port = system.get_available_port ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node2 (system.add_node (config, node_flags));

	std::atomic<bool> done{ false };
	auto task = ([config = node1->config, &node1, &done] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "telemetry", "ack": true})json");
		EXPECT_TRUE (client.await_ack ());
		done = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::telemetry));
		return client.get_response ();
	});

	auto future = std::async (std::launch::async, task);

	ASSERT_TIMELY (10s, done);

	auto channel = node1->network.find_node_id (node2->get_node_id ());
	ASSERT_NE (channel, nullptr);
	ASSERT_TIMELY (5s, node1->telemetry.get_telemetry (channel->get_remote_endpoint ()));

	ASSERT_TIMELY_EQ (10s, future.wait_for (0s), std::future_status::ready);

	// Check the telemetry notification message
	auto response = future.get ();

	std::stringstream stream;
	stream << response.value ();
	boost::property_tree::ptree event;
	boost::property_tree::read_json (stream, event);
	ASSERT_EQ (event.get<std::string> ("topic"), "telemetry");

	auto & contents = event.get_child ("message");
	nano::jsonconfig telemetry_contents (contents);
	nano::messages::telemetry_data telemetry_data;
	telemetry_data.deserialize_json (telemetry_contents, false);

	ASSERT_TRUE (nano::test::compare_telemetry (telemetry_data, *node2));

	auto channel2 = node2->network.find_node_id (node1->get_node_id ());
	ASSERT_NE (channel2, nullptr);

	ASSERT_EQ (contents.get<std::string> ("address"), channel2->get_local_endpoint ().address ().to_string ());
	ASSERT_EQ (contents.get<uint16_t> ("port"), channel2->get_local_endpoint ().port ());

	// Other node should have no subscribers
	EXPECT_EQ (0, node2->websocket.server->subscriber_count (nano::websocket::topic::telemetry));
}

TEST (websocket, new_unconfirmed_block)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node1 (system.add_node (config));

	std::atomic<bool> ack_ready{ false };
	auto task = ([&ack_ready, config, node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "new_unconfirmed_block", "ack": "true"})json");
		EXPECT_TRUE (client.await_ack ());
		ack_ready = true;
		EXPECT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::new_unconfirmed_block));
		return client.get_response ();
	});
	auto future = std::async (std::launch::async, task);

	ASSERT_TIMELY (5s, ack_ready);

	nano::state_block_builder builder;
	// Process a new block
	auto send1 = builder
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();

	ASSERT_EQ (nano::block_status::progress, node1->process_local (send1).value ());

	ASSERT_TIMELY_EQ (5s, future.wait_for (0s), std::future_status::ready);

	// Check the response
	std::optional<std::string> response = future.get ();
	ASSERT_TRUE (response);
	std::stringstream stream;
	stream << response.value ();
	boost::property_tree::ptree event;
	boost::property_tree::read_json (stream, event);
	ASSERT_EQ (event.get<std::string> ("topic"), "new_unconfirmed_block");
	ASSERT_EQ (event.get<std::string> ("hash"), send1->hash ().to_string ());

	auto message_contents = event.get_child ("message");
	ASSERT_EQ ("state", message_contents.get<std::string> ("type"));
	ASSERT_EQ ("send", message_contents.get<std::string> ("subtype"));
}

// Test verifying that multiple subscribers with different options receive messages with their correct
// individual settings applied (specifically targeting the bug that was fixed)
TEST (websocket, confirmation_options_independent)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node1 (system.add_node (config));

	// First prepare a block we'll confirm later
	nano::keypair key;
	nano::state_block_builder builder;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto prev_balance = nano::dev::constants.genesis_amount;
	auto send_amount = node1->online_reps.delta () + 1;
	auto new_balance = prev_balance - send_amount;
	nano::block_hash previous (node1->latest (nano::dev::genesis_key.pub));

	auto send = builder
				.account (nano::dev::genesis_key.pub)
				.previous (previous)
				.representative (nano::dev::genesis_key.pub)
				.balance (new_balance)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (previous))
				.build ();

	// Set up two concurrent tasks to subscribe with different options and wait for responses
	std::atomic<bool> client1_done{ false };
	std::atomic<bool> client2_done{ false };
	std::optional<std::string> client1_response;
	std::optional<std::string> client2_response;

	// Client 1: Subscribe with include_block = true but no sideband
	auto client1_task = ([&client1_done, &client1_response, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": "true", "options": {"include_block": "true", "include_sideband_info": "false"}})json");
		ASSERT_TRUE (client.await_ack ());
		auto response = client.get_response ();
		client1_response = response;
		client1_done = true;
	});

	// Client 2: Subscribe with include_block = true AND include_sideband_info = true
	auto client2_task = ([&client2_done, &client2_response, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": "true", "options": {"include_block": "true", "include_sideband_info": "true"}})json");
		ASSERT_TRUE (client.await_ack ());
		auto response = client.get_response ();
		client2_response = response;
		client2_done = true;
	});

	// Start both client tasks concurrently
	auto future1 = std::async (std::launch::async, client1_task);
	auto future2 = std::async (std::launch::async, client2_task);

	// Wait for both clients to be set up (both awaiting notifications)
	ASSERT_TIMELY (5s, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation) == 2);

	// Now process the block to trigger notifications to both clients
	node1->process_active (send);

	// Wait for both clients to receive their responses
	ASSERT_TIMELY (5s, client1_done && client2_done);

	// Verify both clients got responses
	ASSERT_TRUE (client1_response.has_value ());
	ASSERT_TRUE (client2_response.has_value ());

	// Parse and check client1 response (should have block but no sideband)
	boost::property_tree::ptree event1;
	std::stringstream stream1;
	stream1 << client1_response.value ();
	boost::property_tree::read_json (stream1, event1);
	ASSERT_EQ (event1.get<std::string> ("topic"), "confirmation");

	auto & message1 = event1.get_child ("message");
	ASSERT_EQ (1, message1.count ("block"));
	ASSERT_EQ (0, message1.count ("sideband"));

	// Parse and check client2 response (should have both block AND sideband)
	boost::property_tree::ptree event2;
	std::stringstream stream2;
	stream2 << client2_response.value ();
	boost::property_tree::read_json (stream2, event2);
	ASSERT_EQ (event2.get<std::string> ("topic"), "confirmation");

	auto & message2 = event2.get_child ("message");
	ASSERT_EQ (1, message2.count ("block"));

	// With the old caching code, this would fail because client2 would receive the same
	// message as client1 (with no sideband info) despite requesting it
	ASSERT_EQ (1, message2.count ("sideband"));

	// Verify sideband contains expected fields
	auto & sideband = message2.get_child ("sideband");
	ASSERT_EQ (1, sideband.count ("height"));
	ASSERT_EQ (1, sideband.count ("local_timestamp"));
}

/*
 * A client keeps replacing and dropping its confirmation subscription while confirmations are being broadcast
 * Once it settles, the next confirmation it receives is formatted with its final options
 */
TEST (websocket, confirmation_resubscribe_during_broadcast)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node1 (system.add_node (config));

	// Client churns through confirmation subscriptions, then settles on the final options and waits for one confirmation
	std::atomic<bool> subscribed{ false };
	auto task = ([&subscribed, &node1] () {
		fake_websocket_client client (node1->websocket.server->listening_port ().value ());

		// Each round subscribes, swaps the options and unsubscribes again, these options only pass inactive confirmations
		for (int i = 0; i < 200; ++i)
		{
			client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "options": {"confirmation_type": "inactive", "include_block": "false"}})json");
			client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "options": {"confirmation_type": "inactive", "include_election_info": "true"}})json");
			client.send_message (R"json({"action": "unsubscribe", "topic": "confirmation"})json");
		}

		// The session handles messages in order, so the ack of the final subscription also marks the end of the churn
		client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": true, "options": {"confirmation_type": "active_confirmation_height", "include_block": "false", "include_sideband_info": "true"}})json");
		EXPECT_TRUE (client.await_ack ());
		subscribed = true;
		return client.get_response ();
	});
	auto future = std::async (std::launch::async, task);

	// Broadcast quorum confirmations of the genesis block while the client churns, none of them pass its options
	// The pause between broadcasts leaves the session room to handle the client's messages
	nano::block_confirmation_info confirmation{
		.status = { .winner = nano::dev::genesis },
		.type = nano::confirmation_type::active_confirmed_quorum,
		.account = nano::dev::genesis_key.pub,
	};
	auto const deadline = std::chrono::steady_clock::now () + 10s;
	while (!subscribed)
	{
		ASSERT_LT (std::chrono::steady_clock::now (), deadline);
		node1->websocket.server->broadcast_confirmation (confirmation, "");
		std::this_thread::sleep_for (100us);
	}

	// The churn left the subscriber count balanced, only the final subscription is counted
	ASSERT_EQ (1, node1->websocket.server->subscriber_count (nano::websocket::topic::confirmation));

	// A confirmation that passes the final options reaches the client
	confirmation.type = nano::confirmation_type::active_confirmation_height;
	node1->websocket.server->broadcast_confirmation (confirmation, "");
	ASSERT_TIMELY_EQ (5s, future.wait_for (0s), std::future_status::ready);

	// The message is formatted with the final options: sideband included, block left out
	auto response = future.get ();
	ASSERT_TRUE (response);
	boost::property_tree::ptree event;
	std::stringstream stream;
	stream << response.value ();
	boost::property_tree::read_json (stream, event);
	ASSERT_EQ (event.get<std::string> ("topic"), "confirmation");
	auto & message = event.get_child ("message");
	ASSERT_EQ ("active_confirmation_height", message.get<std::string> ("confirmation_type"));
	ASSERT_EQ (0, message.count ("block"));
	ASSERT_EQ (1, message.count ("sideband"));
}

/*
 * A session still held by a pending handler when the io threads stop is only destroyed with the io_context
 * The node releases the listener before that, so the session keeps it alive until it has removed its subscriptions
 */
TEST (websocket, session_outlives_listener)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// The io_context is declared before the listener so it is destroyed after it, the order the node destroys them in
	auto io_ctx = std::make_shared<boost::asio::io_context> ();
	auto listener = std::make_shared<nano::websocket::listener> (*node.config.websocket_config, node.logger, node, node.wallets, *io_ctx, nano::endpoint{ boost::asio::ip::address_v6::loopback (), 0 });
	std::weak_ptr<nano::websocket::listener> weak_listener{ listener };

	// Declared before the acceptor, so an early exit closes the acceptor and cancels its accept before the runner joins
	socket_type socket{ *io_ctx };
	nano::thread_runner runner{ io_ctx, node.logger, /* num_threads */ 1 };

	// Accept one connection into a session, leaving the listener's own accept loop off since it would hold the listener too
	boost::asio::ip::tcp::acceptor acceptor{ *io_ctx, nano::endpoint{ boost::asio::ip::address_v6::loopback (), 0 } };
	acceptor.async_accept (socket, [&socket, &listener, &node] (boost::system::error_code const & ec) {
		if (!ec)
		{
			std::make_shared<nano::websocket::session> (listener, std::move (socket), node.logger)->handshake ();
		}
	});

	// The client subscribes and stays connected, so its session waits on a read
	fake_websocket_client client (acceptor.local_endpoint ().port ());
	client.send_message (R"json({"action": "subscribe", "topic": "confirmation"})json");
	ASSERT_TIMELY_EQ (5s, 1, listener->subscriber_count (nano::websocket::topic::confirmation));

	// Stop the io thread with the read still pending, as node shutdown does
	runner.abort ();
	runner.join ();

	// Without the test's reference the listener is left to the session, which the io_context destroys at the end of the test
	listener.reset ();
	ASSERT_FALSE (weak_listener.expired ());
}

/*
 * Stopping the node closes its sessions without waiting for the clients to answer
 * A connected client that never reads, and so never answers the close, must not hold up node shutdown
 */
TEST (websocket, stop_with_unresponsive_client)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node = system.add_node (config);

	// Declared before the client, so an early exit disconnects the client before waiting for the stop to finish
	std::future<void> stop;

	// The client subscribes and then reads nothing more
	fake_websocket_client client (node->websocket.server->listening_port ().value ());
	client.send_message (R"json({"action": "subscribe", "topic": "confirmation"})json");
	ASSERT_TIMELY_EQ (5s, 1, node->websocket.server->subscriber_count (nano::websocket::topic::confirmation));

	// The server starts closing the session, and the close frame reaches the client, which never answers it
	node->websocket.server->stop ();
	ASSERT_TIMELY (5s, client.available () > 0);

	// The node stops all the same
	stop = std::async (std::launch::async, [&node] () { node->stop (); });
	ASSERT_TIMELY_EQ (5s, stop.wait_for (0s), std::future_status::ready);
	stop.get ();
}

/*
 * Stopping the server drops a connection whose websocket upgrade has not completed
 * There is no websocket to close on such a connection yet, so the server must not begin a closing handshake there
 */
TEST (websocket, stop_during_upgrade)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node = system.add_node (config);

	// A client connects but never sends the upgrade request
	boost::asio::io_context client_ctx;
	boost::asio::ip::tcp::socket client{ client_ctx };
	client.connect (nano::endpoint{ boost::asio::ip::address_v6::loopback (), node->websocket.server->listening_port ().value () });

	// Connections are accepted in order, so once a later client has upgraded, the first connection is waiting for its own upgrade
	fake_websocket_client later_client (node->websocket.server->listening_port ().value ());

	// The server stops while the first connection waits for the upgrade
	node->websocket.server->stop ();

	// The connection ends without the server sending anything
	std::optional<boost::system::error_code> result;
	std::array<char, 1> buffer{};
	client.async_read_some (boost::asio::buffer (buffer), [&result] (boost::system::error_code const & ec, std::size_t) {
		result = ec;
	});
	client_ctx.run_for (5s);
	ASSERT_TRUE (result.has_value ());
	ASSERT_TRUE (result->failed ());
}

/*
 * Stopping the server closes each open session with a closing handshake that the client can complete
 */
TEST (websocket, stop_closes_sessions)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node = system.add_node (config);

	// The client subscribes, so its session is open
	fake_websocket_client client (node->websocket.server->listening_port ().value ());
	client.send_message (R"json({"action": "subscribe", "topic": "confirmation"})json");
	ASSERT_TIMELY_EQ (5s, 1, node->websocket.server->subscriber_count (nano::websocket::topic::confirmation));

	// The client waits for the close while the server stops
	auto closed = std::async (std::launch::async, [&client] () { return client.await_close (); });
	node->websocket.server->stop ();
	ASSERT_TIMELY_EQ (5s, closed.wait_for (0s), std::future_status::ready);

	// The close carries the server's reason, and the session ends with it
	auto reason = closed.get ();
	ASSERT_TRUE (reason.has_value ());
	ASSERT_EQ (boost::beast::websocket::close_code::normal, reason->code);
	ASSERT_EQ ("Shutting down", std::string_view (reason->reason.data (), reason->reason.size ()));
	ASSERT_TIMELY_EQ (5s, 0, node->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
}

/*
 * A connection that does not complete its upgrade within the handshake timeout is dropped
 */
TEST (websocket, upgrade_timeout)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	config.websocket_config->handshake_timeout = 1s;
	auto node = system.add_node (config);

	// A client connects but never sends the upgrade request
	boost::asio::io_context client_ctx;
	boost::asio::ip::tcp::socket client{ client_ctx };
	client.connect (nano::endpoint{ boost::asio::ip::address_v6::loopback (), node->websocket.server->listening_port ().value () });

	// Once the timeout passes, the connection ends without the server sending anything
	std::optional<boost::system::error_code> result;
	std::array<char, 1> buffer{};
	client.async_read_some (boost::asio::buffer (buffer), [&result] (boost::system::error_code const & ec, std::size_t) {
		result = ec;
	});
	client_ctx.run_for (5s);
	ASSERT_TRUE (result.has_value ());
	ASSERT_TRUE (result->failed ());
}

/*
 * A session that receives nothing for the idle timeout, not even a reply to the server's ping, is closed
 */
TEST (websocket, idle_timeout_unanswered)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	config.websocket_config->idle_timeout = 2s;
	auto node = system.add_node (config);

	// The client subscribes and then reads nothing more, so it never answers a ping
	fake_websocket_client client (node->websocket.server->listening_port ().value ());
	client.send_message (R"json({"action": "subscribe", "topic": "confirmation"})json");
	ASSERT_TIMELY_EQ (5s, 1, node->websocket.server->subscriber_count (nano::websocket::topic::confirmation));

	// The server pings once half the timeout has passed in silence, and closes the session when the rest passes too
	ASSERT_TIMELY_EQ (10s, 0, node->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
}

/*
 * A quiet client that answers the server's pings keeps its session past the idle timeout
 */
TEST (websocket, idle_timeout_answered)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	config.websocket_config->idle_timeout = 2s;
	auto node = system.add_node (config);

	// The client subscribes and sends nothing more
	fake_websocket_client client (node->websocket.server->listening_port ().value ());
	client.send_message (R"json({"action": "subscribe", "topic": "confirmation"})json");
	ASSERT_TIMELY_EQ (5s, 1, node->websocket.server->subscriber_count (nano::websocket::topic::confirmation));

	// Reading for twice the timeout, the client answers the pings it gets, and its connection and subscription stay
	auto pings = client.answer_pings (4s);
	ASSERT_TRUE (pings.has_value ());
	ASSERT_LE (1, pings.value ());
	ASSERT_EQ (1, node->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
}

/*
 * A client that never answers the server's close is dropped once the handshake timeout passes
 */
TEST (websocket, close_timeout)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	config.websocket_config->handshake_timeout = 1s;
	auto node = system.add_node (config);

	// The client subscribes and then reads nothing more
	fake_websocket_client client (node->websocket.server->listening_port ().value ());
	client.send_message (R"json({"action": "subscribe", "topic": "confirmation"})json");
	ASSERT_TIMELY_EQ (5s, 1, node->websocket.server->subscriber_count (nano::websocket::topic::confirmation));

	// The server starts closing the session, and the close frame reaches the client, which never answers it
	node->websocket.server->stop ();
	ASSERT_TIMELY (5s, client.available () > 0);

	// The session ends once the timeout passes
	ASSERT_TIMELY_EQ (5s, 0, node->websocket.server->subscriber_count (nano::websocket::topic::confirmation));
}

/*
 * With the handshake timeout disabled, a close the server starts waits for the client however long it takes
 * The idle timeout, which only applies to an open session, must not end that close either
 */
TEST (websocket, close_without_timeout)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	config.websocket_config->handshake_timeout = 0s;
	config.websocket_config->idle_timeout = 2s;
	auto node = system.add_node (config);

	// The client subscribes and then reads nothing more
	fake_websocket_client client (node->websocket.server->listening_port ().value ());
	client.send_message (R"json({"action": "subscribe", "topic": "confirmation"})json");
	ASSERT_TIMELY_EQ (5s, 1, node->websocket.server->subscriber_count (nano::websocket::topic::confirmation));

	// The server starts closing the session, and the close frame reaches the client, which never answers it
	node->websocket.server->stop ();
	ASSERT_TIMELY (5s, client.available () > 0);

	// Well past the idle timeout, the session still waits for the client
	ASSERT_NEVER (3s, node->websocket.server->subscriber_count (nano::websocket::topic::confirmation) == 0);
}

/*
 * An election can confirm with a copy of its block taken from the fork cache as its winner, and that copy has no sideband
 * A subscriber still gets the send subtype, the linked account and the sideband of the block as the ledger holds it
 */
TEST (websocket, confirmation_fork_cache_send)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto & node = *system.add_node (config);

	// The client asks for the block with its linked account, and for the sideband
	// Its wait for the confirmation covers the election setup below, so it stretches with the test deadlines
	auto const deadline = std::chrono::duration_cast<std::chrono::seconds> (20s * nano::test::deadline_scaling_factor ());
	std::atomic<bool> subscribed{ false };
	auto task = ([&subscribed, &node, deadline] () {
		fake_websocket_client client (node.websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": true, "options": {"confirmation_type": "active_quorum", "include_block": "true", "include_linked_account": "true", "include_sideband_info": "true"}})json");
		EXPECT_TRUE (client.await_ack ());
		subscribed = true;
		return client.get_response (deadline);
	});
	auto future = std::async (std::launch::async, task);
	ASSERT_TIMELY (5s, subscribed);

	nano::keypair key;
	nano::block_builder builder;
	auto send = builder.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();

	// A copy without sideband waits in the fork cache, as a block first seen as a fork would
	node.fork_cache.put (send->clone ());

	// The block enters the ledger, and its election swaps the ledger copy for the cached one
	node.process_active (send);
	std::shared_ptr<nano::election> election;
	ASSERT_TIMELY (5s, (election = node.active.election (send->qualified_root ())) != nullptr);
	ASSERT_TIMELY (5s, !election->winner ()->has_sideband ());

	// A final vote from genesis confirms the election with the cached copy as its winner
	node.vote_processor.vote (nano::test::make_final_vote (nano::dev::genesis_key, { send }), std::make_shared<nano::transport::inproc::channel> (node, node));
	ASSERT_TIMELY_EQ (10s, future.wait_for (0s), std::future_status::ready);

	// The message describes the block as the ledger holds it
	auto response = future.get ();
	ASSERT_TRUE (response);
	boost::property_tree::ptree event;
	std::stringstream stream;
	stream << response.value ();
	boost::property_tree::read_json (stream, event);
	ASSERT_EQ ("confirmation", event.get<std::string> ("topic"));
	auto & message = event.get_child ("message");
	ASSERT_EQ (send->hash ().to_string (), message.get<std::string> ("hash"));
	ASSERT_EQ ("send", message.get<std::string> ("block.subtype"));
	ASSERT_EQ (key.pub.to_account (), message.get<std::string> ("block.linked_account"));
	ASSERT_EQ ("2", message.get<std::string> ("sideband.height"));
	ASSERT_NE ("0", message.get<std::string> ("sideband.local_timestamp"));
}

/*
 * The same route for a block that is not a send, whose subtype is read from the winner rather than given with the confirmation
 * A change confirmed with the cached copy as its winner still reaches the subscriber with its subtype, linked account and sideband
 */
TEST (websocket, confirmation_fork_cache_change)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto & node = *system.add_node (config);

	// The client asks for the block with its linked account, and for the sideband
	// Its wait for the confirmation covers the election setup below, so it stretches with the test deadlines
	auto const deadline = std::chrono::duration_cast<std::chrono::seconds> (20s * nano::test::deadline_scaling_factor ());
	std::atomic<bool> subscribed{ false };
	auto task = ([&subscribed, &node, deadline] () {
		fake_websocket_client client (node.websocket.server->listening_port ().value ());
		client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": true, "options": {"confirmation_type": "active_quorum", "include_block": "true", "include_linked_account": "true", "include_sideband_info": "true"}})json");
		EXPECT_TRUE (client.await_ack ());
		subscribed = true;
		return client.get_response (deadline);
	});
	auto future = std::async (std::launch::async, task);
	ASSERT_TIMELY (5s, subscribed);

	// Genesis stays its own representative, so the change leaves the weight of its vote intact
	nano::block_builder builder;
	auto change = builder.state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (nano::dev::genesis->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (nano::dev::constants.genesis_amount)
				  .link (0)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*system.work.generate (nano::dev::genesis->hash ()))
				  .build ();

	// A copy without sideband waits in the fork cache, as a block first seen as a fork would
	node.fork_cache.put (change->clone ());

	// The block enters the ledger, and its election swaps the ledger copy for the cached one
	node.process_active (change);
	std::shared_ptr<nano::election> election;
	ASSERT_TIMELY (5s, (election = node.active.election (change->qualified_root ())) != nullptr);
	ASSERT_TIMELY (5s, !election->winner ()->has_sideband ());

	// A final vote from genesis confirms the election with the cached copy as its winner
	node.vote_processor.vote (nano::test::make_final_vote (nano::dev::genesis_key, { change }), std::make_shared<nano::transport::inproc::channel> (node, node));
	ASSERT_TIMELY_EQ (10s, future.wait_for (0s), std::future_status::ready);

	// The message describes the block as the ledger holds it, a change has no linked account
	auto response = future.get ();
	ASSERT_TRUE (response);
	boost::property_tree::ptree event;
	std::stringstream stream;
	stream << response.value ();
	boost::property_tree::read_json (stream, event);
	ASSERT_EQ ("confirmation", event.get<std::string> ("topic"));
	auto & message = event.get_child ("message");
	ASSERT_EQ (change->hash ().to_string (), message.get<std::string> ("hash"));
	ASSERT_EQ ("change", message.get<std::string> ("block.subtype"));
	ASSERT_EQ ("0", message.get<std::string> ("block.linked_account"));
	ASSERT_EQ ("2", message.get<std::string> ("sideband.height"));
	ASSERT_NE ("0", message.get<std::string> ("sideband.local_timestamp"));
}

/*
 * A node whose websocket port another socket holds fails to start, as it does when its peering port is taken
 * Running on without the server would leave a configured feature off with only a log line to show for it
 */
TEST (websocket, port_in_use_fails_start)
{
	nano::test::system system;

	// Another socket listens on the port the server is configured with
	boost::asio::ip::tcp::acceptor occupant{ *system.io_ctx, nano::endpoint{ boost::asio::ip::address_v6::loopback (), 0 }, /* reuse_addr */ false };
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = occupant.local_endpoint ().port ();

	// Starting the node fails, and the guard stops what the start had begun
	nano::node_scope_guard node{ std::make_shared<nano::node> (nano::unique_path (), config, system.work, nano::node_flags{}) };
	ASSERT_THROW (node->start (), boost::system::system_error);
}

/*
 * Building a node does not take its websocket port, only starting it does
 * Commands that build a node without starting it must not hold the port a running node needs
 */
TEST (websocket, port_bound_at_start)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();

	// A node that is built but not started has no socket for the server, so it reports no port
	nano::node_scope_guard node{ std::make_shared<nano::node> (nano::unique_path (), config, system.work, nano::node_flags{}) };
	ASSERT_FALSE (node->websocket.server->listening_port ().has_value ());

	// Starting the node takes a port
	node->start ();
	ASSERT_NE (0, node->websocket.server->listening_port ().value ());
}

/*
 * A listener stopped before it runs stays closed when it is run
 * Otherwise it would take its port after the node had stopped, with an accept pending that holds the listener
 */
TEST (websocket, stop_before_run)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// The test polls the listener's context itself, which runs only the handlers that are ready, and declares it first so it outlives the listener
	boost::asio::io_context io_ctx;
	auto listener = std::make_shared<nano::websocket::listener> (*node.config.websocket_config, node.logger, node, node.wallets, io_ctx, nano::endpoint{ boost::asio::ip::address_v6::loopback (), 0 });
	std::weak_ptr<nano::websocket::listener> weak_listener{ listener };

	// Running the listener after it stopped leaves nothing that holds it
	listener->stop ();
	listener->run ();
	listener.reset ();
	io_ctx.poll ();
	ASSERT_TRUE (weak_listener.expired ());
}

/*
 * After a failed accept the server waits before it accepts again
 * An error such as running out of file descriptors fails every accept while it lasts, so retrying at once would spin on it
 */
TEST (websocket, accept_error_delays_retry)
{
	nano::test::system system;

	// A delay other than the default, so the wait shows the configured one is used
	nano::node_config config = system.default_config ();
	config.websocket_config->accept_retry_delay = 250ms;
	auto & node = *system.add_node (config);

	// The test polls the listener's context itself, which runs only the handlers that are ready, and declares it first so it outlives the listener
	boost::asio::io_context io_ctx;

	// A listener that has not started, so it has no socket and no accept in progress
	auto listener = std::make_shared<nano::websocket::listener> (*node.config.websocket_config, node.logger, node, node.wallets, io_ctx, nano::endpoint{ boost::asio::ip::address_v6::loopback (), 0 });

	// An accept fails the way it does when the process runs out of file descriptors
	auto const failed = std::chrono::steady_clock::now ();
	listener->on_accept (boost::asio::error::no_descriptors);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::websocket, nano::stat::detail::accept_error));

	// The first handler to run is the retry, once the delay has passed
	ASSERT_EQ (1, io_ctx.run_one_for (5s));
	ASSERT_GE (std::chrono::steady_clock::now () - failed, node.config.websocket_config->accept_retry_delay);

	// The retried accept fails as well, since the listener has no socket
	ASSERT_EQ (1, io_ctx.poll_one ());
	ASSERT_EQ (2, node.stats.count (nano::stat::type::websocket, nano::stat::detail::accept_error));

	// The node does not stop a listener it does not own
	listener->stop ();
	io_ctx.poll ();
}

/*
 * Stopping the server while it waits after a failed accept ends the wait
 * The wait holds the listener, which is released at once rather than when the delay runs out
 */
TEST (websocket, stop_during_accept_retry)
{
	nano::test::system system;

	// A delay long enough that only stopping can end the wait while the test runs
	nano::node_config config = system.default_config ();
	config.websocket_config->accept_retry_delay = 60s;
	auto & node = *system.add_node (config);

	// The test polls the listener's context itself, which runs only the handlers that are ready, and declares it first so it outlives the listener
	boost::asio::io_context io_ctx;

	// A listener that has not started, so no accept is in progress
	auto listener = std::make_shared<nano::websocket::listener> (*node.config.websocket_config, node.logger, node, node.wallets, io_ctx, nano::endpoint{ boost::asio::ip::address_v6::loopback (), 0 });
	std::weak_ptr<nano::websocket::listener> weak_listener{ listener };

	// An accept fails, so the listener waits before it accepts again
	listener->on_accept (boost::asio::error::no_descriptors);

	// Stopping ends the wait at once, and the ended wait, the only handler to run, releases the last reference to the listener without accepting again
	listener->stop ();
	listener.reset ();
	ASSERT_EQ (1, io_ctx.poll_one ());
	ASSERT_TRUE (weak_listener.expired ());
}

/*
 * A failed write ends the session, since nothing queued for it can be delivered any more
 * Its subscriptions go at once, even while broadcasts in flight still hold the session, and the session goes once released
 */
TEST (websocket, failed_write_ends_session)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	standalone_session server{ node };

	// The client subscribes and stays connected, so its session waits on a read
	fake_websocket_client client (server.port);
	client.send_message (R"json({"action": "subscribe", "topic": "confirmation"})json");
	ASSERT_TIMELY_EQ (5s, 1, server.listener->subscriber_count (nano::websocket::topic::confirmation));

	// The test holds the session, as a broadcast in flight does
	auto session = server.session.lock ();
	ASSERT_NE (nullptr, session);

	// The server's side stops sending, so writing the answer to the ping fails
	ASSERT_EQ (0, ::shutdown (server.native_socket.value (), boost::asio::socket_base::shutdown_send));
	client.send_message (R"json({"action": "ping"})json");

	// The subscription goes while the session is still held
	ASSERT_TIMELY_EQ (5s, 0, server.listener->subscriber_count (nano::websocket::topic::confirmation));

	// Once released, the session goes
	std::weak_ptr<nano::websocket::session> released{ session };
	session.reset ();
	ASSERT_TIMELY (5s, released.expired ());
}

/*
 * Messages queued behind a write in flight are all sent once it completes, in the order they were queued
 */
TEST (websocket, queued_messages_sent_in_order)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	standalone_session server{ node };

	// The client subscribes
	fake_websocket_client client (server.port);
	client.send_message (R"json({"action": "subscribe", "topic": "confirmation"})json");
	ASSERT_TIMELY_EQ (5s, 1, server.listener->subscriber_count (nano::websocket::topic::confirmation));
	auto session = server.session.lock ();
	ASSERT_NE (nullptr, session);

	// Written from the fixture's only io thread, every message is queued before the first write starts, so all but the first wait behind a write in flight
	boost::asio::post (*server.io_ctx, [session] () {
		for (int sequence = 0; sequence < 5; ++sequence)
		{
			boost::property_tree::ptree contents;
			contents.put ("sequence", sequence);
			session->write (nano::websocket::message{ nano::websocket::topic::confirmation, contents });
		}
	});

	// Every message arrives, in order
	for (int sequence = 0; sequence < 5; ++sequence)
	{
		auto response = client.get_response ();
		ASSERT_TRUE (response);
		boost::property_tree::ptree event;
		std::stringstream stream{ response.value () };
		boost::property_tree::read_json (stream, event);
		ASSERT_EQ (sequence, event.get<int> ("sequence"));
	}
}

/*
 * A client closing its connection without a closing handshake ends the session
 * Its subscriptions go at once, even while broadcasts in flight still hold the session
 */
TEST (websocket, closed_connection_ends_session)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	standalone_session server{ node };

	// The client subscribes
	fake_websocket_client client (server.port);
	client.send_message (R"json({"action": "subscribe", "topic": "confirmation"})json");
	ASSERT_TIMELY_EQ (5s, 1, server.listener->subscriber_count (nano::websocket::topic::confirmation));

	// The test holds the session, as a broadcast in flight does
	auto session = server.session.lock ();
	ASSERT_NE (nullptr, session);

	// The client's connection ends without a closing handshake
	client.disconnect ();

	// The subscription goes while the session is still held
	ASSERT_TIMELY_EQ (5s, 0, server.listener->subscriber_count (nano::websocket::topic::confirmation));
}

/*
 * A client sending something other than JSON is dropped rather than left connected and unread
 * Its subscriptions go at once, even while broadcasts in flight still hold the session, and its connection ends
 */
TEST (websocket, malformed_message_ends_session)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	standalone_session server{ node };

	// The client subscribes
	fake_websocket_client client (server.port);
	client.send_message (R"json({"action": "subscribe", "topic": "confirmation"})json");
	ASSERT_TIMELY_EQ (5s, 1, server.listener->subscriber_count (nano::websocket::topic::confirmation));

	// The test holds the session, as a broadcast in flight does
	auto session = server.session.lock ();
	ASSERT_NE (nullptr, session);

	// The client sends a message that is not JSON
	client.send_message ("not json");

	// The subscription goes while the session is still held, and the server ends the connection
	ASSERT_TIMELY_EQ (5s, 0, server.listener->subscriber_count (nano::websocket::topic::confirmation));
	ASSERT_TRUE (client.await_disconnect ());
}

/*
 * A subscription's ack reaches the client ahead of every confirmation the subscription lets through
 * Confirmations are broadcast while new clients keep subscribing, so some of them race the ack of the subscription they pass
 */
TEST (websocket, subscribe_ack_precedes_confirmations)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.websocket_config->enabled = true;
	config.websocket_config->port = system.get_available_port ();
	auto node = system.add_node (config);

	// Each round a new client subscribes with an ack, which must come first, followed by a confirmation, and a missing message ends the rounds
	auto task = ([&node] () -> std::optional<int> {
		int out_of_order = 0;
		for (int round = 0; round < 25; ++round)
		{
			fake_websocket_client client (node->websocket.server->listening_port ().value ());
			client.send_message (R"json({"action": "subscribe", "topic": "confirmation", "ack": true})json");
			auto acked = client.await_ack ();
			auto next = client.get_response ();
			if (!next)
			{
				return std::nullopt;
			}
			boost::property_tree::ptree event;
			std::stringstream stream{ next.value () };
			boost::property_tree::read_json (stream, event);
			if (!acked || event.get<std::string> ("topic", "") != "confirmation")
			{
				++out_of_order;
			}
		}
		return out_of_order;
	});
	auto const deadline = std::chrono::steady_clock::now () + std::chrono::duration_cast<std::chrono::milliseconds> (10s * nano::test::deadline_scaling_factor ());
	auto future = std::async (std::launch::async, task);

	// Confirmations that every subscription passes are broadcast until the last round ends, with pauses that leave the sessions room to work
	nano::block_confirmation_info confirmation{
		.status = { .winner = nano::dev::genesis },
		.type = nano::confirmation_type::active_confirmed_quorum,
		.account = nano::dev::genesis_key.pub,
	};
	while (future.wait_for (0s) != std::future_status::ready)
	{
		ASSERT_LT (std::chrono::steady_clock::now (), deadline);
		node->websocket.server->broadcast_confirmation (confirmation, "");
		std::this_thread::sleep_for (100us);
	}

	// Every client got its ack first and a confirmation after it
	auto out_of_order = future.get ();
	ASSERT_TRUE (out_of_order.has_value ());
	ASSERT_EQ (0, out_of_order.value ());
}

/*
 * The server reports a port only while it listens: not before it runs, not after it failed to listen and not after it stops
 * A caller can ask at any time, and a port it gets is one the server accepts connections on
 */
TEST (websocket, port_reported_while_listening)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// The test polls the listeners' context itself, which runs only the handlers that are ready, and declares it first so it outlives the listeners
	boost::asio::io_context io_ctx;

	// A listener that has not run reports no port
	auto listener = std::make_shared<nano::websocket::listener> (*node.config.websocket_config, node.logger, node, node.wallets, io_ctx, nano::endpoint{ boost::asio::ip::address_v6::loopback (), 0 });
	ASSERT_FALSE (listener->listening_port ().has_value ());

	// Once it listens it reports the port it was given
	listener->run ();
	ASSERT_TRUE (listener->listening_port ().has_value ());
	ASSERT_NE (0, listener->listening_port ().value ());

	// A client can connect to the reported port
	boost::asio::ip::tcp::socket client{ io_ctx };
	client.connect (nano::endpoint{ boost::asio::ip::address_v6::loopback (), listener->listening_port ().value () });

	// A second listener on the port the first one holds fails to listen and reports no port
	auto occupied = std::make_shared<nano::websocket::listener> (*node.config.websocket_config, node.logger, node, node.wallets, io_ctx, nano::endpoint{ boost::asio::ip::address_v6::loopback (), listener->listening_port ().value () });
	ASSERT_THROW (occupied->run (), boost::system::system_error);
	ASSERT_FALSE (occupied->listening_port ().has_value ());

	// A stopped listener reports no port
	listener->stop ();
	ASSERT_FALSE (listener->listening_port ().has_value ());

	// The node does not stop listeners it does not own, and the aborted accept releases the first one
	occupied->stop ();
	io_ctx.poll ();
}
