#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/config.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/lmdbconfig.hpp>
#include <nano/lib/result.hpp>
#include <nano/lib/thread_roles.hpp>
#include <nano/lib/walletconfig.hpp>
#include <nano/node/active_elections.hpp>
#include <nano/node/backlog_scan.hpp>
#include <nano/node/election.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/wallet.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/store/iterator.hpp>
#include <nano/store/lmdb/lmdb_env.hpp>
#include <nano/store/versioning.hpp>
#include <nano/test_common/hooked_wallets_backend.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>
#include <nano/wallet/lmdb/wallets_backend_lmdb.hpp>

#include <gtest/gtest.h>

#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>

#include <atomic>
#include <barrier>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <tuple>
#include <vector>

using namespace std::chrono_literals;

namespace
{
nano::wallet::wallets make_wallets (nano::node & node)
{
	return nano::wallet::wallets (node, node.wallets_backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger);
}

// Hook that holds the first caller at the gate and lets every later one pass
std::function<void ()> hold_first (nano::test::shared_gate gate)
{
	return [gate, first = std::make_shared<std::atomic<bool>> (true)] () {
		if (first->exchange (false))
		{
			EXPECT_TRUE (gate.wait ());
		}
	};
}

// Read transactions that take up every reader slot of the wallet environment but the given number
std::vector<nano::store::read_transaction> fill_reader_table (nano::wallet::wallets_backend & backend, int free)
{
	std::vector<nano::store::read_transaction> filler;
	for (auto i = 0; i < static_cast<int> (nano::store::lmdb::env::max_readers) - free; ++i)
	{
		filler.push_back (backend.tx_begin_read ());
	}
	return filler;
}

// Runs the operation on a new wallet that holds the key, destroys the wallet while the operation is inside the store, and expects the destruction to wait for it
void expect_destroy_waits (nano::test::system & system, nano::wallet::wallets & wallets, nano::test::hooked_wallets_backend & backend, nano::keypair const & key, std::function<void (nano::wallet::wallet &)> const & operation)
{
	auto id = nano::random_wallet_id ();
	auto wallet = wallets.create (id).value ();
	ASSERT_TRUE (wallet->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));

	// Hold the operation at its first access to the store
	nano::test::shared_gate gate;
	backend.before_read = [gate] () {
		EXPECT_TRUE (gate.wait ());
	};
	std::thread user ([&operation, wallet] () {
		operation (*wallet);
	});
	EXPECT_TIMELY (5s, gate.waiting () == 1);

	// A destruction that starts now is still waiting after a time in which it would otherwise be long done
	auto destroyed = std::async (std::launch::async, [&wallets, id] () {
		return wallets.destroy (id);
	});
	EXPECT_EQ (std::future_status::timeout, destroyed.wait_for (100ms));

	// Let go of the operation: it returns, and the destruction goes through
	gate.open ();
	user.join ();
	EXPECT_TRUE (destroyed.get ());
	backend.before_read = nullptr;
	EXPECT_EQ (nullptr, wallets.open (id));
	EXPECT_TRUE (wallet->accounts ().empty ());
}
}

TEST (wallets, open_create)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	auto wallets = make_wallets (node);
	ASSERT_EQ (1, wallets.wallet_count ()); // it starts out with a default wallet
	auto id = nano::random_wallet_id ();
	ASSERT_EQ (nullptr, wallets.open (id));
	auto wallet = wallets.create (id).value ();
	ASSERT_NE (nullptr, wallet);
	ASSERT_EQ (wallet, wallets.open (id));
}

TEST (wallets, open_existing)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	auto id (nano::random_wallet_id ());
	{
		auto wallets = make_wallets (node);
		ASSERT_EQ (1, wallets.wallet_count ());
		auto wallet = wallets.create (id).value ();
		ASSERT_EQ (wallet, wallets.open (id));
		nano::raw_key password;
		password.clear ();
		system.deadline_set (10s);
		while (password == 0)
		{
			ASSERT_NO_ERROR (system.poll ());
			wallet->store.password.value (password);
		}
	}
	{
		auto wallets = make_wallets (node);
		ASSERT_EQ (2, wallets.wallet_count ());
		ASSERT_NE (nullptr, wallets.open (id));
	}
}

TEST (wallets, remove)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	nano::wallet_id one (1);
	{
		auto wallets = make_wallets (node);
		ASSERT_EQ (1, wallets.wallet_count ());
		auto wallet = wallets.create (one).value ();
		ASSERT_EQ (2, wallets.wallet_count ());
		ASSERT_TRUE (wallets.destroy (one));
		ASSERT_EQ (1, wallets.wallet_count ());
	}
	{
		auto wallets = make_wallets (node);
		ASSERT_EQ (1, wallets.wallet_count ());
	}
}

/*
 * A wallet exported as JSON is created again from the export under an id no wallet has, with the account it held
 * A text that cannot be read as an export is refused as such and adds no wallet, so the id stays free
 */
TEST (wallets, create_from_json)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	nano::wallet_id id (1);
	std::string json;
	nano::public_key account;

	// Export a wallet that holds an account, then destroy it
	{
		auto wallets = make_wallets (node);
		auto wallet = wallets.create (id).value ();
		auto account_result = wallet->insert_deterministic ();
		ASSERT_TRUE (account_result);
		account = account_result.value ();
		wallet->serialize_json (json);
		ASSERT_FALSE (json.empty ());
		ASSERT_TRUE (wallets.destroy (id));
		ASSERT_EQ (nullptr, wallets.open (id));
	}
	{
		auto wallets = make_wallets (node);

		// A text that is no export is refused and leaves nothing in the store that a reload would open as a wallet
		ASSERT_EQ (nano::error_wallet::wallet_import_failed, wallets.create_from_json (id, "not valid json").error ());
		wallets.reload ();
		ASSERT_EQ (nullptr, wallets.open (id));

		// The export makes the wallet again, with its account
		auto wallet = wallets.create_from_json (id, json).value ();
		ASSERT_NE (nullptr, wallet);
		ASSERT_EQ (wallet, wallets.open (id));
		ASSERT_TRUE (wallet->exists (account));
	}
}

// Reload must pick up wallets created through another wallets instance sharing the same backend and drop wallets destroyed through it.
TEST (wallets, reload)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	auto wallets1 = make_wallets (node);
	auto wallets2 = make_wallets (node);
	ASSERT_EQ (1, wallets1.wallet_count ()); // it starts out with a default wallet
	ASSERT_EQ (1, wallets2.wallet_count ());
	nano::wallet_id id (1);
	// A wallet created through wallets1 appears in wallets2 after reload
	ASSERT_TRUE (wallets1.create (id));
	ASSERT_EQ (nullptr, wallets2.open (id));
	wallets2.reload ();
	ASSERT_NE (nullptr, wallets2.open (id));
	ASSERT_EQ (2, wallets2.wallet_count ());
	// A wallet destroyed through wallets1 disappears from wallets2 after reload
	ASSERT_TRUE (wallets1.destroy (id));
	ASSERT_NE (nullptr, wallets2.open (id));
	wallets2.reload ();
	ASSERT_EQ (nullptr, wallets2.open (id));
	ASSERT_EQ (1, wallets2.wallet_count ());
}

TEST (wallets, vote_minimum)
{
	nano::test::system system (1);
	auto & node1 (*system.nodes[0]);
	nano::keypair key1;
	nano::keypair key2;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (std::numeric_limits<nano::uint128_t>::max () - node1.config.vote_minimum.number ())
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, node1.process (send1));
	auto open1 = builder
				 .state ()
				 .account (key1.pub)
				 .previous (0)
				 .representative (key1.pub)
				 .balance (node1.config.vote_minimum.number ())
				 .link (send1->hash ())
				 .sign (key1.prv, key1.pub)
				 .work (*system.work.generate (key1.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, node1.process (open1));
	// send2 with amount vote_minimum - 1 (not voting representative)
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (std::numeric_limits<nano::uint128_t>::max () - 2 * node1.config.vote_minimum.number () + 1)
				 .link (key2.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, node1.process (send2));
	auto open2 = builder
				 .state ()
				 .account (key2.pub)
				 .previous (0)
				 .representative (key2.pub)
				 .balance (node1.config.vote_minimum.number () - 1)
				 .link (send2->hash ())
				 .sign (key2.prv, key2.pub)
				 .work (*system.work.generate (key2.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, node1.process (open2));
	auto wallet (system.wallet (0));
	ASSERT_EQ (0, wallet->reps ().size ());
	ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv));
	ASSERT_TRUE (wallet->insert_adhoc (key1.prv));
	ASSERT_TRUE (wallet->insert_adhoc (key2.prv));
	node1.wallets.refresh_reps ();
	ASSERT_EQ (2, wallet->reps ().size ());
}

TEST (wallets, exists)
{
	nano::test::system system (1);
	auto & node (*system.nodes[0]);
	nano::keypair key1;
	nano::keypair key2;
	ASSERT_FALSE (node.wallets.exists (key1.pub));
	ASSERT_FALSE (node.wallets.exists (key2.pub));
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (key1.prv));
	ASSERT_TRUE (node.wallets.exists (key1.pub));
	ASSERT_FALSE (node.wallets.exists (key2.pub));
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (key2.prv));
	ASSERT_TRUE (node.wallets.exists (key1.pub));
	ASSERT_TRUE (node.wallets.exists (key2.pub));
}

TEST (wallets, search_receivable)
{
	for (auto search_all : { false, true })
	{
		nano::test::system system;
		nano::node_config config = system.default_config ();
		config.enable_voting = false;
		config.backlog_scan->enable = false;
		nano::node_flags flags;
		flags.disable_search_pending = true;
		auto & node (*system.add_node (config, flags));

		auto wallets = node.wallets.all_wallets ();
		ASSERT_EQ (1, wallets.size ());
		auto wallet_id = wallets.begin ()->first;
		auto wallet = wallets.begin ()->second;

		ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv));
		nano::block_builder builder;
		auto send = builder.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (nano::dev::genesis->hash ())
					.representative (nano::dev::genesis_key.pub)
					.balance (nano::dev::constants.genesis_amount - node.config.receive_minimum.number ())
					.link (nano::dev::genesis_key.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (nano::dev::genesis->hash ()))
					.build ();
		ASSERT_EQ (nano::block_status::progress, node.process (send));

		// Pending search should start an election
		ASSERT_TRUE (node.active.empty ());
		if (search_all)
		{
			node.wallets.search_receivable_all ();
		}
		else
		{
			ASSERT_TRUE (node.wallets.search_receivable (wallet_id));
		}
		std::shared_ptr<nano::election> election;
		ASSERT_TIMELY (5s, election = node.active.election (send->qualified_root ()));

		// Erase the key so the confirmation does not trigger an automatic receive
		ASSERT_TRUE (wallet->remove_account (nano::dev::genesis_key.pub));

		// Now confirm the election
		election->force_confirm ();

		ASSERT_TIMELY (5s, node.block_confirmed (send->hash ()) && node.active.empty ());

		// Re-insert the key
		ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv));

		// Pending search should create the receive block
		ASSERT_EQ (2, node.ledger.block_count ());
		if (search_all)
		{
			node.wallets.search_receivable_all ();
		}
		else
		{
			ASSERT_TRUE (node.wallets.search_receivable (wallet_id));
		}
		ASSERT_TIMELY_EQ (5s, node.balance (nano::dev::genesis_key.pub), nano::dev::constants.genesis_amount);
		auto receive_hash = node.ledger.any.account_head (node.ledger.tx_begin_read (), nano::dev::genesis_key.pub);
		auto receive = node.block (receive_hash);
		ASSERT_NE (nullptr, receive);
		ASSERT_EQ (receive->sideband ().height, 3);
		ASSERT_EQ (send->hash (), receive->source ());
	}
}

// Test that the background reps scanning thread automatically detects new representatives
TEST (wallets, rep_scan)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.enable_voting = true;
	auto & node = *system.add_node (config);

	auto wallet = system.wallet (0);

	// Insert a key that initially has no balance (not a representative)
	nano::keypair key;
	ASSERT_TRUE (wallet->insert_adhoc (key.prv));

	// Initially the account should not be detected as a representative
	ASSERT_EQ (0, wallet->reps ().count (key.pub));

	// Send funds to make the account a representative (vote_minimum amount)
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - node.config.vote_minimum.number ())
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node.process (send));

	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (node.config.vote_minimum.number ())
				.link (send->hash ())
				.sign (key.prv, key.pub)
				.work (*system.work.generate (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node.process (open));

	// Clear stats and wait for the reps scan loop to run
	node.stats.clear ();
	ASSERT_TIMELY (5s, node.stats.count (nano::stat::type::wallet, nano::stat::detail::loop_reps) > 1);

	// Verify that the wallet now detects the account as a representative
	ASSERT_TIMELY (5s, wallet->reps ().count (key.pub) == 1);

	// Also verify via the wallets reps() accessor
	auto reps = node.wallets.reps ();
	ASSERT_TRUE (reps.exists (key.pub));
}

// Test that the background receivable scanning thread automatically processes receivables
TEST (wallets, receivable_scan)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.backlog_scan->enable = false;
	auto & node = *system.add_node (config);

	auto wallet = system.wallet (0);
	ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv));

	// Create a send block to self (creates a receivable)
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - node.config.receive_minimum.number ())
				.link (nano::dev::genesis_key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node.process (send));

	// Confirm the send block (receivable scan only processes confirmed blocks)
	ASSERT_TIMELY (5s, node.block_confirmed (send->hash ()));

	// Clear stats and wait for the receivable scan loop to run
	node.stats.clear ();
	ASSERT_TIMELY (5s, node.stats.count (nano::stat::type::wallet, nano::stat::detail::loop_receivable) > 1);

	// Verify the background scan automatically created the receive block
	ASSERT_TIMELY_EQ (5s, node.balance (nano::dev::genesis_key.pub), nano::dev::constants.genesis_amount);

	// Verify the receive block exists
	auto receive_hash = node.ledger.any.account_head (node.ledger.tx_begin_read (), nano::dev::genesis_key.pub);
	auto receive = node.block (receive_hash);
	ASSERT_NE (nullptr, receive);
	ASSERT_EQ (receive->sideband ().height, 3);
	ASSERT_EQ (send->hash (), receive->source ());
}

/*
 * Signer with no representatives should not invoke the callback
 */
TEST (wallets, signer_none)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	auto sign = node.wallets.signer ();

	int called = 0;
	sign ([&] (nano::public_key const &, nano::raw_key const &) {
		++called;
	});
	ASSERT_EQ (0, called);
}

/*
 * Signer should invoke the callback for each representative with voting weight
 */
TEST (wallets, signer_multiple)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	nano::keypair rep2;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	system.wallet (0)->insert_adhoc (rep2.prv);

	auto const amount = 100 * nano::Knano_ratio;
	system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = rep2.pub, .amount = amount });
	ASSERT_TIMELY (5s, node.balance (rep2.pub) == amount);
	system.wallet (0)->change ({ .account = rep2.pub, .representative = rep2.pub });
	node.wallets.refresh_reps ();
	ASSERT_EQ (2, node.wallets.reps ().voting);

	auto sign = node.wallets.signer ();

	std::set<nano::account> accounts;
	sign ([&] (nano::public_key const & pub, nano::raw_key const &) {
		accounts.insert (pub);
	});

	ASSERT_EQ (2, accounts.size ());
	ASSERT_TRUE (accounts.count (nano::dev::genesis_key.pub));
	ASSERT_TRUE (accounts.count (rep2.pub));
}

