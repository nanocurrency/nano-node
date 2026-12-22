#include <nano/boost/asio/ip/tcp.hpp>
#include <nano/boost/asio/post.hpp>
#include <nano/boost/asio/read.hpp>
#include <nano/boost/beast/core/flat_buffer.hpp>
#include <nano/boost/beast/http.hpp>
#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/stats.hpp>
#include <nano/node/active_elections.hpp>
#include <nano/node/election.hpp>
#include <nano/node/fork_cache.hpp>
#include <nano/node/http_callbacks.hpp>
#include <nano/node/node_observers.hpp>
#include <nano/node/node_scope_guard.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/transport/inproc.hpp>
#include <nano/node/vote_processor.hpp>
#include <nano/secure/election_status.hpp>
#include <nano/test_common/common.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <boost/property_tree/json_parser.hpp>

#include <chrono>
#include <future>
#include <optional>
#include <sstream>
#include <string>

using namespace std::chrono_literals;

/*
 * An election can confirm with a copy of its block taken from the fork cache as its winner, and that copy has no sideband
 * The callback for that confirmation still reaches the target, with the subtype read from the winner
 */
TEST (http_callbacks, confirmation_fork_cache_change)
{
	nano::test::system system;

	// The test listens for the callback on a port of its own
	boost::asio::io_context io_ctx;
	boost::asio::ip::tcp::acceptor acceptor{ io_ctx, boost::asio::ip::tcp::endpoint{ boost::asio::ip::address_v6::loopback (), 0 } };

	nano::node_config config = system.default_config ();
	config.http_callbacks->address = "::1";
	config.http_callbacks->port = acceptor.local_endpoint ().port ();
	config.http_callbacks->target = "/";
	auto & node = *system.add_node (config);

	// Answers the first callback with OK and returns its body, or nothing if none arrives in time
	// The wait covers the election setup below, so it stretches with the test deadlines
	auto const deadline = std::chrono::duration_cast<std::chrono::milliseconds> (20s * nano::test::deadline_scaling_factor ());
	auto callback = std::async (std::launch::async, [&io_ctx, &acceptor, deadline] () {
		std::optional<std::string> body;
		boost::asio::ip::tcp::socket socket{ io_ctx };
		boost::beast::flat_buffer buffer;
		boost::beast::http::request<boost::beast::http::string_body> request;
		boost::beast::http::response<boost::beast::http::string_body> response{ boost::beast::http::status::ok, 11 };
		acceptor.async_accept (socket, [&] (boost::system::error_code const & accept_error) {
			if (!accept_error)
			{
				boost::beast::http::async_read (socket, buffer, request, [&] (boost::system::error_code const & read_error, std::size_t) {
					if (!read_error)
					{
						body = request.body ();
						response.prepare_payload ();
						boost::beast::http::async_write (socket, response, [] (boost::system::error_code const &, std::size_t) {});
					}
				});
			}
		});
		io_ctx.run_for (deadline);

		// Operations still pending at the deadline are cancelled and run to completion before their buffers go
		boost::system::error_code ignored;
		acceptor.close (ignored);
		socket.close (ignored);
		io_ctx.restart ();
		io_ctx.run ();
		return body;
	});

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
	ASSERT_TIMELY_EQ (10s, callback.wait_for (0s), std::future_status::ready);

	// The callback describes the change of the genesis account
	auto const body = callback.get ();
	ASSERT_TRUE (body);
	boost::property_tree::ptree event;
	std::stringstream stream{ body.value () };
	boost::property_tree::read_json (stream, event);
	ASSERT_EQ (change->hash ().to_string (), event.get<std::string> ("hash"));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), event.get<std::string> ("account"));
	ASSERT_EQ ("0", event.get<std::string> ("amount"));
	ASSERT_EQ ("change", event.get<std::string> ("subtype"));
}

/*
 * A callback target that accepts the connection and reads the request but never answers keeps the request open only until the callback timeout
 * The node then closes the connection and counts the timeout
 */
