#include <nano/lib/container_info.hpp>
#include <nano/lib/enum_util.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/network_formatting.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/tomlconfig.hpp>
#include <nano/node/peer_penalties.hpp>
#include <nano/node/transport/formatting.hpp>
#include <nano/node/transport/tcp_channel.hpp>
#include <nano/secure/network_params.hpp>

using namespace std::chrono_literals;

/*
 * peer_penalties
 */

nano::peer_penalties::peer_penalties (nano::peer_penalties_config const & config_a, nano::peer_penalties_constants const & constants_a, nano::stats & stats_a, nano::logger & logger_a) :
	config{ config_a },
	stats{ stats_a },
	logger{ logger_a },
	index{ constants_a }
{
}

void nano::peer_penalties::report (std::shared_ptr<nano::transport::channel> const & channel, nano::peer_offense offense, clock::time_point now)
{
	stats.inc (nano::stat::type::peer_penalties_offense, to_stat_detail (offense));

	// A local channel carries this node's own traffic, there is no peer behind it
	auto const connection = std::dynamic_pointer_cast<nano::transport::tcp_channel> (channel);
	if (connection == nullptr)
	{
		stats.inc (nano::stat::type::peer_penalties, nano::stat::detail::ignored);
		return;
	}
	if (!config.enable)
	{
		stats.inc (nano::stat::type::peer_penalties, nano::stat::detail::disabled);
		return;
	}
	// What the connection had queued when it was caught is still processed, a further offense in it does not count again
	if (!connection->mark_penalized ())
	{
		stats.inc (nano::stat::type::peer_penalties, nano::stat::detail::repeated);
		return;
	}

	auto const address = connection->get_remote_endpoint ().address ();

	std::unique_lock lock{ mutex };
	auto const penalty = index.strike (address, now);
	lock.unlock ();

	if (penalty.ban > 0s)
	{
		stats.inc (nano::stat::type::peer_penalties, nano::stat::detail::banned);
		logger.paced (15s).warn (nano::log::type::peer_penalties, "Banned peer address {} for {}s: strike {} for {} ({})",
		address,
		penalty.ban.count (),
		penalty.strikes,
		to_string (offense),
		channel);
	}
	else
	{
		stats.inc (nano::stat::type::peer_penalties, nano::stat::detail::warned);
		logger.paced (15s).info (nano::log::type::peer_penalties, "Closing connection to peer address {}: first strike for {} ({})",
		address,
		to_string (offense),
		channel);
	}

	// Closed without waiting for the connection's tasks, which a reporting thread may be in no position to do
	connection->async_close ();
}

bool nano::peer_penalties::banned (nano::ip_address const & address, clock::time_point now) const
{
	std::lock_guard guard{ mutex };
	return index.banned (address, now);
}

nano::container_info nano::peer_penalties::container_info () const
{
	std::lock_guard guard{ mutex };

	nano::container_info info;
	info.put ("addresses", index.size ());
	return info;
}

/*
 * peer_penalties_config
 */

nano::error nano::peer_penalties_config::serialize (nano::tomlconfig & toml) const
{
	toml.put ("enable", enable, "Enable or disable penalties for misbehaving peers. A peer that sends a vote or publishes a block whose signature does not verify loses its connection, and its address is refused for a while when it does so again. When disabled such offenses are only counted.\ntype:bool");

	return toml.get_error ();
}

nano::error nano::peer_penalties_config::deserialize (nano::tomlconfig & toml)
{
	toml.get ("enable", enable);

	return toml.get_error ();
}

/*
 *
 */

std::string_view nano::to_string (nano::peer_offense offense)
{
	return nano::enum_to_string (offense);
}

nano::stat::detail nano::to_stat_detail (nano::peer_offense offense)
{
	return nano::enum_convert<nano::stat::detail> (offense);
}
