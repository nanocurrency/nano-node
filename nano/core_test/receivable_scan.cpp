#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/thread_roles.hpp>
#include <nano/node/active_elections.hpp>
#include <nano/node/backlog_scan.hpp>
#include <nano/node/election.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/scheduler/component.hpp>
#include <nano/node/scheduler/manual.hpp>
#include <nano/node/wallet.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/secure/ledger_set_cemented.hpp>
#include <nano/test_common/hooked_wallets_backend.hpp>
#include <nano/test_common/shared_values.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace
{
// Flags of a node that searches only the wallets it is asked to
nano::node_flags no_periodic_pass ()
{
	nano::node_flags flags;
	flags.disable_search_pending = true;
	return flags;
}

// Wallets on the store of the node, whose own ones have to be stopped
nano::wallet::wallets make_wallets (nano::node & node)
{
	return nano::wallet::wallets (node, node.wallets_backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger);
}

// Puts a send of the receive minimum from the genesis account into the ledger, without confirming it
std::shared_ptr<nano::block> process_send (nano::test::system & system, nano::node & node, nano::account const & destination)
{
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - node.config.receive_minimum.number ())
				.link (destination)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();
	EXPECT_EQ (nano::block_status::progress, node.process (send));
	return send;
}

// Sends the receive minimum with the wallet's own key and returns the send
std::shared_ptr<nano::block> send_minimum (nano::wallet::wallet & wallet, nano::account const & source, nano::account const & destination)
{
	auto const amount = wallet.wallets.config.receive_minimum.number ();
	auto const sent = wallet.send ({ .source = source, .destination = destination, .amount = amount });
	EXPECT_TRUE (sent);
	return sent.value ();
}
}

/*
 * The periodic pass searches the wallets by itself, and what it finds is received
 */
TEST (receivable_scan, periodic_pass)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.backlog_scan->enable = false;
	config.wallets->receivable_scan.rate_limit = 0; // Without limits a slow batch does not put the next pass off
	config.wallets->receivable_scan.duty_limit = 0;
	auto & node = *system.add_node (config);
	auto wallet = system.wallet (0);
	ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv));

	// Nothing but the scan starts an election for the send
	auto const send = process_send (system, node, nano::dev::genesis_key.pub);
	ASSERT_TIMELY (5s, node.block_confirmed (send->hash ()));

	// Passes go on after that
	node.stats.clear ();
	ASSERT_TIMELY (5s, node.stats.count (nano::stat::type::wallet, nano::stat::detail::loop_receivable) > 1);

	// The send was received in the block after it
	ASSERT_TIMELY_EQ (5s, node.balance (nano::dev::genesis_key.pub), nano::dev::constants.genesis_amount);
	auto const receive = node.block (node.latest (nano::dev::genesis_key.pub));
	ASSERT_NE (nullptr, receive);
	ASSERT_EQ (receive->sideband ().height, 3);
	ASSERT_EQ (send->hash (), receive->source ());
}

/*
 * A requested search, of one wallet or of all of them, starts an election for a send that is not confirmed yet and receives one that is
 */
TEST (receivable_scan, trigger)
{
	for (auto all : { false, true })
	{
		SCOPED_TRACE (all ? "all wallets" : "one wallet");
		nano::test::system system;
		auto config = system.default_config ();
		config.enable_voting = false;
		config.backlog_scan->enable = false;
		auto & node = *system.add_node (config, no_periodic_pass ());
		auto wallet = system.wallet (0);
		auto const trigger = [&] () {
			if (all)
			{
				node.wallets.receivable_scan.trigger_all ();
			}
			else
			{
				EXPECT_TRUE (node.wallets.receivable_scan.trigger (*wallet));
			}
		};
		ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv));
		auto const send = process_send (system, node, nano::dev::genesis_key.pub);

		// The send is not confirmed, so the search starts an election
		ASSERT_TRUE (node.active.empty ());
		trigger ();
		std::shared_ptr<nano::election> election;
		ASSERT_TIMELY (5s, election = node.active.election (send->qualified_root ()));

		// Without the key in the wallet its confirmation does not bring a receive
		ASSERT_TRUE (wallet->remove_account (nano::dev::genesis_key.pub));
		election->force_confirm ();
		ASSERT_TIMELY (5s, node.block_confirmed (send->hash ()) && node.active.empty ());
		ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv));
		ASSERT_EQ (2, node.ledger.block_count ());

		// Now that it is confirmed, the search receives it in the block after it
		trigger ();
		ASSERT_TIMELY_EQ (5s, node.balance (nano::dev::genesis_key.pub), nano::dev::constants.genesis_amount);
		auto const receive = node.block (node.latest (nano::dev::genesis_key.pub));
		ASSERT_NE (nullptr, receive);
		ASSERT_EQ (receive->sideband ().height, 3);
		ASSERT_EQ (send->hash (), receive->source ());
	}
}