/*
 * Signer should skip representatives with zero weight or weight below vote_minimum
 */
TEST (wallets, signer_below_weight)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.vote_minimum = nano::Knano_ratio; // 1000 nano
	auto & node = *system.add_node (config);

	nano::keypair zero_weight;
	nano::keypair below_minimum;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	system.wallet (0)->insert_adhoc (zero_weight.prv);
	system.wallet (0)->insert_adhoc (below_minimum.prv);

	// Give below_minimum account less than vote_minimum
	auto const amount = nano::Knano_ratio - 1;
	system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = below_minimum.pub, .amount = amount });
	ASSERT_TIMELY (5s, node.balance (below_minimum.pub) == amount);
	system.wallet (0)->change ({ .account = below_minimum.pub, .representative = below_minimum.pub });

	ASSERT_EQ (0, node.weight (zero_weight.pub));
	ASSERT_TRUE (node.weight (below_minimum.pub) > 0);
	ASSERT_TRUE (node.weight (below_minimum.pub) < config.vote_minimum.number ());

	node.wallets.refresh_reps ();
	ASSERT_EQ (1, node.wallets.reps ().voting);

	auto sign = node.wallets.signer ();

	std::set<nano::account> accounts;
	sign ([&] (nano::public_key const & pub, nano::raw_key const &) {
		accounts.insert (pub);
	});

	// Only genesis should sign, others are below threshold
	ASSERT_EQ (1, accounts.size ());
	ASSERT_TRUE (accounts.count (nano::dev::genesis_key.pub));
	ASSERT_FALSE (accounts.count (zero_weight.pub));
	ASSERT_FALSE (accounts.count (below_minimum.pub));
}

/*
 * rep_keys_cache tests
 */

/*
 * Locking a wallet should clear its reps from the cache
 */
TEST (wallets, rep_keys_cache_lock_clears)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	node.wallets.refresh_reps ();

	// Pre-condition: genesis key is in cache
	{
		auto sign = node.wallets.signer ();
		int called = 0;
		sign ([&] (nano::public_key const &, nano::raw_key const &) {
			++called;
		});
		ASSERT_EQ (1, called);
	}

	// Lock the wallet
	ASSERT_TRUE (system.wallet (0)->rekey ("pass"));
	system.wallet (0)->lock ();
	ASSERT_TRUE (system.wallet (0)->is_locked ());

	// Cache should be empty
	auto sign = node.wallets.signer ();
	int called = 0;
	sign ([&] (nano::public_key const &, nano::raw_key const &) {
		++called;
	});
	ASSERT_EQ (0, called);
}

/*
 * Unlocking a wallet should repopulate the cache
 */
TEST (wallets, rep_keys_cache_unlock_repopulates)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	node.wallets.refresh_reps ();

	// Lock the wallet
	ASSERT_TRUE (system.wallet (0)->rekey ("pass"));
	system.wallet (0)->lock ();

	// Pre-condition: cache is empty
	{
		auto sign = node.wallets.signer ();
		int called = 0;
		sign ([&] (nano::public_key const &, nano::raw_key const &) {
			++called;
		});
		ASSERT_EQ (0, called);
	}

	// Unlock the wallet
	ASSERT_TRUE (system.wallet (0)->enter_password ("pass"));
	ASSERT_FALSE (system.wallet (0)->is_locked ());

	// Cache should be repopulated
	auto sign = node.wallets.signer ();
	std::set<nano::account> accounts;
	sign ([&] (nano::public_key const & pub, nano::raw_key const &) {
		accounts.insert (pub);
	});
	ASSERT_EQ (1, accounts.size ());
	ASSERT_TRUE (accounts.count (nano::dev::genesis_key.pub));
}

/*
 * Rekeying a wallet should preserve cached keys (wallet stays unlocked)
 */
TEST (wallets, rep_keys_cache_rekey_preserves)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	node.wallets.refresh_reps ();

	// Capture key pair before rekey
	nano::public_key pub_before;
	nano::raw_key prv_before;
	{
		auto sign = node.wallets.signer ();
		sign ([&] (nano::public_key const & pub, nano::raw_key const & prv) {
			pub_before = pub;
			prv_before = prv;
		});
	}
	ASSERT_EQ (nano::dev::genesis_key.pub, pub_before);

	// Rekey
	ASSERT_TRUE (system.wallet (0)->rekey ("newpass"));
	ASSERT_FALSE (system.wallet (0)->is_locked ());

	// Capture key pair after rekey — should be identical
	nano::public_key pub_after;
	nano::raw_key prv_after;
	{
		auto sign = node.wallets.signer ();
		sign ([&] (nano::public_key const & pub, nano::raw_key const & prv) {
			pub_after = pub;
			prv_after = prv;
		});
	}
	ASSERT_EQ (pub_before, pub_after);
	ASSERT_EQ (prv_before, prv_after);
	ASSERT_EQ (nano::dev::genesis_key.prv, prv_after);
}

/*
 * insert_adhoc of a key with rep-level weight should immediately update the cache
 * without needing an explicit refresh_reps() call
 */
TEST (wallets, rep_keys_cache_insert_adhoc_qualifying)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);

	// Create a second account with vote_minimum weight
	nano::keypair rep2;
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - node.config.vote_minimum.number ())
				.link (rep2.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node.process (send));

	auto open = builder
				.state ()
				.account (rep2.pub)
				.previous (0)
				.representative (rep2.pub)
				.balance (node.config.vote_minimum.number ())
				.link (send->hash ())
				.sign (rep2.prv, rep2.pub)
				.work (*system.work.generate (rep2.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node.process (open));

	node.wallets.refresh_reps ();

	// Pre-condition: only genesis in cache
	{
		auto sign = node.wallets.signer ();
		std::set<nano::account> accounts;
		sign ([&] (nano::public_key const & pub, nano::raw_key const &) {
			accounts.insert (pub);
		});
		ASSERT_EQ (1, accounts.size ());
		ASSERT_TRUE (accounts.count (nano::dev::genesis_key.pub));
	}

	// Insert rep2 — should immediately appear in cache (no refresh_reps needed)
	system.wallet (0)->insert_adhoc (rep2.prv);

	auto sign = node.wallets.signer ();
	std::set<nano::account> accounts;
	sign ([&] (nano::public_key const & pub, nano::raw_key const &) {
		accounts.insert (pub);
	});
	ASSERT_EQ (2, accounts.size ());
	ASSERT_TRUE (accounts.count (nano::dev::genesis_key.pub));
	ASSERT_TRUE (accounts.count (rep2.pub));
}

/*
 * insert_deterministic with explicit index should update the rep keys cache
 */
TEST (wallets, rep_keys_cache_insert_deterministic_index)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);

	// Derive the key that will be at index 0 for a known seed
	nano::raw_key seed;
	seed = 1;
	auto det_prv = nano::deterministic_key (seed, 0);
	auto det_pub = nano::pub_key (det_prv);

	// Fund the deterministic account with vote_minimum weight
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - node.config.vote_minimum.number ())
				.link (det_pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node.process (send));

	auto open = builder
				.state ()
				.account (det_pub)
				.previous (0)
				.representative (det_pub)
				.balance (node.config.vote_minimum.number ())
				.link (send->hash ())
				.sign (det_prv, det_pub)
				.work (*system.work.generate (det_pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node.process (open));

	node.wallets.refresh_reps ();

	// Pre-condition: only genesis in cache
	{
		auto sign = node.wallets.signer ();
		std::set<nano::account> accounts;
		sign ([&] (nano::public_key const & pub, nano::raw_key const &) {
			accounts.insert (pub);
		});
		ASSERT_EQ (1, accounts.size ());
		ASSERT_TRUE (accounts.count (nano::dev::genesis_key.pub));
	}

	// Set the seed and insert at index 0
	system.wallet (0)->change_seed (seed);
	auto result = system.wallet (0)->insert_deterministic (uint32_t{ 0 });
	ASSERT_TRUE (result);
	ASSERT_EQ (det_pub, result.value ());

	// Should immediately appear in cache
	auto sign = node.wallets.signer ();
	std::set<nano::account> accounts;
	sign ([&] (nano::public_key const & pub, nano::raw_key const &) {
		accounts.insert (pub);
	});
	ASSERT_TRUE (accounts.count (nano::dev::genesis_key.pub));
	ASSERT_TRUE (accounts.count (det_pub));
}

/*
 * insert_adhoc of a zero-weight key should not modify the cache
 */
TEST (wallets, rep_keys_cache_insert_adhoc_nonqualifying)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	node.wallets.refresh_reps ();

	// Insert a key with no weight
	nano::keypair nobody;
	system.wallet (0)->insert_adhoc (nobody.prv);

	// Cache should still contain only genesis
	auto sign = node.wallets.signer ();
	std::set<nano::account> accounts;
	sign ([&] (nano::public_key const & pub, nano::raw_key const &) {
		accounts.insert (pub);
	});
	ASSERT_EQ (1, accounts.size ());
	ASSERT_TRUE (accounts.count (nano::dev::genesis_key.pub));
	ASSERT_FALSE (accounts.count (nobody.pub));
}

/*
 * With two wallets, locking one should only remove that wallet's reps from cache
 */
TEST (wallets, rep_keys_cache_multiple_wallets_partial_lock)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	// Wallet 1: genesis key
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);

	// Create rep2 with voting weight
	nano::keypair rep2;
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - node.config.vote_minimum.number ())
				.link (rep2.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node.process (send));

	auto open = builder
				.state ()
				.account (rep2.pub)
				.previous (0)
				.representative (rep2.pub)
				.balance (node.config.vote_minimum.number ())
				.link (send->hash ())
				.sign (rep2.prv, rep2.pub)
				.work (*system.work.generate (rep2.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node.process (open));

	// Wallet 2: rep2 key
	auto wallet2 = node.wallets.create (nano::random_wallet_id ()).value ();
	wallet2->insert_adhoc (rep2.prv);

	node.wallets.refresh_reps ();

	// Pre-condition: both reps in cache
	{
		auto sign = node.wallets.signer ();
		std::set<nano::account> accounts;
		sign ([&] (nano::public_key const & pub, nano::raw_key const &) {
			accounts.insert (pub);
		});
		ASSERT_EQ (2, accounts.size ());
		ASSERT_TRUE (accounts.count (nano::dev::genesis_key.pub));
		ASSERT_TRUE (accounts.count (rep2.pub));
	}

	// Lock wallet2 only
	ASSERT_TRUE (wallet2->rekey ("pass"));
	wallet2->lock ();

	// Only wallet1's rep should remain
	auto sign = node.wallets.signer ();
	std::set<nano::account> accounts;
	sign ([&] (nano::public_key const & pub, nano::raw_key const &) {
		accounts.insert (pub);
	});
	ASSERT_EQ (1, accounts.size ());
	ASSERT_TRUE (accounts.count (nano::dev::genesis_key.pub));
	ASSERT_FALSE (accounts.count (rep2.pub));
}

/*
 * Private keys reconstructed from fan objects should derive to the correct public keys
 */
TEST (wallets, rep_keys_cache_key_correctness)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	node.wallets.refresh_reps ();

	auto sign = node.wallets.signer ();
	std::map<nano::public_key, nano::raw_key> key_pairs;
	sign ([&] (nano::public_key const & pub, nano::raw_key const & prv) {
		key_pairs[pub] = prv;
	});

	ASSERT_EQ (1, key_pairs.size ());
	ASSERT_TRUE (key_pairs.count (nano::dev::genesis_key.pub));

	// Verify the cached private key matches the original
	ASSERT_EQ (nano::dev::genesis_key.prv, key_pairs[nano::dev::genesis_key.pub]);

	// Verify the private key derives back to the correct public key
	ASSERT_EQ (nano::dev::genesis_key.pub, nano::pub_key (key_pairs[nano::dev::genesis_key.pub]));
}

/*
 * With voting disabled, foreach_representative should never invoke the callback
 */
TEST (wallets, rep_keys_cache_voting_disabled)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.enable_voting = false;
	auto & node = *system.add_node (config);

	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	node.wallets.refresh_reps ();

	auto sign = node.wallets.signer ();
	int called = 0;
	sign ([&] (nano::public_key const &, nano::raw_key const &) {
		++called;
	});
	ASSERT_EQ (0, called);
}

/*
 * After removing an account from a wallet, refresh_reps should exclude it from the cache
 */
TEST (wallets, rep_keys_cache_account_removed)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	node.wallets.refresh_reps ();

	// Pre-condition: genesis in cache
	{
		auto sign = node.wallets.signer ();
		int called = 0;
		sign ([&] (nano::public_key const &, nano::raw_key const &) {
			++called;
		});
		ASSERT_EQ (1, called);
	}

	// Remove account and refresh
	ASSERT_TRUE (system.wallet (0)->remove_account (nano::dev::genesis_key.pub));
	node.wallets.refresh_reps ();

	// Cache should be empty
	auto sign = node.wallets.signer ();
	int called = 0;
	sign ([&] (nano::public_key const &, nano::raw_key const &) {
		++called;
	});
	ASSERT_EQ (0, called);
}

/*
 * A rep that loses all weight should be excluded from the cache on next refresh
 */
TEST (wallets, rep_keys_cache_weight_lost)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);

	// Create rep2 with vote_minimum weight
	nano::keypair rep2;
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - node.config.vote_minimum.number ())
				.link (rep2.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node.process (send));

	auto open = builder
				.state ()
				.account (rep2.pub)
				.previous (0)
				.representative (rep2.pub)
				.balance (node.config.vote_minimum.number ())
				.link (send->hash ())
				.sign (rep2.prv, rep2.pub)
				.work (*system.work.generate (rep2.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node.process (open));

	system.wallet (0)->insert_adhoc (rep2.prv);
	node.wallets.refresh_reps ();

	// Pre-condition: both reps in cache
	{
		auto sign = node.wallets.signer ();
		std::set<nano::account> accounts;
		sign ([&] (nano::public_key const & pub, nano::raw_key const &) {
			accounts.insert (pub);
		});
		ASSERT_EQ (2, accounts.size ());
	}

	// rep2 sends all balance back to genesis (weight drops to zero)
	auto send_back = builder
					 .state ()
					 .account (rep2.pub)
					 .previous (open->hash ())
					 .representative (rep2.pub)
					 .balance (0)
					 .link (nano::dev::genesis_key.pub)
					 .sign (rep2.prv, rep2.pub)
					 .work (*system.work.generate (open->hash ()))
					 .build ();
	ASSERT_EQ (nano::block_status::progress, node.process (send_back));
	ASSERT_EQ (0, node.weight (rep2.pub));

	node.wallets.refresh_reps ();

	// Only genesis should remain
	auto sign = node.wallets.signer ();
	std::set<nano::account> accounts;
	sign ([&] (nano::public_key const & pub, nano::raw_key const &) {
		accounts.insert (pub);
	});
	ASSERT_EQ (1, accounts.size ());
	ASSERT_TRUE (accounts.count (nano::dev::genesis_key.pub));
	ASSERT_FALSE (accounts.count (rep2.pub));
}