TEST (http_callbacks, timeout_unanswered)
{
	nano::test::system system;

	// The test listens for the callback on a port of its own
	boost::asio::io_context io_ctx;
	boost::asio::ip::tcp::acceptor acceptor{ io_ctx, boost::asio::ip::tcp::endpoint{ boost::asio::ip::address_v6::loopback (), 0 } };

	// A short callback timeout keeps the test quick
	nano::node_config config = system.default_config ();
	config.http_callbacks->address = "::1";
	config.http_callbacks->port = acceptor.local_endpoint ().port ();
	config.http_callbacks->target = "/";
	config.http_callbacks->timeout = 500ms;
	auto & node = *system.add_node (config);

	// Reads the first connection without ever answering, and returns what arrived once the node closes it, or nothing if it stays open
	auto const deadline = std::chrono::duration_cast<std::chrono::milliseconds> (20s * nano::test::deadline_scaling_factor ());
	auto request = std::async (std::launch::async, [&io_ctx, &acceptor, deadline] () {
		std::optional<std::string> received;
		boost::asio::ip::tcp::socket socket{ io_ctx };
		std::string data;
		acceptor.async_accept (socket, [&] (boost::system::error_code const & accept_error) {
			if (!accept_error)
			{
				boost::asio::async_read (socket, boost::asio::dynamic_buffer (data), [&] (boost::system::error_code const & read_error, std::size_t) {
					// Anything but the listener's own cancel means the node ended the connection, which Windows can report as a reset
					if (read_error != boost::asio::error::operation_aborted)
					{
						received = data;
					}
				});
			}
		});
		io_ctx.run_for (deadline);

		// Operations still pending at the deadline are cancelled and run to completion before their buffers go
		boost::system::error_code ignored;
		acceptor.close (ignored);
		socket.close (ignored);
		io_ctx.restart ();
		io_ctx.run ();
		return received;
	});

	// A change of the genesis account, confirmed through its own election, sends one callback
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
	ASSERT_TRUE (nano::test::process (node, { change }));
	ASSERT_TRUE (nano::test::start_elections (system, node, { change }, /* forced */ true));

	// The target got the request for the change, and the node closed the connection once the timeout passed without an answer
	ASSERT_TIMELY_EQ (5s, request.wait_for (0s), std::future_status::ready);
	auto const received = request.get ();
	ASSERT_TRUE (received.has_value ());
	ASSERT_TRUE (received.value ().starts_with ("POST / HTTP/1.1"));
	ASSERT_NE (std::string::npos, received.value ().find (change->hash ().to_string ()));

	// The timeout is counted once, as the error that ended the wait for the response
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::http_callbacks_ec, nano::stat::detail::timeout));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::http_callbacks, nano::stat::detail::error_completing));
}

/*
 * With a limit of one callback in flight, a confirmation while a callback waits for its response sends no callback and counts the drop
 * Once that callback ends, its place goes back and the next confirmation sends its callback
 */
TEST (http_callbacks, max_in_flight)
{
	nano::test::system system;

	// The test listens for the callbacks on a port of its own
	boost::asio::io_context io_ctx;
	boost::asio::ip::tcp::acceptor acceptor{ io_ctx, boost::asio::ip::tcp::endpoint{ boost::asio::ip::address_v6::loopback (), 0 } };

	// With the timeout disabled, a callback stays in flight until its target closes the connection
	nano::node_config config = system.default_config ();
	config.http_callbacks->address = "::1";
	config.http_callbacks->port = acceptor.local_endpoint ().port ();
	config.http_callbacks->target = "/";
	config.http_callbacks->timeout = 0ms;
	config.http_callbacks->max_in_flight = 1;
	auto & node = *system.add_node (config);

	// Accepts two connections in turn and reads the request on each without answering
	boost::asio::ip::tcp::socket first{ io_ctx };
	boost::asio::ip::tcp::socket second{ io_ctx };
	boost::beast::flat_buffer first_buffer;
	boost::beast::flat_buffer second_buffer;
	boost::beast::http::request<boost::beast::http::string_body> first_message;
	boost::beast::http::request<boost::beast::http::string_body> second_message;
	std::promise<std::string> first_promise;
	std::promise<std::string> second_promise;
	auto first_request = first_promise.get_future ();
	auto second_request = second_promise.get_future ();
	auto const deadline = std::chrono::duration_cast<std::chrono::milliseconds> (20s * nano::test::deadline_scaling_factor ());
	auto listener = std::async (std::launch::async, [&] () {
		acceptor.async_accept (first, [&] (boost::system::error_code const & accept_error) {
			if (!accept_error)
			{
				boost::beast::http::async_read (first, first_buffer, first_message, [&] (boost::system::error_code const & read_error, std::size_t) {
					if (!read_error)
					{
						first_promise.set_value (first_message.body ());
					}
				});
				acceptor.async_accept (second, [&] (boost::system::error_code const & accept_error) {
					if (!accept_error)
					{
						boost::beast::http::async_read (second, second_buffer, second_message, [&] (boost::system::error_code const & read_error, std::size_t) {
							if (!read_error)
							{
								second_promise.set_value (second_message.body ());
							}
						});
					}
				});
			}
		});
		io_ctx.run_for (deadline);

		// Operations still pending at the deadline are cancelled and run to completion before their buffers go
		boost::system::error_code ignored;
		acceptor.close (ignored);
		first.close (ignored);
		second.close (ignored);
		io_ctx.restart ();
		io_ctx.run ();
	});

	// Three changes of the genesis account in a chain, confirmed one at a time
	nano::block_builder builder;
	auto make_change = [&] (nano::block_hash const & previous) {
		return builder.state ()
		.account (nano::dev::genesis_key.pub)
		.previous (previous)
		.representative (nano::dev::genesis_key.pub)
		.balance (nano::dev::constants.genesis_amount)
		.link (0)
		.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
		.work (*system.work.generate (previous))
		.build ();
	};
	auto change1 = make_change (nano::dev::genesis->hash ());
	auto change2 = make_change (change1->hash ());
	auto change3 = make_change (change2->hash ());
	ASSERT_TRUE (nano::test::process (node, { change1, change2, change3 }));

	// The first confirmation takes the only place, its callback waiting for a response
	ASSERT_TRUE (nano::test::start_elections (system, node, { change1 }, /* forced */ true));
	ASSERT_TIMELY_EQ (5s, first_request.wait_for (0s), std::future_status::ready);
	ASSERT_NE (std::string::npos, first_request.get ().find (change1->hash ().to_string ()));
	ASSERT_EQ (1, node.http_callbacks.in_flight ());

	// The second confirmation finds no place, so it sends nothing and counts the drop
	ASSERT_TRUE (nano::test::start_elections (system, node, { change2 }, /* forced */ true));
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::http_callbacks, nano::stat::detail::overfill));

	// The target closes the first connection, which ends that callback and gives its place back
	boost::asio::post (io_ctx, [&first] () {
		boost::system::error_code ignored;
		first.close (ignored);
	});
	ASSERT_TIMELY_EQ (5s, 0, node.http_callbacks.in_flight ());

	// The third confirmation takes the place again, and its callback reaches the target on the second connection
	ASSERT_TRUE (nano::test::start_elections (system, node, { change3 }, /* forced */ true));
	ASSERT_TIMELY_EQ (5s, second_request.wait_for (0s), std::future_status::ready);
	ASSERT_NE (std::string::npos, second_request.get ().find (change3->hash ().to_string ()));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::http_callbacks, nano::stat::detail::overfill));
}