/*
 * A search is refused for a locked wallet and for one that was destroyed, each with its own reason
 */
TEST (receivable_scan, trigger_refused)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto & scan = node.wallets.receivable_scan;
	auto const id = nano::random_wallet_id ();
	auto wallet = node.wallets.create (id).value ();

	// Unlocked, the wallet is searched
	ASSERT_TRUE (scan.trigger (*wallet));

	// Locked, it is not
	wallet->lock ();
	ASSERT_EQ (nano::error_wallet::wallet_locked, scan.trigger (*wallet).error ());

	// Nor is it once it was destroyed
	ASSERT_TRUE (node.wallets.destroy (id));
	ASSERT_EQ (nano::error_wallet::wallet_not_found, scan.trigger (*wallet).error ());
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
 * Unlocking a wallet brings a search of it, which receives what was sent to its accounts before
 */
TEST (receivable_scan, unlock)
{
	nano::test::system system;
	auto & node = *system.add_node (system.default_config (), no_periodic_pass ());
	auto wallet = system.wallet (0);
	ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv));

	// The wallet gets the account only after the send to it is confirmed, so its confirmation does not bring a receive
	nano::keypair key;
	auto const send = send_minimum (*wallet, nano::dev::genesis_key.pub, key.pub);
	ASSERT_TIMELY (10s, node.block_confirmed (send->hash ()));
	ASSERT_TIMELY (10s, node.active.empty ());
	ASSERT_TRUE (wallet->insert_adhoc (key.prv));

	// The unlock receives it
	wallet->lock ();
	ASSERT_TRUE (wallet->enter_password (""));
	ASSERT_TIMELY_EQ (10s, node.balance (key.pub), node.config.receive_minimum.number ());
}

/*
 * A search runs on the scan's own thread, which is there also when the periodic pass is turned off
 * However long it takes, it holds up neither the unlock that requests it nor the actions of the wallets
 */
TEST (receivable_scan, search_holds_up_no_action)
{
	nano::test::system system;
	auto & node = *system.add_node (system.default_config (), no_periodic_pass ());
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
 * A wallet that is destroyed while it waits for its search is passed over, and the wallets behind it are searched
 */
TEST (receivable_scan, destroyed_while_waiting)
{
	nano::test::system system;
	auto & node = *system.add_node (system.default_config (), no_periodic_pass ());
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Wallets on a backend that counts the searches, each of which reads its wallet once, and holds the first of them
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	nano::test::shared_counter searches;
	nano::test::shared_gate gate;
	backend.after_begin_read = [searches, gate] () {
		if (nano::thread_role::get () == nano::thread_role::name::wallet_receivable)
		{
			searches.inc ();
			EXPECT_TRUE (gate.wait ());
		}
	};

	// The search of the default wallet is the one that is held
	ASSERT_TRUE (wallets.receivable_scan.trigger (*wallets.open (wallets.wallet_ids ().front ())));
	wallets.start ();
	ASSERT_TIMELY_EQ (5s, 1, gate.waiting ());

	// Two more wallets wait behind it, the first of which is destroyed
	auto const id = nano::random_wallet_id ();
	auto destroyed = wallets.create (id).value ();
	auto kept = wallets.create (nano::random_wallet_id ()).value ();
	ASSERT_TRUE (wallets.receivable_scan.trigger (*destroyed));
	ASSERT_TRUE (wallets.receivable_scan.trigger (*kept));
	ASSERT_TRUE (wallets.destroy (id));

	// Only the other one is searched
	gate.open ();
	ASSERT_TIMELY_EQ (5s, 2, searches.value ());
	wallets.stop ();
	ASSERT_EQ (2, searches.value ());
}

/*
 * A search receives a send to an account that the wallet got only after the send was made
 */
TEST (receivable_scan, receive)
{
	nano::test::system system;
	auto & node = *system.add_node (system.default_config (), no_periodic_pass ());
	auto wallet = system.wallet (0);
	ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv));

	nano::keypair key;
	send_minimum (*wallet, nano::dev::genesis_key.pub, key.pub);
	ASSERT_TRUE (wallet->insert_adhoc (key.prv));
	ASSERT_TRUE (node.wallets.receivable_scan.trigger (*wallet));
	ASSERT_TIMELY_EQ (10s, node.balance (key.pub), node.config.receive_minimum.number ());
}

