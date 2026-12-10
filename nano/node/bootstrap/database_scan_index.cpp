#include <nano/lib/utility.hpp>
#include <nano/node/bootstrap/bootstrap_config.hpp>
#include <nano/node/bootstrap/database_scan_index.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/store/ledger/account.hpp>
#include <nano/store/ledger/confirmation_height.hpp>
#include <nano/store/ledger/pending.hpp>

namespace nano::bootstrap
{
/*
 * database_scan_index
 */

database_scan_index::database_scan_index (database_scan_config const & config_a, nano::ledger & ledger_a) :
	config{ config_a },
	ledger{ ledger_a },
	account_scanner{ ledger },
	pending_scanner{ ledger }
{
}

void database_scan_index::reset ()
{
	queue.clear ();

	account_scanner.next = nano::account{ 0 };
	account_scanner.completed = 0;

	pending_scanner.next = nano::account{ 0 };
	pending_scanner.completed = 0;

	account_change_pass = 0;
	pending_change_pass = 0;
}

std::optional<blocks_query> database_scan_index::next (std::function<bool (nano::account const &)> const & filter)
{
	// Hand out the first eligible query already queued
	if (auto query = take (filter, queue.size ()))
	{
		return query;
	}

	// Nothing queued is eligible; stop when the scan has found every account it can offer already queued
	if (exhausted ())
	{
		return std::nullopt;
	}

	// Read on past the rejected queries, so a slow request does not hold back the rest of the ledger
	auto const added = fill ();

	// Only the newly queued queries can be eligible, and fill puts them at the front
	return take (filter, added);
}

std::optional<blocks_query> database_scan_index::take (std::function<bool (nano::account const &)> const & filter, size_t count)
{
	auto & sequenced = queue.get<tag_sequenced> ();

	for (; count > 0; --count)
	{
		release_assert (!sequenced.empty ());

		auto const it = sequenced.begin ();
		if (filter (it->account))
		{
			auto query = *it;
			sequenced.erase (it);

			// The account left the queue, so the scan needs a whole new pass before it can stop reading
			account_change_pass = account_scanner.completed;
			pending_change_pass = pending_scanner.completed;
			return query;
		}

		// Rejected, keep it behind the rest of the queue
		sequenced.relocate (sequenced.end (), it);
	}

	return std::nullopt;
}

bool database_scan_index::exhausted () const
{
	// The pass after the one with the last change must be complete for a table to have been read whole with nothing new
	auto const accounts_queued = account_scanner.completed >= account_change_pass + 2;
	auto const pending_queued = pending_scanner.completed >= pending_change_pass + 2;
	return accounts_queued && pending_queued;
}

size_t database_scan_index::fill ()
{
	auto transaction = ledger.store.tx_begin_read ();

	// Passes the pages belong to, taken before reading them can complete one
	auto const account_pass = account_scanner.completed;
	auto const pending_pass = pending_scanner.completed;

	auto set1 = account_scanner.next_batch (transaction, config.batch_size);
	auto set2 = pending_scanner.next_batch (transaction, config.batch_size);

	// New queries go ahead of the queued ones, keeping their batch order
	auto & sequenced = queue.get<tag_sequenced> ();
	auto const position = sequenced.begin ();

	// Queues the query, or refreshes the query of an account already queued with the newer cursor; returns whether it queued it
	auto enqueue = [&sequenced, position] (blocks_query const & query) {
		auto const [it, inserted] = sequenced.insert (position, query);
		if (!inserted)
		{
			sequenced.replace (it, query);
		}
		return inserted;
	};

	// Build the pull queries while the scan transaction is open, so no secondary lookup is needed on the request path
	size_t added = 0;
	for (auto const & account : set1)
	{
		if (enqueue (prepare_query (transaction, account)))
		{
			++added;
			account_change_pass = account_pass;
		}
	}
	for (auto const & account : set2)
	{
		if (enqueue (prepare_query (transaction, account)))
		{
			++added;
			pending_change_pass = pending_pass;
		}
	}

	return added;
}

blocks_query database_scan_index::prepare_query (nano::store::transaction & transaction, nano::account const & account) const
{
	// The database scan always issues safe requests, starting from the confirmed frontier when available.
	// Accounts without a confirmation height (new or pending-only accounts) are pulled from the account root.
	blocks_query query{};
	query.account = account;
	query.count = config.pull_count;
	query.type = query_type::blocks_by_account;
	query.start = account;

	if (auto conf_info = ledger.store.confirmation_height.get (transaction, account))
	{
		query.type = query_type::blocks_by_hash;
		query.start = conf_info->frontier;
	}

	return query;
}

bool database_scan_index::warmed_up () const
{
	return account_scanner.completed > 0 && pending_scanner.completed > 0;
}

nano::container_info database_scan_index::container_info () const
{
	nano::container_info info;
	info.put ("accounts_iterator", account_scanner.completed);
	info.put ("pending_iterator", pending_scanner.completed);
	return info;
}

/*
 * account_database_scanner
 */

std::deque<nano::account> account_database_scanner::next_batch (nano::store::transaction & transaction, size_t batch_size)
{
	std::deque<nano::account> result;

	auto crawler = ledger.store.account.crawl (transaction, next);

	for (; crawler && result.size () < batch_size; ++crawler)
	{
		auto const & [account, info] = *crawler;
		result.push_back (account);
	}

	// Empty crawler indicates end of ledger
	if (!crawler)
	{
		// Reset for the next ledger iteration
		next = { 0 };
		++completed;
	}
	else
	{
		next = crawler.group_key ();
	}

	return result;
}

/*
 * pending_database_scanner
 */

std::deque<nano::account> pending_database_scanner::next_batch (nano::store::transaction & transaction, size_t batch_size)
{
	std::deque<nano::account> result;

	auto crawler = ledger.store.pending.crawl (transaction, next);

	// Advance group-wise to visit each account once, regardless of its number of pending entries
	for (; crawler && result.size () < batch_size; crawler.next_group ())
	{
		auto const & [key, info] = *crawler;
		result.push_back (key.account);
	}

	// Empty crawler indicates end of ledger
	if (!crawler)
	{
		// Reset for the next ledger iteration
		next = { 0 };
		++completed;
	}
	else
	{
		next = crawler.group_key ();
	}

	return result;
}
}
