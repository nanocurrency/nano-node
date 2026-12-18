#include <nano/boost/asio/ip/tcp.hpp>
#include <nano/boost/beast/core/flat_buffer.hpp>
#include <nano/boost/beast/http.hpp>
#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/node/active_elections.hpp>
#include <nano/node/election.hpp>
#include <nano/node/fork_cache.hpp>
#include <nano/node/http_callbacks.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/transport/inproc.hpp>
#include <nano/node/vote_processor.hpp>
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