/*
 * A search receives every send to an account, also when two of them come from the same one
 */
TEST (receivable_scan, receive_same_source)
{
	nano::test::system system;
	auto & node = *system.add_node (system.default_config (), no_periodic_pass ());
	auto wallet = system.wallet (0);
	ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv));

	nano::keypair key;
	send_minimum (*wallet, nano::dev::genesis_key.pub, key.pub);
	send_minimum (*wallet, nano::dev::genesis_key.pub, key.pub);
	ASSERT_TRUE (wallet->insert_adhoc (key.prv));
	ASSERT_TRUE (node.wallets.receivable_scan.trigger (*wallet));
	ASSERT_TIMELY_EQ (10s, node.balance (key.pub), 2 * node.config.receive_minimum.number ());
}

/*
 * A search receives the sends to an account from two different ones
 */
TEST (receivable_scan, receive_several_sources)
{
	nano::test::system system;
	auto & node = *system.add_node (system.default_config (), no_periodic_pass ());
	auto wallet = system.wallet (0);
	ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv));

	// The second source gets its balance from the first, which is received as soon as it is confirmed
	nano::keypair source;
	ASSERT_TRUE (wallet->insert_adhoc (source.prv));
	send_minimum (*wallet, nano::dev::genesis_key.pub, source.pub);
	ASSERT_TIMELY_EQ (10s, node.balance (source.pub), node.config.receive_minimum.number ());

	nano::keypair key;
	send_minimum (*wallet, nano::dev::genesis_key.pub, key.pub);
	send_minimum (*wallet, source.pub, key.pub);
	ASSERT_TRUE (wallet->insert_adhoc (key.prv));
	ASSERT_TRUE (node.wallets.receivable_scan.trigger (*wallet));
	ASSERT_TIMELY_EQ (10s, node.balance (key.pub), 2 * node.config.receive_minimum.number ());
}

/*
 * A search receives sends that were confirmed before the wallet had their account, without another election for them
 */
TEST (receivable_scan, receive_confirmed)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.enable_voting = false; // Leaves it to the test to confirm the sends
	config.backlog_scan->enable = false;
	auto & node = *system.add_node (config, no_periodic_pass ());
	auto wallet = system.wallet (0);
	ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv));

	// Two sends that are confirmed in the ledger alone, so that nothing but a search receives them
	nano::keypair key;
	auto const send1 = send_minimum (*wallet, nano::dev::genesis_key.pub, key.pub);
	auto const send2 = send_minimum (*wallet, nano::dev::genesis_key.pub, key.pub);
	nano::test::confirm (node.ledger, { send1, send2 });

	// Stopped, the scheduler keeps every election that it is asked for in its queue
	node.scheduler.manual.stop ();

	// Both sends are received, which takes a search that has been over both of them, and no election was asked for
	ASSERT_TRUE (wallet->insert_adhoc (key.prv));
	ASSERT_TRUE (node.wallets.receivable_scan.trigger (*wallet));
	ASSERT_TIMELY_EQ (5s, node.balance (key.pub), 2 * node.config.receive_minimum.number ());
	ASSERT_FALSE (node.scheduler.manual.contains (send1->hash ()));
	ASSERT_FALSE (node.scheduler.manual.contains (send2->hash ()));
}

