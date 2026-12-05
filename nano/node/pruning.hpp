#pragma once

#include <nano/lib/background_pacer.hpp>
#include <nano/lib/locks.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/node/fwd.hpp>

#include <condition_variable>
#include <deque>
#include <thread>

namespace nano
{
class pruning final
{
public:
	pruning (nano::node_config const &, nano::node_flags const &, nano::ledger &, nano::stats &, nano::logger &);
	~pruning ();

	void start ();
	void stop ();

	nano::container_info container_info () const;

	void ledger_pruning (uint64_t batch_size, bool bootstrap_weight_reached);
	bool collect_ledger_pruning_targets (std::deque<nano::block_hash> & pruning_targets_out, nano::account & last_account_out, uint64_t batch_read_size, uint64_t max_depth, uint64_t cutoff_time);

private: // Dependencies
	nano::node_config const & config;
	nano::node_flags const & flags;
	nano::ledger & ledger;
	nano::stats & stats;
	nano::logger & logger;

private:
	// Progress of one pass over the ledger
	struct pass
	{
		uint64_t max_depth; // Most blocks kept at the head of an account
		uint64_t cutoff_time; // Blocks newer than this are kept
		nano::account last_account{ 1 }; // Where the search for targets continues; 0 Burn account is never opened. So it can be used to break loop
		std::deque<nano::block_hash> targets; // Found by the search and not pruned yet
		bool targets_finished{ false }; // Whether the search went through every account
		uint64_t pruned_count{ 0 };
	};

	void run ();

	// Starts a pass with the limits that hold at this moment
	pass begin_pass (bool bootstrap_weight_reached);

	// Searches for the next targets of the pass and prunes one batch of them; returns whether the pass has more to do
	bool prune_batch (pass &, uint64_t batch_size);

private:
	// Holds the pruning thread to its duty limit
	nano::background_pacer pacer;

	bool stopped{ false };
	nano::condition_variable condition;
	mutable nano::mutex mutex;
	std::thread thread;
};
}