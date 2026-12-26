#include <nano/lib/thread_roles.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/wallet.hpp>
#include <nano/test_common/hooked_wallets_backend.hpp>
#include <nano/test_common/shared_values.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

using namespace std::chrono_literals;

/*
 * A search runs on the scan's own thread, which is there also when the periodic pass is turned off
 * However long it takes, it holds up neither the unlock that requests it nor the actions of the wallets
 */
TEST (receivable_scan, search_holds_up_no_action)
{
	nano::test::system system;
	nano::node_flags flags;
	flags.disable_search_pending = true;
	auto & node = *system.add_node (system.default_config (), flags);
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Wallets on a backend that holds the scan once it has begun to read a wallet and lets every other thread pass
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto const & source = nano::dev::genesis_key;
	auto wallet = wallets.create (nano::random_wallet_id ()).value ();
	ASSERT_TRUE (wallet->insert_adhoc (source.prv, nano::wallet::next_work::on_demand));
	nano::test::shared_gate gate;
	backend.after_begin_read = [gate] () {
		if (nano::thread_role::get () == nano::thread_role::name::wallet_receivable)
		{
			EXPECT_TRUE (gate.wait ());
		}
	};
	wallets.start ();

	// The unlock returns although no search gets on
	wallet->lock ();
	ASSERT_TRUE (wallet->enter_password (""));
	ASSERT_TIMELY_EQ (5s, 1, gate.waiting ());

	// So does a send, which goes through the action queue
	auto const sent = wallet->send ({ .source = source.pub, .destination = source.pub, .amount = 1 }, nano::wallet::next_work::on_demand);
	ASSERT_TRUE (sent);
	ASSERT_EQ (sent.value ()->hash (), node.latest (source.pub));

	gate.open ();
	wallets.stop ();
}

/*
 * A search that is requested once the scan has stopped is refused, as nothing would run it
 */
TEST (receivable_scan, refused_after_stop)
{
	nano::test::system system (1);
	auto & scan = system.nodes[0]->wallets.receivable_scan;
	auto const wallet = system.wallet (0);
	ASSERT_TRUE (scan.trigger (*wallet));

	scan.stop ();
	ASSERT_EQ (nano::error_wallet::action_cancelled, scan.trigger (*wallet).error ());
}

/*
 * The scan leaves a send alone that is below the receive minimum, and goes by the one that is set rather than by the configured one
 */
TEST (receivable_scan, receive_minimum)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	nano::wallet::wallets wallets{ node, node.wallets_backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto wallet = wallets.create (nano::random_wallet_id ()).value ();
	auto const & source = nano::dev::genesis_key;
	ASSERT_TRUE (wallet->insert_adhoc (source.prv, nano::wallet::next_work::on_demand));

	// A cemented send just below the configured minimum
	auto const amount = node.config.receive_minimum.number () - 1;
	auto const sent = wallet->send_action ({ .source = source.pub, .destination = source.pub, .amount = amount }, nano::wallet::next_work::on_demand);
	ASSERT_TRUE (sent);
	nano::test::confirm (node.ledger, sent.value ().block);

	// The action worker never starts, so whatever the scan queues stays there
	auto const none_queued = [&wallets] () {
		nano::lock_guard<nano::mutex> guard{ wallets.action_mutex };
		return wallets.actions.empty ();
	};

	// The first pass is over once the second one has begun, and it has queued nothing
	node.stats.clear ();
	wallets.receivable_scan.start ();
	ASSERT_TIMELY (10s, node.stats.count (nano::stat::type::wallet, nano::stat::detail::loop_receivable) >= 2);
	ASSERT_TRUE (none_queued ());

	// With the minimum set to the send's amount, a later pass queues its receive
	wallets.set_receive_minimum (amount);
	ASSERT_TIMELY (5s, !none_queued ());
}