/*
 * A search receives a send whose block has been pruned from the ledger since it was confirmed
 */
TEST (receivable_scan, receive_pruned)
{
	nano::test::system system;

	// The first node makes and confirms the blocks, the second one prunes them and searches
	auto config1 = system.default_config ();
	config1.backlog_scan->enable = false;
	auto & node1 = *system.add_node (config1);
	auto config2 = system.default_config ();
	config2.enable_voting = false; // Remove after allowing pruned voting
	auto flags2 = no_periodic_pass ();
	flags2.enable_pruning = true;
	flags2.disable_topo_index = true; // Topo index is incompatible with pruning
	auto & node2 = *system.add_node (config2, flags2);
	auto wallet1 = system.wallet (0);
	auto wallet2 = system.wallet (1);
	ASSERT_TRUE (wallet1->insert_adhoc (nano::dev::genesis_key.prv));

	// Two sends that both nodes have cemented
	nano::keypair key;
	auto const send1 = send_minimum (*wallet1, nano::dev::genesis_key.pub, key.pub);
	auto const send2 = send_minimum (*wallet1, nano::dev::genesis_key.pub, key.pub);
	ASSERT_TIMELY (10s, node1.active.empty () && node2.active.empty ());
	ASSERT_TIMELY (5s, node1.ledger.cemented.block_exists_or_pruned (node1.ledger.tx_begin_read (), send2->hash ()));
	ASSERT_TIMELY_EQ (5s, node2.ledger.cemented_count (), 3);
	ASSERT_TRUE (wallet1->remove_account (nano::dev::genesis_key.pub));

	// The second node prunes the first of them
	{
		auto transaction = node2.ledger.tx_begin_write ();
		ASSERT_EQ (1, node2.ledger.pruning_action (transaction, send1->hash (), 1));
	}
	ASSERT_EQ (1, node2.ledger.pruned_count ());
	ASSERT_TRUE (node2.block_or_pruned_exists (send1->hash ()));

	// Its wallet receives both
	ASSERT_TRUE (wallet2->insert_adhoc (key.prv));
	ASSERT_TRUE (node2.wallets.receivable_scan.trigger (*wallet2));
	ASSERT_TIMELY_EQ (10s, node2.balance (key.pub), 2 * node2.config.receive_minimum.number ());
}

/*
 * The scan leaves a send alone that is below the receive minimum, and goes by the one that is set rather than by the configured one
 */
TEST (receivable_scan, receive_minimum)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	auto wallets = make_wallets (node);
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

/*
 * The config turns the periodic pass off, and the flag does so for a run whatever the config says
 * A search that is requested runs all the same
 */
TEST (receivable_scan, pass_disabled)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.backlog_scan->enable = false; // Leaves only the scan to start an election below
	config.wallets->receivable_scan.enable = false;
	auto & by_config = *system.add_node (config);
	auto & by_flag = *system.add_node (no_periodic_pass ());

	// A node started after both has begun its second pass, and neither of them its first
	auto & passing = *system.add_node ();
	ASSERT_TIMELY (10s, passing.stats.count (nano::stat::type::wallet, nano::stat::detail::loop_receivable) >= 2);
	ASSERT_EQ (0, by_config.stats.count (nano::stat::type::wallet, nano::stat::detail::loop_receivable));
	ASSERT_EQ (0, by_flag.stats.count (nano::stat::type::wallet, nano::stat::detail::loop_receivable));

	// The requested search finds the send and gets it confirmed
	auto wallet = system.wallet (0);
	ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv));
	auto const send = process_send (system, by_config, nano::dev::genesis_key.pub);
	ASSERT_TRUE (by_config.wallets.receivable_scan.trigger (*wallet));
	ASSERT_TIMELY (5s, by_config.block_confirmed (send->hash ()));
}

/*
 * A search that reads one account or receivable at a time still receives every send to the accounts of its wallet, and none to one the wallet only watches
 */
