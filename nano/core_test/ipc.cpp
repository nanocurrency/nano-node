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
#include <nano/test_common/common.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/write.hpp>
#include <boost/property_tree/json_parser.hpp>

#include <array>
#include <chrono>
#include <deque>
#include <future>
#include <memory>
#include <optional>
#include <sstream>
#include <thread>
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

// Connects a client to a local port, throws when the connection is refused
boost::asio::ip::tcp::socket connect_client (boost::asio::io_context & io_ctx, uint16_t port)
{
	boost::asio::ip::tcp::socket socket{ io_ctx };
	socket.connect ({ boost::asio::ip::address_v6::loopback (), port });
	return socket;
}

// Runs a client's io_context until it is out of work, for five seconds at most, scaled like every test deadline
void run_client (boost::asio::io_context & io_ctx)
{
	io_ctx.restart ();
	io_ctx.run_for (std::chrono::duration_cast<std::chrono::milliseconds> (5s * nano::test::deadline_scaling_factor ()));
}

// Waits for the server to end the client's connection, false when it sends something or keeps the connection open
bool await_close (boost::asio::io_context & io_ctx, boost::asio::ip::tcp::socket & client)
{
	// Shared with the read, which outlives this call when the connection stays open
	auto result = std::make_shared<std::optional<boost::system::error_code>> ();
	auto buffer = std::make_shared<std::array<char, 1>> ();
	client.async_read_some (boost::asio::buffer (*buffer), [result, buffer] (boost::system::error_code const & ec, std::size_t) {
		*result = ec;
	});
	run_client (io_ctx);

	// Which of these a close shows as depends on the platform
	return *result == boost::asio::error::eof || *result == boost::asio::error::connection_reset || *result == boost::asio::error::connection_aborted;
}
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

/*
 * The server can be stopped in the middle of accepting a connection, when its io thread is using the sockets that stopping closes
 * Stopping does not wait for the clients to hang up, and no client stays connected to a stopped server
 */
TEST (ipc, stop_while_accepting)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	node.config.ipc_config->transport_tcp.enabled = true;
	auto const request = nano::ipc::prepare_request (nano::ipc::payload_encoding::json_v1, R"({"action": "block_count"})").to_bytes ();

	for (std::size_t round = 0; round < 25; ++round)
	{
		// Handling a request holds the server's only io thread until the gate opens
		nano::test::shared_gate gate;
		nano::node_rpc_config node_rpc_config;
		node_rpc_config.set_request_callback ([gate] (boost::property_tree::ptree const &) {
			gate.wait ();
		});
		node.config.ipc_config->transport_tcp.port = system.get_available_port ();
		nano::ipc::ipc_server ipc (node, node_rpc_config);
		auto const port = ipc.listening_tcp_port ().value ();

		// Declared before the clients, so an early exit disconnects the clients before waiting for the stop to finish
		std::future<bool> stop;
		boost::asio::io_context client_ctx;

		// One client's request holds the io thread
		auto holding_client = connect_client (client_ctx, port);
		boost::asio::write (holding_client, boost::asio::buffer (request));
		ASSERT_TIMELY_EQ (5s, 1, gate.waiting ());

		// Accepting a client takes the next session id, which shows when the server is in the middle of it
		// The rounds take turns in stopping the server at the first, second and third client
		std::size_t const client_count = 3;
		auto const stop_id = ipc.id_dispenser.load () + 1 + round % client_count;

		// Meanwhile more clients connect and wait to be accepted
		std::deque<boost::asio::ip::tcp::socket> clients;
		for (std::size_t i = 0; i < client_count; ++i)
		{
			clients.push_back (connect_client (client_ctx, port));
		}

		// The io thread is let go to accept the waiting clients, and the server is stopped in the middle of that
		stop = std::async (std::launch::async, [&ipc, gate, stop_id] () {
			gate.open ();
			auto const deadline = std::chrono::steady_clock::now () + 5s * nano::test::deadline_scaling_factor ();
			while (ipc.id_dispenser < stop_id && std::chrono::steady_clock::now () < deadline)
			{
			}
			auto const accepting = ipc.id_dispenser >= stop_id;
			ipc.stop ();
			return accepting;
		});

		// The server stops while the clients keep their connections
		ASSERT_TIMELY_EQ (10s, stop.wait_for (0s), std::future_status::ready);
		ASSERT_TRUE (stop.get ());

		// None of the connections outlives the server
		for (auto & client : clients)
		{
			// Linux can drop a connection without telling the client, which then gets the reset only once it sends something
			boost::system::error_code ec_ignored;
			boost::asio::write (client, boost::asio::buffer ("N", 1), ec_ignored);
			ASSERT_TRUE (await_close (client_ctx, client));
		}
	}
}

