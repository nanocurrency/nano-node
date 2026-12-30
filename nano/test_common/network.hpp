#pragma once

#include <nano/node/endpoint.hpp>
#include <nano/node/fwd.hpp>
#include <nano/node/transport/traffic_type.hpp>
#include <nano/test_common/system.hpp>

#include <optional>

namespace nano
{
namespace test
{
	class system;
	/** Waits until a TCP connection is established and returns the TCP channel on success*/
	std::shared_ptr<nano::transport::tcp_channel> establish_tcp (nano::test::system &, nano::node &, nano::endpoint const &);

	/** Adds a node to the system without establishing connections */
	std::shared_ptr<nano::node> add_outer_node (nano::test::system & system, nano::node_config const & config_a, nano::node_flags const &);
	std::shared_ptr<nano::node> add_outer_node (nano::test::system & system, nano::node_config const & config_a);

	/** Adds a node to the system without establishing connections */
	std::shared_ptr<nano::node> add_outer_node (nano::test::system & system, nano::node_flags const &);
	std::shared_ptr<nano::node> add_outer_node (nano::test::system & system);

	/** Returns a TCP port that is free now; nothing reserves it, so another socket may take it before the caller binds it */
	uint16_t pick_free_port ();

	/** An endpoint where a connect gets no answer, for a test that needs one to stay pending. Nothing where this host's network turns such a connect down instead, which the call finds out by trying for half a second */
	std::optional<nano::endpoint> unanswered_endpoint ();

	/** Congests the node's network for the traffic type: every channel it has now reports that traffic as full until unsaturate_network () */
	void saturate_network (nano::node &, nano::transport::traffic_type);
	void unsaturate_network (nano::node &, nano::transport::traffic_type);
}
}
