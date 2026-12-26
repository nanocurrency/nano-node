#include <nano/lib/assert.hpp>
#include <nano/lib/container_info.hpp>
#include <nano/node/wallet/receivable_scan_index.hpp>

#include <algorithm>

namespace nano::wallet
{
receivable_scan_index::receivable_scan_index (clock::duration pass_interval_a) :
	pass_interval{ pass_interval_a }
{
}

void receivable_scan_index::request (nano::wallet_id const & wallet)
{
	auto & by_wallet = searches.get<tag_wallet> ();
	auto const existing = by_wallet.equal_range (wallet);

	// One that has yet to begin will find whatever this request is about
	bool const waiting = std::any_of (existing.first, existing.second, [] (search const & item) {
		return item.reason == reason::requested && !item.begun;
	});
	if (waiting)
	{
		return;
	}

	// The requested search covers all that the pass's one has left to do
	for (auto it = existing.first; it != existing.second;)
	{
		it = it->reason == reason::pass ? by_wallet.erase (it) : std::next (it);
	}
	by_wallet.insert (search{ .reason = reason::requested, .id = next_id++, .wallet = wallet });
}

bool receivable_scan_index::pass_due (clock::time_point now) const
{
	return !passing && now >= next_pass_timestamp;
}

void receivable_scan_index::begin_pass (std::vector<nano::wallet_id> const & wallets, clock::time_point now)
{
	debug_assert (!passing);
	passing = true;

	for (auto const & wallet : wallets)
	{
		if (!searches.get<tag_wallet> ().contains (wallet))
		{
			searches.insert (search{ .reason = reason::pass, .id = next_id++, .wallet = wallet });
		}
	}
	end_pass_if_over (now);
}

auto receivable_scan_index::next_pass () const -> clock::time_point
{
	debug_assert (!passing);
	return next_pass_timestamp;
}

bool receivable_scan_index::any (reason reason) const
{
	auto const & by_order = searches.get<tag_order> ();
	auto const first = by_order.lower_bound (std::pair{ reason, uint64_t{ 0 } });
	return first != by_order.end () && first->reason == reason;
}

auto receivable_scan_index::next (reason reason) -> std::optional<search>
{
	if (!any (reason))
	{
		return std::nullopt;
	}
	auto & by_order = searches.get<tag_order> ();
	auto const first = by_order.lower_bound (std::pair{ reason, uint64_t{ 0 } });
	by_order.modify (first, [] (search & item) { item.begun = true; });
	return *first;
}

void receivable_scan_index::advance (search const & done, std::optional<nano::pending_key> const & next, clock::time_point now)
{
	// A search of the pass is gone by now when its wallet was requested during the batch
	auto & by_order = searches.get<tag_order> ();
	if (auto const existing = by_order.find (done.order ()); existing != by_order.end ())
	{
		if (next)
		{
			by_order.modify (existing, [&next] (search & item) { item.next = next.value (); });
		}
		else
		{
			by_order.erase (existing);
		}
	}
	end_pass_if_over (now);
}

void receivable_scan_index::end_pass_if_over (clock::time_point now)
{
	if (passing && !any (reason::pass))
	{
		passing = false;
		next_pass_timestamp = now + pass_interval;
	}
}

bool receivable_scan_index::empty () const
{
	return searches.empty ();
}

std::size_t receivable_scan_index::size () const
{
	return searches.size ();
}

nano::container_info receivable_scan_index::container_info () const
{
	nano::container_info info;
	info.put ("searches", searches.size ());
	return info;
}

/*
 * receivable_scan_index::search
 */

auto receivable_scan_index::search::order () const -> std::pair<receivable_scan_index::reason, uint64_t>
{
	return { reason, id };
}
}
