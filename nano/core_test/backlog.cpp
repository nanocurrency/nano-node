#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/node/active_elections.hpp>
#include <nano/node/backlog_scan.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/test_common/chains.hpp>
#include <nano/test_common/ledger_context.hpp>
#include <nano/test_common/shared_values.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <numeric>
#include <thread>
#include <unordered_set>
#include <vector>

using namespace std::chrono_literals;

namespace
{
/**
 * Standalone backlog scan over a ledger that holds the genesis account alone, stopped when the test ends
 */
struct scan_context
{
	explicit scan_context (nano::backlog_scan_config config_a) :
		config{ config_a },
		scan{ config, ledger_ctx.ledger (), ledger_ctx.stats () }
	{
	}

	~scan_context ()
	{
		scan.stop ();
	}

	nano::test::ledger_context ledger_ctx{ nano::test::ledger_empty () };
	nano::backlog_scan_config config;
	nano::backlog_scan scan;
};
}

/*
 * Ensures all not confirmed accounts get activated by backlog scan periodically
 */
TEST (backlog, population)
{
	nano::mutex mutex;
	std::unordered_set<nano::account> activated;

	nano::test::system system{};
	auto & node = *system.add_node ();

	node.backlog_scan.batch_activated.add ([&] (auto const & batch) {
		nano::lock_guard<nano::mutex> lock{ mutex };
		for (auto const & info : batch)
		{
			activated.insert (info.account);
		}
	});

	auto blocks = nano::test::setup_independent_blocks (system, node, 256);

	// Checks if `activated` set contains all accounts we previously set up
	auto all_activated = [&] () {
		nano::lock_guard<nano::mutex> lock{ mutex };
		return std::all_of (blocks.begin (), blocks.end (), [&] (auto const & item) {
			return activated.count (item->account ()) != 0;
		});
	};
	ASSERT_TIMELY (5s, all_activated ());

	// Clear activated set to ensure we activate those accounts more than once
	{
		nano::lock_guard<nano::mutex> lock{ mutex };
		activated.clear ();
	}

	ASSERT_TIMELY (5s, all_activated ());
}

/*
 * Ensures that elections are activated without live traffic
 */
TEST (backlog, election_activation)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	auto & node = *system.add_node (node_config);
	nano::keypair key;
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*node.work_generate_blocking (nano::dev::genesis->hash ()))
				.build ();
	{
		auto transaction = node.ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, node.ledger.process (transaction, send));
	}
	ASSERT_TIMELY_EQ (5s, node.active.size (), 1);
}

/*
 * The duty limit covers what the scan's observers do with a batch: at 10% an observer that takes 150ms overdraws the 100ms the limit starts with, so the next batch starts at least half a second after it, the time it takes to earn that back
 */
TEST (backlog, duty_limit)
{
	nano::test::system system;

	// No rate limit, so that the duty limit alone decides when the next batch starts
	nano::backlog_scan_config config;
	config.rate_limit = 0;
	config.duty_limit = 10;
	scan_context ctx{ config };

	// The observer notes when each batch reaches it, then takes its time
	nano::test::shared_locked<std::vector<std::chrono::steady_clock::time_point>> batches;
	ctx.scan.batch_scanned.add ([batches] (auto const &) {
		batches->push_back (std::chrono::steady_clock::now ());
		std::this_thread::sleep_for (150ms);
	});

	// The ledger holds one account, so every pass over it is one batch
	ctx.scan.start ();
	ASSERT_TIMELY (5s, batches->size () >= 2);

	// The second batch could only start once the 50ms or more overdrawn by the first were earned back
	auto const first = batches->at (0);
	auto const second = batches->at (1);
	ASSERT_GE (second - first, 500ms);

	// That wait is counted against the duty limit, and none against the rate limit that is off
	ASSERT_GE (ctx.ledger_ctx.stats ().count (nano::stat::type::backlog_scan, nano::stat::detail::duty_limited), 1u);
	ASSERT_EQ (0, ctx.ledger_ctx.stats ().count (nano::stat::type::backlog_scan, nano::stat::detail::rate_limited));
}

/*
 * A batch counts in full against the rate limit however few accounts it found, so passes over a small ledger stay apart: at 1000 accounts per second and batches of 1000, a ledger of one account is scanned once a second
 */
TEST (backlog, rate_limit_full_batches)
{
	nano::test::system system;

	// No duty limit, so that the rate limit alone decides when the next batch starts
	nano::backlog_scan_config config;
	config.rate_limit = 1000;
	config.batch_size = 1000;
	config.duty_limit = 0;
	scan_context ctx{ config };

	// The observer notes when each batch reaches it
	nano::test::shared_locked<std::vector<std::chrono::steady_clock::time_point>> batches;
	ctx.scan.batch_scanned.add ([batches] (auto const &) {
		batches->push_back (std::chrono::steady_clock::now ());
	});

	// The first pass runs on the budget the limit starts with, the second has to wait for more
	ctx.scan.start ();
	ASSERT_TIMELY (5s, batches->size () >= 2);

	// The second waited a second for another 1000 however little the first one used, where charging only the one account found would have let it follow at once
	auto const first = batches->at (0);
	auto const second = batches->at (1);
	ASSERT_GE (second - first, 900ms);
	ASSERT_GE (ctx.ledger_ctx.stats ().count (nano::stat::type::backlog_scan, nano::stat::detail::rate_limited), 1u);
}