TEST (receivable_scan, smallest_batches)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.wallets->receivable_scan.batch_size = 1;
	config.enable_voting = false; // Leaves it to the test to confirm the sends
	auto & node = *system.add_node (config, no_periodic_pass ());
	auto wallet = system.wallet (0);
	ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv));

	// Two sends to each of three accounts and one to a fourth, which are confirmed in the ledger alone, so that nothing but a search receives them
	std::vector<nano::keypair> const keys (3);
	nano::keypair const watched;
	for (auto const & key : keys)
	{
		send_minimum (*wallet, nano::dev::genesis_key.pub, key.pub);
		send_minimum (*wallet, nano::dev::genesis_key.pub, key.pub);
	}
	auto const last = send_minimum (*wallet, nano::dev::genesis_key.pub, watched.pub);
	nano::test::confirm (node.ledger, last);
	for (auto const & key : keys)
	{
		ASSERT_TRUE (wallet->insert_adhoc (key.prv));
	}
	ASSERT_TRUE (wallet->insert_watch (watched.pub));

	ASSERT_TRUE (node.wallets.receivable_scan.trigger (*wallet));
	for (auto const & key : keys)
	{
		ASSERT_TIMELY_EQ (10s, node.balance (key.pub), 2 * node.config.receive_minimum.number ());
	}
	ASSERT_EQ (0, node.balance (watched.pub));
}

/*
 * A long search does not hold up the others, as the requested ones and those of the pass take turns batch by batch
 * Here the pass gets through its wallet while the requested search, which began before it, is still under way
 */
TEST (receivable_scan, taking_turns)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.wallets->receivable_scan.batch_size = 1; // Every account is a batch of its own
	config.wallets->receivable_scan.rate_limit = 0; // Without limits only the turns decide who goes on
	config.wallets->receivable_scan.duty_limit = 0;
	auto & node = *system.add_node (config);
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// One wallet that is requested and has many accounts, and one with a few that only the pass searches
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto passed = wallets.open (wallets.wallet_ids ().front ());
	auto requested = wallets.create (nano::random_wallet_id ()).value ();
	for (auto i = 0; i < 10; ++i)
	{
		ASSERT_TRUE (passed->insert_deterministic (nano::wallet::next_work::on_demand));
	}
	for (auto i = 0; i < 100; ++i)
	{
		ASSERT_TRUE (requested->insert_deterministic (nano::wallet::next_work::on_demand));
	}

	// The last account the pass comes to has a send to receive, which is only queued as the action worker never starts
	auto const send = process_send (system, node, passed->accounts ().back ());
	nano::test::confirm (node.ledger, send);

	// The scan is held in its 60th read, by when a wallet with 10 accounts is through and one with 100 is not
	nano::test::shared_counter reads;
	nano::test::shared_gate gate;
	backend.after_begin_read = [reads, gate] () {
		if (nano::thread_role::get () == nano::thread_role::name::wallet_receivable)
		{
			reads.inc ();
			EXPECT_TRUE (reads.value () != 60 || gate.wait ());
		}
	};
	ASSERT_TRUE (wallets.receivable_scan.trigger (*requested));
	wallets.receivable_scan.start ();
	ASSERT_TIMELY_EQ (5s, 1, gate.waiting ());

	// The pass has found the send by then
	ASSERT_EQ (1, wallets.actions.size ());
	gate.open ();
}

/*
 * The rate limit holds back the pass, but not a search that is requested
 * At one account per second the pass needs half a minute for the wallet, whose last account the requested search gets to at once
 */
