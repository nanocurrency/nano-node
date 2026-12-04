#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/config.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/walletconfig.hpp>
#include <nano/node/active_elections.hpp>
#include <nano/node/backlog_scan.hpp>
#include <nano/node/election.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/wallet.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/store/lmdb/lmdb_env.hpp>
#include <nano/store/versioning.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <future>
#include <thread>

using namespace std::chrono_literals;

namespace
{
nano::wallet::wallets make_wallets (nano::node & node)
{
	return nano::wallet::wallets (node, node.wallets_backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger);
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
	auto wallet (wallets.create (id));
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
		auto wallet (wallets.create (id));
		ASSERT_NE (nullptr, wallet);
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
		auto wallet (wallets.create (one));
		ASSERT_NE (nullptr, wallet);
		ASSERT_EQ (2, wallets.wallet_count ());
		wallets.destroy (one);
		ASSERT_EQ (1, wallets.wallet_count ());
	}
	{
		auto wallets = make_wallets (node);
		ASSERT_EQ (1, wallets.wallet_count ());
	}
}

TEST (wallets, create_from_json)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment
	nano::wallet_id id (1);
	std::string json;
	nano::public_key account;
	{
		auto wallets = make_wallets (node);
		auto wallet = wallets.create (id);
		ASSERT_NE (nullptr, wallet);
		auto account_result = wallet->deterministic_insert ();
		ASSERT_TRUE (account_result);
		account = account_result.value ();
		wallet->serialize_json (json);
		ASSERT_FALSE (json.empty ());
		wallets.destroy (id);
		ASSERT_EQ (nullptr, wallets.open (id));
	}
	{
		auto wallets = make_wallets (node);
		// Invalid JSON should return nullptr
		auto bad_wallet = wallets.create_from_json (id, "not valid json");
		ASSERT_EQ (nullptr, bad_wallet);
		ASSERT_EQ (nullptr, wallets.open (id));
		// Create wallet from exported JSON
		auto wallet = wallets.create_from_json (id, json);
		ASSERT_NE (nullptr, wallet);
		ASSERT_NE (nullptr, wallets.open (id));
		// Verify the account was restored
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
	ASSERT_NE (nullptr, wallets1.create (id));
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
			node.wallets.search_receivable (wallet_id);
		}
		std::shared_ptr<nano::election> election;
		ASSERT_TIMELY (5s, election = node.active.election (send->qualified_root ()));

		// Erase the key so the confirmation does not trigger an automatic receive
		wallet->remove_account (nano::dev::genesis_key.pub);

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
			node.wallets.search_receivable (wallet_id);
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
	system.wallet (0)->send_sync (nano::dev::genesis_key.pub, rep2.pub, amount);
	ASSERT_TIMELY (5s, node.balance (rep2.pub) == amount);
	system.wallet (0)->change_sync (rep2.pub, rep2.pub);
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
	system.wallet (0)->send_sync (nano::dev::genesis_key.pub, below_minimum.pub, amount);
	ASSERT_TIMELY (5s, node.balance (below_minimum.pub) == amount);
	system.wallet (0)->change_sync (below_minimum.pub, below_minimum.pub);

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
	system.wallet (0)->rekey ("pass");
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
	system.wallet (0)->rekey ("pass");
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
	ASSERT_FALSE (system.wallet (0)->enter_password ("pass"));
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
	ASSERT_FALSE (system.wallet (0)->rekey ("newpass"));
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
 * deterministic_insert with explicit index should update the rep keys cache
 */
TEST (wallets, rep_keys_cache_deterministic_insert_index)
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
	auto result = system.wallet (0)->deterministic_insert (uint32_t{ 0 });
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
	auto wallet2 = node.wallets.create (nano::random_wallet_id ());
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
	wallet2->rekey ("pass");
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
	system.wallet (0)->remove_account (nano::dev::genesis_key.pub);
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
	ASSERT_FALSE (system.wallet (0)->insert_watch (nano::dev::genesis_key.pub));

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
	ASSERT_TRUE (system.wallet (0)->enter_password ("wrong"));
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
	if (opened)
	{
		nano::write_wallet_config (config, data_path);
	}
	return opened;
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
		node.wallets.destroy (id);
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
	auto inserted = wallet->deterministic_insert ();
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
	wallet->rekey ("password");
	wallet->lock ();
	ASSERT_TRUE (wallet->is_locked ());
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);

	nano::wallet_config config;
	auto opened = open_wallet_from_config_file (node, path, config);
	ASSERT_FALSE (opened);
	ASSERT_EQ (opened.error (), nano::error_common::wallet_locked);
	ASSERT_FALSE (std::filesystem::exists (nano::get_qtwallet_toml_config_path (path)));
}

/*
 * Callers queued on wallets::mutex must not sit on a wallet read transaction while they wait: every open
 * transaction occupies a reader slot of the wallet environment, and a full table aborts the node. Fills the
 * table until fewer slots are free than half the threads it then queues up behind the mutex, in the account
 * lookup and in the rep keys refresh
 */
