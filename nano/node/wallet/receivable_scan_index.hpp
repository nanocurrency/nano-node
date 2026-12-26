#pragma once

#include <nano/lib/fwd.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/numbers_templ.hpp>

#include <boost/multi_index/hashed_index.hpp>
#include <boost/multi_index/mem_fun.hpp>
#include <boost/multi_index/member.hpp>
#include <boost/multi_index/ordered_index.hpp>
#include <boost/multi_index_container.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace mi = boost::multi_index;

namespace nano::wallet
{
/**
 * Wallets that wait to be searched for receivables
 * Those a search was requested for come first, in the order of the requests, then those that are only waiting for the periodic pass over all wallets
 */
class receivable_scan_index final
{
public:
	using clock = std::chrono::steady_clock;

	explicit receivable_scan_index (clock::duration pass_interval);

	// Adds the wallet ahead of those that only wait for the pass, one that was requested already keeps its place
	void request (nano::wallet_id const &);

	// Whether the next pass can begin, which is at once for the first one and an interval after the end of the last one for the others
	bool pass_due (clock::time_point now) const;
	// Adds the wallets of a pass, except for those that wait already
	void begin_pass (std::vector<nano::wallet_id> const &);
	// When the next pass can begin, provided that none is going on
	clock::time_point next_pass () const;

	// Takes out the wallet to search next, none when no wallet waits. Called once the search of the wallet taken before is over, which ends the pass when that was its last one
	std::optional<nano::wallet_id> pop (clock::time_point now);

	bool empty () const;
	std::size_t size () const;

	nano::container_info container_info () const;

private:
	struct entry
	{
		nano::wallet_id wallet;
		bool requested; // Whether its search was requested, it waits for the pass otherwise
		uint64_t sequence; // Counts up with every entry, so that it orders those of the same kind

		// Sorts the requested ones first
		std::pair<bool, uint64_t> order () const;
	};

	// Whether any wallet waits for the pass only
	bool pass_waiting () const;

private:
	// clang-format off
	class tag_wallet {};
	class tag_order {};

	using ordered_wallets = boost::multi_index_container<entry,
	mi::indexed_by<
		mi::hashed_unique<mi::tag<tag_wallet>,
			mi::member<entry, nano::wallet_id, &entry::wallet>>,
		mi::ordered_unique<mi::tag<tag_order>,
			mi::const_mem_fun<entry, std::pair<bool, uint64_t>, &entry::order>>
	>>;
	// clang-format on

	ordered_wallets waiting;

	clock::duration const pass_interval;

	// Whether a pass has begun and is not over yet
	bool passing{ false };
	clock::time_point next_pass_timestamp{};

	uint64_t next_sequence{ 0 };
};
}