TEST (receivable_scan, rate_limit)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.wallets->receivable_scan.batch_size = 1;
	config.wallets->receivable_scan.rate_limit = 1;
	config.wallets->receivable_scan.duty_limit = 0;
	auto & node = *system.add_node (config);
	auto wallet = system.wallet (0);
	for (auto i = 0; i < 30; ++i)
	{
		ASSERT_TRUE (wallet->insert_deterministic (nano::wallet::next_work::on_demand));
	}

	// The last account has a send to receive, which nothing but a search finds as it was confirmed in the ledger alone
	auto const last = wallet->accounts ().back ();
	auto const send = process_send (system, node, last);
	nano::test::confirm (node.ledger, send);

	// The pass has been held back between its first accounts
	ASSERT_TIMELY (10s, node.stats.count (nano::stat::type::receivable_scan, nano::stat::detail::rate_limited) >= 1);
	ASSERT_EQ (0, node.stats.count (nano::stat::type::receivable_scan, nano::stat::detail::duty_limited));
	ASSERT_EQ (0, node.balance (last));

	// The requested search is not
	ASSERT_TRUE (node.wallets.receivable_scan.trigger (*wallet));
	ASSERT_TIMELY_EQ (5s, node.balance (last), node.config.receive_minimum.number ());
}

/*
 * The duty limit makes the pass rest after a batch in proportion to the time that took
 */
TEST (receivable_scan, duty_limit)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.wallets->receivable_scan.batch_size = 1;
	config.wallets->receivable_scan.rate_limit = 0;
	config.wallets->receivable_scan.duty_limit = 10;
	auto & node = *system.add_node (config);
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// A wallet of several batches on a backend that notes when each of them begins to read, and makes it take 150 ms
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto wallet = wallets.open (wallets.wallet_ids ().front ());
	for (auto i = 0; i < 5; ++i)
	{
		ASSERT_TRUE (wallet->insert_deterministic (nano::wallet::next_work::on_demand));
	}
	node.stats.clear ();
	nano::test::shared_locked<std::vector<std::chrono::steady_clock::time_point>> batches;
	backend.after_begin_read = [batches] () {
		if (nano::thread_role::get () == nano::thread_role::name::wallet_receivable)
		{
			batches->push_back (std::chrono::steady_clock::now ());
			std::this_thread::sleep_for (150ms);
		}
	};
	wallets.receivable_scan.start ();
	ASSERT_TIMELY (10s, batches->size () >= 2);

	// The first batch took 50 ms or more over the tenth of a second it is allowed, which take ten times as long to earn back
	auto const first = batches->at (0);
	auto const second = batches->at (1);
	ASSERT_GE (second - first, 500ms);
	ASSERT_GE (node.stats.count (nano::stat::type::receivable_scan, nano::stat::detail::duty_limited), 1);
	ASSERT_EQ (0, node.stats.count (nano::stat::type::receivable_scan, nano::stat::detail::rate_limited));
	wallets.receivable_scan.stop ();
}

/*
 * The scan stops at once while the pass rests, however long that rest still is
 */
TEST (receivable_scan, stop_during_rest)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.wallets->receivable_scan.batch_size = 100;
	config.wallets->receivable_scan.rate_limit = 1;
	auto & node = *system.add_node (config);
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Two batches for the pass, the first of which uses up what the rate limit allows in 100 seconds
	auto wallets = make_wallets (node);
	auto wallet = wallets.open (wallets.wallet_ids ().front ());
	for (auto i = 0; i < 150; ++i)
	{
		ASSERT_TRUE (wallet->insert_deterministic (nano::wallet::next_work::on_demand));
	}
	node.stats.clear ();
	wallets.receivable_scan.start ();
	ASSERT_TIMELY_EQ (5s, 100, node.stats.count (nano::stat::type::receivable_scan, nano::stat::detail::scanned));

	// The second one has not begun, and the stop does not wait for it
	auto stopped = std::async (std::launch::async, [&wallets] () { wallets.receivable_scan.stop (); });
	ASSERT_EQ (std::future_status::ready, stopped.wait_for (5s));
	ASSERT_EQ (100, node.stats.count (nano::stat::type::receivable_scan, nano::stat::detail::scanned));
}

/*
 * A stop waits for the batch that is running, after which no other one begins
 */