/*
 * A watch-only account (public key only, no private key) can hold representative weight, e.g. via the
 * wallet_add_watch RPC. The reps scan must not abort on such an account: it cannot vote, so it is simply
 * excluded from the keys cache. Regression test for a release_assert in refresh_rep_keys_cache that
 * aborted the node whenever a representative had no fetchable private key.
 */
TEST (wallets, rep_keys_cache_watch_only_representative)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	// Genesis holds the entire supply, so it qualifies as a representative by weight. Add it as a
	// watch-only account (no private key), exactly as wallet_add_watch does.
	ASSERT_TRUE (system.wallet (0)->insert_watch (nano::dev::genesis_key.pub));

	// Must not abort even though a representative-weight account has no fetchable private key.
	node.wallets.refresh_reps ();

	// The watch-only representative contributes no votable key to the cache.
	auto sign = node.wallets.signer ();
	std::set<nano::account> accounts;
	sign ([&] (nano::public_key const & pub, nano::raw_key const &) {
		accounts.insert (pub);
	});
	ASSERT_TRUE (accounts.empty ());
}

/*
 * A failed password attempt overwrites the live password and locks the wallet,
 * so cached representative keys must be cleared instead of surviving the failure
 */
TEST (wallets, rep_keys_cache_failed_password_attempt)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	node.wallets.refresh_reps ();

	// Pre-condition: genesis rep key cached
	{
		auto sign = node.wallets.signer ();
		int called = 0;
		sign ([&] (nano::public_key const &, nano::raw_key const &) {
			++called;
		});
		ASSERT_EQ (1, called);
	}

	// A wrong password locks the wallet as a side effect
	ASSERT_EQ (nano::error_wallet::invalid_password, system.wallet (0)->enter_password ("wrong").error ());
	ASSERT_TRUE (system.wallet (0)->is_locked ());

	// The locked wallet must no longer serve its rep key from the cache
	auto sign = node.wallets.signer ();
	int called = 0;
	sign ([&] (nano::public_key const &, nano::raw_key const &) {
		++called;
	});
	ASSERT_EQ (0, called);
}

namespace
{
/** Reads the wallet config in \p data_path, opens the wallet it points at and persists the result, as the wallet executable does on startup */
nano::result<std::shared_ptr<nano::wallet::wallet>> open_wallet_from_config_file (nano::node & node, std::filesystem::path const & data_path, nano::wallet_config & config)
{
	if (auto error = nano::read_wallet_config (config, data_path))
	{
		return error;
	}
	auto opened = nano::wallet::open_configured_wallet (node.wallets, config);
	if (!opened)
	{
		return nano::error (opened.error ());
	}
	nano::write_wallet_config (config, data_path);
	return opened.value ();
}

std::string read_file (std::filesystem::path const & path)
{
	std::ifstream stream{ path };
	return { std::istreambuf_iterator<char>{ stream }, std::istreambuf_iterator<char>{} };
}
}

/** A fresh install, with neither a wallet nor a wallet config, gets a new wallet and account and persists the pointer to them */
TEST (configured_wallet, fresh_data_dir)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	for (auto const & [id, wallet] : node.wallets.all_wallets ())
	{
		ASSERT_TRUE (node.wallets.destroy (id));
	}
	ASSERT_TRUE (node.wallets.all_wallets ().empty ());
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);

	nano::wallet_config config;
	auto opened = open_wallet_from_config_file (node, path, config);
	ASSERT_TRUE (opened) << opened.error ().get_message ();
	ASSERT_EQ (node.wallets.open (config.wallet), opened.value ());
	ASSERT_TRUE (opened.value ()->exists (config.account));

	nano::wallet_config persisted;
	ASSERT_FALSE (nano::read_wallet_config (persisted, path));
	ASSERT_EQ (persisted.wallet, config.wallet);
	ASSERT_EQ (persisted.account, config.account);
}

/** A second start reads the persisted pointer, opens the same wallet and account and leaves the file unchanged */
TEST (configured_wallet, restart)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);

	nano::wallet_config first;
	auto opened = open_wallet_from_config_file (node, path, first);
	ASSERT_TRUE (opened) << opened.error ().get_message ();
	auto const file = nano::get_qtwallet_toml_config_path (path);
	auto const written = read_file (file);

	nano::wallet_config second;
	ASSERT_NE (second.wallet, first.wallet);
	auto reopened = open_wallet_from_config_file (node, path, second);
	ASSERT_TRUE (reopened) << reopened.error ().get_message ();
	ASSERT_EQ (reopened.value (), opened.value ());
	ASSERT_EQ (second.wallet, first.wallet);
	ASSERT_EQ (second.account, first.account);
	ASSERT_EQ (read_file (file), written);
}

/** A lost wallet config is recovered from the only wallet in the store and its account, and the pointer is persisted again */
TEST (configured_wallet, lost_config)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto wallet = system.wallet (0);
	auto inserted = wallet->insert_deterministic ();
	ASSERT_TRUE (inserted);
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);

	nano::wallet_config config;
	auto opened = open_wallet_from_config_file (node, path, config);
	ASSERT_TRUE (opened) << opened.error ().get_message ();
	ASSERT_EQ (opened.value (), wallet);
	ASSERT_EQ (config.account, inserted.value ());

	nano::wallet_config persisted;
	ASSERT_FALSE (nano::read_wallet_config (persisted, path));
	ASSERT_EQ (persisted.account, inserted.value ());
}

/** A locked wallet without accounts cannot get one, the error is returned and nothing is persisted */
TEST (configured_wallet, locked_wallet)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto wallet = system.wallet (0);
	ASSERT_TRUE (wallet->rekey ("password"));
	wallet->lock ();
	ASSERT_TRUE (wallet->is_locked ());
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);

	nano::wallet_config config;
	auto opened = open_wallet_from_config_file (node, path, config);
	ASSERT_FALSE (opened);
	ASSERT_EQ (opened.error (), nano::error_wallet::wallet_locked);
	ASSERT_FALSE (std::filesystem::exists (nano::get_qtwallet_toml_config_path (path)));
}

/*
 * Callers queued for a refresh of the representative keys must not sit on a wallet read transaction while they
 * wait: every open transaction occupies a reader slot of the wallet environment, and a full table aborts the
 * node. Fills the table until fewer slots are free than half the threads that then queue up behind a refresh
 * that is held inside the store
 */
TEST (wallets, queued_callers_hold_no_reader_slot)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// The node's one wallet, on a backend that runs a hook right before every read of a wallet's entries. It holds a representative, whose key a refresh reads
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	ASSERT_EQ (1, wallets.wallet_count ());
	auto wallet = wallets.open (wallets.wallet_ids ().front ());
	ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv, nano::wallet::next_work::on_demand));

	// Fewer free slots than threads, a slot per waiter overflows the table while one at a time fits
	auto const threads_count = 200;
	auto const filler = fill_reader_table (node.wallets_backend, threads_count / 4);

	// Hold the refresh that lock () runs inside the store, so that every later one queues behind it
	nano::test::shared_gate gate;
	backend.before_read = hold_first (gate);
	std::vector<std::thread> threads;
	threads.emplace_back ([wallet] () { wallet->lock (); });
	EXPECT_TIMELY (5s, gate.waiting () == 1);
	std::atomic<int> started{ 0 };
	for (auto i = 0; i < threads_count; ++i)
	{
		threads.emplace_back ([&started, wallet] () {
			++started;
			wallet->lock ();
		});
	}

	// Wait until every thread is inside its call, then give the last ones a moment to get in line
	EXPECT_TIMELY (10s, started == threads_count);
	std::this_thread::sleep_for (250ms);

	// A reader slot per waiter would have aborted the process by now, the calls complete once the first refresh goes on
	gate.open ();
	for (auto & thread : threads)
	{
		thread.join ();
	}
	ASSERT_TRUE (wallet->is_locked ());
}

/*
 * Callers queued for the derivation of a password's key do not sit on a wallet read transaction either: the kdf
 * serves one of them at a time, across all wallets. For each operation that derives a key, more callers get in
 * line behind its lock than there are free slots, each with a wallet of its own as attempts on one wallet take turns
 */
TEST (wallets, queued_derivations_hold_no_reader_slot)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// A wallet for every caller, on a backend that counts the read transactions that are over
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto const callers = 5;
	while (wallets.wallet_count () < callers)
	{
		ASSERT_TRUE (wallets.create (nano::random_wallet_id ()));
	}
	auto const opened = wallets.all_wallets ();
	nano::test::shared_counter reads;
	backend.after_read_transaction = [reads] () { reads.inc (); };

	// The operations that derive a key, each with the number of read transactions it goes through ahead of that
	struct derivation
	{
		std::function<bool (nano::wallet::wallet &)> run;
		std::size_t reads;
	};
	std::vector<derivation> const derivations{
		{ [] (nano::wallet::wallet & wallet) { return wallet.unlocked_with_empty_password (); }, 1 },
		{ [] (nano::wallet::wallet & wallet) { return wallet.rekey ("").has_value (); }, 2 },
		{ [] (nano::wallet::wallet & wallet) { return wallet.enter_password ("").has_value (); }, 1 },
	};
	for (auto const & derivation : derivations)
	{
		auto filler = fill_reader_table (node.wallets_backend, callers - 1);
		auto const reads_before = reads.value ();
		std::vector<std::future<bool>> results;
		{
			// Hold up every derivation while the callers get in line, each one after the caller before it is done with its reads
			nano::lock_guard<nano::mutex> guard{ wallets.kdf.mutex };
			for (auto const & [id, wallet] : opened)
			{
				results.push_back (std::async (std::launch::async, [&derivation, wallet = wallet] () { return derivation.run (*wallet); }));
				ASSERT_TIMELY_EQ (5s, reads_before + results.size () * derivation.reads, reads.value ());
			}

			// A reader slot per waiter would have aborted the process by now, from here on there are enough for all
			filler.clear ();
		}

		// All of them succeed once the derivations go on
		for (auto & result : results)
		{
			EXPECT_TRUE (result.get ());
		}
	}
}

/*
 * A reload does not keep the list of wallets locked while it waits for the wallet write transaction, so wallet
 * lookups keep answering while a writer is busy instead of queueing behind it
 */
TEST (wallets, reload_waits_for_writer_outside_lock)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop the scan threads so the reload under test is the only one running

	// Hold the wallet write transaction so the reload has to wait for it
	auto write_txn = node.wallets_backend.tx_begin_write ();
	std::thread reloader ([&node] () {
		node.wallets.reload ();
	});

	// Give the reload time to reach the write transaction wait
	std::this_thread::sleep_for (250ms);

	// A lookup needs only the list and must answer while the writer is held
	auto lookup = std::async (std::launch::async, [&node] () {
		return node.wallets.wallet_count ();
	});
	EXPECT_EQ (std::future_status::ready, lookup.wait_for (5s));

	// Let the reload through, the lookup saw the one default wallet
	write_txn.commit ();
	reloader.join ();
	ASSERT_EQ (1, lookup.get ());
}

/*
 * change_seed and deterministic_restore insert accounts inside one transaction and register the
 * representatives among them once it has committed, so seed accounts that already hold weight are
 * in the rep index and the keys cache when the call returns, without a reps scan
 */
TEST (wallets, seed_inserts_register_representatives)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// The first three accounts of a known seed, funded with vote_minimum weight each as the test needs them
	nano::raw_key seed;
	seed = 1;
	std::vector<nano::keypair> keys;
	for (uint32_t index = 0; index < 3; ++index)
	{
		keys.emplace_back (nano::deterministic_key (seed, index).to_string ());
	}
	nano::block_builder builder;
	auto previous = nano::dev::genesis->hash ();
	auto balance = nano::dev::constants.genesis_amount;
	auto fund = [&] (nano::keypair const & key) {
		balance -= node.config.vote_minimum.number ();
		auto send = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (previous)
					.representative (nano::dev::genesis_key.pub)
					.balance (balance)
					.link (key.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (previous))
					.build ();
		ASSERT_EQ (nano::block_status::progress, node.process (send));
		previous = send->hash ();
		auto open = builder
					.state ()
					.account (key.pub)
					.previous (0)
					.representative (key.pub)
					.balance (node.config.vote_minimum.number ())
					.link (send->hash ())
					.sign (key.prv, key.pub)
					.work (*system.work.generate (key.pub))
					.build ();
		ASSERT_EQ (nano::block_status::progress, node.process (open));
	};

	// A wallets instance without scan threads, so only the calls under test can register the accounts
	auto wallets = make_wallets (node);
	auto wallet = wallets.all_wallets ().begin ()->second;
	ASSERT_TRUE (wallet->reps ().empty ());

	// Accounts 0 and 1 are in use before the wallet knows the seed, so setting it inserts both and registers both before returning
	fund (keys[0]);
	fund (keys[1]);
	auto changed = wallet->change_seed (seed);
	ASSERT_TRUE (changed);
	ASSERT_EQ (keys[1].pub, changed.value ().account);
	ASSERT_EQ (2, changed.value ().count);
	ASSERT_EQ (1, wallet->reps ().count (keys[0].pub));
	ASSERT_EQ (1, wallet->reps ().count (keys[1].pub));
	ASSERT_TRUE (wallets.reps ().exists (keys[0].pub));
	ASSERT_TRUE (wallets.reps ().exists (keys[1].pub));

	// Account 2 comes into use afterwards, restoring finds it in the ledger, inserts it and registers it the same way
	fund (keys[2]);
	ASSERT_TRUE (wallet->deterministic_restore ());
	ASSERT_TRUE (wallet->exists (keys[2].pub));
	ASSERT_EQ (1, wallet->reps ().count (keys[2].pub));
	ASSERT_TRUE (wallets.reps ().exists (keys[2].pub));

	// The signer serves all three keys without a reps scan having run
	auto sign = wallets.signer ();
	std::set<nano::account> accounts;
	sign ([&] (nano::public_key const & pub, nano::raw_key const &) {
		accounts.insert (pub);
	});
	ASSERT_EQ (3, accounts.size ());
	ASSERT_TRUE (accounts.count (keys[0].pub));
	ASSERT_TRUE (accounts.count (keys[1].pub));
	ASSERT_TRUE (accounts.count (keys[2].pub));
}

/*
 * Stopping the wallets completes every queued send, change and receive as cancelled instead of dropping it
 * A request queued after the stop completes the same way, and none of them changes the account
 */
