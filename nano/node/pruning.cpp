#include <nano/lib/logging.hpp>
#include <nano/lib/saturate.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/thread_roles.hpp>
#include <nano/lib/threading.hpp>
#include <nano/node/node.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/pruning.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/store/ledger/confirmation_height.hpp>

nano::pruning::pruning (nano::node_config const & config_a, nano::node_flags const & flags_a, nano::ledger & ledger_a, nano::stats & stats_a, nano::logger & logger_a) :
	config{ config_a },
	flags{ flags_a },
	ledger{ ledger_a },
	stats{ stats_a },
	logger{ logger_a },
	pacer{ nano::rate_limit::unlimited (), nano::duty_limit{ .percent = config.pruning_duty_limit } }
{
}

nano::pruning::~pruning ()
{
	// Thread must be stopped before destruction
	debug_assert (!thread.joinable ());
}

void nano::pruning::start ()
{
	debug_assert (!thread.joinable ());

	// The persisted ledger flag is authoritative, a pruned ledger is always actively pruning
	if (!ledger.flags.pruning)
	{
		return;
	}

	thread = std::thread{ [this] () {
		nano::thread_role::set (nano::thread_role::name::pruning);
		run ();
	} };
}

void nano::pruning::stop ()
{
	{
		nano::lock_guard<nano::mutex> lock{ mutex };
		stopped = true;
	}
	condition.notify_all ();
	nano::join_or_pass (thread);
}

void nano::pruning::run ()
{
	nano::unique_lock<nano::mutex> lock{ mutex };
	while (!stopped)
	{
		bool bootstrap_height_reached = ledger.bootstrap_height_reached ();
		uint64_t const batch_size = flags.block_processor_batch_size != 0 ? flags.block_processor_batch_size : 2 * 1024;

		// One pass over the ledger, resting between its batches as the pacer asks
		auto current = begin_pass (bootstrap_height_reached);
		bool more = true;
		while (more)
		{
			// Wait for the pacer
			auto ticket = pacer.enter (batch_size, lock, condition, [this] { return stopped; });
			if (!ticket)
			{
				return;
			}

			if (ticket.duty_limited ())
			{
				stats.inc (nano::stat::type::pruning, nano::stat::detail::duty_limited);
			}

			auto const pruned_before = current.pruned_count;

			lock.unlock ();
			more = prune_batch (current, batch_size);
			lock.lock ();

			ticket.leave (current.pruned_count - pruned_before);
		}

		logger.info (nano::log::type::pruning, "Recently pruned blocks: {}", current.pruned_count);

		auto const ledger_pruning_interval (bootstrap_height_reached ? config.max_pruning_age : std::min (config.max_pruning_age, std::chrono::seconds (15 * 60)));
		logger.debug (nano::log::type::pruning, "Next pruning iteration in {}s", ledger_pruning_interval.count ());

		condition.wait_for (lock, ledger_pruning_interval, [this] () {
			return stopped;
		});
	}
}

void nano::pruning::ledger_pruning (uint64_t const batch_size_a, bool bootstrap_weight_reached_a)
{
	auto current = begin_pass (bootstrap_weight_reached_a);
	bool more = true;
	while (more && !stopped)
	{
		more = prune_batch (current, batch_size_a);
	}

	logger.info (nano::log::type::pruning, "Recently pruned blocks: {}", current.pruned_count);
}

auto nano::pruning::begin_pass (bool bootstrap_weight_reached) -> pass
{
	stats.inc (nano::stat::type::pruning, nano::stat::detail::ledger_pruning);

	return {
		.max_depth = config.max_pruning_depth != 0 ? config.max_pruning_depth : std::numeric_limits<uint64_t>::max (),
		.cutoff_time = bootstrap_weight_reached ? nano::seconds_since_epoch () - config.max_pruning_age.count () : std::numeric_limits<uint64_t>::max (),
	};
}

bool nano::pruning::prune_batch (pass & current, uint64_t batch_size)
{
	// Search pruning targets
	while (current.targets.size () < batch_size && !current.targets_finished && !stopped)
	{
		stats.inc (nano::stat::type::pruning, nano::stat::detail::collect_targets);
		current.targets_finished = collect_ledger_pruning_targets (current.targets, current.last_account, batch_size * 2, current.max_depth, current.cutoff_time);
	}

	// Pruning write operation
	uint64_t transaction_write_count = 0;
	if (!current.targets.empty () && !stopped)
	{
		auto write_transaction = ledger.tx_begin_write (nano::store::writer::pruning);
		while (!current.targets.empty () && transaction_write_count < batch_size && !stopped)
		{
			stats.inc (nano::stat::type::pruning, nano::stat::detail::pruning_target);

			auto const & pruning_hash (current.targets.front ());
			auto account_pruned_count (ledger.pruning_action (write_transaction, pruning_hash, batch_size));
			transaction_write_count += account_pruned_count;
			current.targets.pop_front ();

			stats.add (nano::stat::type::pruning, nano::stat::detail::pruned_count, account_pruned_count);
		}
		current.pruned_count += transaction_write_count;

		logger.debug (nano::log::type::pruning, "Pruned blocks: {}", current.pruned_count);
	}

	// A batch that pruned nothing after the search went through every account ends the pass
	return transaction_write_count != 0 || !current.targets_finished;
}

bool nano::pruning::collect_ledger_pruning_targets (std::deque<nano::block_hash> & pruning_targets_a, nano::account & last_account_a, uint64_t const batch_read_size_a, uint64_t const max_depth_a, uint64_t const cutoff_time_a)
{
	uint64_t read_operations (0);
	bool finish_transaction (false);
	auto transaction = ledger.tx_begin_read ();
	for (auto i (ledger.store.confirmation_height.begin (transaction, last_account_a)), n (ledger.store.confirmation_height.end (transaction)); i != n && !finish_transaction;)
	{
		++read_operations;
		auto const & account (i->first);
		nano::block_hash hash (i->second.frontier);
		uint64_t depth (0);
		while (!hash.is_zero () && depth < max_depth_a)
		{
			auto block = ledger.any.block_get (transaction, hash);
			if (block != nullptr)
			{
				if (block->sideband ().timestamp > cutoff_time_a || depth == 0)
				{
					hash = block->previous ();
				}
				else
				{
					break;
				}
			}
			else
			{
				release_assert (depth != 0);
				hash = 0;
			}
			++depth;
		}
		if (!hash.is_zero ())
		{
			pruning_targets_a.push_back (hash);
		}
		read_operations += depth;
		if (read_operations >= batch_read_size_a)
		{
			last_account_a = inc_sat (account.number ());
			finish_transaction = true;
		}
		else
		{
			++i;
		}
	}
	return !finish_transaction || last_account_a.is_zero ();
}

nano::container_info nano::pruning::container_info () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };

	nano::container_info info;
	info.add ("pacer", pacer.container_info ());
	return info;
}