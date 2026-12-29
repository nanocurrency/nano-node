#include <nano/secure/election_pacing.hpp>

#include <algorithm>

nano::election_pacing::election_pacing (nano::election_constants const & params_a) :
	params{ params_a }
{
}

bool nano::election_pacing::due_vote (std::chrono::steady_clock::time_point now) const
{
	return !last_vote || now >= *last_vote + params.vote_broadcast_interval;
}

void nano::election_pacing::vote_sent (std::chrono::steady_clock::time_point now)
{
	last_vote = now;
	++votes;
}

void nano::election_pacing::early_vote_sent ()
{
	++votes;
}

void nano::election_pacing::reset_vote ()
{
	last_vote.reset ();
}

unsigned nano::election_pacing::vote_count () const
{
	return votes;
}

bool nano::election_pacing::due_flood (nano::block_hash const & winner, std::chrono::steady_clock::time_point now) const
{
	return !last_flood || *last_flood + params.block_flood_interval < now || winner != last_flood_hash;
}

void nano::election_pacing::flood_sent (nano::block_hash const & winner, std::chrono::steady_clock::time_point now)
{
	last_flood = now;
	last_flood_hash = winner;
	++floods;
}

bool nano::election_pacing::is_first_flood () const
{
	return floods == 0;
}

bool nano::election_pacing::due_broadcast (nano::block_hash const & winner, std::chrono::steady_clock::time_point now) const
{
	// The winner's flood goes first, the reps that still lack a vote get it directly once the flood had time to spread
	if (!last_flood || winner != last_flood_hash || now < *last_flood + params.block_broadcast_delay)
	{
		return false;
	}
	return !last_broadcast || *last_broadcast + params.block_broadcast_interval < now || winner != last_broadcast_hash;
}

void nano::election_pacing::broadcast_sent (nano::block_hash const & winner, std::chrono::steady_clock::time_point now)
{
	last_broadcast = now;
	last_broadcast_hash = winner;
}

bool nano::election_pacing::due_request (std::chrono::steady_clock::time_point now) const
{
	return !last_request || request_interval () < now - *last_request;
}

void nano::election_pacing::request_sent (std::chrono::steady_clock::time_point now)
{
	last_request = now;
	++requests;
}

std::chrono::milliseconds nano::election_pacing::request_interval () const
{
	// One doubling per request after the first, bounded so the shift of a long running election cannot overflow
	auto const doublings = requests > 0 ? std::min (requests - 1, 31u) : 0u;
	return std::min (params.base_latency * (1u << doublings), params.request_interval);
}

unsigned nano::election_pacing::request_count () const
{
	return requests;
}
