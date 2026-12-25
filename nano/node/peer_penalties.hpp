#pragma once

#include <nano/lib/network_types.hpp>
#include <nano/node/fwd.hpp>
#include <nano/node/peer_penalties_index.hpp>
#include <nano/node/transport/fwd.hpp>

#include <chrono>
#include <memory>
#include <mutex>
#include <string_view>

namespace nano
{
class peer_penalties_config final
{
public:
	nano::error deserialize (nano::tomlconfig &);
	nano::error serialize (nano::tomlconfig &) const;

public:
	bool enable{ true };
};

// What a peer is penalized for
enum class peer_offense
{
	vote_signature, // Delivered a vote whose signature does not verify
	block_signature, // Delivered a block whose signature does not verify
};

std::string_view to_string (peer_offense);
nano::stat::detail to_stat_detail (peer_offense);

/**
 * Penalizes peers that misbehave.
 * A reported peer loses its connection and its address takes a strike.
 * The first strike against an address is a warning, every further one while the address is remembered bans it for a growing time.
 * Strikes and bans are kept in memory only.
 */
class peer_penalties final
{
public:
	using clock = std::chrono::steady_clock;

public:
	peer_penalties (nano::peer_penalties_config const &, nano::peer_penalties_constants const &, nano::stats &, nano::logger &);

	// Penalizes the peer behind the channel for an offense at `now`
	// Only a connection to a network peer is penalized, and only once, whatever else is reported on it
	// Safe to call from any thread and under any lock: the connection is closed without waiting for it
	void report (std::shared_ptr<nano::transport::channel> const &, nano::peer_offense, clock::time_point now = clock::now ());

	// Whether connections with the address are refused at `now`
	bool banned (nano::ip_address const &, clock::time_point now = clock::now ()) const;

	nano::container_info container_info () const;

private: // Dependencies
	nano::peer_penalties_config const & config;
	nano::stats & stats;
	nano::logger & logger;

private:
	nano::peer_penalties_index index;
	mutable std::mutex mutex;
};
}
