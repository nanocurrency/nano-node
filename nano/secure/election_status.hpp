#pragma once

#include <nano/lib/fwd.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/stats_enums.hpp>
#include <nano/secure/election_ballot.hpp>
#include <nano/secure/fwd.hpp>

#include <chrono>
#include <memory>
#include <vector>

namespace nano
{
/* Classifies how a cemented block came to be confirmed */
enum class confirmation_type
{
	active_confirmed_quorum, // Winner of its own election reaching final quorum
	active_confirmation_height, // Cemented under a dependent election while its own election was still live
	inactive_confirmation_height, // Cemented without a live election
};

std::string_view to_string (confirmation_type);
nano::stat::detail to_stat_detail (confirmation_type);

/** Summary of an election */
struct election_status final
{
	std::shared_ptr<nano::block> winner{}; // The winning block
	nano::amount tally{ 0 }; // Vote weight behind the winner, normal + final votes
	nano::amount final_tally{ 0 }; // Vote weight behind the winner, final votes only
	std::chrono::system_clock::time_point election_end{}; // When the election confirmed, as system time
	std::chrono::milliseconds election_duration{}; // Time from election start to confirmation
	unsigned confirmation_request_count{ 0 }; // Confirmation requests sent
	unsigned vote_broadcast_count{ 0 }; // Votes broadcast for the winner
	unsigned block_count{ 0 }; // Held fork blocks
	unsigned voter_count{ 0 }; // Representatives with a recorded vote

	bool operator== (nano::election_status const &) const = default;

	void operator() (nano::object_stream &) const;
};

/** Status extended with copies of the ballot state, all taken as one consistent snapshot */
struct election_extended_status final
{
	nano::election_behavior behavior; // Scheduling behavior at the time of the snapshot
	nano::election_status status; // The status summary
	std::vector<nano::vote_with_weight_info> votes; // All recorded votes with representative weights, heaviest rep first
	nano::election_ballot::block_map blocks; // All held blocks by hash
	nano::election_ballot::weight_map weights; // Vote weight by hash behind every held block and every voted-for hash, zero-vote blocks included

	void operator() (nano::object_stream &) const;
};

/** Notification payload for a confirmed block */
struct block_confirmation_info final
{
	nano::election_status status; // Election summary for the confirmed block
	nano::confirmation_type type; // How the block came to be confirmed
	std::vector<nano::vote_with_weight_info> votes; // Recorded votes with representative weights
	nano::account account; // Account of the confirmed block
	nano::amount amount; // Amount transferred by the block
	bool is_state_send{ false }; // The block is a state send
	bool is_state_epoch{ false }; // The block is a state epoch
};
}