TEST (wallets, cancel_actions_on_stop)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop ();
	auto wallets = make_wallets (node);
	auto wallet = wallets.open (wallets.wallet_ids ().front ());
	auto const & source = nano::dev::genesis_key;
	ASSERT_TRUE (wallet->insert_adhoc (source.prv, nano::wallet::next_work::on_demand));

	// A send to itself leaves a receivable for the queued receive
	auto amount = node.config.receive_minimum.number ();
	auto send = wallet->send_action ({ .source = source.pub, .destination = source.pub, .amount = amount }, nano::wallet::next_work::on_demand).value ().block;
	ASSERT_NE (nullptr, send);
	nano::test::shared_counter cancelled;
	auto callback = [cancelled] (auto const & made) {
		EXPECT_EQ (nano::error_wallet::action_cancelled, made.error ());
		cancelled.inc ();
	};

	// Keep the action worker unstarted so all three requests are still queued when stop runs
	wallet->send_async ({ .source = source.pub, .destination = source.pub, .amount = 1 }, callback);
	wallet->change_async ({ .account = source.pub, .representative = source.pub }, callback);
	wallet->receive_async ({ .account = source.pub, .send_hash = send->hash (), .amount = amount, .representative = source.pub }, callback);
	wallets.stop ();
	EXPECT_EQ (3, cancelled.value ());

	// A send queued after the stop completes at once with a cancellation
	wallet->send_async ({ .source = source.pub, .destination = source.pub, .amount = 1 }, callback);
	wallets.stop ();
	EXPECT_EQ (4, cancelled.value ());
	EXPECT_EQ (send->hash (), node.latest (source.pub));
}

/*
 * A request queued for a wallet that is deleted before it runs completes as cancelled once the worker reaches it
 */
TEST (wallets, cancel_actions_for_deleted_wallet)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop ();
	auto wallets = make_wallets (node);
	auto id = nano::random_wallet_id ();
	auto wallet = wallets.create (id).value ();
	auto const & source = nano::dev::genesis_key;
	ASSERT_TRUE (wallet->insert_adhoc (source.prv, nano::wallet::next_work::on_demand));

	// The send is queued while the worker is stopped, then the wallet is deleted
	nano::test::shared_counter cancelled;
	wallet->send_async ({ .source = source.pub, .destination = source.pub, .amount = 1 }, [cancelled] (auto const & sent) {
		EXPECT_EQ (nano::error_wallet::action_cancelled, sent.error ());
		cancelled.inc ();
	});
	ASSERT_TRUE (wallets.destroy (id));

	// Starting the worker completes the request once, as cancelled
	wallets.start ();
	EXPECT_TIMELY (5s, cancelled.value () == 1);
	wallets.stop ();
	EXPECT_EQ (1, cancelled.value ());
	EXPECT_EQ (nano::dev::genesis->hash (), node.latest (source.pub));
}

/*
 * A request for a wallet that is already deleted is refused before the call returns, as not found
 * The action worker never starts here, so only the requesting call itself can complete the requests
 */
TEST (wallets, actions_refused_after_delete)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop ();
	auto wallets = make_wallets (node);
	auto id = nano::random_wallet_id ();
	auto wallet = wallets.create (id).value ();
	auto const & source = nano::dev::genesis_key;
	ASSERT_TRUE (wallet->insert_adhoc (source.prv, nano::wallet::next_work::on_demand));

	// The wallet is deleted while the test still holds it
	ASSERT_TRUE (wallets.destroy (id));

	// Each request has completed by the time its call returns
	nano::test::shared_counter refused;
	auto callback = [refused] (auto const & made) {
		EXPECT_EQ (nano::error_wallet::wallet_not_found, made.error ());
		refused.inc ();
	};
	wallet->send_async ({ .source = source.pub, .destination = source.pub, .amount = 1 }, callback);
	wallet->change_async ({ .account = source.pub, .representative = source.pub }, callback);
	wallet->receive_async ({ .account = source.pub, .send_hash = nano::dev::genesis->hash (), .amount = 1, .representative = source.pub }, callback);
	EXPECT_EQ (3, refused.value ());
	EXPECT_EQ (nano::dev::genesis->hash (), node.latest (source.pub));
}

/*
 * A representative held by several wallets counts once and signs once, with the key of any wallet that can use it
 * A watch-only or locked copy in one wallet must not hide the signing key another wallet holds
 */
TEST (wallets, representative_in_multiple_wallets)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop ();
	auto wallets = make_wallets (node); // Only the explicit refresh below runs a representative scan
	auto primary = wallets.all_wallets ().begin ()->second;
	auto secondary = wallets.create (nano::random_wallet_id ()).value ();
	auto const & rep = nano::dev::genesis_key;
	auto sign = wallets.signer ();
	auto signer_count = [&] () {
		unsigned count = 0;
		sign ([&] (nano::public_key const & pub, nano::raw_key const & prv) {
			EXPECT_EQ (rep.pub, pub);
			EXPECT_EQ (pub, nano::pub_key (prv));
			++count;
		});
		return count;
	};

	// A watched copy in the primary wallet leaves the key of the secondary wallet usable
	ASSERT_TRUE (primary->insert_watch (rep.pub));
	wallets.refresh_reps ();
	EXPECT_EQ (0, signer_count ());
	ASSERT_TRUE (secondary->insert_adhoc (rep.prv, nano::wallet::next_work::on_demand));
	EXPECT_EQ (1, signer_count ());

	// With a key in both wallets the representative still counts and signs once
	ASSERT_TRUE (primary->insert_adhoc (rep.prv, nano::wallet::next_work::on_demand));
	wallets.refresh_reps ();
	EXPECT_EQ (1, wallets.reps ().voting);
	EXPECT_EQ (1, signer_count ());

	// Signing continues while either wallet is unlocked
	ASSERT_TRUE (primary->rekey ("primary"));
	ASSERT_TRUE (secondary->rekey ("secondary"));
	primary->lock ();
	EXPECT_EQ (1, signer_count ());
	secondary->lock ();
	EXPECT_EQ (0, signer_count ());
	ASSERT_TRUE (primary->enter_password ("primary"));
	EXPECT_EQ (1, signer_count ());
}

/*
 * A full representative scan finds the signing key whichever wallet it visits first
 * The representative is watched in one wallet and held with its key in the other, then the two wallets swap roles
 */
TEST (wallets, representative_watched_in_other_wallet)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop ();
	auto wallets = make_wallets (node); // Only the explicit refreshes below run a representative scan
	auto first = wallets.all_wallets ().begin ()->second;
	auto second = wallets.create (nano::random_wallet_id ()).value ();
	auto const & rep = nano::dev::genesis_key;
	auto sign = wallets.signer ();
	auto signer_count = [&] () {
		unsigned count = 0;
		sign ([&] (nano::public_key const & pub, nano::raw_key const & prv) {
			EXPECT_EQ (rep.pub, pub);
			EXPECT_EQ (pub, nano::pub_key (prv));
			++count;
		});
		return count;
	};

	// The first wallet watches the representative and the second holds its key
	ASSERT_TRUE (first->insert_watch (rep.pub));
	ASSERT_TRUE (second->insert_adhoc (rep.prv, nano::wallet::next_work::on_demand));
	wallets.refresh_reps ();
	EXPECT_EQ (1, wallets.reps ().voting);
	EXPECT_EQ (1, signer_count ());

	// The scan meets the wallets in the same order after they swap roles, so it has now started from each kind of copy
	ASSERT_TRUE (first->remove_account (rep.pub));
	ASSERT_TRUE (second->remove_account (rep.pub));
	ASSERT_TRUE (first->insert_adhoc (rep.prv, nano::wallet::next_work::on_demand));
	ASSERT_TRUE (second->insert_watch (rep.pub));
	wallets.refresh_reps ();
	EXPECT_EQ (1, wallets.reps ().voting);
	EXPECT_EQ (1, signer_count ());
}

/*
 * A wallet that is destroyed while a caller still holds it answers every read without using its store
 * Queries read as an empty, locked wallet and the reads that return an error code report wallet_not_found
 */
TEST (wallets, destroyed_wallet_reads)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	auto wallets = make_wallets (node);

	// A wallet with two accounts, so that none of the values checked below is what a new wallet reads as anyway
	auto id = nano::random_wallet_id ();
	auto wallet = wallets.create (id).value ();
	nano::keypair key;
	ASSERT_TRUE (wallet->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));
	ASSERT_TRUE (wallet->insert_deterministic (nano::wallet::next_work::on_demand));
	ASSERT_EQ (1, wallet->get_deterministic_index ());

	// The wallet is destroyed while the test keeps its pointer, as a scan or an RPC handler does
	ASSERT_TRUE (wallets.destroy (id));

	// Queries read as an empty, locked wallet
	EXPECT_TRUE (wallet->is_locked ());
	EXPECT_FALSE (wallet->unlocked_with_empty_password ());
	EXPECT_TRUE (wallet->accounts ().empty ());
	EXPECT_FALSE (wallet->exists (key.pub));
	EXPECT_EQ (nano::wallet::key_type::watch, wallet->key_type (key.pub));
	EXPECT_EQ (0, wallet->get_deterministic_index ());
	EXPECT_TRUE (wallet->get_representative ().is_zero ());
	EXPECT_FALSE (wallet->deterministic_check (/* index */ 0).has_value ());

	// Reads that return an error code name the reason
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->get_seed ().error ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->fetch_prv (key.pub).error ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->get_work (key.pub).error ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->entries ().error ());

	// The receivable search is refused for the same reason, asked of the wallet and asked for by its id
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->search_receivable ().error ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallets.search_receivable (id).error ());

	// Exports produce nothing
	std::string json;
	wallet->serialize_json (json);
	EXPECT_TRUE (json.empty ());
	auto const backup_path = nano::unique_path () / "backup.json";
	std::filesystem::create_directories (backup_path.parent_path ());
	wallet->write_backup (backup_path);
	EXPECT_FALSE (std::filesystem::exists (backup_path));
}

/*
 * Every write to a destroyed wallet fails, with wallet_not_found where the call returns an error code,
 * and none of them brings the wallet's table back
 */
TEST (wallets, destroyed_wallet_writes)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	auto wallets = make_wallets (node);

	// A second wallet stays, as the other side of the moves and the source of a valid export
	auto other = wallets.create (nano::random_wallet_id ()).value ();
	nano::keypair other_key;
	ASSERT_TRUE (other->insert_adhoc (other_key.prv, nano::wallet::next_work::on_demand));
	std::string json;
	other->serialize_json (json);
	ASSERT_FALSE (json.empty ());

	// The wallet holds a key when it is destroyed while the test keeps its pointer
	auto id = nano::random_wallet_id ();
	auto wallet = wallets.create (id).value ();
	nano::keypair key;
	ASSERT_TRUE (wallet->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));
	ASSERT_TRUE (wallets.destroy (id));

	// Adding accounts reports the wallet as gone
	nano::keypair added;
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->insert_adhoc (added.prv, nano::wallet::next_work::on_demand).error ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->insert_deterministic (nano::wallet::next_work::on_demand).error ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->insert_deterministic (uint32_t{ 1 }, nano::wallet::next_work::on_demand).error ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->insert_watch_accounts ({ added.pub }).error ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->insert_watch (added.pub).error ());
	nano::raw_key seed;
	seed = 1;
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->change_seed (seed).error ());

	// Password changes and an import fail
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->enter_password ("").error ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->rekey ("password").error ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->import (json, "").error ());

	// A move fails whichever side is gone and leaves the other wallet's account in place
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->move_accounts (*other, { other_key.pub }).error ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, other->move_accounts (*wallet, { key.pub }).error ());
	EXPECT_TRUE (other->exists (other_key.pub));

	// Removing the account it held, caching work for it and setting a representative report the wallet as gone
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->remove_account (key.pub).error ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->set_work (key.pub, /* work */ 1).error ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->set_representative (added.pub).error ());

	// So does restoring accounts from the seed
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->deterministic_restore ().error ());

	// Calls without a result return, the initial password one after a lock so that it has a password to attempt
	wallet->work_cache_blocking (key.pub, nano::dev::genesis->hash ());
	wallet->lock ();
	wallet->enter_initial_password ();

	// The wallet is still gone, in this instance and for one that reads the store anew
	EXPECT_EQ (nullptr, wallets.open (id));
	auto reopened = make_wallets (node);
	EXPECT_EQ (nullptr, reopened.open (id));
	EXPECT_NE (nullptr, reopened.open (wallets.wallet_ids ().front ()));
}

/*
 * A send, a change and a receive asked of a destroyed wallet make no block, although the wallet held the key
 * and the funds for each of them when it was destroyed
 */
TEST (wallets, destroyed_wallet_block_actions)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	auto wallets = make_wallets (node);
	auto id = nano::random_wallet_id ();
	auto wallet = wallets.create (id).value ();
	auto const & source = nano::dev::genesis_key;
	ASSERT_TRUE (wallet->insert_adhoc (source.prv, nano::wallet::next_work::on_demand));

	// A send to itself leaves the wallet a receivable, so each of the three actions could succeed
	auto const amount = node.config.receive_minimum.number ();
	auto send = wallet->send_action ({ .source = source.pub, .destination = source.pub, .amount = amount }, nano::wallet::next_work::on_demand).value ().block;
	ASSERT_NE (nullptr, send);

	// The wallet is destroyed while the test keeps its pointer
	ASSERT_TRUE (wallets.destroy (id));

	// None of the actions makes a block
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->send_action ({ .source = source.pub, .destination = source.pub, .amount = 1 }, nano::wallet::next_work::on_demand).error ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->change_action ({ .account = source.pub, .representative = source.pub }, nano::wallet::next_work::on_demand).error ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->receive_action ({ .account = source.pub, .send_hash = send->hash (), .amount = amount, .representative = source.pub }, nano::wallet::next_work::on_demand).error ());
	EXPECT_EQ (send->hash (), node.latest (source.pub));

	// The destroyed wallet is the reason also for a receive it would have refused for its amount
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->receive_action ({ .account = source.pub, .send_hash = send->hash (), .amount = amount - 1, .representative = source.pub }, nano::wallet::next_work::on_demand).error ());
}

/*
 * A send that the action worker has already taken off the queue when its wallet is destroyed completes with
 * wallet_not_found. The worker skips the actions of a destroyed wallet before it starts them, this is the send
 * that got past that check, in both its forms: a send with an id writes to the wallet store, one without reads it
 */
TEST (wallets, destroyed_wallet_running_send)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	auto const & source = nano::dev::genesis_key;

	auto const running_send = [&] (std::optional<std::string> const & send_id) {
		auto wallets = make_wallets (node);
		auto id = nano::random_wallet_id ();
		auto wallet = wallets.create (id).value ();
		ASSERT_TRUE (wallet->insert_adhoc (source.prv, nano::wallet::next_work::on_demand));

		// The worker reports an action right before running it, which is after it checked the wallet: park it there
		nano::test::shared_gate gate;
		wallets.observer = [gate] (bool active) {
			if (active)
			{
				EXPECT_TRUE (gate.wait ());
			}
		};

		// Queue the send and wait until the worker holds it
		nano::test::shared_result<nano::wallet::wallet_result<nano::wallet::wallet::send_result>> sent;
		wallet->send_async (
		{ .source = source.pub, .destination = source.pub, .amount = 1 }, [sent] (auto const & result) {
			sent.set (result);
		},
		nano::wallet::next_work::on_demand, send_id);
		wallets.start ();
		ASSERT_TIMELY_EQ (5s, 1, gate.waiting ());

		// Destroy the wallet under the parked send, then let the send run
		ASSERT_TRUE (wallets.destroy (id));
		gate.open ();

		// The send found the wallet gone and made no block
		ASSERT_TIMELY (5s, sent.is_set ());
		auto const [result] = sent.get ();
		EXPECT_EQ (nano::error_wallet::wallet_not_found, result.error ());
		wallets.stop ();
	};

	running_send (std::nullopt);
	running_send (std::string{ "id" });
	EXPECT_EQ (nano::dev::genesis->hash (), node.latest (source.pub));
}

