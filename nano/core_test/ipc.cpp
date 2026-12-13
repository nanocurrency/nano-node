#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/ipc_client.hpp>
#include <nano/lib/tomlconfig.hpp>
#include <nano/node/active_elections.hpp>
#include <nano/node/election.hpp>
#include <nano/node/fork_cache.hpp>
#include <nano/node/ipc/ipc_access_config.hpp>
#include <nano/node/ipc/ipc_broker.hpp>
#include <nano/node/ipc/ipc_config.hpp>
#include <nano/node/ipc/ipc_server.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/transport/inproc.hpp>
#include <nano/node/vote_processor.hpp>
#include <nano/rpc/rpc_server.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <boost/property_tree/json_parser.hpp>

#include <chrono>
#include <memory>
#include <sstream>
#include <vector>

using namespace std::chrono_literals;

namespace
{
// Stands in for an IPC session subscribed to confirmations, keeping the events the broker sends it in the binary encoding
class confirmation_subscriber final : public nano::ipc::subscriber
{
public:
	void async_send_message (uint8_t const * data, std::size_t /* length */, std::function<void (nano::error const &)> completion) override
	{
		events.lock ()->push_back (nanoapi::UnPackEnvelope (data));
		completion (nano::error{});
	}

	uint64_t get_id () const override
	{
		return 1;
	}

	std::string get_service_name () const override
	{
		return {};
	}

	void set_service_name (std::string const &) override
	{
	}

	nano::ipc::payload_encoding get_active_encoding () const override
	{
		return nano::ipc::payload_encoding::flatbuffers;
	}

	nano::locked<std::deque<std::unique_ptr<nanoapi::EnvelopeT>>> events;
};
}

TEST (ipc, asynchronous)
{
	nano::test::system system (1);
	system.nodes[0]->config.ipc_config->transport_tcp.enabled = true;
	system.nodes[0]->config.ipc_config->transport_tcp.port = system.get_available_port ();
	nano::node_rpc_config node_rpc_config;
	nano::ipc::ipc_server ipc (*system.nodes[0], node_rpc_config);
	nano::ipc::ipc_client client (system.nodes[0]->io_ctx_shared);

	auto req (nano::ipc::prepare_request (nano::ipc::payload_encoding::json_v1, std::string (R"({"action": "block_count"})")));
	auto res (std::make_shared<std::vector<uint8_t>> ());
	std::atomic<bool> call_completed{ false };
	client.async_connect ("::1", ipc.listening_tcp_port ().value (), [&client, &req, &res, &call_completed] (nano::error err) {
		client.async_write (req, [&client, &req, &res, &call_completed] (nano::error err_a, size_t size_a) {
			ASSERT_NO_ERROR (static_cast<std::error_code> (err_a));
			ASSERT_EQ (size_a, req.size ());
			// Read length
			client.async_read (res, sizeof (uint32_t), [&client, &res, &call_completed] (nano::error err_read_a, size_t size_read_a) {
				ASSERT_NO_ERROR (static_cast<std::error_code> (err_read_a));
				ASSERT_EQ (size_read_a, sizeof (uint32_t));
				uint32_t payload_size_l = boost::endian::big_to_native (*reinterpret_cast<uint32_t *> (res->data ()));
				// Read json payload
				client.async_read (res, payload_size_l, [&res, &call_completed] (nano::error err_read_a, size_t size_read_a) {
					std::string payload (res->begin (), res->end ());
					std::stringstream ss;
					ss << payload;

					// Make sure the response is valid json
					boost::property_tree::ptree blocks;
					boost::property_tree::read_json (ss, blocks);
					ASSERT_EQ (blocks.get<int> ("count"), 1);
					call_completed = true;
				});
			});
		});
	});
	ASSERT_TIMELY (5s, call_completed);
	ipc.stop ();
}

TEST (ipc, synchronous)
{
	nano::test::system system (1);
	system.nodes[0]->config.ipc_config->transport_tcp.enabled = true;
	system.nodes[0]->config.ipc_config->transport_tcp.port = system.get_available_port ();
	nano::node_rpc_config node_rpc_config;
	nano::ipc::ipc_server ipc (*system.nodes[0], node_rpc_config);
	nano::ipc::ipc_client client (system.nodes[0]->io_ctx_shared);

	// Start blocking IPC client in a separate thread
	std::atomic<bool> call_completed{ false };
	std::thread client_thread ([&] () {
		client.connect ("::1", ipc.listening_tcp_port ().value ());
		std::string response (nano::ipc::request (nano::ipc::payload_encoding::json_v1, client, std::string (R"({"action": "block_count"})")));
		std::stringstream ss;
		ss << response;
		// Make sure the response is valid json
		boost::property_tree::ptree blocks;
		boost::property_tree::read_json (ss, blocks);
		ASSERT_EQ (blocks.get<int> ("count"), 1);

		call_completed = true;
	});
	client_thread.detach ();

	ASSERT_TIMELY (5s, call_completed);
	ipc.stop ();
}

TEST (ipc, permissions_default_user)
{
	// Test empty/nonexistent access config. The default user still exists with default permissions.
	std::stringstream ss;
	ss << R"toml(
	)toml";

	nano::tomlconfig toml;
	toml.read (ss);

	nano::ipc::access access;
	access.deserialize_toml (toml);
	ASSERT_TRUE (access.has_access ("", nano::ipc::access_permission::api_account_weight));
}

