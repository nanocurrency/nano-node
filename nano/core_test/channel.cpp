#include <nano/lib/stats.hpp>
#include <nano/messages/keepalive.hpp>
#include <nano/messages/telemetry.hpp>
#include <nano/node/node.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/transport/fake.hpp>
#include <nano/node/transport/null_channel.hpp>
#include <nano/secure/network_params.hpp>
#include <nano/test_common/system.hpp>

#include <gtest/gtest.h>

/*
 * A message handed to a channel is counted under its own type and in the total over all types, as sent or as dropped depending on whether the channel took it.
 * A message and a buffer serialized ahead of time count alike.
 */
TEST (channel, messages_counted)
{
	// Without peers and with the rep crawler off, the node sends no messages of its own
	nano::test::system system;
	nano::node_flags flags;
	flags.disable_rep_crawler = true;
	auto & node = *system.add_node (flags);

	// One message is sent as it is, the other as a buffer
	nano::messages::keepalive const keepalive{ nano::dev::network_params.network };
	nano::messages::telemetry_req const telemetry_req{ nano::dev::network_params.network };
	auto const buffer = telemetry_req.to_shared_const_buffer ();

	// A channel that takes everything
	nano::transport::fake::channel accepting{ node };
	ASSERT_TRUE (accepting.send (keepalive, nano::transport::traffic_type::test));
	ASSERT_TRUE (accepting.send_buffer (buffer, nano::messages::message_type::telemetry_req, nano::transport::traffic_type::test));

	// Each counts once under its type, and both count in the total of sent messages
	ASSERT_EQ (1, node.stats.count (nano::stat::type::message, nano::stat::detail::keepalive, nano::stat::dir::out));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::message, nano::stat::detail::telemetry_req, nano::stat::dir::out));
	ASSERT_EQ (2, node.stats.count (nano::stat::type::message, nano::stat::detail::all, nano::stat::dir::out));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::all, nano::stat::dir::out));

	// A channel that drops everything
	nano::transport::null_channel dropping{ node };
	ASSERT_FALSE (dropping.send (keepalive, nano::transport::traffic_type::test));
	ASSERT_FALSE (dropping.send_buffer (buffer, nano::messages::message_type::telemetry_req, nano::transport::traffic_type::test));

	// The same counters go up for dropped messages, and the total of sent messages stays as it was
	ASSERT_EQ (1, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::keepalive, nano::stat::dir::out));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::telemetry_req, nano::stat::dir::out));
	ASSERT_EQ (2, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::all, nano::stat::dir::out));
	ASSERT_EQ (2, node.stats.count (nano::stat::type::message, nano::stat::detail::all, nano::stat::dir::out));
}