/*
 * A work precache that the action worker has already taken off the queue when its wallet is destroyed stores
 * nothing. The worker skips the actions of a destroyed wallet before it starts them, this is the precache that
 * got past that check
 */
TEST (wallets, destroyed_wallet_running_precache)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.wallets->work_precache_delay = std::chrono::seconds{ 0 };
	auto & node = *system.add_node (config);
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	auto wallets = make_wallets (node);
	auto id = nano::random_wallet_id ();
	auto wallet = wallets.create (id).value ();

	// The worker reports an action right before running it, which is after it checked the wallet: park it there, and count the actions it completes
	nano::test::shared_gate gate;
	nano::test::shared_counter completed;
	wallets.observer = [gate, completed] (bool active) {
		if (active)
		{
			EXPECT_TRUE (gate.wait ());
		}
		else
		{
			completed.inc ();
		}
	};

	// Inserting an account schedules the precache of its work, which the worker takes once the wallets start
	nano::keypair key;
	ASSERT_TRUE (wallet->insert_adhoc (key.prv));
	wallets.start ();
	ASSERT_TIMELY_EQ (5s, 1, gate.waiting ());

	// The precache is neither scheduled nor queued any more, so it is the action the worker holds
	ASSERT_EQ (0, wallets.delayed_work->count (key.pub));
	{
		nano::lock_guard<nano::mutex> guard{ wallets.action_mutex };
		ASSERT_TRUE (wallets.actions.empty ());
	}

	// Destroy the wallet under the parked precache, then let it run
	ASSERT_TRUE (wallets.destroy (id));
	gate.open ();

	// The precache generated its work, found the wallet gone and returned
	ASSERT_TIMELY (5s, completed.value () >= 1);
	EXPECT_EQ (nullptr, wallets.open (id));
	wallets.stop ();
}

/*
 * A wallet's table is not dropped while a read is using it. Each read in turn is held inside its first access
 * to the store, and the destruction of its wallet that starts meanwhile cannot complete until the read is let
 * go. The read then finishes on the store it began with, the destruction goes through and the wallet is gone
 */
TEST (wallets, destroy_waits_for_reads)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Wallets on a backend that runs a hook right before every read of a wallet's entries
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	nano::keypair key;
	nano::keypair unknown;
	auto const backup_path = nano::unique_path () / "backup.json";
	std::filesystem::create_directories (backup_path.parent_path ());

	// A receivable for the account every wallet below holds, so that the receive action has a key to fetch
	auto const amount = node.config.receive_minimum.number ();
	nano::block_builder builder;
	auto send = builder.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - amount)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node.process (send));

	// Every read of a wallet, the send and the change with arguments that make them give up once they have read the store
	std::vector<std::function<void (nano::wallet::wallet &)>> const reads{
		[] (nano::wallet::wallet & wallet) { wallet.is_locked (); },
		[&wallets] (nano::wallet::wallet &) { wallets.summary (); },
		[] (nano::wallet::wallet & wallet) { wallet.unlocked_with_empty_password (); },
		[] (nano::wallet::wallet & wallet) { wallet.accounts (); },
		[key] (nano::wallet::wallet & wallet) { wallet.exists (key.pub); },
		[key] (nano::wallet::wallet & wallet) { wallet.key_type (key.pub); },
		[] (nano::wallet::wallet & wallet) { std::ignore = wallet.get_seed (); },
		[] (nano::wallet::wallet & wallet) { wallet.get_deterministic_index (); },
		[] (nano::wallet::wallet & wallet) { wallet.get_representative (); },
		[key] (nano::wallet::wallet & wallet) { std::ignore = wallet.fetch_prv (key.pub); },
		[key] (nano::wallet::wallet & wallet) { std::ignore = wallet.get_work (key.pub); },
		[] (nano::wallet::wallet & wallet) { wallet.deterministic_check (/* index */ 0); },
		[] (nano::wallet::wallet & wallet) { std::ignore = wallet.search_receivable (); },
		[] (nano::wallet::wallet & wallet) { std::ignore = wallet.entries (); },
		[json = std::string{}] (nano::wallet::wallet & wallet) mutable { wallet.serialize_json (json); },
		[backup_path] (nano::wallet::wallet & wallet) { wallet.write_backup (backup_path); },
		[unknown] (nano::wallet::wallet & wallet) { std::ignore = wallet.send_action ({ .source = unknown.pub, .destination = unknown.pub, .amount = 1 }, nano::wallet::next_work::on_demand); },
		[unknown] (nano::wallet::wallet & wallet) { std::ignore = wallet.change_action ({ .account = unknown.pub, .representative = unknown.pub }, nano::wallet::next_work::on_demand); },
		[send, key, amount] (nano::wallet::wallet & wallet) { std::ignore = wallet.receive_action ({ .account = key.pub, .send_hash = send->hash (), .amount = amount, .representative = key.pub }, nano::wallet::next_work::on_demand); },
	};

	// Each one holds up the destruction of its wallet
	for (auto const & read : reads)
	{
		expect_destroy_waits (system, wallets, backend, key, read);
	}
}

/*
 * A wallet that another wallets instance destroyed is closed by the reload that drops it from this instance
 * Whoever still holds it is told the wallet is gone instead of using a table that no longer exists
 */
TEST (wallets, reload_closes_removed_wallet)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	auto wallets1 = make_wallets (node);
	auto wallets2 = make_wallets (node);

	// A wallet created through wallets1 is picked up by a reload of wallets2, where the test holds it
	auto id = nano::random_wallet_id ();
	ASSERT_TRUE (wallets1.create (id));
	wallets2.reload ();
	auto held = wallets2.open (id);
	ASSERT_NE (nullptr, held);
	ASSERT_TRUE (held->insert_deterministic (nano::wallet::next_work::on_demand));
	ASSERT_EQ (1, held->accounts ().size ());

	// Destroyed through wallets1, it is dropped and closed by the next reload of wallets2
	ASSERT_TRUE (wallets1.destroy (id));
	wallets2.reload ();
	ASSERT_EQ (nullptr, wallets2.open (id));
	EXPECT_TRUE (held->is_locked ());
	EXPECT_TRUE (held->accounts ().empty ());
	EXPECT_EQ (nano::error_wallet::wallet_not_found, held->insert_deterministic (nano::wallet::next_work::on_demand).error ());
}

/*
 * Operations racing the destruction of their wallet. In every round a reading thread and a writing thread keep
 * using a wallet while it is destroyed: both have used the wallet before it goes, and both must find it gone
 * afterwards instead of touching its table. Under a thread sanitizer the rounds also show that the table is not
 * dropped under an operation
 */
TEST (wallets, destroy_concurrent_operations)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	auto wallets = make_wallets (node);

	// Waits for something the two threads bring about within moments
	auto const reached = [] (auto const & condition) {
		auto const deadline = std::chrono::steady_clock::now () + 10s;
		while (!condition () && std::chrono::steady_clock::now () < deadline)
		{
			std::this_thread::yield ();
		}
		return condition ();
	};

	auto const rounds = 100;
	for (auto round = 0; round < rounds; ++round)
	{
		// A wallet with one account, so that a read of its accounts tells a live wallet from a destroyed one
		auto id = nano::random_wallet_id ();
		auto wallet = wallets.create (id).value ();
		ASSERT_TRUE (wallet->insert_deterministic (nano::wallet::next_work::on_demand));

		// The reader lists the accounts and the writer adds one, each counting what it saw of the wallet
		std::atomic<bool> done{ false };
		std::atomic<int> reads_live{ 0 };
		std::atomic<int> reads_gone{ 0 };
		std::atomic<int> writes_live{ 0 };
		std::atomic<int> writes_gone{ 0 };
		std::thread reader ([&] () {
			while (!done)
			{
				auto const accounts = wallet->accounts ();
				if (accounts.empty ())
				{
					++reads_gone;
				}
				else
				{
					++reads_live;
				}
			}
		});
		std::thread writer ([&] () {
			while (!done)
			{
				auto const inserted = wallet->insert_deterministic (nano::wallet::next_work::on_demand);
				if (inserted)
				{
					++writes_live;
				}
				else
				{
					EXPECT_EQ (nano::error_wallet::wallet_not_found, inserted.error ());
					++writes_gone;
				}
			}
		});

		// Destroy the wallet once both threads are using it
		EXPECT_TRUE (reached ([&] () { return reads_live > 0 && writes_live > 0; }));
		EXPECT_TRUE (wallets.destroy (id));

		// Both threads go on and find the wallet gone, and neither saw it again after that
		EXPECT_TRUE (reached ([&] () { return reads_gone > 0 && writes_gone > 0; }));
		auto const reads_live_after = reads_live.load ();
		auto const writes_live_after = writes_live.load ();
		EXPECT_TRUE (reached ([&] () { return reads_gone > 1 && writes_gone > 1; }));
		done = true;
		reader.join ();
		writer.join ();
		EXPECT_EQ (reads_live_after, reads_live.load ());
		EXPECT_EQ (writes_live_after, writes_live.load ());
		EXPECT_EQ (nullptr, wallets.open (id));
	}
}

/*
 * A cemented send is received into every wallet that holds its destination for as long as it is receivable, and
 * only then: one that was received already queues nothing, and neither does one below the receive minimum or one
 * to an account no wallet holds
 */
TEST (wallets, receive_cemented_send)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// The action worker of these wallets never starts, so a queued receive stays where the test can count it
	auto wallets = make_wallets (node);
	auto wallet = wallets.create (nano::random_wallet_id ()).value ();
	auto const & source = nano::dev::genesis_key;
	ASSERT_TRUE (wallet->insert_adhoc (source.prv, nano::wallet::next_work::on_demand));

	// Three sends to itself, all cemented: one received by hand, one below the receive minimum, and one left to receive
	auto const amount = node.config.receive_minimum.number ();
	auto received = wallet->send_action ({ .source = source.pub, .destination = source.pub, .amount = amount }, nano::wallet::next_work::on_demand).value ().block;
	ASSERT_NE (nullptr, received);
	ASSERT_TRUE (wallet->receive_action ({ .account = source.pub, .send_hash = received->hash (), .amount = amount, .representative = source.pub }, nano::wallet::next_work::on_demand));
	auto small = wallet->send_action ({ .source = source.pub, .destination = source.pub, .amount = amount - 1 }, nano::wallet::next_work::on_demand).value ().block;
	ASSERT_NE (nullptr, small);
	auto receivable = wallet->send_action ({ .source = source.pub, .destination = source.pub, .amount = amount }, nano::wallet::next_work::on_demand).value ().block;
	ASSERT_NE (nullptr, receivable);
	nano::test::confirm (node.ledger, receivable);
	ASSERT_EQ (0, wallets.actions.size ());

	// The send that was received already queues nothing
	wallets.receive_cemented_send (received->hash (), source.pub);
	EXPECT_EQ (0, wallets.actions.size ());

	// Nor does the one below the receive minimum
	wallets.receive_cemented_send (small->hash (), source.pub);
	EXPECT_EQ (0, wallets.actions.size ());

	// Nor does a send to an account that no wallet holds
	nano::keypair other;
	wallets.receive_cemented_send (receivable->hash (), other.pub);
	EXPECT_EQ (0, wallets.actions.size ());

	// The receivable one queues its receive, once for the one wallet that holds the destination
	wallets.receive_cemented_send (receivable->hash (), source.pub);
	EXPECT_EQ (1, wallets.actions.size ());

	// With a second wallet that holds the destination, each of the two queues one
	auto second = wallets.create (nano::random_wallet_id ()).value ();
	ASSERT_TRUE (second->insert_adhoc (source.prv, nano::wallet::next_work::on_demand));
	wallets.receive_cemented_send (receivable->hash (), source.pub);
	EXPECT_EQ (3, wallets.actions.size ());
}

/*
 * Destroying a wallet reports an id no wallet has as not found, which the id of a destroyed wallet is too
 */
TEST (wallets, destroy_unknown)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	auto wallets = make_wallets (node);
	auto const count = wallets.wallet_count ();

	// An id that was never used
	ASSERT_EQ (nano::error_wallet::wallet_not_found, wallets.destroy (nano::random_wallet_id ()).error ());

	// The id of a wallet that is gone already
	auto const id = nano::random_wallet_id ();
	ASSERT_TRUE (wallets.create (id));
	ASSERT_TRUE (wallets.destroy (id));
	ASSERT_EQ (nano::error_wallet::wallet_not_found, wallets.destroy (id).error ());

	// The other wallets are left alone
	ASSERT_EQ (count, wallets.wallet_count ());
}

/*
 * An export and a backup first take what they need from the store and only then turn it into JSON and write it,
 * so the time a large wallet takes to format is not spent in the store read that other wallet operations wait
 * behind. When the read transaction of each one ends nothing has been produced yet, and the whole export is
 * there once the call returns
 */
TEST (wallets, export_formats_after_store_read)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Wallets on a backend that runs a hook when a read transaction is over
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto wallet = wallets.create (nano::random_wallet_id ()).value ();
	nano::keypair key;
	ASSERT_TRUE (wallet->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));

	// An export taken before any hook is in place holds every entry of the wallet, the special ones included, with its key data as stored
	std::string expected;
	wallet->serialize_json (expected);
	auto const entries = wallet->entries ();
	ASSERT_TRUE (entries);
	boost::property_tree::ptree exported;
	std::istringstream input{ expected };
	boost::property_tree::read_json (input, exported);
	ASSERT_EQ (entries.value ().size (), exported.size ());
	for (auto const & [account, stored] : entries.value ())
	{
		EXPECT_EQ (stored.key.to_string (), exported.get<std::string> (account.to_string (), ""));
	}

	// The export's string is still empty when its store read ends, and complete when the call returns
	auto const json = std::make_shared<std::string> ();
	nano::test::shared_counter exports_read;
	backend.after_read_transaction = [json, exports_read] () {
		EXPECT_TRUE (json->empty ());
		exports_read.inc ();
	};
	wallet->serialize_json (*json);
	EXPECT_EQ (1, exports_read.value ());
	EXPECT_EQ (expected, *json);

	// The backup's file does not exist yet when its store read ends, and holds the export when the call returns
	auto const backup_path = nano::unique_path () / "backup.json";
	std::filesystem::create_directories (backup_path.parent_path ());
	nano::test::shared_counter backups_read;
	backend.after_read_transaction = [backup_path, backups_read] () {
		EXPECT_FALSE (std::filesystem::exists (backup_path));
		backups_read.inc ();
	};
	wallet->write_backup (backup_path);
	backend.after_read_transaction = nullptr;
	EXPECT_EQ (1, backups_read.value ());
	std::ifstream backup_file{ backup_path };
	std::string const written{ std::istreambuf_iterator<char>{ backup_file }, {} };
	EXPECT_EQ (expected, written);
}

