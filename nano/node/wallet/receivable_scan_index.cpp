#include <nano/lib/assert.hpp>
#include <nano/lib/container_info.hpp>
#include <nano/node/wallet/receivable_scan_index.hpp>

namespace nano::wallet
{
receivable_scan_index::receivable_scan_index (clock::duration pass_interval_a) :
	pass_interval{ pass_interval_a }
{
}

void receivable_scan_index::request (nano::wallet_id const & wallet)
{
	auto & by_wallet = waiting.get<tag_wallet> ();
	auto const existing = by_wallet.find (wallet);
	if (existing == by_wallet.end ())
	{
		by_wallet.insert (entry{ .wallet = wallet, .requested = true, .sequence = next_sequence++ });
	}
	else if (!existing->requested)
	{
		// No longer left to the pass, it goes behind the wallets requested before it
		by_wallet.modify (existing, [this] (entry & item) {
			item.requested = true;
			item.sequence = next_sequence++;
		});
	}
}

bool receivable_scan_index::pass_due (clock::time_point now) const
{
	return !passing && now >= next_pass_timestamp;
}

void receivable_scan_index::begin_pass (std::vector<nano::wallet_id> const & wallets)
{
	debug_assert (!passing);
	passing = true;

	// The insert leaves a wallet that waits already where it is
	for (auto const & wallet : wallets)
	{
		waiting.get<tag_wallet> ().insert (entry{ .wallet = wallet, .requested = false, .sequence = next_sequence++ });
	}
}

auto receivable_scan_index::next_pass () const -> clock::time_point
{
	debug_assert (!passing);
	return next_pass_timestamp;
}

std::optional<nano::wallet_id> receivable_scan_index::pop (clock::time_point now)
{
	// The search of the pass's last wallet is over by now
	if (passing && !pass_waiting ())
	{
		passing = false;
		next_pass_timestamp = now + pass_interval;
	}

	auto & by_order = waiting.get<tag_order> ();
	if (by_order.empty ())
	{
		return std::nullopt;
	}
	auto const wallet = by_order.begin ()->wallet;
	by_order.erase (by_order.begin ());
	return wallet;
}

bool receivable_scan_index::pass_waiting () const
{
	// Those that wait for the pass are the last ones in order
	auto const & by_order = waiting.get<tag_order> ();
	return !by_order.empty () && !by_order.rbegin ()->requested;
}

bool receivable_scan_index::empty () const
{
	return waiting.empty ();
}

std::size_t receivable_scan_index::size () const
{
	return waiting.size ();
}

nano::container_info receivable_scan_index::container_info () const
{
	nano::container_info info;
	info.put ("waiting", waiting.size ());
	return info;
}

/*
 * receivable_scan_index::entry
 */

std::pair<bool, uint64_t> receivable_scan_index::entry::order () const
{
	return { !requested, sequence };
}
}