TEST (receivable_scan, stop_during_batch)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.wallets->receivable_scan.batch_size = 1; // Every account is a batch of its own
	config.wallets->receivable_scan.rate_limit = 0;
	config.wallets->receivable_scan.duty_limit = 0;
	auto & node = *system.add_node (config);
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// One wallet for a requested search and one for the pass, both with more than one batch to search
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto passed = wallets.open (wallets.wallet_ids ().front ());
	auto requested = wallets.create (nano::random_wallet_id ()).value ();
	for (auto const & wallet : { passed, requested })
	{
		for (auto i = 0; i < 5; ++i)
		{
			ASSERT_TRUE (wallet->insert_deterministic (nano::wallet::next_work::on_demand));
		}
	}

	// The scan is held in its first batch, which is one of the requested search
	nano::test::shared_counter reads;
	nano::test::shared_gate gate;
	backend.after_begin_read = [reads, gate] () {
		if (nano::thread_role::get () == nano::thread_role::name::wallet_receivable)
		{
			reads.inc ();
			EXPECT_TRUE (gate.wait ());
		}
	};
	ASSERT_TRUE (wallets.receivable_scan.trigger (*requested));
	wallets.receivable_scan.start ();
	ASSERT_TIMELY_EQ (5s, 1, gate.waiting ());

	// The scan is told to stop, from when on it refuses requests
	auto stopped = std::async (std::launch::async, [&wallets] () { wallets.receivable_scan.stop (); });
	ASSERT_TIMELY (5s, !wallets.receivable_scan.trigger (*requested));

	// The batch it was in is the only one it has run
	gate.open ();
	ASSERT_EQ (std::future_status::ready, stopped.wait_for (5s));
	ASSERT_EQ (1, reads.value ());
}

/*
 * Accounts that are only watched have nothing to search for, but reading them counts against the limits of the pass all the same
 */
TEST (receivable_scan, watch_only_accounts)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.wallets->receivable_scan.batch_size = 100;
	config.wallets->receivable_scan.rate_limit = 1;
	config.wallets->receivable_scan.duty_limit = 0;
	auto & node = *system.add_node (config);
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Two batches for the pass, the first of which uses up what the rate limit allows in 100 seconds
	auto wallets = make_wallets (node);
	auto wallet = wallets.open (wallets.wallet_ids ().front ());
	for (auto i = 0; i < 150; ++i)
	{
		ASSERT_TRUE (wallet->insert_watch (nano::keypair ().pub));
	}
	node.stats.clear ();
	wallets.receivable_scan.start ();
	ASSERT_TIMELY_EQ (5s, 100, node.stats.count (nano::stat::type::receivable_scan, nano::stat::detail::scanned));

	// The second one has not run by the time the scan has stopped
	wallets.receivable_scan.stop ();
	ASSERT_EQ (100, node.stats.count (nano::stat::type::receivable_scan, nano::stat::detail::scanned));
}

/*
 * Everything that a search reads is counted, also the accounts that a batch reads from the wallet but does not get to in the ledger
 */
TEST (receivable_scan, scanned)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.wallets->receivable_scan.batch_size = 3;
	config.enable_voting = false; // Leaves the sends unconfirmed, so that the wallet does not receive them on its own
	auto & node = *system.add_node (config, no_periodic_pass ());
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Three accounts, the first of which has four sends to receive
	auto wallets = make_wallets (node);
	auto sender = wallets.create (nano::random_wallet_id ()).value ();
	ASSERT_TRUE (sender->insert_adhoc (nano::dev::genesis_key.prv, nano::wallet::next_work::on_demand));
	auto wallet = wallets.create (nano::random_wallet_id ()).value ();
	for (auto i = 0; i < 3; ++i)
	{
		ASSERT_TRUE (wallet->insert_deterministic (nano::wallet::next_work::on_demand));
	}
	for (auto i = 0; i < 4; ++i)
	{
		auto const amount = node.config.receive_minimum.number ();
		ASSERT_TRUE (sender->send_action ({ .source = nano::dev::genesis_key.pub, .destination = wallet->accounts ().front (), .amount = amount }, nano::wallet::next_work::on_demand));
	}

	// Two batches read all three accounts and two of the sends each, and a third one the two accounts that are left
	node.stats.clear ();
	ASSERT_TRUE (wallets.receivable_scan.trigger (*wallet));
	wallets.receivable_scan.start ();
	ASSERT_TIMELY_EQ (5s, 12, node.stats.count (nano::stat::type::receivable_scan, nano::stat::detail::scanned));
}