/*
 * A summary counts the node's wallets, the locked ones among them and the accounts across them, watch-only ones included.
 * It counts the local representatives, and apart from them the unlocked ones, as the last completed refresh found them, and not at all before the first refresh
 */
TEST (wallets, summary)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Wallets that are never started, so that only the test refreshes their representatives, loading the node's own empty wallet from the shared store
	auto wallets = make_wallets (node);
	ASSERT_EQ (1, wallets.wallet_count ());
	auto first = wallets.create (nano::random_wallet_id ()).value ();
	auto second = wallets.create (nano::random_wallet_id ()).value ();

	// The first wallet holds the genesis representative and watches an account, the second holds a key without weight
	ASSERT_TRUE (first->insert_adhoc (nano::dev::genesis_key.prv, nano::wallet::next_work::on_demand));
	nano::keypair watched;
	ASSERT_TRUE (first->insert_watch (watched.pub));
	nano::keypair key;
	ASSERT_TRUE (second->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));

	// Before any refresh the wallets and accounts are counted, the representatives are not
	auto const unrefreshed = wallets.summary ();
	ASSERT_EQ (3, unrefreshed.wallets);
	ASSERT_EQ (0, unrefreshed.locked);
	ASSERT_EQ (3, unrefreshed.accounts);
	ASSERT_FALSE (unrefreshed.representatives.has_value ());

	// A refresh finds the one representative, whose key is unlocked
	wallets.refresh_reps ();
	auto const unlocked = wallets.summary ();
	ASSERT_TRUE (unlocked.representatives.has_value ());
	ASSERT_EQ (1, unlocked.representatives->total);
	ASSERT_EQ (1, unlocked.representatives->unlocked);

	// Locking the representative's wallet counts the wallet as locked at once, and the representative as locked from the next refresh
	ASSERT_TRUE (first->rekey ("pass"));
	first->lock ();
	auto const locked = wallets.summary ();
	ASSERT_EQ (3, locked.wallets);
	ASSERT_EQ (1, locked.locked);
	ASSERT_EQ (3, locked.accounts);
	ASSERT_EQ (1, locked.representatives->unlocked);
	wallets.refresh_reps ();
	auto const refreshed = wallets.summary ();
	ASSERT_EQ (1, refreshed.representatives->total);
	ASSERT_EQ (0, refreshed.representatives->unlocked);
}

/*
 * With voting disabled the summary counts no local representatives, even after a refresh found one, since the node keeps no keys to vote with and so has no unlocked count
 */
TEST (wallets, summary_voting_disabled)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.enable_voting = false;
	auto & node = *system.add_node (config);

	// The node's wallet holds the genesis representative, unlocked
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv));

	// A refresh, as a seed change runs one with voting disabled, leaves the representatives uncounted while the wallets and accounts are counted
	node.wallets.refresh_reps ();
	auto const summary = node.wallets.summary ();
	ASSERT_EQ (1, summary.wallets);
	ASSERT_EQ (0, summary.locked);
	ASSERT_EQ (1, summary.accounts);
	ASSERT_FALSE (summary.representatives.has_value ());
}

/*
 * A synchronous send, change or receive that never runs returns the cancellation instead of waiting
 * The wallets are stopped here, so each request completes inside its own call and none of them changes the account
 */
TEST (wallets, cancel_sync_actions_after_stop)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop ();
	auto wallets = make_wallets (node);
	auto wallet = wallets.open (wallets.wallet_ids ().front ());
	auto const & source = nano::dev::genesis_key;
	ASSERT_TRUE (wallet->insert_adhoc (source.prv, nano::wallet::next_work::on_demand));

	// A send to itself leaves a receivable for the receive
	auto amount = node.config.receive_minimum.number ();
	auto send = wallet->send_action ({ .source = source.pub, .destination = source.pub, .amount = amount }, nano::wallet::next_work::on_demand).value ().block;
	ASSERT_NE (nullptr, send);
	wallets.stop ();

	// Each call returns the cancellation
	auto const sent = wallet->send ({ .source = source.pub, .destination = source.pub, .amount = 1 });
	ASSERT_FALSE (sent);
	EXPECT_EQ (nano::error_wallet::action_cancelled, sent.error ());
	auto const changed = wallet->change ({ .account = source.pub, .representative = source.pub });
	ASSERT_FALSE (changed);
	EXPECT_EQ (nano::error_wallet::action_cancelled, changed.error ());
	auto const received = wallet->receive ({ .account = send->destination (), .send_hash = send->hash (), .amount = amount, .representative = source.pub });
	ASSERT_FALSE (received);
	EXPECT_EQ (nano::error_wallet::action_cancelled, received.error ());
	EXPECT_EQ (send->hash (), node.latest (source.pub));
}

/*
 * The queued block actions refuse an account the wallet cannot sign for before their call returns, and queue nothing for it
 * That is any account of a locked wallet, an account the wallet does not hold and one it only watches, while an account it can sign for is queued
 */
TEST (wallets, actions_refused_when_requested)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	auto wallets = make_wallets (node);
	auto wallet = wallets.open (wallets.wallet_ids ().front ());
	auto const & genesis = nano::dev::genesis_key;
	ASSERT_TRUE (wallet->insert_adhoc (genesis.prv, nano::wallet::next_work::on_demand));
	nano::keypair watched;
	ASSERT_TRUE (wallet->insert_watch (watched.pub));
	nano::keypair absent;

	// Requests a send, a receive and a representative change for the account, and returns what their callbacks reported before the calls returned
	using reasons = std::vector<std::optional<nano::error_wallet>>;
	auto const request = [&wallet] (nano::account const & account) {
		nano::test::shared_result<nano::error_wallet> sent;
		nano::test::shared_result<nano::error_wallet> received;
		nano::test::shared_result<nano::error_wallet> changed;
		auto const report = [] (nano::test::shared_result<nano::error_wallet> const & reported) {
			return [reported] (auto const & made) {
				reported.set (made.error ());
			};
		};
		wallet->send_async ({ .source = account, .destination = account, .amount = 1 }, report (sent));
		wallet->receive_async ({ .account = account, .send_hash = nano::dev::genesis->hash (), .amount = 1, .representative = account }, report (received));
		wallet->change_async ({ .account = account, .representative = account }, report (changed));
		reasons reported_before_return;
		for (auto const & reported : { sent, received, changed })
		{
			reported_before_return.push_back (reported.is_set () ? std::make_optional (std::get<0> (reported.get ())) : std::nullopt);
		}
		return reported_before_return;
	};

	// A locked wallet refuses all three
	wallet->lock ();
	EXPECT_EQ (reasons (3, nano::error_wallet::wallet_locked), request (genesis.pub));

	EXPECT_TRUE (wallets.actions.empty ());

	// Unlocked, it refuses an account it does not hold and one it only watches; unlocking queued a receivable search
	ASSERT_TRUE (wallet->enter_password (""));
	auto const queued = wallets.actions.size ();
	EXPECT_EQ (reasons (3, nano::error_wallet::account_not_found), request (absent.pub));
	EXPECT_EQ (reasons (3, nano::error_wallet::account_watch_only), request (watched.pub));
	EXPECT_EQ (queued, wallets.actions.size ());

	// An account it can sign for is queued, so no callback has been called yet
	EXPECT_EQ (reasons (3, std::nullopt), request (genesis.pub));
	EXPECT_EQ (queued + 3, wallets.actions.size ());
	wallets.stop ();
}

/*
 * A store with more wallets than its table limit has room for opens the ones that fit and leaves the rest out, when it is loaded and when it is reloaded
 * A wallet left out is opened by a later reload, once there is room for it
 */
TEST (wallets, load_table_limit)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto const path = nano::unique_path () / "wallets.ldb";

	// A store of its own with three wallets, made while it had room for them
	{
		nano::wallet::lmdb::wallets_backend_lmdb backend{ path };
		nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
		for (auto i = 0; i < 3; ++i)
		{
			ASSERT_TRUE (wallets.create (nano::random_wallet_id ()));
		}
	}

	// Loaded with room for two of them next to the backend's own table, it opens two
	nano::wallet::lmdb::wallets_backend_lmdb backend{ path, nano::lmdb_config{ .max_databases = 3 } };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	ASSERT_EQ (2, wallets.wallet_count ());

	// A reload does not get the third one open either, and keeps the two
	auto const opened = wallets.wallet_ids ();
	wallets.reload ();
	ASSERT_EQ (2, wallets.wallet_count ());
	for (auto const & id : opened)
	{
		ASSERT_NE (nullptr, wallets.open (id));
	}

	// Destroying one of the two leaves its room to the third
	ASSERT_TRUE (wallets.destroy (opened.front ()));
	wallets.reload ();
	ASSERT_EQ (2, wallets.wallet_count ());
	ASSERT_EQ (nullptr, wallets.open (opened.front ()));
	ASSERT_NE (nullptr, wallets.open (opened.back ()));
}

/*
 * A store that has no room for another wallet's table refuses a new wallet and one from an export with the reason, and neither is added
 * Destroying a wallet makes room for another one
 */
TEST (wallets, create_table_limit)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	// A store of its own, with room for one wallet next to the backend's own table
	nano::wallet::lmdb::wallets_backend_lmdb backend{ nano::unique_path () / "wallets.ldb", nano::lmdb_config{ .max_databases = 2 } };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto const id = nano::random_wallet_id ();
	auto const wallet = wallets.create (id).value ();
	std::string json;
	wallet->serialize_json (json);

	// A second wallet does not fit, also when its export can be read
	auto const refused = nano::random_wallet_id ();
	ASSERT_EQ (nano::error_wallet::wallet_lmdb_max_dbs, wallets.create (refused).error ());
	ASSERT_EQ (nano::error_wallet::wallet_lmdb_max_dbs, wallets.create_from_json (refused, json).error ());
	ASSERT_EQ (nullptr, wallets.open (refused));
	ASSERT_EQ (1, wallets.wallet_count ());

	// It does once the first one is gone
	ASSERT_TRUE (wallets.destroy (id));
	ASSERT_TRUE (wallets.create_from_json (refused, json));
	ASSERT_NE (nullptr, wallets.open (refused));
}

/*
 * A failure that is neither the table limit nor an unreadable export is reported as wallet_create_failed, and no wallet is added
 * That goes for an error without a code and for one of another kind, whatever its code's number would mean as a wallet's reason
 */
TEST (wallets, create_failed)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Wallets on a backend that can be made to fail, and an export that can be read
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto const count = wallets.wallet_count ();
	std::string json;
	wallets.open (wallets.wallet_ids ().front ())->serialize_json (json);

	// Each failure refuses both a new wallet and one from the export
	auto const id = nano::random_wallet_id ();
	std::vector<std::function<void ()>> const failures{
		[] () { throw std::runtime_error ("no code"); },
		[] () { throw std::system_error (static_cast<int> (nano::error_wallet::wallet_lmdb_max_dbs), std::generic_category ()); },
	};
	for (auto const & failure : failures)
	{
		backend.before_open = failure;
		ASSERT_EQ (nano::error_wallet::wallet_create_failed, wallets.create (id).error ());
		ASSERT_EQ (nano::error_wallet::wallet_create_failed, wallets.create_from_json (id, json).error ());
		ASSERT_EQ (nullptr, wallets.open (id));
		ASSERT_EQ (count, wallets.wallet_count ());
	}

	// Once the backend works again the id can still be used
	backend.before_open = nullptr;
	ASSERT_TRUE (wallets.create (id));
	ASSERT_EQ (count + 1, wallets.wallet_count ());
}

/*
 * A first start that cannot create its wallet returns the reason and leaves the config without an account
 */
TEST (configured_wallet, create_failed)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	// An empty store that only has room for the backend's own table
	nano::wallet::lmdb::wallets_backend_lmdb backend{ nano::unique_path () / "wallets.ldb", nano::lmdb_config{ .max_databases = 1 } };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };

	// There is no wallet to open, and none can be created
	nano::wallet_config config;
	auto const opened = nano::wallet::open_configured_wallet (wallets, config);
	ASSERT_FALSE (opened);
	ASSERT_EQ (nano::error_wallet::wallet_lmdb_max_dbs, opened.error ());
	ASSERT_EQ (0, wallets.wallet_count ());
	ASSERT_TRUE (config.account.is_zero ());
}

/*
 * A receive minimum that is set replaces the configured one in every check the wallets make: of a send that was just cemented, in a receivable search, and in the receive action itself
 */
TEST (wallets, set_receive_minimum)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// The action worker of these wallets never starts, so a queued receive stays where the test can count it
	auto wallets = make_wallets (node);
	auto wallet = wallets.create (nano::random_wallet_id ()).value ();
	auto const & source = nano::dev::genesis_key;
	ASSERT_TRUE (wallet->insert_adhoc (source.prv, nano::wallet::next_work::on_demand));
	ASSERT_EQ (node.config.receive_minimum, wallets.get_receive_minimum ());

	// A cemented send just below the configured minimum
	auto const amount = node.config.receive_minimum.number () - 1;
	auto send = wallet->send_action ({ .source = source.pub, .destination = source.pub, .amount = amount }, nano::wallet::next_work::on_demand).value ().block;
	ASSERT_NE (nullptr, send);
	nano::test::confirm (node.ledger, send);
	nano::wallet::receive_params const receive{ .account = source.pub, .send_hash = send->hash (), .amount = amount, .representative = source.pub };

	// None of the three checks lets it through
	wallets.receive_cemented_send (send->hash (), source.pub);
	EXPECT_EQ (0, wallets.actions.size ());
	ASSERT_TRUE (wallet->search_receivable ());
	EXPECT_EQ (0, wallets.actions.size ());
	EXPECT_EQ (nano::error_wallet::amount_below_minimum, wallet->receive_action (receive, nano::wallet::next_work::on_demand).error ());

	// With the minimum set to the send's amount all three do
	wallets.set_receive_minimum (amount);
	ASSERT_EQ (nano::amount{ amount }, wallets.get_receive_minimum ());
	wallets.receive_cemented_send (send->hash (), source.pub);
	EXPECT_EQ (1, wallets.actions.size ());
	ASSERT_TRUE (wallet->search_receivable ());
	EXPECT_EQ (2, wallets.actions.size ());
	EXPECT_TRUE (wallet->receive_action (receive, nano::wallet::next_work::on_demand));
}

/*
 * The receive minimum can be set while the wallets check a send against it, as an RPC does from its own thread
 * Both minimums used here let the send through, so every check has to queue its receive, whichever of the two it sees
 */
