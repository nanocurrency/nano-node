#pragma once

#include <nano/lib/numbers.hpp>
#include <nano/secure/network_params.hpp>

#include <chrono>
#include <optional>

namespace nano
{
/**
 * Paces outbound election activity: vote broadcasts, winner floods, directed winner broadcasts and confirmation requests.
 * Pure logic with injected time, guarded externally by the owning election's mutex.
 */
class election_pacing final
{
public:
	explicit election_pacing (nano::election_constants const &);

	// Vote broadcast is due when the vote interval elapsed since the last paced one (or none was sent yet)
	bool due_vote (std::chrono::steady_clock::time_point now) const;
	// Record a paced vote that went out
	void vote_sent (std::chrono::steady_clock::time_point now);
	// Count a vote that went out ahead of its turn, the next paced vote keeps its time and repeats it if it was dropped
	void early_vote_sent ();
	// Allow the next vote broadcast immediately
	void reset_vote ();
	// Number of votes recorded as sent, early ones included
	unsigned vote_count () const;

	// Winner flood is due when none went out yet, the flood interval elapsed or the winner changed
	bool due_flood (nano::block_hash const & winner, std::chrono::steady_clock::time_point now) const;
	void flood_sent (nano::block_hash const & winner, std::chrono::steady_clock::time_point now);
	// True until the first flood is recorded
	bool is_first_flood () const;

	// Directed winner broadcast is due once the block delay passed since the winner's latest flood, then again after the block interval or for a new winner
	bool due_broadcast (nano::block_hash const & winner, std::chrono::steady_clock::time_point now) const;
	void broadcast_sent (nano::block_hash const & winner, std::chrono::steady_clock::time_point now);

	// Confirmation request is due when none went out yet or the request interval elapsed since the latest one
	bool due_request (std::chrono::steady_clock::time_point now) const;
	// Record a confirmation request that went out, each one doubles the gap to the next up to the configured request interval
	void request_sent (std::chrono::steady_clock::time_point now);

	// Time from the latest confirmation request until the next one, between the base latency and the configured request interval
	std::chrono::milliseconds request_interval () const;
	// Number of confirmation requests recorded as sent
	unsigned request_count () const;

private:
	nano::election_constants const params;

	// Latest time of each paced action, with the winner of the latest block action and the number of votes, floods and requests
	std::optional<std::chrono::steady_clock::time_point> last_vote;
	unsigned votes{ 0 };
	std::optional<std::chrono::steady_clock::time_point> last_flood;
	nano::block_hash last_flood_hash{ 0 };
	unsigned floods{ 0 };
	std::optional<std::chrono::steady_clock::time_point> last_broadcast;
	nano::block_hash last_broadcast_hash{ 0 };
	std::optional<std::chrono::steady_clock::time_point> last_request;
	unsigned requests{ 0 };
};
}
