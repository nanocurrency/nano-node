#include <nano/lib/assert.hpp>
#include <nano/node/wallet/receivable_batch.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_cemented.hpp>
#include <nano/store/ledger/pending.hpp>

#include <algorithm>

namespace nano::wallet
{
receivable_batch find_receivables (nano::ledger const & ledger, nano::secure::transaction const & ledger_txn, std::deque<nano::account> const & accounts, nano::pending_key const & start, nano::uint128_t const & min_amount, std::size_t max_count)
{
	debug_assert (max_count > 0);

	receivable_batch batch;
	auto const end = ledger.store.pending.end (ledger_txn);
	for (auto account = std::ranges::lower_bound (accounts, start.account); account != accounts.end (); ++account)
	{
		if (batch.accounts + batch.receivables >= max_count)
		{
			batch.next = nano::pending_key{ *account, 0 };
			return batch;
		}
		++batch.accounts;

		// The account that the last batch stopped in goes on from there
		auto const first = *account == start.account ? start : nano::pending_key{ *account, 0 };
		auto entry = ledger.store.pending.begin (ledger_txn, first);
		while (entry != end && entry->first.account == *account)
		{
			auto const & [key, info] = *entry;
			if (info.amount.number () >= min_amount)
			{
				batch.found.push_back ({ .account = key.account,
				.send_hash = key.hash,
				.source = info.source,
				.amount = info.amount.number (),
				.confirmed = ledger.cemented.block_exists_or_pruned (ledger_txn, key.hash) });
			}
			++batch.receivables;
			++entry;

			// Checked after a receivable is read, so that every batch gets further than the last one
			if (batch.accounts + batch.receivables >= max_count && entry != end && entry->first.account == *account)
			{
				batch.next = entry->first;
				return batch;
			}
		}
	}
	return batch;
}
}