TEST (wallets, set_receive_minimum_concurrent)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// The action worker of these wallets never starts, so a queued receive stays where the test can count it
	auto wallets = make_wallets (node);
	auto wallet = wallets.create (nano::random_wallet_id ()).value ();
	auto const & source = nano::dev::genesis_key;
	ASSERT_TRUE (wallet->insert_adhoc (source.prv, nano::wallet::next_work::on_demand));

	// The send is as large as the higher minimum, a value mixed from bytes or halves of the two can be larger than that
	nano::uint128_t const higher = nano::uint128_t{ 1 } << 64;
	nano::uint128_t const lower = higher - 1;
	auto send = wallet->send_action ({ .source = source.pub, .destination = source.pub, .amount = higher }, nano::wallet::next_work::on_demand).value ().block;
	ASSERT_NE (nullptr, send);
	nano::test::confirm (node.ledger, send);
	wallets.set_receive_minimum (higher);

	// In every round one thread sets a minimum while the other one checks the send
	std::size_t const rounds = 25;
	std::barrier barrier{ 2 };
	std::thread setter{ [&] () {
		for (std::size_t round = 0; round < rounds; ++round)
		{
			barrier.arrive_and_wait ();
			wallets.set_receive_minimum (round % 2 == 0 ? lower : higher);
		}
	} };
	for (std::size_t round = 0; round < rounds; ++round)
	{
		barrier.arrive_and_wait ();
		wallets.receive_cemented_send (send->hash (), source.pub);
	}
	setter.join ();

	// No check left the send out
	EXPECT_EQ (rounds, wallets.actions.size ());
}

/*
 * A wallet's table is not dropped while a write is using it, which is held up the same way as a read: inside its first access to the store.
 * The destruction of the wallet waits until the write is let go, for a write on two wallets whichever of them is destroyed
 */
TEST (wallets, destroy_waits_for_writes)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Wallets on a backend that runs a hook right before every read of a wallet's entries, which every write below starts with
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	nano::keypair key;
	nano::keypair added;

	// A second wallet stays, as the other side of the moves and the source of the import
	auto other = wallets.create (nano::random_wallet_id ()).value ();
	nano::keypair other_key;
	ASSERT_TRUE (other->insert_adhoc (other_key.prv, nano::wallet::next_work::on_demand));
	std::string json;
	other->serialize_json (json);
	ASSERT_FALSE (json.empty ());

	std::vector<std::function<void (nano::wallet::wallet &)>> const writes{
		[added] (nano::wallet::wallet & wallet) { std::ignore = wallet.insert_adhoc (added.prv, nano::wallet::next_work::on_demand); },
		[] (nano::wallet::wallet & wallet) { std::ignore = wallet.insert_deterministic (nano::wallet::next_work::on_demand); },
		[] (nano::wallet::wallet & wallet) { std::ignore = wallet.insert_deterministic (uint32_t{ 1 }, nano::wallet::next_work::on_demand); },
		[added] (nano::wallet::wallet & wallet) { std::ignore = wallet.insert_watch (added.pub); },
		[added] (nano::wallet::wallet & wallet) { std::ignore = wallet.insert_watch_accounts ({ added.pub }); },
		[key] (nano::wallet::wallet & wallet) { std::ignore = wallet.remove_account (key.pub); },
		[key] (nano::wallet::wallet & wallet) { std::ignore = wallet.set_work (key.pub, /* work */ 1); },
		[key] (nano::wallet::wallet & wallet) { wallet.work_cache_blocking (key.pub, key.pub); },
		[] (nano::wallet::wallet & wallet) { std::ignore = wallet.enter_password (""); },
		[] (nano::wallet::wallet & wallet) { std::ignore = wallet.rekey ("password"); },
		[] (nano::wallet::wallet & wallet) { std::ignore = wallet.change_seed (nano::raw_key{ 1 }); },
		[] (nano::wallet::wallet & wallet) { std::ignore = wallet.deterministic_restore (); },
		[json] (nano::wallet::wallet & wallet) { std::ignore = wallet.import (json, ""); },
		[added] (nano::wallet::wallet & wallet) { std::ignore = wallet.send_action ({ .source = added.pub, .destination = added.pub, .amount = 1 }, nano::wallet::next_work::on_demand, std::string{ "id" }); },
		[other, other_key] (nano::wallet::wallet & wallet) { std::ignore = wallet.move_accounts (*other, { other_key.pub }); },
		[other, key] (nano::wallet::wallet & wallet) { std::ignore = other->move_accounts (wallet, { key.pub }); },
	};

	// Each one holds up the destruction of its wallet
	for (auto const & write : writes)
	{
		expect_destroy_waits (system, wallets, backend, key, write);
	}
}

/*
 * A wallet is gone from the moment its destruction starts, also while that still waits for a read inside the wallet
 * Everyone else is told so at once: a second destruction, operations on the wallet, and the lookups and counts over all wallets
 */
TEST (wallets, destroy_in_progress)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto const id = nano::random_wallet_id ();
	auto wallet = wallets.create (id).value ();
	nano::keypair key;
	ASSERT_TRUE (wallet->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));

	// The wallet's account is found by either name, and counted
	nano::keypair unknown;
	nano::keypair unknown2;
	auto const count = wallets.summary ().wallets;
	ASSERT_TRUE (wallets.exists_any (key.pub, unknown.pub));
	ASSERT_TRUE (wallets.exists_any (unknown.pub, key.pub));
	ASSERT_FALSE (wallets.exists_any (unknown.pub, unknown2.pub));

	// Hold a read of the wallet inside the store, and start to destroy the wallet
	nano::test::shared_gate gate;
	backend.before_read = hold_first (gate);
	std::thread reader ([wallet] () {
		wallet->accounts ();
	});
	EXPECT_TIMELY (5s, gate.waiting () == 1);
	auto destroyed = std::async (std::launch::async, [&wallets, id] () {
		return wallets.destroy (id);
	});
	EXPECT_TIMELY (5s, !wallet->store.is_open ());
	std::this_thread::sleep_for (50ms);

	auto others = std::async (std::launch::async, [&] () {
		// Nothing is left to destroy, to use or to find
		EXPECT_EQ (nano::error_wallet::wallet_not_found, wallets.destroy (id).error ());
		EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->fetch_prv (key.pub).error ());
		EXPECT_EQ (nano::error_wallet::wallet_not_found, wallet->insert_watch (unknown.pub).error ());
		EXPECT_EQ (nullptr, wallets.open (id));
		EXPECT_FALSE (wallets.all_wallets ().contains (id));
		EXPECT_EQ (count - 1, wallets.wallet_ids ().size ());
		EXPECT_EQ (count - 1, wallets.wallet_count ());
		EXPECT_FALSE (wallets.exists_any (key.pub, unknown.pub));
		EXPECT_FALSE (wallets.exists (key.pub));
		EXPECT_EQ (count - 1, wallets.summary ().wallets);
		wallets.refresh_reps ();
	});
	EXPECT_EQ (std::future_status::ready, others.wait_for (10s));

	// Let go of the read, the destruction goes through
	gate.open ();
	reader.join ();
	EXPECT_TRUE (destroyed.get ());
	others.get ();
	EXPECT_EQ (nullptr, wallets.open (id));
}

/*
 * The id of a wallet is taken until the destruction of the wallet is over, also while that waits for a read inside the wallet
 * Until then neither a new wallet nor one from an export is created under it, as they would open the old wallet's table
 */
TEST (wallets, create_during_destroy)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// A wallet with a key and its export, on a backend that runs a hook right before every read of a wallet's entries
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto const id = nano::random_wallet_id ();
	auto wallet = wallets.create (id).value ();
	nano::keypair key;
	ASSERT_TRUE (wallet->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));
	std::string json;
	wallet->serialize_json (json);

	// Hold a read of the wallet inside the store, and start to destroy the wallet
	nano::test::shared_gate gate;
	backend.before_read = hold_first (gate);
	std::thread reader ([wallet] () {
		wallet->accounts ();
	});
	EXPECT_TIMELY (5s, gate.waiting () == 1);
	auto destroyed = std::async (std::launch::async, [&wallets, id] () {
		return wallets.destroy (id);
	});
	EXPECT_TIMELY (5s, !wallet->store.is_open ());

	// The id is not free yet
	EXPECT_EQ (nano::error_wallet::wallet_already_exists, wallets.create (id).error ());
	EXPECT_EQ (nano::error_wallet::wallet_already_exists, wallets.create_from_json (id, json).error ());

	// Let go of the read, the destruction goes through
	gate.open ();
	reader.join ();
	EXPECT_TRUE (destroyed.get ());

	// A wallet created under the id now has nothing of the old one
	auto recreated = wallets.create (id).value ();
	EXPECT_EQ (recreated, wallets.open (id));
	EXPECT_FALSE (recreated->exists (key.pub));
}

/*
 * An id is also taken by a wallet that is in the store without being listed, such as one that another process created since the last reload
 * Neither a new wallet nor one from an export is created under it, and the wallet that is there keeps its account
 */
TEST (wallets, create_stored_id)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// One set of wallets creates a wallet that the other one has not loaded
	auto wallets1 = make_wallets (node);
	auto wallets2 = make_wallets (node);
	auto const id = nano::random_wallet_id ();
	auto wallet = wallets1.create (id).value ();
	nano::keypair key;
	ASSERT_TRUE (wallet->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));
	std::string json;
	wallet->serialize_json (json);
	ASSERT_EQ (nullptr, wallets2.open (id));

	// The other one refuses the id
	EXPECT_EQ (nano::error_wallet::wallet_already_exists, wallets2.create (id).error ());
	EXPECT_EQ (nano::error_wallet::wallet_already_exists, wallets2.create_from_json (id, json).error ());

	// A reload finds the wallet there with its account
	wallets2.reload ();
	ASSERT_NE (nullptr, wallets2.open (id));
	ASSERT_TRUE (wallets2.open (id)->exists (key.pub));
}

/*
 * A read that takes long holds up nothing but the destruction of its own wallet
 * While one is held inside the store, wallets are looked up, created, destroyed and reloaded, and both another wallet and the one being read are read and written
 */
TEST (wallets, operations_during_read)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto const id = nano::random_wallet_id ();
	auto const other_id = nano::random_wallet_id ();
	auto wallet = wallets.create (id).value ();
	auto other = wallets.create (other_id).value ();
	auto const count = wallets.wallet_count ();

	// Hold a read of the first wallet at its first access to the store, the operations below are let through
	nano::test::shared_gate gate;
	backend.before_read = hold_first (gate);
	std::thread reader ([wallet] () {
		wallet->accounts ();
	});
	EXPECT_TIMELY (5s, gate.waiting () == 1);

	auto operations = std::async (std::launch::async, [&] () {
		// The wallets are looked up
		EXPECT_EQ (count, wallets.wallet_count ());
		EXPECT_EQ (wallet, wallets.open (id));

		// Another wallet is written and read
		nano::keypair key;
		EXPECT_TRUE (other->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));
		EXPECT_TRUE (other->exists (key.pub));

		// So is the wallet the read is still in
		nano::keypair watched;
		EXPECT_TRUE (wallet->insert_watch (watched.pub));
		EXPECT_TRUE (wallet->exists (watched.pub));

		// Every wallet is searched for an account and for representatives
		EXPECT_TRUE (wallets.exists (watched.pub));
		wallets.refresh_reps ();

		// Wallets come and go
		auto const created_id = nano::random_wallet_id ();
		EXPECT_TRUE (wallets.create (created_id));
		EXPECT_TRUE (wallets.destroy (created_id));
		EXPECT_TRUE (wallets.destroy (other_id));
		wallets.reload ();
		EXPECT_EQ (count - 1, wallets.wallet_count ());
	});
	EXPECT_EQ (std::future_status::ready, operations.wait_for (10s));

	// Let go of the read
	gate.open ();
	operations.get ();
	reader.join ();
}

/*
 * A wallet has a single instance, also when a reload of the store runs into its creation or destruction
 * A whole reload runs right before the write transaction of either is begun and right after it is committed. It finds the table of a new wallet only together with the wallet, and never the table of a wallet that is not listed anymore, or it would open a second instance
 */
TEST (wallets, create_destroy_during_reload)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Wallets on a backend that runs hooks around every write transaction
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto const id = nano::random_wallet_id ();

	// Holds up whoever runs it until another thread has reloaded the wallets, which does not make a wallet of its own under the id. The reload writes too, which is let through
	std::atomic<bool> reloading{ false };
	auto reloads = 0;
	auto const reload = [&] () {
		if (reloading.exchange (true))
		{
			return;
		}
		std::async (std::launch::async, [&] () { wallets.reload (); }).get ();
		++reloads;
		EXPECT_EQ (nullptr, wallets.open (id));
		reloading = false;
	};
	backend.before_begin_write = reload;
	backend.after_commit = reload;

	// The wallet that is created is the one found under the id
	auto wallet = wallets.create (id).value ();
	ASSERT_EQ (2, reloads);
	ASSERT_EQ (wallet, wallets.open (id));

	// None is found once it is destroyed
	ASSERT_TRUE (wallets.destroy (id));
	ASSERT_EQ (4, reloads);
	ASSERT_EQ (nullptr, wallets.open (id));
}

/*
 * A wallet can be gone from the store by the time its destruction gets to write, when another wallets instance has destroyed it and a reload has found out
 * It is reported as not found, there is no table left to drop
 */
TEST (wallets, destroy_removed_meanwhile)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Two instances on the same store hold the wallet, the first on a backend that runs a hook right before every write transaction
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets1{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto wallets2 = make_wallets (node);
	auto const id = nano::random_wallet_id ();
	ASSERT_TRUE (wallets1.create (id));
	wallets2.reload ();

	// Right before the first instance writes, the second one destroys the wallet and a reload of the first finds it removed
	std::atomic<bool> first{ true };
	backend.before_begin_write = [&] () {
		if (first.exchange (false))
		{
			std::async (std::launch::async, [&] () {
				EXPECT_TRUE (wallets2.destroy (id));
				wallets1.reload ();
			})
			.get ();
		}
	};
	EXPECT_EQ (nano::error_wallet::wallet_not_found, wallets1.destroy (id).error ());
	EXPECT_FALSE (first);
	EXPECT_EQ (nullptr, wallets1.open (id));
}

/*
 * Destroying a wallet that another process has removed from the store reports it as not found, also before a reload has noticed
 */
TEST (wallets, destroy_removed)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Two sets of wallets have the same wallet loaded, and one of them destroys it
	auto wallets1 = make_wallets (node);
	auto const id = nano::random_wallet_id ();
	ASSERT_TRUE (wallets1.create (id));
	auto wallets2 = make_wallets (node);
	ASSERT_NE (nullptr, wallets2.open (id));
	ASSERT_TRUE (wallets1.destroy (id));

	// The other one finds nothing left to destroy, and does not list the wallet any more
	ASSERT_EQ (nano::error_wallet::wallet_not_found, wallets2.destroy (id).error ());
	ASSERT_EQ (nullptr, wallets2.open (id));
}

/*
 * The keys the node votes with are those of the refresh that began last, also when an earlier one takes longer
 * A refresh that has read the key of an unlocked wallet and is held before it is done does not bring that key back after the wallet was locked
 */