/*
 * A connection that was accepted but not yet handled when the server stops is dropped, and the server does not wait for its client to hang up
 * Requests hold the server's only io thread, first while the clients connect and then, with an accepted connection queued behind it, while the server stops
 */
TEST (ipc, stop_drops_unhandled_connection)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	node.config.ipc_config->transport_tcp.enabled = true;
	node.config.ipc_config->transport_tcp.port = system.get_available_port ();

	// Handling a request holds the io thread at the gate that the request names
	nano::test::shared_gate first_gate;
	nano::test::shared_gate second_gate;
	nano::node_rpc_config node_rpc_config;
	node_rpc_config.set_request_callback ([first_gate, second_gate] (boost::property_tree::ptree const & request) {
		auto const & gate = request.get<std::string> ("gate") == "first" ? first_gate : second_gate;
		gate.wait ();
	});
	auto const first_request = nano::ipc::prepare_request (nano::ipc::payload_encoding::json_v1, R"({"action": "block_count", "gate": "first"})").to_bytes ();
	auto const second_request = nano::ipc::prepare_request (nano::ipc::payload_encoding::json_v1, R"({"action": "block_count", "gate": "second"})").to_bytes ();

	nano::ipc::ipc_server ipc (node, node_rpc_config);
	auto const port = ipc.listening_tcp_port ().value ();

	// Declared before the clients, so an early exit disconnects the clients before waiting for the stop to finish
	std::future<void> stop;
	boost::asio::io_context client_ctx;

	// Clients are accepted in order, so the second client has its session once the first request holds the io thread
	auto second_client = connect_client (client_ctx, port);
	auto first_client = connect_client (client_ctx, port);
	boost::asio::write (first_client, boost::asio::buffer (first_request));
	ASSERT_TIMELY_EQ (5s, 1, first_gate.waiting ());
	auto const last_id = ipc.id_dispenser.load ();

	// The second request arrives in the meantime, and then more clients than the io thread gets to before it handles that request
	boost::asio::write (second_client, boost::asio::buffer (second_request));
	std::deque<boost::asio::ip::tcp::socket> clients;
	for (int i = 0; i < 8; ++i)
	{
		clients.push_back (connect_client (client_ctx, port));
	}

	// Handling a client starts the next accept, which takes another waiting client at once, until the second request holds the io thread
	first_gate.open ();
	ASSERT_TIMELY_EQ (5s, 1, second_gate.waiting ());

	// The request took one id and each handled client another, so one accepted client is not handled yet and the last client is not accepted
	auto const handled = ipc.id_dispenser.load () - last_id - 1;
	ASSERT_GE (handled, 1);
	ASSERT_LT (handled, clients.size () - 1);

	// The server stops listening, which drops the client it has not accepted
	stop = std::async (std::launch::async, [&ipc] () { ipc.stop (); });
	ASSERT_TRUE (await_close (client_ctx, clients.back ()));
	clients.pop_back ();

	// The io thread gets to the accepted connection only now, and the server stops while the clients keep their connections
	second_gate.open ();
	ASSERT_TIMELY_EQ (5s, stop.wait_for (0s), std::future_status::ready);
	for (auto & client : clients)
	{
		ASSERT_TRUE (await_close (client_ctx, client));
	}
}

/*
 * A client that leaves a request unfinished for longer than the IO timeout is disconnected
 */
