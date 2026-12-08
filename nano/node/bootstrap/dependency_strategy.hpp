#pragma once

#include <nano/node/bootstrap/bootstrap_context.hpp>

#include <thread>

namespace nano::bootstrap
{
class dependency_strategy
{
public:
	explicit dependency_strategy (bootstrap_context & ctx);

	void start ();
	void stop ();
	void run_one ();

	bool process (nano::messages::asc_pull_ack::account_info_payload const & response, async_tag const & tag);

private:
	void run ();
	void run_sync ();

	// The dependency due to be asked about, if any, without picking it
	nano::block_hash due_blocking (std::chrono::steady_clock::time_point now);
	// Waits until a dependency is due, false once stopped
	bool wait_blocking ();
	// Picks the dependency due now and starts its cooldown, or gives the reserved peer back if none is due any more
	nano::block_hash next_blocking (std::shared_ptr<nano::transport::channel> const & channel);
	bool request_info (nano::block_hash hash, std::shared_ptr<nano::transport::channel> const & channel);

	bootstrap_context & ctx;
	std::thread thread;
	std::thread sync_thread;
};
}
