#pragma once

#include <nano/lib/container_info.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/numbers_templ.hpp>
#include <nano/node/bootstrap/queries.hpp>
#include <nano/node/fwd.hpp>
#include <nano/secure/pending_info.hpp>

#include <boost/multi_index/hashed_index.hpp>
#include <boost/multi_index/member.hpp>
#include <boost/multi_index/sequenced_index.hpp>
#include <boost/multi_index_container.hpp>

#include <deque>
#include <optional>

namespace mi = boost::multi_index;

namespace nano::bootstrap
{
struct account_database_scanner
{
	nano::ledger & ledger;

	std::deque<nano::account> next_batch (nano::store::transaction &, size_t batch_size);

	nano::account next{ 0 };
	size_t completed{ 0 };
};

struct pending_database_scanner
{
	nano::ledger & ledger;

	std::deque<nano::account> next_batch (nano::store::transaction &, size_t batch_size);

	nano::account next{ 0 };
	size_t completed{ 0 };
};

class database_scan_index
{
public:
	database_scan_index (database_scan_config const &, nano::ledger &);

	// Returns a safe pull query for an account that passes the filter, or nullopt when there is none; rejected queries stay queued for later calls
	std::optional<blocks_query> next (std::function<bool (nano::account const &)> const & filter);

	// Indicates if a full ledger iteration has taken place e.g. warmed up
	bool warmed_up () const;

	void reset ();

	nano::container_info container_info () const;

private: // Dependencies
	database_scan_config const & config;
	nano::ledger & ledger;

private:
	// Reads the next batch: queues accounts not queued yet ahead of the queued ones and refreshes the queries of the rest; returns how many it queued
	size_t fill ();

	// Takes the first of the `count` front queries whose account passes the filter, moving each rejected one to the back
	std::optional<blocks_query> take (std::function<bool (nano::account const &)> const & filter, size_t count);

	// Whether every account the scan can offer is queued: each table has had a whole pass that queued nothing new since the queue last changed
	bool exhausted () const;

	// Builds a safe pull query for the given account, starting from the confirmed frontier when available
	blocks_query prepare_query (nano::store::transaction &, nano::account const &) const;

private:
	account_database_scanner account_scanner;
	pending_database_scanner pending_scanner;

	// clang-format off
	class tag_sequenced {};
	class tag_account {};

	using ordered_queries = boost::multi_index_container<blocks_query,
	mi::indexed_by<
		mi::sequenced<mi::tag<tag_sequenced>>,
		mi::hashed_unique<mi::tag<tag_account>,
			mi::member<blocks_query, nano::account, &blocks_query::account>>
	>>;
	// clang-format on

	// Queries not yet handed out, at most one per account, the rejected ones included
	ordered_queries queue;

	// Pass of each scanner in which the queue last changed: a read from its table queued a new account, or a query was handed out
	size_t account_change_pass{ 0 };
	size_t pending_change_pass{ 0 };
};
}