TEST (ipc, io_timeout)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	node.config.ipc_config->transport_tcp.enabled = true;
	node.config.ipc_config->transport_tcp.port = system.get_available_port ();
	node.config.ipc_config->transport_tcp.io_timeout = 1;
	nano::node_rpc_config node_rpc_config;
	nano::ipc::ipc_server ipc (node, node_rpc_config);

	// The client sends only the preamble of a request, so the server waits for the rest
	boost::asio::io_context client_ctx;
	auto client = connect_client (client_ctx, ipc.listening_tcp_port ().value ());
	auto const started = std::chrono::steady_clock::now ();
	boost::asio::write (client, boost::asio::buffer (nano::ipc::get_preamble (nano::ipc::payload_encoding::json_v1)));

	// The server ends the connection, and not before the timeout has passed
	ASSERT_TRUE (await_close (client_ctx, client));
	ASSERT_GE (std::chrono::steady_clock::now () - started, 1s);
}

/*
 * A session can end just as its IO timeout expires, which an io thread that was busy meanwhile finds out about in one go
 * The timeout is then handled after the session is gone and has to leave it alone, and the server goes on serving its other clients
 */
TEST (ipc, io_timeout_ended_session)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	node.config.ipc_config->transport_tcp.enabled = true;
	node.config.ipc_config->transport_tcp.port = system.get_available_port ();
	node.config.ipc_config->transport_tcp.io_timeout = 1;

	// Handling a request holds the server's only io thread until the gate opens
	nano::test::shared_gate gate;
	nano::test::shared_counter requests;
	nano::node_rpc_config node_rpc_config;
	node_rpc_config.set_request_callback ([gate, requests] (boost::property_tree::ptree const &) {
		requests.inc ();
		gate.wait ();
	});
	nano::ipc::ipc_server ipc (node, node_rpc_config);
	auto const port = ipc.listening_tcp_port ().value ();
	boost::asio::io_context client_ctx;

	// One client sends only the preamble of a request, so its session waits for the rest with the timeout running
	auto leaving_client = connect_client (client_ctx, port);
	boost::asio::write (leaving_client, boost::asio::buffer (nano::ipc::get_preamble (nano::ipc::payload_encoding::json_v1)));

	// The other client's request holds the io thread
	auto staying_client = connect_client (client_ctx, port);
	auto const request = nano::ipc::prepare_request (nano::ipc::payload_encoding::json_v1, R"({"action": "block_count"})").to_bytes ();
	boost::asio::write (staying_client, boost::asio::buffer (request));
	ASSERT_TIMELY_EQ (5s, 1, gate.waiting ());

	// The first client hangs up, and the timeout of its session passes
	leaving_client.close ();
	WAIT (1200ms);

	// The io thread now finds the end of the connection and the expired timeout together
	gate.open ();

	// The server still handles the next request of the client that stayed
	boost::asio::write (staying_client, boost::asio::buffer (request));
	ASSERT_TIMELY_EQ (5s, 2, requests.value ());
}

/*
 * The client's IO timeout can expire on a connection that the server has already reset, when the client was not run in between
 * The read fails with the reset, and closing the disconnected socket on the timeout is not an error
 */
TEST (ipc, io_timeout_client_reset)
{
	boost::asio::io_context server_ctx;
	boost::asio::ip::tcp::acceptor acceptor{ server_ctx, boost::asio::ip::tcp::endpoint{ boost::asio::ip::address_v6::loopback (), 0 } };

	// The client's io_context runs only when the test runs it
	auto client_ctx = std::make_shared<boost::asio::io_context> ();
	nano::ipc::ipc_client client{ client_ctx };
	std::optional<std::error_code> connected;
	client.async_connect ("::1", acceptor.local_endpoint ().port (), [&connected] (nano::error err) {
		connected = static_cast<std::error_code> (err);
	});
	run_client (*client_ctx);
	ASSERT_TRUE (connected.has_value ());
	ASSERT_NO_ERROR (connected.value ());
	auto connection = acceptor.accept ();

	// The client waits a second at most for a message
	std::optional<std::error_code> received;
	client.async_read_message (std::make_shared<std::vector<uint8_t>> (), 1s, [&received] (nano::error err, std::size_t) {
		received = static_cast<std::error_code> (err);
	});

	// The server resets the connection, and the timeout passes before the client runs again
	connection.set_option (boost::asio::socket_base::linger (true, 0));
	connection.close ();
	std::this_thread::sleep_for (1200ms);

	// The client finds the reset and the expired timeout together
	ASSERT_NO_THROW (run_client (*client_ctx));
	ASSERT_TRUE (received.has_value ());
	ASSERT_IS_ERROR (received.value ());
}