TEST (wallets, queued_callers_hold_no_reader_slot)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto wallet = system.wallet (0);
	nano::keypair key;

	// Fewer free slots than the threads of either call path, a slot per waiter overflows the table while one at a time fits
	auto const threads_count = 200;
	auto const filler_count = static_cast<int> (nano::store::lmdb::env::max_readers) - threads_count / 4;
	std::vector<nano::store::read_transaction> filler;
	for (auto i = 0; i < filler_count; ++i)
	{
		filler.push_back (node.wallets_backend.tx_begin_read ());
	}
	std::vector<std::thread> threads;
	std::atomic<int> started{ 0 };
	{
		// Hold the mutex so every caller queues behind it, alternating the account lookup with the refresh that lock () runs
		nano::lock_guard<nano::mutex> guard{ node.wallets.mutex };
		for (auto i = 0; i < threads_count; ++i)
		{
			threads.emplace_back ([&, i] () {
				++started;
				if (i % 2 == 0)
				{
					node.wallets.exists (key.pub);
				}
				else
				{
					wallet->lock ();
				}
			});
		}

		// Wait until every thread is inside its call, then give the last ones a moment to reach the mutex
		auto const deadline = std::chrono::steady_clock::now () + 10s;
		while (started < threads_count && std::chrono::steady_clock::now () < deadline)
		{
			std::this_thread::sleep_for (1ms);
		}
		std::this_thread::sleep_for (250ms);
	}

	// A reader slot per waiter would have aborted the process by now, the calls complete once the mutex is free
	for (auto & thread : threads)
	{
		thread.join ();
	}
	ASSERT_EQ (threads_count, started.load ());
	ASSERT_FALSE (node.wallets.exists (key.pub));
	ASSERT_TRUE (wallet->is_locked ());
}

/*
 * A reload waits for the wallet write transaction before taking wallets::mutex, so wallet lookups keep
 * answering while a writer is busy instead of queueing behind it
 */
TEST (wallets, reload_waits_for_writer_outside_mutex)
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

	// A lookup needs only the mutex and must answer while the writer is held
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
	ASSERT_EQ (keys[1].pub, changed.value ());
	ASSERT_EQ (1, wallet->reps ().count (keys[0].pub));
	ASSERT_EQ (1, wallet->reps ().count (keys[1].pub));
	ASSERT_TRUE (wallets.reps ().exists (keys[0].pub));
	ASSERT_TRUE (wallets.reps ().exists (keys[1].pub));

	// Account 2 comes into use afterwards, restoring finds it in the ledger, inserts it and registers it the same way
	fund (keys[2]);
	wallet->deterministic_restore ();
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
 * Stopping the wallets completes every queued send, change and receive with an empty result instead of dropping it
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
	ASSERT_TRUE (wallet->insert_adhoc (source.prv, false));

	// A send to itself leaves a receivable for the queued receive
	auto amount = node.config.receive_minimum.number ();
	auto send = wallet->send_action (source.pub, source.pub, amount, 0, false);
	ASSERT_NE (nullptr, send);
	nano::test::shared_counter cancelled;
	auto callback = [cancelled] (std::shared_ptr<nano::block> const & block) {
		EXPECT_EQ (nullptr, block);
		cancelled.inc ();
	};

	// Keep the action worker unstarted so all three requests are still queued when stop runs
	wallet->send_async (source.pub, source.pub, 1, callback);
	wallet->change_async (source.pub, source.pub, callback);
	wallet->receive_async (send->hash (), source.pub, amount, source.pub, callback);
	wallets.stop ();
	EXPECT_EQ (3, cancelled.value ());

	// A send queued after the stop completes at once with a cancellation
	wallet->send_async_with_result (source.pub, source.pub, 1, [cancelled] (auto const & result) {
		EXPECT_TRUE (result.hash.is_zero ());
		EXPECT_EQ (std::errc::operation_canceled, result.error);
		cancelled.inc ();
	});
	wallets.stop ();
	EXPECT_EQ (4, cancelled.value ());
	EXPECT_EQ (send->hash (), node.latest (source.pub));
}

/*
 * A request queued for a wallet that is deleted before it runs completes with an empty result once the worker reaches it
 */
TEST (wallets, cancel_actions_for_deleted_wallet)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop ();
	auto wallets = make_wallets (node);
	auto id = nano::random_wallet_id ();
	auto wallet = wallets.create (id);
	auto const & source = nano::dev::genesis_key;
	ASSERT_TRUE (wallet->insert_adhoc (source.prv, false));

	// The send is queued while the worker is stopped, then the wallet is deleted
	nano::test::shared_counter cancelled;
	wallet->send_async (source.pub, source.pub, 1, [cancelled] (auto const & block) {
		EXPECT_EQ (nullptr, block);
		cancelled.inc ();
	});
	ASSERT_TRUE (wallets.destroy (id));

	// Starting the worker completes the request once, without a block
	wallets.start ();
	EXPECT_TIMELY (5s, cancelled.value () == 1);
	wallets.stop ();
	EXPECT_EQ (1, cancelled.value ());
	EXPECT_EQ (nano::dev::genesis->hash (), node.latest (source.pub));
}

