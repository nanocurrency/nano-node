#pragma once

#include <nano/lib/fwd.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/numbers_templ.hpp>
#include <nano/secure/pending_info.hpp>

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
 * Searches of the wallets for receivables that wait or are under way
 * The requested ones and those of the periodic pass over all wallets are kept apart, each kind is worked through in the order it was added
 * A search runs in batches. After each of them the index is told where the search goes on, so that others can run in between
 */
class receivable_scan_index final
{
public:
	using clock = std::chrono::steady_clock;

	// Why a wallet is searched
	enum class reason
	{
		requested, // It was unlocked, or an RPC or the Qt wallet asked for it
		pass, // The periodic pass over all wallets came to it
	};

	// A search of one wallet
	struct search
	{
		receivable_scan_index::reason reason;
		uint64_t id; // Counts up with every search, which tells apart those of the same wallet
		nano::wallet_id wallet;
		bool begun{ false }; // Whether its first batch has been handed out
		nano::pending_key next{}; // Where its next batch starts

		// Sorts by reason, then by age
		std::pair<receivable_scan_index::reason, uint64_t> order () const;
	};

public:
	explicit receivable_scan_index (clock::duration pass_interval);

	// Requests one search of the whole wallet, which the pass then leaves out. Does nothing while a requested one has yet to begin
	void request (nano::wallet_id const &);

	// Whether the next pass can begin, which is at once for the first one and an interval after the end of the last one for the others
	bool pass_due (clock::time_point now) const;
	// Adds the searches of a pass over the wallets, leaving out those with a requested one
	void begin_pass (std::vector<nano::wallet_id> const &, clock::time_point now);
	// When the next pass can begin, provided that none is going on
	clock::time_point next_pass () const;

	// Whether any search is left with this reason
	bool any (reason) const;
	// The search with this reason whose batch is to run next, none when none is left
	std::optional<search> next (reason);
	// Records that a batch of the search is done: the search goes on at `next`, or is over without one. The pass is over with its last search
	void advance (search const &, std::optional<nano::pending_key> const & next, clock::time_point now);

	bool empty () const;
	std::size_t size () const;

	nano::container_info container_info () const;

private:
	// Ends the pass once none of its searches is left
	void end_pass_if_over (clock::time_point now);

private:
	// clang-format off
	class tag_order {};
	class tag_wallet {};

	using ordered_searches = boost::multi_index_container<search,
	mi::indexed_by<
		mi::ordered_unique<mi::tag<tag_order>,
			mi::const_mem_fun<search, std::pair<reason, uint64_t>, &search::order>>,
		mi::hashed_non_unique<mi::tag<tag_wallet>, // A requested search can wait behind one that is under way
			mi::member<search, nano::wallet_id, &search::wallet>>
	>>;
	// clang-format on

	ordered_searches searches;

	clock::duration const pass_interval;

	// Whether a pass has begun and is not over yet
	bool passing{ false };
	clock::time_point next_pass_timestamp{};

	uint64_t next_id{ 0 };
};
}