/*
 * A node that is built but not started can already be told of a confirmation, as block_confirm does on the inactive node behind --debug_rpc
 * Its callback waits for the node to start and is sent then
 */
TEST (http_callbacks, confirmation_before_start)
{
	nano::test::system system;

	// The test listens for the callback on a port of its own, and reads one request whenever it polls the context
	boost::asio::io_context io_ctx;
	boost::asio::ip::tcp::acceptor acceptor{ io_ctx, boost::asio::ip::tcp::endpoint{ boost::asio::ip::address_v6::loopback (), 0 } };
	boost::asio::ip::tcp::socket socket{ io_ctx };
	boost::beast::flat_buffer buffer;
	boost::beast::http::request<boost::beast::http::string_body> request;
	bool received = false;
	acceptor.async_accept (socket, [&] (boost::system::error_code const & accept_error) {
		if (!accept_error)
		{
			boost::beast::http::async_read (socket, buffer, request, [&] (boost::system::error_code const & read_error, std::size_t) {
				received = !read_error;
			});
		}
	});

	// The node is built with callbacks configured but not started
	nano::node_config config = system.default_config ();
	config.http_callbacks->address = "::1";
	config.http_callbacks->port = acceptor.local_endpoint ().port ();
	config.http_callbacks->target = "/";
	nano::node_scope_guard node{ std::make_shared<nano::node> (nano::unique_path (), config, system.work, nano::node_flags{}) };

	// The cemented genesis block is reported confirmed, as block_confirm reports a block that is already cemented
	nano::block_confirmation_info const confirmation{
		.status = { .winner = nano::dev::genesis, .block_count = 1 },
		.type = nano::confirmation_type::active_confirmation_height,
		.account = nano::dev::genesis_key.pub,
		.amount = nano::dev::constants.genesis_amount,
	};
	node->observers.block_confirmed.notify (confirmation);

	// The callback is taken up but nothing is sent yet
	ASSERT_EQ (1, node->stats.count (nano::stat::type::http_callbacks_notified, nano::stat::detail::block_confirmed));
	ASSERT_EQ (1, node->http_callbacks.in_flight ());
	ASSERT_EQ (0, node->stats.count (nano::stat::type::http_callbacks, nano::stat::detail::initiate));

	// Starting the node sends it, and the target receives the confirmation
	node->start ();
	ASSERT_TIMELY (5s, (io_ctx.poll (), received));
	ASSERT_NE (std::string::npos, request.body ().find (nano::dev::genesis->hash ().to_string ()));
}
