#pragma once

#include <nano/lib/constants.hpp>
#include <nano/lib/epochs.hpp>
#include <nano/lib/fwd.hpp>
#include <nano/lib/keypair.hpp>
#include <nano/lib/numbers.hpp>

#include <algorithm>
#include <chrono>
#include <memory>

namespace nano
{
/** Genesis keys and ledger constants for network variants */
class ledger_constants
{
public:
	ledger_constants (nano::network_type);

	nano::keypair zero_key;
	nano::account nano_beta_account;
	nano::account nano_live_account;
	nano::account nano_test_account;
	std::shared_ptr<nano::block> nano_dev_genesis;
	std::shared_ptr<nano::block> nano_beta_genesis;
	std::shared_ptr<nano::block> nano_live_genesis;
	std::shared_ptr<nano::block> nano_test_genesis;
	std::shared_ptr<nano::block> genesis;
	nano::uint128_t genesis_amount;
	nano::account burn_account;
	nano::epochs epochs;
};

/** Node related constants whose value depends on the active network */
class node_constants
{
public:
	explicit node_constants (nano::network_constants const &);

	std::chrono::minutes backup_interval;
	std::chrono::seconds search_pending_interval;
	std::chrono::minutes unchecked_cleaning_interval;

	// Time between collecting online representative samples
	std::chrono::seconds weight_interval;
	// The maximum time to keep online weight samples: 2 weeks on live or 1 day on beta
	std::chrono::seconds weight_cutoff;
};

/** Port-mapping related constants whose value depends on the active network */
class portmapping_constants
{
public:
	explicit portmapping_constants (nano::network_constants const &);

	// Timeouts are primes so they infrequently happen at the same time
	std::chrono::seconds lease_duration;
	std::chrono::seconds health_check_period;
};

/** Bootstrap related constants whose value depends on the active network */
class bootstrap_constants
{
public:
	explicit bootstrap_constants (nano::network_constants const &);

	uint32_t lazy_max_pull_blocks;
	uint32_t lazy_min_pull_blocks;
	unsigned frontier_retry_limit;
	unsigned lazy_retry_limit;
	unsigned lazy_destinations_retry_limit;
	std::chrono::milliseconds gap_cache_bootstrap_start_interval;
	uint32_t default_frontiers_age_seconds;
};

/** Caps a vote solicitation round applies, the dev network sends one copy of a winner per election */
struct solicitation_constants final
{
	std::size_t election_vote_requests{ 50 }; // Reps without a vote asked for one per election
	std::size_t election_fork_requests{ 10 }; // Reps with a non-final vote for a different hash asked again per election, on top of the others
	std::size_t election_block_broadcasts{ 3 }; // Reps without a vote sent the winner block per election
	std::size_t election_fork_broadcasts{ 3 }; // Reps that voted for a different hash sent the winner block per election, on top of the others
	std::size_t channel_messages{ 32 }; // Messages planned per channel and traffic type in one round, what a channel queue takes while below its max threshold
};

/**
 * Election timings and quorum.
 * A tally weighs every vote an election holds, the quorum delta only the weight of the representatives that count as online.
 * So an election must end before a representative it holds a vote of stops counting, which is why that time derives from the election's time to live.
 */
struct election_constants final
{
	std::chrono::milliseconds tick_interval{ 300ms }; // Time between ticks of an election
	std::chrono::milliseconds passive_duration{ 1s }; // Time an election that started with cached votes only listens for before it requests votes
	std::chrono::milliseconds base_latency{ 1s }; // Expected round trip of a vote request, the first gap between an election's vote requests
	std::chrono::milliseconds vote_broadcast_interval{ 15s }; // Between an election's broadcasts of this node's own vote
	std::chrono::milliseconds block_flood_interval{ 30s }; // Between an election's floods of the same winner, the block rebroadcaster's cooldown can hold a flood back for longer
	std::chrono::milliseconds block_broadcast_interval{ 30s }; // Between an election's directed broadcasts of the same winner to the reps that still lack a vote
	std::chrono::milliseconds block_broadcast_delay{ 5s }; // From an election's flood of a winner until its directed broadcast to the reps that still lack a vote
	std::chrono::milliseconds request_interval{ 15s }; // Longest gap between an election's vote requests, the gap doubles up to it from the base latency
	std::chrono::milliseconds time_to_live{ 5min }; // Longest a priority or manual election runs without confirming
	std::chrono::milliseconds time_to_live_hinted{ 30s }; // Longest a hinted or optimistic election runs without confirming
	std::chrono::milliseconds online_rep_cutoff{ std::max (time_to_live, time_to_live_hinted) * 2 }; // How long a representative counts as online after a vote of it reached an election, twice the longest election
	std::chrono::seconds vote_cooldown{ 15s }; // Shortest time between the non-final votes an election takes from one representative
	std::chrono::seconds vote_cooldown_tier_2{ 5s }; // The same for a representative of tier 2
	std::chrono::seconds vote_cooldown_tier_3{ 1s }; // The same for a representative of tier 3
	unsigned quorum_percent{ 67 }; // Percent of the online weight that confirms a block
};

/** Strikes against the address of a misbehaving peer and the bans they earn */
struct peer_penalties_constants final
{
	std::chrono::seconds ban_initial{ 10min }; // Ban the second strike against an address earns, every further strike doubles it
	std::chrono::seconds ban_max{ 1h }; // Longest ban a strike earns
	std::chrono::seconds retention{ 24h }; // How long an address is remembered after its last strike or the end of its ban, its next strike is a first one after that
	std::size_t max_size{ 64 * 1024 }; // Addresses remembered at once, a new one takes the place of the one that would be forgotten soonest
};

nano::work_thresholds work_thresholds_for_network (nano::network_type);

/** Constants whose value depends on the active network */
class network_params
{
public:
	explicit network_params (nano::network_type);

	unsigned kdf_work;
	nano::work_thresholds work;
	nano::network_constants network;
	nano::ledger_constants ledger;
	nano::node_constants node;
	nano::portmapping_constants portmapping;
	nano::bootstrap_constants bootstrap;
	nano::solicitation_constants solicitation;
	nano::election_constants election;
	nano::peer_penalties_constants peer_penalties;
};

namespace dev
{
	extern nano::keypair genesis_key;
	extern nano::network_params network_params;
	extern nano::ledger_constants & constants;
	extern std::shared_ptr<nano::block> & genesis;
}
}