TEST (ipc, permissions_deny_default)
{
	// All users have api_account_weight permissions by default. This removes the permission for a specific user.
	std::stringstream ss;
	ss << R"toml(
	[[user]]
	id = "user1"
	deny = "api_account_weight"
	)toml";

	nano::tomlconfig toml;
	toml.read (ss);

	nano::ipc::access access;
	access.deserialize_toml (toml);
	ASSERT_FALSE (access.has_access ("user1", nano::ipc::access_permission::api_account_weight));
}

TEST (ipc, permissions_groups)
{
	// Make sure role permissions are adopted by user
	std::stringstream ss;
	ss << R"toml(
	[[role]]
	id = "mywalletadmin"
	allow = "wallet_read, wallet_write"

	[[user]]
	id = "user1"
	roles = "mywalletadmin"
	deny = "api_account_weight"
	)toml";

	nano::tomlconfig toml;
	toml.read (ss);

	nano::ipc::access access;
	access.deserialize_toml (toml);
	ASSERT_FALSE (access.has_access ("user1", nano::ipc::access_permission::api_account_weight));
	ASSERT_TRUE (access.has_access_to_all ("user1", { nano::ipc::access_permission::wallet_read, nano::ipc::access_permission::wallet_write }));
}

TEST (ipc, permissions_oneof)
{
	// Test one of two permissions
	std::stringstream ss;
	ss << R"toml(
	[[user]]
	id = "user1"
	allow = "api_account_weight"
	[[user]]
	id = "user2"
	allow = "api_account_weight, account_query"
	[[user]]
	id = "user3"
	deny = "api_account_weight, account_query"
	)toml";

	nano::tomlconfig toml;
	toml.read (ss);

	nano::ipc::access access;
	access.deserialize_toml (toml);
	ASSERT_TRUE (access.has_access ("user1", nano::ipc::access_permission::api_account_weight));
	ASSERT_TRUE (access.has_access ("user2", nano::ipc::access_permission::api_account_weight));
	ASSERT_FALSE (access.has_access ("user3", nano::ipc::access_permission::api_account_weight));
	ASSERT_TRUE (access.has_access_to_oneof ("user1", { nano::ipc::access_permission::account_query, nano::ipc::access_permission::api_account_weight }));
	ASSERT_TRUE (access.has_access_to_oneof ("user2", { nano::ipc::access_permission::account_query, nano::ipc::access_permission::api_account_weight }));
	ASSERT_FALSE (access.has_access_to_oneof ("user3", { nano::ipc::access_permission::account_query, nano::ipc::access_permission::api_account_weight }));
}

TEST (ipc, permissions_default_user_order)
{
	// If changing the default user, it must come first
	std::stringstream ss;
	ss << R"toml(
	[[user]]
	id = "user1"
	[[user]]
	id = ""
	)toml";

	nano::tomlconfig toml;
	toml.read (ss);

	nano::ipc::access access;
	ASSERT_TRUE (access.deserialize_toml (toml));
}

TEST (ipc, invalid_endpoint)
{
	nano::test::system system (1);
	system.nodes[0]->config.ipc_config->transport_tcp.enabled = true;
	system.nodes[0]->config.ipc_config->transport_tcp.port = system.get_available_port ();
	nano::node_rpc_config node_rpc_config;
	nano::ipc::ipc_client client (system.nodes[0]->io_ctx_shared);

	std::atomic<bool> call_completed{ false };
	client.async_connect ("::-1", 24077, [&client, &call_completed] (nano::error err) {
		ASSERT_IS_ERROR (static_cast<std::error_code> (err));
		call_completed = true;
	});
	ASSERT_TIMELY (5s, call_completed);
}

/*
 * An election can confirm with a copy of its block taken from the fork cache as its winner, and that copy has no sideband
 * A confirmation subscriber of the broker still gets the event, with the account and the subtype the broker reads from the winner
 */
TEST (ipc, confirmation_fork_cache_change)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// The broker serves a subscriber that takes every confirmation, with the block included
	auto broker = std::make_shared<nano::ipc::broker> (node);
	broker->start ();
	auto subscriber = std::make_shared<confirmation_subscriber> ();
	broker->subscribe (subscriber, std::make_shared<nanoapi::TopicConfirmationT> ());
	ASSERT_EQ (1, broker->confirmation_subscriber_count ());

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
	ASSERT_TIMELY_EQ (5s, 1, subscriber->events.lock ()->size ());

	// The event is a confirmation by quorum of the genesis account
	auto events = subscriber->events.lock ();
	auto const * event = events->front ()->message.AsEventConfirmation ();
	ASSERT_NE (nullptr, event);
	ASSERT_EQ (nanoapi::TopicConfirmationType::TopicConfirmationType_active_quorum, event->confirmation_type);
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), event->account);

	// Its block is the change, with the account and the subtype of the block as the ledger holds it
	auto const * block = event->block.AsBlockState ();
	ASSERT_NE (nullptr, block);
	ASSERT_EQ (change->hash ().to_string (), block->hash);
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), block->account);
	ASSERT_EQ (nanoapi::BlockSubType::BlockSubType_change, block->subtype);
}