/*
 * A request for a wallet that is already deleted completes before the call returns, without a block
 * The action worker never starts here, so only the queueing call itself can complete the requests
 */
TEST (wallets, cancel_actions_queued_after_delete)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop ();
	auto wallets = make_wallets (node);
	auto id = nano::random_wallet_id ();
	auto wallet = wallets.create (id);
	auto const & source = nano::dev::genesis_key;
	ASSERT_TRUE (wallet->insert_adhoc (source.prv, false));

	// The wallet is deleted while the test still holds it
	ASSERT_TRUE (wallets.destroy (id));

	// Each request has completed by the time its call returns
	nano::test::shared_counter cancelled;
	auto callback = [cancelled] (std::shared_ptr<nano::block> const & block) {
		EXPECT_EQ (nullptr, block);
		cancelled.inc ();
	};
	wallet->send_async (source.pub, source.pub, 1, callback);
	wallet->change_async (source.pub, source.pub, callback);
	wallet->receive_async (nano::dev::genesis->hash (), source.pub, 1, source.pub, callback);
	EXPECT_EQ (3, cancelled.value ());

	// A send reports the cancellation
	wallet->send_async_with_result (source.pub, source.pub, 1, [cancelled] (auto const & result) {
		EXPECT_TRUE (result.hash.is_zero ());
		EXPECT_EQ (std::errc::operation_canceled, result.error);
		cancelled.inc ();
	});
	EXPECT_EQ (4, cancelled.value ());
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
	auto secondary = wallets.create (nano::random_wallet_id ());
	ASSERT_NE (nullptr, secondary);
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
	ASSERT_FALSE (primary->insert_watch (rep.pub));
	wallets.refresh_reps ();
	EXPECT_EQ (0, signer_count ());
	ASSERT_TRUE (secondary->insert_adhoc (rep.prv, false));
	EXPECT_EQ (1, signer_count ());

	// With a key in both wallets the representative still counts and signs once
	ASSERT_TRUE (primary->insert_adhoc (rep.prv, false));
	wallets.refresh_reps ();
	EXPECT_EQ (1, wallets.reps ().voting);
	EXPECT_EQ (1, signer_count ());

	// Signing continues while either wallet is unlocked
	ASSERT_FALSE (primary->rekey ("primary"));
	ASSERT_FALSE (secondary->rekey ("secondary"));
	primary->lock ();
	EXPECT_EQ (1, signer_count ());
	secondary->lock ();
	EXPECT_EQ (0, signer_count ());
	ASSERT_FALSE (primary->enter_password ("primary"));
	EXPECT_EQ (1, signer_count ());
}

/*
 * Moving, removing and importing an account update the representative indexes and the signing keys right away
 * A local representative keeps voting from the wallet it moved to, stops once removed and returns with the import
 */
TEST (wallets, representative_after_account_changes)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop ();
	auto wallets = make_wallets (node); // Keep periodic scans from refreshing the indexes during the test
	auto source = wallets.all_wallets ().begin ()->second;
	auto destination = wallets.create (nano::random_wallet_id ());
	ASSERT_NE (nullptr, destination);
	auto const & rep = nano::dev::genesis_key;
	auto signer_count = [&] () {
		unsigned count{ 0 };
		wallets.signer () ([&] (nano::public_key const & pub, nano::raw_key const &) {
			EXPECT_EQ (rep.pub, pub);
			++count;
		});
		return count;
	};

	// The source wallet holds the representative, and a backup of it is kept for the import
	ASSERT_TRUE (source->insert_adhoc (rep.prv, false));
	ASSERT_EQ (1, signer_count ());
	std::string backup;
	source->serialize_json (backup);

	// After the move the destination indexes the representative and it keeps signing
	auto moved = destination->move_accounts (*source, { rep.pub });
	ASSERT_TRUE (moved);
	ASSERT_FALSE (moved.value ());
	EXPECT_FALSE (source->reps ().contains (rep.pub));
	EXPECT_TRUE (destination->reps ().contains (rep.pub));
	EXPECT_EQ (1, signer_count ());

	// Removing the account leaves no local representative
	destination->remove_account (rep.pub);
	EXPECT_FALSE (destination->reps ().contains (rep.pub));
	EXPECT_FALSE (wallets.reps ().exists (rep.pub));
	EXPECT_FALSE (wallets.have_voting_reps ());
	EXPECT_EQ (0, signer_count ());

	// Importing the backup brings the representative back
	ASSERT_FALSE (destination->import (backup, ""));
	EXPECT_TRUE (destination->reps ().contains (rep.pub));
	EXPECT_TRUE (wallets.reps ().exists (rep.pub));
	EXPECT_TRUE (wallets.have_voting_reps ());
	EXPECT_EQ (1, signer_count ());
}
