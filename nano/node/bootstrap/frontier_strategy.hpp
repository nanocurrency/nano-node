#pragma once

#include <nano/lib/thread_pool.hpp>
#include <nano/node/bootstrap/bootstrap_context.hpp>

#include <deque>
#include <memory>
#include <thread>
#include <utility>

namespace nano::bootstrap
{
class frontier_strategy
{
public:
	explicit frontier_strategy (bootstrap_context & ctx);

	void start ();
	void stop ();
	void run_one ();

	bool process (nano::messages::asc_pull_ack::frontiers_payload const & response, async_tag const & tag);
	void timeout (async_tag const & tag);
	void failure (async_tag const & tag);
	void confirm (async_tag const & tag, std::chrono::steady_clock::time_point deadline);

private:
	void run ();

	// Waits until a head is due, false once stopped
	bool wait_frontier ();
	// Picks the head due now and starts its cooldown, or gives the reserved peer back if none is
	nano::account next_frontier (std::shared_ptr<nano::transport::channel> const & channel);
	bool request_frontiers (nano::account start, std::shared_ptr<nano::transport::channel> const & channel);
	void process_frontiers (std::deque<std::pair<nano::account, nano::block_hash>> const & frontiers);

	bootstrap_context & ctx;
	std::thread thread;

	// Dedicated pool for the frontier processing tasks (ledger reads)
	nano::thread_pool workers;
};

struct frontier_classification
{
	std::deque<nano::account> prioritize;
	size_t outdated{ 0 };
	size_t pending{ 0 };
};

frontier_classification classify_frontiers (nano::secure::transaction const &, nano::ledger &, std::deque<std::pair<nano::account, nano::block_hash>> const & frontiers);
}
