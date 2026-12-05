#pragma once

#include <nano/node/block_source.hpp>
#include <nano/secure/fwd.hpp>

namespace nano::bootstrap
{
// How a processed block reached the node, as far as the account sets are concerned
enum class block_origin
{
	live, // Flooded by the network, whether by the node that created it or by one passing it on
	bootstrap, // Pulled by bootstrap while syncing its account
	other,
};

// What a processed block means for the account sets
enum class account_feedback
{
	none,
	progressed, // The account made progress, so more of it is worth pulling
	landed, // A live block made progress: the waits it settles end, but its account is not worth pulling for it
	blocked, // The account cannot progress until a missing source block arrives
	behind, // The network is ahead of the ledger on this account, so it is worth pulling
};

// Decides how a block reached the node, given its block source
block_origin classify_origin (nano::block_source);

// Decides what the result of a processed block means for the account sets, given where the block came from
account_feedback classify_feedback (nano::block_status, nano::block_source);
}