TEST (wallets, rep_keys_refresh_order)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Wallets on a backend that runs a hook when a read transaction is over, one of them holds the genesis representative
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto wallet = wallets.create (nano::random_wallet_id ()).value ();
	ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv, nano::wallet::next_work::on_demand));
	auto other = wallets.create (nano::random_wallet_id ()).value ();
	auto const keys = [&wallets] () {
		auto count = 0;
		wallets.foreach_representative ([&count] (nano::public_key const &, nano::raw_key const &) { ++count; });
		return count;
	};
	ASSERT_EQ (1, keys ());

	// Locking the other wallet refreshes the keys: hold that refresh at the end of its read, which covers every wallet
	nano::test::shared_gate gate;
	backend.after_read_transaction = hold_first (gate);
	std::thread refreshing ([other] () { other->lock (); });
	EXPECT_TIMELY (5s, gate.waiting () == 1);

	// Lock the wallet with the representative, then let go of the refresh
	auto locked = std::async (std::launch::async, [wallet] () { wallet->lock (); });
	EXPECT_EQ (std::future_status::timeout, locked.wait_for (100ms));
	gate.open ();
	refreshing.join ();
	locked.get ();
	backend.after_read_transaction = nullptr;

	// The key of the locked wallet is gone
	EXPECT_EQ (0, keys ());
}

/*
 * A representative that is added while the local representatives are being refreshed is one of them afterwards
 * The refresh is held once it has begun to read the wallet, so that it does not see the account that is inserted meanwhile
 */
TEST (wallets, insert_representative_during_refresh)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// The node's one wallet, on a backend that runs a hook right before every read of a wallet's entries
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	ASSERT_EQ (1, wallets.wallet_count ());
	auto wallet = wallets.open (wallets.wallet_ids ().front ());
	auto const & genesis = nano::dev::genesis_key;

	// Hold the refresh at its first access to the store
	nano::test::shared_gate gate;
	backend.before_read = hold_first (gate);
	std::thread refreshing ([&wallets] () { wallets.refresh_reps (); });
	EXPECT_TIMELY (5s, gate.waiting () == 1);

	// The account gets into the wallet while the refresh is held
	std::thread inserting ([&] () { EXPECT_TRUE (wallet->insert_adhoc (genesis.prv, nano::wallet::next_work::on_demand)); });
	EXPECT_TIMELY (5s, wallet->exists (genesis.pub));
	gate.open ();
	refreshing.join ();
	inserting.join ();

	// It is a local representative, and the node votes with its key
	EXPECT_TRUE (wallets.reps ().exists (genesis.pub));
	auto count = 0;
	wallets.foreach_representative ([&count] (nano::public_key const &, nano::raw_key const &) { ++count; });
	EXPECT_EQ (1, count);
}

/*
 * A lookup or a scan over all wallets finds an account that is moved from one wallet to another while it runs, and finds it once
 * It sees the wallets as they were when it began, so the account is where it was before the move, whichever of the two wallets comes first
 */
TEST (wallets, lookup_during_move)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// The node's one wallet and a second one, on a backend that runs a hook when a read transaction has been begun. The account is a representative
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	ASSERT_EQ (1, wallets.wallet_count ());
	auto source = wallets.open (wallets.wallet_ids ().front ());
	auto target = wallets.create (nano::random_wallet_id ()).value ();
	auto const & key = nano::dev::genesis_key;
	nano::keypair unknown;
	ASSERT_TRUE (source->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));
	ASSERT_EQ (1, wallets.summary ().accounts);

	std::vector<std::function<bool ()>> const passes{
		[&] () { return wallets.exists (key.pub); },
		[&] () { return wallets.exists_any (key.pub, unknown.pub); },
		[&] () { return wallets.exists_any (unknown.pub, key.pub); },
		[&] () { return wallets.summary ().accounts == 1; },
		[&] () {
			wallets.refresh_reps ();
			return wallets.reps ().exists (key.pub) && wallets.have_voting_reps ();
		},
	};
	for (auto const & pass : passes)
	{
		// The account moves there and back, one of the two moves goes against the order the wallets are gone through in
		for (auto i = 0; i < 2; ++i)
		{
			// Hold the pass once it has begun to read
			nano::test::shared_gate gate;
			backend.after_begin_read = hold_first (gate);
			auto found = std::async (std::launch::async, pass);
			EXPECT_TIMELY (5s, gate.waiting () == 1);

			// Move the account meanwhile, then let the pass go on
			EXPECT_TRUE (target->move_accounts (*source, { key.pub }));
			gate.open ();
			EXPECT_TRUE (found.get ());
			backend.after_begin_read = nullptr;
			std::swap (source, target);
		}
	}
}

/*
 * A lookup or a scan over all wallets reads them in a single transaction, however many there are
 */
TEST (wallets, lookup_in_one_transaction)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Several wallets, on a backend that runs a hook when a read transaction is over
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	while (wallets.wallet_count () < 3)
	{
		ASSERT_TRUE (wallets.create (nano::random_wallet_id ()));
	}
	nano::test::shared_counter transactions;
	backend.after_read_transaction = [transactions] () { transactions.inc (); };

	// No wallet holds the accounts, so each lookup goes through all of them
	nano::keypair unknown1;
	nano::keypair unknown2;
	ASSERT_FALSE (wallets.exists (unknown1.pub));
	ASSERT_EQ (1, transactions.value ());
	ASSERT_FALSE (wallets.exists_any (unknown1.pub, unknown2.pub));
	ASSERT_EQ (2, transactions.value ());
	wallets.receive_cemented_send (nano::block_hash{ 1 }, unknown1.pub);
	ASSERT_EQ (3, transactions.value ());
	ASSERT_EQ (3, wallets.summary ().wallets);
	ASSERT_EQ (4, transactions.value ());

	// The refresh of the representatives scans twice: for the accounts with weight, and for the keys to vote with
	wallets.refresh_reps ();
	ASSERT_EQ (6, transactions.value ());
}

/*
 * A change of the password or the seed is prepared from a read of the wallet and made in the write that follows
 * A wallet that is locked or destroyed in between is left as it was, and the call reports the reason
 */
TEST (wallets, changes_refused_after_preparation)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Wallets on a backend that runs a hook when a read transaction is over
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };

	std::vector<std::function<nano::error_wallet (nano::wallet::wallet &)>> const changes{
		[] (nano::wallet::wallet & wallet) { return wallet.rekey ("password").error (); },
		[] (nano::wallet::wallet & wallet) { return wallet.change_seed (nano::raw_key{ 1 }).error (); },
	};
	for (auto const & change : changes)
	{
		auto id = nano::random_wallet_id ();
		auto wallet = wallets.create (id).value ();
		auto const seed = wallet->get_seed ();
		ASSERT_TRUE (seed);

		// Locked while the change is held at the end of its first read, the wallet refuses the write
		{
			nano::test::shared_gate gate;
			backend.after_read_transaction = hold_first (gate);
			auto changed = std::async (std::launch::async, [&change, wallet] () {
				return change (*wallet);
			});
			EXPECT_TIMELY (5s, gate.waiting () == 1);
			wallet->lock ();
			gate.open ();
			EXPECT_EQ (nano::error_wallet::wallet_locked, changed.get ());
			backend.after_read_transaction = nullptr;
		}

		// It still has the empty password and its seed
		EXPECT_TRUE (wallet->enter_password (""));
		EXPECT_EQ (seed.value (), wallet->get_seed ().value ());

		// Destroyed at the same point, it is reported as gone
		{
			nano::test::shared_gate gate;
			backend.after_read_transaction = hold_first (gate);
			auto changed = std::async (std::launch::async, [&change, wallet] () {
				return change (*wallet);
			});
			EXPECT_TIMELY (5s, gate.waiting () == 1);
			auto destroyed = std::async (std::launch::async, [&wallets, id] () {
				return wallets.destroy (id);
			});
			EXPECT_TIMELY (5s, !wallet->store.is_open ());
			gate.open ();
			EXPECT_EQ (nano::error_wallet::wallet_not_found, changed.get ());
			EXPECT_TRUE (destroyed.get ());
			backend.after_read_transaction = nullptr;
		}
	}
}

/*
 * Locking a wallet is not undone by a password attempt that began before: the lock waits for the attempt, which is held here before it has derived its key
 */
TEST (wallets, lock_during_password_attempt)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// A wallet on a backend that runs a hook right before every read of a wallet's entries
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto wallet = wallets.create (nano::random_wallet_id ()).value ();

	// Hold an attempt with the right password at its first access to the store
	nano::test::shared_gate gate;
	backend.before_read = hold_first (gate);
	auto entered = std::async (std::launch::async, [wallet] () { return wallet->enter_password (""); });
	EXPECT_TIMELY (5s, gate.waiting () == 1);

	// A lock that is asked for meanwhile takes effect after the attempt
	auto locked = std::async (std::launch::async, [wallet] () { wallet->lock (); });
	EXPECT_EQ (std::future_status::timeout, locked.wait_for (100ms));
	gate.open ();
	EXPECT_TRUE (entered.get ());
	locked.get ();
	EXPECT_TRUE (wallet->is_locked ());
}

/*
 * The last outcome reported to lock_observer is that of the last password attempt, or a wallet that is unlocked could be shown as locked
 * A wrong password is held right before its outcome is reported, and the right one that is entered meanwhile waits for it
 */
TEST (wallets, password_outcomes_in_order)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// A wallet on a backend that runs a hook when a read transaction is over
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto wallet = wallets.create (nano::random_wallet_id ()).value ();
	nano::test::shared_locked<std::vector<bool>> outcomes;
	wallet->lock_observer = [outcomes] (bool locked, bool) { outcomes->push_back (locked); };

	// The first transaction of an attempt reads the salt, the second one tries the password: hold the wrong password at the end of that
	nano::test::shared_gate gate;
	backend.after_read_transaction = [gate, ended = std::make_shared<std::atomic<int>> (0)] () {
		if (++*ended == 2)
		{
			EXPECT_TRUE (gate.wait ());
		}
	};
	auto wrong = std::async (std::launch::async, [wallet] () { return wallet->enter_password ("wrong"); });
	EXPECT_TIMELY (5s, gate.waiting () == 1);
	EXPECT_TRUE (wallet->is_locked ());

	// The right password is entered meanwhile
	auto right = std::async (std::launch::async, [wallet] () { return wallet->enter_password (""); });
	EXPECT_EQ (std::future_status::timeout, right.wait_for (100ms));
	gate.open ();
	EXPECT_EQ (nano::error_wallet::invalid_password, wrong.get ().error ());
	EXPECT_TRUE (right.get ());
	EXPECT_FALSE (wallet->is_locked ());
	EXPECT_EQ ((std::vector<bool>{ true, false }), *outcomes.lock ());
}

/*
 * Once the wallets stop, no queued action begins any more, even while a search for receivables has yet to finish its batch
 */
TEST (wallets, stop_during_search)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto wallet = wallets.open (wallets.wallet_ids ().front ());
	auto const & source = nano::dev::genesis_key;
	ASSERT_TRUE (wallet->insert_adhoc (source.prv, nano::wallet::next_work::on_demand));

	// The first search is held in its batch, and every action right before it runs
	nano::test::shared_gate search;
	backend.after_begin_read = [search] () {
		if (nano::thread_role::get () == nano::thread_role::name::wallet_receivable)
		{
			EXPECT_TRUE (search.wait ());
		}
	};
	nano::test::shared_gate action;
	wallets.observer = [action] (bool active) {
		if (active)
		{
			EXPECT_TRUE (action.wait ());
		}
	};
	wallets.start ();
	ASSERT_TIMELY_EQ (5s, 1, search.waiting ());

	// One send runs and another one waits behind it
	using sent_result = nano::test::shared_result<nano::wallet::wallet_result<nano::wallet::wallet::send_result>>;
	auto const request_send = [&wallet, &source] (sent_result const & sent) {
		wallet->send_async (
		{ .source = source.pub, .destination = source.pub, .amount = 1 }, [sent] (auto const & result) { sent.set (result); },
		nano::wallet::next_work::on_demand);
	};
	sent_result running;
	sent_result waiting;
	request_send (running);
	ASSERT_TIMELY_EQ (5s, 1, action.waiting ());
	request_send (waiting);

	// The wallets stop, from when on a send is refused at once
	auto stopped = std::async (std::launch::async, [&wallets] () { wallets.stop (); });
	auto const refused = [&request_send] () {
		sent_result sent;
		request_send (sent);
		return sent.is_set ();
	};
	ASSERT_TIMELY (5s, refused ());

	// The running send is made and the waiting one is cancelled, all while the search is held
	action.open ();
	ASSERT_TIMELY (5s, running.is_set () && waiting.is_set ());
	auto const [made] = running.get ();
	EXPECT_TRUE (made);
	auto const [cancelled] = waiting.get ();
	EXPECT_EQ (nano::error_wallet::action_cancelled, cancelled.error ());
	EXPECT_EQ (1, search.waiting ());

	search.open ();
	EXPECT_EQ (std::future_status::ready, stopped.wait_for (5s));
}

/*
 * A wallet that another process adds to the store is opened within the reload interval, without anyone asking for it
 * That does not depend on the receivable scan, which this node does not run
 */
TEST (wallets, reload_periodically)
{
	nano::test::system system;
	nano::node_flags flags;
	flags.disable_search_pending = true;
	auto & node = *system.add_node (system.default_config (), flags);

	// A second instance on the same store stands in for the other process
	auto wallets = make_wallets (node);
	auto const id = nano::random_wallet_id ();
	ASSERT_TRUE (wallets.create (id));

	// The node opens the wallet by itself
	ASSERT_TIMELY (5s, node.wallets.open (id) != nullptr);
}

/*
 * A node started with the flag for it does not reload its wallets, while one without it that started later has already done so twice
 */
TEST (wallets, reload_disabled)
{
	nano::test::system system;
	nano::node_flags flags;
	flags.disable_wallet_reload = true;
	auto & node = *system.add_node (flags);
	auto & reloading = *system.add_node ();

	ASSERT_TIMELY (10s, reloading.stats.count (nano::stat::type::wallet, nano::stat::detail::loop_reload) >= 2);
	ASSERT_EQ (0, node.stats.count (nano::stat::type::wallet, nano::stat::detail::loop_reload));
}

/*
 * A wallet knows the id it is listed under, whichever way it came to be: created, made from an export, loaded with the store or found by a reload
 */
TEST (wallets, wallet_knows_id)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Two wallets made through the first instance, one of them from the export of the other
	auto wallets1 = make_wallets (node);
	auto const created = wallets1.create (nano::random_wallet_id ()).value ();
	std::string json;
	created->serialize_json (json);
	ASSERT_TRUE (wallets1.create_from_json (nano::random_wallet_id (), json));

	// The second instance loads these two, and the first one finds another that is made through the second
	auto wallets2 = make_wallets (node);
	ASSERT_TRUE (wallets2.create (nano::random_wallet_id ()));
	wallets1.reload ();

	// Both list the same four wallets, the default one included
	for (auto const * wallets : { &wallets1, &wallets2 })
	{
		auto const listed = wallets->all_wallets ();
		ASSERT_EQ (4, listed.size ());
		for (auto const & [id, wallet] : listed)
		{
			ASSERT_EQ (id, wallet->id);
		}
	}
}
