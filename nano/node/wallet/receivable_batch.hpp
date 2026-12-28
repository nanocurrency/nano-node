#pragma once

#include <nano/lib/numbers.hpp>
#include <nano/secure/fwd.hpp>
#include <nano/secure/pending_info.hpp>

#include <cstddef>
#include <deque>
#include <optional>

namespace nano::wallet
{
// A send that one of the searched accounts has not received yet
struct receivable
{
	nano::account account; // Account the send is to
	nano::block_hash send_hash; // Hash of the send
	nano::account source; // Account the send is from
	nano::uint128_t amount{ 0 }; // Amount of the send
	bool confirmed{ false }; // Whether the send is cemented, which it has to be before it is received

	bool operator== (receivable const &) const = default;
};

// What one batch of a search for receivables found
struct receivable_batch
{
	std::deque<receivable> found; // Receivables of at least the minimum amount, ordered by account and send hash
	std::size_t accounts{ 0 }; // Accounts looked up
	std::size_t receivables{ 0 }; // Receivables read, those below the minimum included
	std::optional<nano::pending_key> next; // Where the next batch starts, none when all the accounts have been searched
};

/*
 * Reads the receivables of the accounts, which are in ascending order, from `start` on
 * Stops once it has read `max_count` accounts and receivables, also in the middle of an account
 * The ledger may change until the next batch, which reads whatever is there from its start on
 */
receivable_batch find_receivables (nano::ledger const &, nano::secure::transaction const &, std::deque<nano::account> const & accounts, nano::pending_key const & start, nano::uint128_t const & min_amount, std::size_t max_count);
}
