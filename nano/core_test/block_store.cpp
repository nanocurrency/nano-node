#include <nano/crypto_lib/random_pool.hpp>
#include <nano/lib/block_type.hpp>
#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/lmdbconfig.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/ratios.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/utility.hpp>
#include <nano/lib/work.hpp>
#include <nano/node/endpoint.hpp>
#include <nano/node/unchecked_map.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/store/db_val.hpp>
#include <nano/store/db_val_templ.hpp>
#include <nano/store/ledger/account.hpp>
#include <nano/store/ledger/block.hpp>
#include <nano/store/ledger/confirmation_height.hpp>
#include <nano/store/ledger/final_vote.hpp>
#include <nano/store/ledger/online_weight.hpp>
#include <nano/store/ledger/peer.hpp>
#include <nano/store/ledger/pending.hpp>
#include <nano/store/ledger/pruned.hpp>
#include <nano/store/ledger/successor.hpp>
#include <nano/store/ledger/topology.hpp>
#include <nano/store/ledger/version.hpp>
#include <nano/store/ledger_store.hpp>
#include <nano/store/lmdb/backend_lmdb.hpp>
#include <nano/store/rocksdb/backend_rocksdb.hpp>
#include <nano/store/versioning.hpp>
#include <nano/test_common/make_store.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>
#include <unordered_set>
#include <vector>

using namespace std::chrono_literals;

TEST (block_store, construction)
{
	auto store = nano::test::make_store ();
}

TEST (block_store, block_details)
{
	nano::block_details details_send (nano::epoch::epoch_0, true, false, false);
	ASSERT_TRUE (details_send.is_send);
	ASSERT_FALSE (details_send.is_receive);
	ASSERT_FALSE (details_send.is_epoch);
	ASSERT_EQ (nano::epoch::epoch_0, details_send.epoch);

	nano::block_details details_receive (nano::epoch::epoch_1, false, true, false);
	ASSERT_FALSE (details_receive.is_send);
	ASSERT_TRUE (details_receive.is_receive);
	ASSERT_FALSE (details_receive.is_epoch);
	ASSERT_EQ (nano::epoch::epoch_1, details_receive.epoch);

	nano::block_details details_epoch (nano::epoch::epoch_2, false, false, true);
	ASSERT_FALSE (details_epoch.is_send);
	ASSERT_FALSE (details_epoch.is_receive);
	ASSERT_TRUE (details_epoch.is_epoch);
	ASSERT_EQ (nano::epoch::epoch_2, details_epoch.epoch);

	nano::block_details details_none (nano::epoch::unspecified, false, false, false);
	ASSERT_FALSE (details_none.is_send);
	ASSERT_FALSE (details_none.is_receive);
	ASSERT_FALSE (details_none.is_epoch);
	ASSERT_EQ (nano::epoch::unspecified, details_none.epoch);
}

TEST (block_store, block_details_serialization)
{
	nano::block_details details1;
	details1.epoch = nano::epoch::epoch_2;
	details1.is_epoch = false;
	details1.is_receive = true;
	details1.is_send = false;
	std::vector<uint8_t> vector;
	{
		nano::stream_writer stream1;
		details1.serialize (stream1);
		vector = stream1.release ();
	}
	nano::stream_reader stream2{ vector };
	nano::block_details details2;
	details2.deserialize (stream2);
	ASSERT_EQ (details1, details2);
}

TEST (block_store, sideband_serialization)
{
	nano::block_sideband sideband1;
	sideband1.account = 1;
	sideband1.balance = 2;
	sideband1.height = 3;
	sideband1.timestamp = 5;
	sideband1.topo_height = 42;
	std::vector<uint8_t> vector;
	{
		nano::stream_writer stream1;
		sideband1.serialize (stream1, nano::block_type::receive);
		vector = stream1.release ();
	}
	nano::stream_reader stream2{ vector };
	nano::block_sideband const sideband2{ stream2, nano::block_type::receive };
	ASSERT_EQ (sideband1.account, sideband2.account);
	ASSERT_EQ (sideband1.balance, sideband2.balance);
	ASSERT_EQ (sideband1.height, sideband2.height);
	ASSERT_EQ (sideband1.timestamp, sideband2.timestamp);
	ASSERT_EQ (sideband1.topo_height, sideband2.topo_height);
}

TEST (block_store, add_item)
{
	auto store = nano::test::make_store ();

	nano::block_builder builder;
	auto block = builder
				 .open ()
				 .source (0)
				 .representative (1)
				 .account (0)
				 .sign (nano::keypair ().prv, 0)
				 .work (0)
				 .build ();
	block->sideband_set ({});
	auto hash1 (block->hash ());
	auto transaction (store->tx_begin_write ());
	auto latest1 (store->block.get (transaction, hash1));
	ASSERT_EQ (nullptr, latest1);
	ASSERT_FALSE (store->block.exists (transaction, hash1));
	store->block.put (transaction, hash1, *block);
	auto latest2 (store->block.get (transaction, hash1));
	ASSERT_NE (nullptr, latest2);
	ASSERT_EQ (*block, *latest2);
	ASSERT_TRUE (store->block.exists (transaction, hash1));
	ASSERT_FALSE (store->block.exists (transaction, hash1.number () - 1));
	store->block.del (transaction, hash1);
	auto latest3 (store->block.get (transaction, hash1));
	ASSERT_EQ (nullptr, latest3);
}

TEST (block_store, clear_successor)
{
	auto store = nano::test::make_store ();

	nano::block_builder builder;
	auto block1 = builder
				  .open ()
				  .source (0)
				  .representative (1)
				  .account (0)
				  .sign (nano::keypair ().prv, 0)
				  .work (0)
				  .build ();
	block1->sideband_set ({});
	auto transaction (store->tx_begin_write ());
	store->block.put (transaction, block1->hash (), *block1);
	// Open block has no predecessor, so no successor entry
	ASSERT_FALSE (store->successor.get (transaction, block1->hash ()).has_value ());
	// Manually set a successor via the successor table
	auto block1_hash = block1->hash ();
	nano::block_hash fake_successor{ 42 };
	store->successor.put (transaction, block1_hash, fake_successor);
	{
		auto result = store->successor.get (transaction, block1_hash);
		ASSERT_TRUE (result.has_value ());
		ASSERT_EQ (fake_successor, *result);
	}
	store->successor.del (transaction, block1_hash);
	{
		auto result = store->successor.get (transaction, block1_hash);
		ASSERT_FALSE (result.has_value ());
	}
}

TEST (block_store, add_nonempty_block)
{
	auto store = nano::test::make_store ();

	nano::keypair key1;
	nano::block_builder builder;
	auto block = builder
				 .open ()
				 .source (0)
				 .representative (1)
				 .account (0)
				 .sign (nano::keypair ().prv, 0)
				 .work (0)
				 .build ();
	block->sideband_set ({});
	auto hash1 (block->hash ());
	block->signature = nano::sign_message (key1.prv, key1.pub, hash1);
	auto transaction (store->tx_begin_write ());
	auto latest1 (store->block.get (transaction, hash1));
	ASSERT_EQ (nullptr, latest1);
	store->block.put (transaction, hash1, *block);
	auto latest2 (store->block.get (transaction, hash1));
	ASSERT_NE (nullptr, latest2);
	ASSERT_EQ (*block, *latest2);
}

TEST (block_store, add_two_items)
{
	auto store = nano::test::make_store ();

	nano::keypair key1;
	nano::block_builder builder;
	auto block = builder
				 .open ()
				 .source (0)
				 .representative (1)
				 .account (1)
				 .sign (nano::keypair ().prv, 0)
				 .work (0)
				 .build ();
	block->sideband_set ({});
	auto hash1 (block->hash ());
	block->signature = nano::sign_message (key1.prv, key1.pub, hash1);
	auto transaction (store->tx_begin_write ());
	auto latest1 (store->block.get (transaction, hash1));
	ASSERT_EQ (nullptr, latest1);
	auto block2 = builder
				  .open ()
				  .source (0)
				  .representative (1)
				  .account (3)
				  .sign (nano::keypair ().prv, 0)
				  .work (0)
				  .build ();
	block2->sideband_set ({});
	block2->hashables.account = 3;
	auto hash2 (block2->hash ());
	block2->signature = nano::sign_message (key1.prv, key1.pub, hash2);
	auto latest2 (store->block.get (transaction, hash2));
	ASSERT_EQ (nullptr, latest2);
	store->block.put (transaction, hash1, *block);
	store->block.put (transaction, hash2, *block2);
	auto latest3 (store->block.get (transaction, hash1));
	ASSERT_NE (nullptr, latest3);
	ASSERT_EQ (*block, *latest3);
	auto latest4 (store->block.get (transaction, hash2));
	ASSERT_NE (nullptr, latest4);
	ASSERT_EQ (*block2, *latest4);
	ASSERT_FALSE (*latest3 == *latest4);
}

TEST (block_store, add_receive)
{
	auto store = nano::test::make_store ();

	nano::keypair key1;
	nano::keypair key2;
	nano::block_builder builder;
	auto block1 = builder
				  .open ()
				  .source (0)
				  .representative (1)
				  .account (0)
				  .sign (nano::keypair ().prv, 0)
				  .work (0)
				  .build ();
	block1->sideband_set ({});
	auto transaction (store->tx_begin_write ());
	store->block.put (transaction, block1->hash (), *block1);
	auto block = builder
				 .receive ()
				 .previous (block1->hash ())
				 .source (1)
				 .sign (nano::keypair ().prv, 2)
				 .work (3)
				 .build ();
	block->sideband_set ({});
	nano::block_hash hash1 (block->hash ());
	auto latest1 (store->block.get (transaction, hash1));
	ASSERT_EQ (nullptr, latest1);
	store->block.put (transaction, hash1, *block);
	auto latest2 (store->block.get (transaction, hash1));
	ASSERT_NE (nullptr, latest2);
	ASSERT_EQ (*block, *latest2);
}

TEST (block_store, add_pending)
{
	auto store = nano::test::make_store ();

	nano::keypair key1;
	nano::pending_key key2 (0, 0);
	auto transaction (store->tx_begin_write ());
	ASSERT_FALSE (store->pending.get (transaction, key2));
	nano::pending_info pending1;
	store->pending.put (transaction, key2, pending1);
	std::optional<nano::pending_info> pending2;
	ASSERT_TRUE (pending2 = store->pending.get (transaction, key2));
	ASSERT_EQ (pending1, pending2);
	store->pending.del (transaction, key2);
	ASSERT_FALSE (store->pending.get (transaction, key2));
}

TEST (block_store, pending_iterator)
{
	auto store = nano::test::make_store ();
	auto transaction (store->tx_begin_write ());
	ASSERT_EQ (store->pending.end (transaction), store->pending.begin (transaction));
	store->pending.put (transaction, nano::pending_key (1, 2), { 2, 3, nano::epoch::epoch_1 });
	auto current (store->pending.begin (transaction));
	ASSERT_NE (store->pending.end (transaction), current);
	nano::pending_key key1 (current->first);
	ASSERT_EQ (nano::account (1), key1.account);
	ASSERT_EQ (nano::block_hash (2), key1.hash);
	nano::pending_info pending (current->second);
	ASSERT_EQ (nano::account (2), pending.source);
	ASSERT_EQ (nano::amount (3), pending.amount);
	ASSERT_EQ (nano::epoch::epoch_1, pending.epoch);
}

/**
 * Regression test for Issue 1164
 * This reconstructs the situation where a key is larger in pending than the account being iterated in pending_v1, leaving
 * iteration order up to the value, causing undefined behavior.
 * After the bugfix, the value is compared only if the keys are equal.
 */
TEST (block_store, pending_iterator_comparison)
{
	nano::test::system system;
	auto store = nano::test::make_store ();

	auto transaction (store->tx_begin_write ());
	// Populate pending
	store->pending.put (transaction, nano::pending_key (nano::account (3), nano::block_hash (1)), nano::pending_info (nano::account (10), nano::amount (1), nano::epoch::epoch_0));
	store->pending.put (transaction, nano::pending_key (nano::account (3), nano::block_hash (4)), nano::pending_info (nano::account (10), nano::amount (0), nano::epoch::epoch_0));
	// Populate pending_v1
	store->pending.put (transaction, nano::pending_key (nano::account (2), nano::block_hash (2)), nano::pending_info (nano::account (10), nano::amount (2), nano::epoch::epoch_1));
	store->pending.put (transaction, nano::pending_key (nano::account (2), nano::block_hash (3)), nano::pending_info (nano::account (10), nano::amount (3), nano::epoch::epoch_1));

	// Iterate account 3 (pending)
	{
		size_t count = 0;
		nano::account begin (3);
		nano::account end (begin.number () + 1);
		for (auto i (store->pending.begin (transaction, nano::pending_key (begin, 0))), n (store->pending.begin (transaction, nano::pending_key (end, 0))); i != n; ++i, ++count)
		{
			nano::pending_key key (i->first);
			ASSERT_EQ (key.account, begin);
			ASSERT_LT (count, 3);
		}
		ASSERT_EQ (count, 2);
	}

	// Iterate account 2 (pending_v1)
	{
		size_t count = 0;
		nano::account begin (2);
		nano::account end (begin.number () + 1);
		for (auto i (store->pending.begin (transaction, nano::pending_key (begin, 0))), n (store->pending.begin (transaction, nano::pending_key (end, 0))); i != n; ++i, ++count)
		{
			nano::pending_key key (i->first);
			ASSERT_EQ (key.account, begin);
			ASSERT_LT (count, 3);
		}
		ASSERT_EQ (count, 2);
	}
}

TEST (block_store, genesis)
{
	auto store = nano::test::make_store ();
	auto transaction (store->tx_begin_write ());
	nano::ledger::seed_genesis (*store, transaction, nano::dev::constants);
	auto const stored_info = store->account.get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (stored_info);
	auto const & info = stored_info.value ();
	ASSERT_EQ (nano::dev::genesis->hash (), info.head);
	auto block1 (store->block.get (transaction, info.head));
	ASSERT_NE (nullptr, block1);
	auto receive1 (dynamic_cast<nano::open_block *> (block1.get ()));
	ASSERT_NE (nullptr, receive1);
	ASSERT_LE (info.modified, nano::seconds_since_epoch ());
	ASSERT_EQ (info.block_count, 1);
	// Genesis block should be confirmed by default
	auto const confirmation_height_info = store->confirmation_height.get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (confirmation_height_info);
	ASSERT_EQ (confirmation_height_info.value ().height, 1);
	ASSERT_EQ (confirmation_height_info.value ().frontier, nano::dev::genesis->hash ());
	auto dev_pub_text (nano::dev::genesis_key.pub.to_string ());
	auto dev_pub_account (nano::dev::genesis_key.pub.to_account ());
	auto dev_prv_text (nano::dev::genesis_key.prv.to_string ());
	ASSERT_EQ (nano::dev::genesis_key.pub, nano::dev::genesis_key.pub);
}

TEST (block_store, empty_accounts)
{
	auto store = nano::test::make_store ();
	auto transaction (store->tx_begin_read ());
	auto begin (store->account.begin (transaction));
	auto end (store->account.end (transaction));
	ASSERT_EQ (end, begin);
}

TEST (block_store, one_block)
{
	auto store = nano::test::make_store ();

	nano::block_builder builder;
	auto block1 = builder
				  .open ()
				  .source (0)
				  .representative (1)
				  .account (0)
				  .sign (nano::keypair ().prv, 0)
				  .work (0)
				  .build ();
	block1->sideband_set ({});
	auto transaction (store->tx_begin_write ());
	store->block.put (transaction, block1->hash (), *block1);
	ASSERT_TRUE (store->block.exists (transaction, block1->hash ()));
}

TEST (block_store, empty_bootstrap)
{
	nano::test::system system{};
	nano::logger logger;
	unsigned max_unchecked_blocks = 65536;
	nano::unchecked_map unchecked{ max_unchecked_blocks, system.stats, false };
	size_t count = 0;
	unchecked.for_each ([&count] (nano::unchecked_key const & key, nano::unchecked_info const & info) {
		++count;
	});
	ASSERT_EQ (count, 0);
}

TEST (block_store, unchecked_begin_search)
{
	auto store = nano::test::make_store ();

	nano::keypair key0;
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (0)
				  .destination (1)
				  .balance (2)
				  .sign (key0.prv, key0.pub)
				  .work (3)
				  .build ();
	auto block2 = builder
				  .send ()
				  .previous (5)
				  .destination (6)
				  .balance (7)
				  .sign (key0.prv, key0.pub)
				  .work (8)
				  .build ();
}

TEST (block_store, frontier_retrieval)
{
	auto store = nano::test::make_store ();

	nano::account account1{};
	nano::account_info info1 (0, 0, 0, 0, 0, 0, nano::epoch::epoch_0);
	auto transaction (store->tx_begin_write ());
	store->account.put (transaction, account1, info1);
	auto const info2 = store->account.get (transaction, account1);
	ASSERT_TRUE (info2);
	ASSERT_EQ (info1, info2.value ());
}

TEST (block_store, one_account)
{
	auto store = nano::test::make_store ();

	nano::account account{};
	nano::block_hash hash (0);
	auto transaction (store->tx_begin_write ());
	store->confirmation_height.put (transaction, account, { 20, nano::block_hash (15) });
	store->account.put (transaction, account, { hash, account, hash, 42, 100, 200, nano::epoch::epoch_0 });
	auto begin (store->account.begin (transaction));
	auto end (store->account.end (transaction));
	ASSERT_NE (end, begin);
	ASSERT_EQ (account, nano::account (begin->first));
	nano::account_info info (begin->second);
	ASSERT_EQ (hash, info.head);
	ASSERT_EQ (42, info.balance.number ());
	ASSERT_EQ (100, info.modified);
	ASSERT_EQ (200, info.block_count);
	auto const confirmation_height_info = store->confirmation_height.get (transaction, account);
	ASSERT_TRUE (confirmation_height_info);
	ASSERT_EQ (20, confirmation_height_info.value ().height);
	ASSERT_EQ (nano::block_hash (15), confirmation_height_info.value ().frontier);
	++begin;
	ASSERT_EQ (end, begin);
}

TEST (block_store, two_block)
{
	auto store = nano::test::make_store ();

	nano::block_builder builder;
	auto block1 = builder
				  .open ()
				  .source (0)
				  .representative (1)
				  .account (1)
				  .sign (nano::keypair ().prv, 0)
				  .work (0)
				  .build ();
	block1->sideband_set ({});
	block1->hashables.account = 1;
	std::vector<nano::block_hash> hashes;
	std::vector<nano::open_block> blocks;
	hashes.push_back (block1->hash ());
	blocks.push_back (*block1);
	auto transaction (store->tx_begin_write ());
	store->block.put (transaction, hashes[0], *block1);
	auto block2 = builder
				  .open ()
				  .source (0)
				  .representative (1)
				  .account (2)
				  .sign (nano::keypair ().prv, 0)
				  .work (0)
				  .build ();
	block2->sideband_set ({});
	hashes.push_back (block2->hash ());
	blocks.push_back (*block2);
	store->block.put (transaction, hashes[1], *block2);
	ASSERT_TRUE (store->block.exists (transaction, block1->hash ()));
	ASSERT_TRUE (store->block.exists (transaction, block2->hash ()));
}

TEST (block_store, two_account)
{
	auto store = nano::test::make_store ();

	nano::account account1 (1);
	nano::block_hash hash1 (2);
	nano::account account2 (3);
	nano::block_hash hash2 (4);
	auto transaction (store->tx_begin_write ());
	store->confirmation_height.put (transaction, account1, { 20, nano::block_hash (10) });
	store->account.put (transaction, account1, { hash1, account1, hash1, 42, 100, 300, nano::epoch::epoch_0 });
	store->confirmation_height.put (transaction, account2, { 30, nano::block_hash (20) });
	store->account.put (transaction, account2, { hash2, account2, hash2, 84, 200, 400, nano::epoch::epoch_0 });
	auto begin (store->account.begin (transaction));
	auto end (store->account.end (transaction));
	ASSERT_NE (end, begin);
	ASSERT_EQ (account1, nano::account (begin->first));
	nano::account_info info1 (begin->second);
	ASSERT_EQ (hash1, info1.head);
	ASSERT_EQ (42, info1.balance.number ());
	ASSERT_EQ (100, info1.modified);
	ASSERT_EQ (300, info1.block_count);
	auto const confirmation_height_info1 = store->confirmation_height.get (transaction, account1);
	ASSERT_TRUE (confirmation_height_info1);
	ASSERT_EQ (20, confirmation_height_info1.value ().height);
	ASSERT_EQ (nano::block_hash (10), confirmation_height_info1.value ().frontier);
	++begin;
	ASSERT_NE (end, begin);
	ASSERT_EQ (account2, nano::account (begin->first));
	nano::account_info info2 (begin->second);
	ASSERT_EQ (hash2, info2.head);
	ASSERT_EQ (84, info2.balance.number ());
	ASSERT_EQ (200, info2.modified);
	ASSERT_EQ (400, info2.block_count);
	auto const confirmation_height_info2 = store->confirmation_height.get (transaction, account2);
	ASSERT_TRUE (confirmation_height_info2);
	ASSERT_EQ (30, confirmation_height_info2.value ().height);
	ASSERT_EQ (nano::block_hash (20), confirmation_height_info2.value ().frontier);
	++begin;
	ASSERT_EQ (end, begin);
}

TEST (block_store, latest_find)
{
	auto store = nano::test::make_store ();

	nano::account account1 (1);
	nano::block_hash hash1 (2);
	nano::account account2 (3);
	nano::block_hash hash2 (4);
	auto transaction (store->tx_begin_write ());
	auto first (store->account.begin (transaction));
	auto second (store->account.begin (transaction));
	++second;
	auto find1 (store->account.begin (transaction, 1));
	ASSERT_EQ (first, find1);
	auto find2 (store->account.begin (transaction, 3));
	ASSERT_EQ (second, find2);
	auto find3 (store->account.begin (transaction, 2));
	ASSERT_EQ (second, find3);
}

// File can be shared
TEST (block_store, DISABLED_already_open)
{
	auto path (nano::unique_path ());
	std::filesystem::create_directories (path.parent_path ());
	nano::set_secure_perm_directory (path.parent_path ());
	std::ofstream file;
	file.open (path.string ().c_str ());
	ASSERT_TRUE (file.is_open ());
	auto store = nano::test::make_store (path);
}

TEST (block_store, roots)
{
	auto store = nano::test::make_store ();

	nano::block_builder builder;
	auto send_block = builder
					  .send ()
					  .previous (0)
					  .destination (1)
					  .balance (2)
					  .sign (nano::keypair ().prv, 4)
					  .work (5)
					  .build ();
	ASSERT_EQ (send_block->hashables.previous, send_block->root ().as_block_hash ());
	auto change_block = builder
						.change ()
						.previous (0)
						.representative (1)
						.sign (nano::keypair ().prv, 3)
						.work (4)
						.build ();
	ASSERT_EQ (change_block->hashables.previous, change_block->root ().as_block_hash ());
	auto receive_block = builder
						 .receive ()
						 .previous (0)
						 .source (1)
						 .sign (nano::keypair ().prv, 3)
						 .work (4)
						 .build ();
	ASSERT_EQ (receive_block->hashables.previous, receive_block->root ().as_block_hash ());
	auto open_block = builder
					  .open ()
					  .source (0)
					  .representative (1)
					  .account (2)
					  .sign (nano::keypair ().prv, 4)
					  .work (5)
					  .build ();
	ASSERT_EQ (open_block->hashables.account, open_block->root ().as_account ());
}

TEST (block_store, pending_exists)
{
	auto store = nano::test::make_store ();

	nano::pending_key two (2, 0);
	nano::pending_info pending;
	auto transaction (store->tx_begin_write ());
	store->pending.put (transaction, two, pending);
	nano::pending_key one (1, 0);
	ASSERT_FALSE (store->pending.exists (transaction, one));
}

TEST (block_store, latest_exists)
{
	auto store = nano::test::make_store ();

	nano::account two (2);
	nano::account_info info;
	auto transaction (store->tx_begin_write ());
	store->account.put (transaction, two, info);
	nano::account one (1);
	ASSERT_FALSE (store->account.exists (transaction, one));
}

TEST (block_store, large_iteration)
{
	auto store = nano::test::make_store ();

	std::unordered_set<nano::account> accounts1;
	for (auto i (0); i < 1000; ++i)
	{
		auto transaction (store->tx_begin_write ());
		nano::account account;
		nano::random_pool::generate_block (account.bytes.data (), account.bytes.size ());
		accounts1.insert (account);
		store->account.put (transaction, account, nano::account_info ());
	}
	std::unordered_set<nano::account> accounts2;
	nano::account previous{};
	auto transaction (store->tx_begin_read ());
	for (auto i (store->account.begin (transaction, 0)), n (store->account.end (transaction)); i != n; ++i)
	{
		nano::account current (i->first);
		ASSERT_GT (current.number (), previous.number ());
		accounts2.insert (current);
		previous = current;
	}
	ASSERT_EQ (accounts1, accounts2);
	// Reverse iteration
	std::unordered_set<nano::account> accounts3;
	previous = std::numeric_limits<nano::uint256_t>::max ();
	for (auto i (store->account.rbegin (transaction)), n (store->account.rend (transaction)); i != n; ++i)
	{
		nano::account current (i->first);
		ASSERT_LT (current.number (), previous.number ());
		accounts3.insert (current);
		previous = current;
	}
	ASSERT_EQ (accounts1, accounts3);
}

TEST (block_store, frontier)
{
	auto store = nano::test::make_store ();
	auto transaction (store->tx_begin_write ());
	nano::block_hash hash (100);
	nano::account account (200);
}

TEST (block_store, block_replace)
{
	auto store = nano::test::make_store ();

	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (0)
				 .destination (0)
				 .balance (0)
				 .sign (nano::keypair ().prv, 0)
				 .work (1)
				 .build ();
	send1->sideband_set ({});
	auto send2 = builder
				 .send ()
				 .previous (0)
				 .destination (0)
				 .balance (0)
				 .sign (nano::keypair ().prv, 0)
				 .work (2)
				 .build ();
	send2->sideband_set ({});
	// Work and signature are not part of the block hash, so both blocks share one and the second put replaces the first
	ASSERT_EQ (send1->hash (), send2->hash ());
	auto transaction (store->tx_begin_write ());
	store->block.put (transaction, send1->hash (), *send1);
	store->block.put (transaction, send1->hash (), *send2);
	auto block3 (store->block.get (transaction, send1->hash ()));
	ASSERT_NE (nullptr, block3);
	ASSERT_EQ (2, block3->block_work ());
}

TEST (block_store, block_count)
{
	auto store = nano::test::make_store ();
	{
		auto transaction (store->tx_begin_write ());
		ASSERT_EQ (0, store->block.count (transaction));
		nano::block_builder builder;
		auto block = builder
					 .open ()
					 .source (0)
					 .representative (1)
					 .account (0)
					 .sign (nano::keypair ().prv, 0)
					 .work (0)
					 .build ();
		block->sideband_set ({});
		auto hash1 (block->hash ());
		store->block.put (transaction, hash1, *block);
	}
	auto transaction (store->tx_begin_read ());
	ASSERT_EQ (1, store->block.count (transaction));
}

TEST (block_store, account_count)
{
	auto store = nano::test::make_store ();
	{
		auto transaction (store->tx_begin_write ());
		ASSERT_EQ (0, store->account.count (transaction));
		nano::account account (200);
		store->account.put (transaction, account, nano::account_info ());
	}
	auto transaction (store->tx_begin_read ());
	ASSERT_EQ (1, store->account.count (transaction));
}

TEST (block_store, cemented_count_cache)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto store = nano::test::make_store (logger, stats);
	nano::ledger ledger (*store, nano::dev::network_params, stats, logger);
	ASSERT_EQ (1, ledger.cemented_count ());
}

TEST (block_store, pruned_random)
{
	auto store = nano::test::make_store ();

	nano::block_builder builder;
	auto block = builder
				 .open ()
				 .source (0)
				 .representative (1)
				 .account (0)
				 .sign (nano::keypair ().prv, 0)
				 .work (0)
				 .build ();
	block->sideband_set ({});
	auto hash1 (block->hash ());
	{
		auto transaction (store->tx_begin_write ());
		nano::ledger::seed_genesis (*store, transaction, nano::dev::constants);
		store->pruned.put (transaction, hash1);
	}
	auto transaction (store->tx_begin_read ());
	auto random_hash (store->pruned.random (transaction));
	ASSERT_EQ (hash1, random_hash);
}

TEST (block_store, state_block)
{
	auto store = nano::test::make_store ();

	nano::keypair key1;
	nano::block_builder builder;
	auto block1 = builder
				  .state ()
				  .account (1)
				  .previous (nano::dev::genesis->hash ())
				  .representative (3)
				  .balance (4)
				  .link (6)
				  .sign (key1.prv, key1.pub)
				  .work (7)
				  .build ();

	block1->sideband_set ({});
	{
		auto transaction (store->tx_begin_write ());
		nano::ledger::seed_genesis (*store, transaction, nano::dev::constants);
		ASSERT_EQ (nano::block_type::state, block1->type ());
		store->block.put (transaction, block1->hash (), *block1);
		ASSERT_TRUE (store->block.exists (transaction, block1->hash ()));
		auto block2 (store->block.get (transaction, block1->hash ()));
		ASSERT_NE (nullptr, block2);
		ASSERT_EQ (*block1, *block2);
	}
	{
		auto transaction (store->tx_begin_write ());
		auto count (store->block.count (transaction));
		ASSERT_EQ (2, count);
		store->block.del (transaction, block1->hash ());
		ASSERT_FALSE (store->block.exists (transaction, block1->hash ()));
	}
	auto transaction (store->tx_begin_read ());
	auto count2 (store->block.count (transaction));
	ASSERT_EQ (1, count2);
}

TEST (block_store, sideband_height)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto store = nano::test::make_store (logger, stats);

	nano::keypair key1;
	nano::keypair key2;
	nano::keypair key3;
	nano::ledger ledger (*store, nano::dev::network_params, stats, logger);
	nano::block_builder builder;
	auto transaction = ledger.tx_begin_write ();
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	auto send = builder
				.send ()
				.previous (nano::dev::genesis->hash ())
				.destination (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
	auto receive = builder
				   .receive ()
				   .previous (send->hash ())
				   .source (send->hash ())
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*pool.generate (send->hash ()))
				   .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive));
	auto change = builder
				  .change ()
				  .previous (receive->hash ())
				  .representative (0)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (receive->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, change));
	auto state_send1 = builder
					   .state ()
					   .account (nano::dev::genesis_key.pub)
					   .previous (change->hash ())
					   .representative (0)
					   .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
					   .link (key1.pub)
					   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					   .work (*pool.generate (change->hash ()))
					   .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, state_send1));
	auto state_send2 = builder
					   .state ()
					   .account (nano::dev::genesis_key.pub)
					   .previous (state_send1->hash ())
					   .representative (0)
					   .balance (nano::dev::constants.genesis_amount - 2 * nano::Knano_ratio)
					   .link (key2.pub)
					   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					   .work (*pool.generate (state_send1->hash ()))
					   .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, state_send2));
	auto state_send3 = builder
					   .state ()
					   .account (nano::dev::genesis_key.pub)
					   .previous (state_send2->hash ())
					   .representative (0)
					   .balance (nano::dev::constants.genesis_amount - 3 * nano::Knano_ratio)
					   .link (key3.pub)
					   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					   .work (*pool.generate (state_send2->hash ()))
					   .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, state_send3));
	auto state_open = builder
					  .state ()
					  .account (key1.pub)
					  .previous (0)
					  .representative (0)
					  .balance (nano::Knano_ratio)
					  .link (state_send1->hash ())
					  .sign (key1.prv, key1.pub)
					  .work (*pool.generate (key1.pub))
					  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, state_open));
	auto epoch = builder
				 .state ()
				 .account (key1.pub)
				 .previous (state_open->hash ())
				 .representative (0)
				 .balance (nano::Knano_ratio)
				 .link (ledger.epoch_link (nano::epoch::epoch_1))
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (state_open->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch));
	ASSERT_EQ (nano::epoch::epoch_1, ledger.version (*epoch));
	auto epoch_open = builder
					  .state ()
					  .account (key2.pub)
					  .previous (0)
					  .representative (0)
					  .balance (0)
					  .link (ledger.epoch_link (nano::epoch::epoch_1))
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (*pool.generate (key2.pub))
					  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch_open));
	ASSERT_EQ (nano::epoch::epoch_1, ledger.version (*epoch_open));
	auto state_receive = builder
						 .state ()
						 .account (key2.pub)
						 .previous (epoch_open->hash ())
						 .representative (0)
						 .balance (nano::Knano_ratio)
						 .link (state_send2->hash ())
						 .sign (key2.prv, key2.pub)
						 .work (*pool.generate (epoch_open->hash ()))
						 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, state_receive));
	auto open = builder
				.open ()
				.source (state_send3->hash ())
				.representative (nano::dev::genesis_key.pub)
				.account (key3.pub)
				.sign (key3.prv, key3.pub)
				.work (*pool.generate (key3.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));
	auto block1 = ledger.any.block_get (transaction, nano::dev::genesis->hash ());
	ASSERT_EQ (block1->sideband ().height, 1);
	auto block2 = ledger.any.block_get (transaction, send->hash ());
	ASSERT_EQ (block2->sideband ().height, 2);
	auto block3 = ledger.any.block_get (transaction, receive->hash ());
	ASSERT_EQ (block3->sideband ().height, 3);
	auto block4 = ledger.any.block_get (transaction, change->hash ());
	ASSERT_EQ (block4->sideband ().height, 4);
	auto block5 = ledger.any.block_get (transaction, state_send1->hash ());
	ASSERT_EQ (block5->sideband ().height, 5);
	auto block6 = ledger.any.block_get (transaction, state_send2->hash ());
	ASSERT_EQ (block6->sideband ().height, 6);
	auto block7 = ledger.any.block_get (transaction, state_send3->hash ());
	ASSERT_EQ (block7->sideband ().height, 7);
	auto block8 = ledger.any.block_get (transaction, state_open->hash ());
	ASSERT_EQ (block8->sideband ().height, 1);
	auto block9 = ledger.any.block_get (transaction, epoch->hash ());
	ASSERT_EQ (block9->sideband ().height, 2);
	auto block10 = ledger.any.block_get (transaction, epoch_open->hash ());
	ASSERT_EQ (block10->sideband ().height, 1);
	auto block11 = ledger.any.block_get (transaction, state_receive->hash ());
	ASSERT_EQ (block11->sideband ().height, 2);
	auto block12 = ledger.any.block_get (transaction, open->hash ());
	ASSERT_EQ (block12->sideband ().height, 1);
}

TEST (block_store, peers)
{
	auto store = nano::test::make_store ();

	nano::endpoint_key endpoint (boost::asio::ip::address_v6::any ().to_bytes (), 100);
	{
		auto transaction (store->tx_begin_write ());

		// Confirm that the store is empty
		ASSERT_FALSE (store->peer.exists (transaction, endpoint));
		ASSERT_EQ (store->peer.count (transaction), 0);

		// Add one
		store->peer.put (transaction, endpoint, 37);
		ASSERT_TRUE (store->peer.exists (transaction, endpoint));
	}

	// Confirm that it can be found
	{
		auto transaction (store->tx_begin_read ());
		ASSERT_EQ (store->peer.count (transaction), 1);
		ASSERT_EQ (store->peer.get (transaction, endpoint), 37);
	}

	// Add another one and check that it (and the existing one) can be found
	nano::endpoint_key endpoint1 (boost::asio::ip::address_v6::any ().to_bytes (), 101);
	{
		auto transaction (store->tx_begin_write ());
		store->peer.put (transaction, endpoint1, 42);
		ASSERT_TRUE (store->peer.exists (transaction, endpoint1)); // Check new peer is here
		ASSERT_TRUE (store->peer.exists (transaction, endpoint)); // Check first peer is still here
	}

	{
		auto transaction (store->tx_begin_read ());
		ASSERT_EQ (store->peer.count (transaction), 2);
		ASSERT_EQ (store->peer.get (transaction, endpoint), 37);
		ASSERT_EQ (store->peer.get (transaction, endpoint1), 42);
	}

	// Delete the first one
	{
		auto transaction (store->tx_begin_write ());
		store->peer.del (transaction, endpoint1);
		ASSERT_FALSE (store->peer.exists (transaction, endpoint1)); // Confirm it no longer exists
		ASSERT_TRUE (store->peer.exists (transaction, endpoint)); // Check first peer is still here
	}

	{
		auto transaction (store->tx_begin_read ());
		ASSERT_EQ (store->peer.count (transaction), 1);
	}

	// Delete original one
	{
		auto transaction (store->tx_begin_write ());
		store->peer.del (transaction, endpoint);
		ASSERT_FALSE (store->peer.exists (transaction, endpoint));
	}

	{
		auto transaction (store->tx_begin_read ());
		ASSERT_EQ (store->peer.count (transaction), 0);
	}
}

TEST (block_store, endpoint_key_byte_order)
{
	boost::asio::ip::address_v6 address (boost::asio::ip::make_address_v6 ("::ffff:127.0.0.1"));
	uint16_t port = 100;
	nano::endpoint_key endpoint_key (address.to_bytes (), port);

	// The key is stored as its memory, which a database value views
	nano::store::db_val const value{ endpoint_key };
	std::vector<uint8_t> const bytes{ value.span_view.begin (), value.span_view.end () };

	// This checks that the endpoint is serialized as expected, with a size
	// of 18 bytes (16 for ipv6 address and 2 for port), both in network byte order.
	ASSERT_EQ (bytes.size (), 18);
	ASSERT_EQ (bytes[10], 0xff);
	ASSERT_EQ (bytes[11], 0xff);
	ASSERT_EQ (bytes[12], 127);
	ASSERT_EQ (bytes[bytes.size () - 2], 0);
	ASSERT_EQ (bytes.back (), 100);

	// Read the same bytes back as a key
	auto const endpoint_key1 = static_cast<nano::endpoint_key> (nano::store::db_val{ std::span<uint8_t const>{ bytes } });

	// This should be in network bytes order
	ASSERT_EQ (address.to_bytes (), endpoint_key1.address_bytes ());

	// This should be in host byte order
	ASSERT_EQ (port, endpoint_key1.port ());
}

TEST (block_store, online_weight)
{
	auto store = nano::test::make_store ();
	{
		auto transaction (store->tx_begin_write ());
		ASSERT_EQ (0, store->online_weight.count (transaction));
		ASSERT_EQ (store->online_weight.end (transaction), store->online_weight.begin (transaction));
		ASSERT_EQ (store->online_weight.rend (transaction), store->online_weight.rbegin (transaction));
		store->online_weight.put (transaction, 1, 2);
		store->online_weight.put (transaction, 3, 4);
	}
	{
		auto transaction (store->tx_begin_write ());
		ASSERT_EQ (2, store->online_weight.count (transaction));
		auto item (store->online_weight.begin (transaction));
		ASSERT_NE (store->online_weight.end (transaction), item);
		ASSERT_EQ (1, item->first);
		ASSERT_EQ (2, item->second.number ());
		auto item_last (store->online_weight.rbegin (transaction));
		ASSERT_NE (store->online_weight.rend (transaction), item_last);
		ASSERT_EQ (3, item_last->first);
		ASSERT_EQ (4, item_last->second.number ());
		store->online_weight.del (transaction, 1);
		ASSERT_EQ (1, store->online_weight.count (transaction));
		ASSERT_EQ (*store->online_weight.begin (transaction), *store->online_weight.rbegin (transaction));
		store->online_weight.del (transaction, 3);
	}
	auto transaction (store->tx_begin_read ());
	ASSERT_EQ (0, store->online_weight.count (transaction));
	ASSERT_EQ (store->online_weight.end (transaction), store->online_weight.begin (transaction));
	ASSERT_EQ (store->online_weight.rend (transaction), store->online_weight.rbegin (transaction));
}

TEST (block_store, pruned_blocks)
{
	auto store = nano::test::make_store ();

	nano::keypair key1;
	nano::block_builder builder;
	auto block1 = builder
				  .open ()
				  .source (0)
				  .representative (1)
				  .account (key1.pub)
				  .sign (key1.prv, key1.pub)
				  .work (0)
				  .build ();
	auto hash1 (block1->hash ());
	{
		auto transaction (store->tx_begin_write ());

		// Confirm that the store is empty
		ASSERT_FALSE (store->pruned.exists (transaction, hash1));
		ASSERT_EQ (store->pruned.count (transaction), 0);

		// Add one
		store->pruned.put (transaction, hash1);
		ASSERT_TRUE (store->pruned.exists (transaction, hash1));
	}

	// Confirm that it can be found
	ASSERT_EQ (store->pruned.count (store->tx_begin_read ()), 1);

	// Add another one and check that it (and the existing one) can be found
	auto block2 = builder
				  .open ()
				  .source (1)
				  .representative (2)
				  .account (key1.pub)
				  .sign (key1.prv, key1.pub)
				  .work (0)
				  .build ();
	block2->sideband_set ({});
	auto hash2 (block2->hash ());
	{
		auto transaction (store->tx_begin_write ());
		store->pruned.put (transaction, hash2);
		ASSERT_TRUE (store->pruned.exists (transaction, hash2)); // Check new pruned hash is here
		ASSERT_FALSE (store->block.exists (transaction, hash2));
		ASSERT_TRUE (store->pruned.exists (transaction, hash1)); // Check first pruned hash is still here
		ASSERT_FALSE (store->block.exists (transaction, hash1));
	}

	ASSERT_EQ (store->pruned.count (store->tx_begin_read ()), 2);

	// Delete the first one
	{
		auto transaction (store->tx_begin_write ());
		store->pruned.del (transaction, hash2);
		ASSERT_FALSE (store->pruned.exists (transaction, hash2)); // Confirm it no longer exists
		ASSERT_FALSE (store->block.exists (transaction, hash2)); // true for block_exists
		store->block.put (transaction, hash2, *block2); // Add corresponding block
		ASSERT_TRUE (store->block.exists (transaction, hash2));
		ASSERT_TRUE (store->pruned.exists (transaction, hash1)); // Check first pruned hash is still here
		ASSERT_FALSE (store->block.exists (transaction, hash1));
	}

	ASSERT_EQ (store->pruned.count (store->tx_begin_read ()), 1);

	// Delete original one
	{
		auto transaction (store->tx_begin_write ());
		store->pruned.del (transaction, hash1);
		ASSERT_FALSE (store->pruned.exists (transaction, hash1));
	}

	ASSERT_EQ (store->pruned.count (store->tx_begin_read ()), 0);
}

// Test various confirmation height values as well as clearing them
TEST (block_store, confirmation_height)
{
	auto path (nano::unique_path ());
	auto store = nano::test::make_store (path);

	nano::account account1{};
	nano::account account2{ 1 };
	nano::account account3{ 2 };
	nano::block_hash cemented_frontier1 (3);
	nano::block_hash cemented_frontier2 (4);
	nano::block_hash cemented_frontier3 (5);
	{
		auto transaction (store->tx_begin_write ());
		store->confirmation_height.put (transaction, account1, { 500, cemented_frontier1 });
		store->confirmation_height.put (transaction, account2, { std::numeric_limits<uint64_t>::max (), cemented_frontier2 });
		store->confirmation_height.put (transaction, account3, { 10, cemented_frontier3 });

		auto const confirmation_height_info1 = store->confirmation_height.get (transaction, account1);
		ASSERT_TRUE (confirmation_height_info1);
		ASSERT_EQ (confirmation_height_info1.value ().height, 500);
		ASSERT_EQ (confirmation_height_info1.value ().frontier, cemented_frontier1);
		auto const confirmation_height_info2 = store->confirmation_height.get (transaction, account2);
		ASSERT_TRUE (confirmation_height_info2);
		ASSERT_EQ (confirmation_height_info2.value ().height, std::numeric_limits<uint64_t>::max ());
		ASSERT_EQ (confirmation_height_info2.value ().frontier, cemented_frontier2);
		auto const confirmation_height_info3 = store->confirmation_height.get (transaction, account3);
		ASSERT_TRUE (confirmation_height_info3);
		ASSERT_EQ (confirmation_height_info3.value ().height, 10);
		ASSERT_EQ (confirmation_height_info3.value ().frontier, cemented_frontier3);
	}

	// Check clearing of confirmation heights
	store->confirmation_height.clear ();

	auto transaction (store->tx_begin_read ());
	ASSERT_TRUE (store->confirmation_height.empty (transaction));
	ASSERT_FALSE (store->confirmation_height.get (transaction, account1));
	ASSERT_FALSE (store->confirmation_height.get (transaction, account2));
	ASSERT_FALSE (store->confirmation_height.get (transaction, account3));
}

// Test various final vote values as well as clearing them
TEST (block_store, final_vote)
{
	auto path (nano::unique_path ());
	auto store = nano::test::make_store (path);

	auto qualified_root = nano::dev::genesis->qualified_root ();
	{
		auto transaction (store->tx_begin_write ());
		store->final_vote.put (transaction, qualified_root, nano::block_hash (2));
	}
	ASSERT_FALSE (store->final_vote.empty (store->tx_begin_read ()));
	store->final_vote.clear ();
	ASSERT_TRUE (store->final_vote.empty (store->tx_begin_read ()));
	{
		auto transaction (store->tx_begin_write ());
		store->final_vote.put (transaction, qualified_root, nano::block_hash (2));
	}
	ASSERT_FALSE (store->final_vote.empty (store->tx_begin_read ()));
	{
		auto transaction (store->tx_begin_write ());
		// Clearing with correct root should remove
		store->final_vote.del (transaction, qualified_root);
	}
	ASSERT_TRUE (store->final_vote.empty (store->tx_begin_read ()));
}

TEST (block_store, topo_key_round_trip)
{
	nano::topo_key key1{ 12345, nano::block_hash{ 42 } };
	nano::store::db_val val{ key1 };
	auto key2 = static_cast<nano::topo_key> (val);
	ASSERT_EQ (key1.topo_height, key2.topo_height);
	ASSERT_EQ (key1.hash, key2.hash);
	ASSERT_EQ (key1, key2);
}

// Lexicographic byte order must match numeric order of topo_height (big-endian encoding),
// otherwise DB-level forward iteration would not yield blocks in topological order.
TEST (block_store, topo_key_ordering)
{
	nano::topo_key a{ 1, nano::block_hash{ 100 } };
	nano::topo_key b{ 1, nano::block_hash{ 200 } };
	nano::topo_key c{ 2, nano::block_hash{ 50 } };
	ASSERT_LT (a, b);
	ASSERT_LT (a, c);
	ASSERT_LT (b, c);

	nano::store::db_val a_val{ a };
	nano::store::db_val b_val{ b };
	nano::store::db_val c_val{ c };
	auto bytes = [] (nano::store::db_val const & v) {
		return std::span<uint8_t const>{ static_cast<uint8_t const *> (v.data ()), v.size () };
	};
	ASSERT_TRUE (std::lexicographical_compare (bytes (a_val).begin (), bytes (a_val).end (), bytes (b_val).begin (), bytes (b_val).end ()));
	ASSERT_TRUE (std::lexicographical_compare (bytes (a_val).begin (), bytes (a_val).end (), bytes (c_val).begin (), bytes (c_val).end ()));
	ASSERT_TRUE (std::lexicographical_compare (bytes (b_val).begin (), bytes (b_val).end (), bytes (c_val).begin (), bytes (c_val).end ()));
}

TEST (block_store, topology_view_put_exists_del)
{
	auto store = nano::test::make_store ();
	nano::block_hash hash_a{ 100 };
	nano::block_hash hash_b{ 200 };

	{
		auto txn = store->tx_begin_read ();
		ASSERT_FALSE (store->topology.exists (txn, { 1, hash_a }));
		ASSERT_EQ (0, store->topology.count (txn));
	}
	{
		auto txn = store->tx_begin_write ();
		store->topology.put (txn, { 1, hash_a });
		store->topology.put (txn, { 2, hash_b });
	}
	{
		auto txn = store->tx_begin_read ();
		ASSERT_TRUE (store->topology.exists (txn, { 1, hash_a }));
		ASSERT_TRUE (store->topology.exists (txn, { 2, hash_b }));
		ASSERT_FALSE (store->topology.exists (txn, { 1, hash_b }));
		ASSERT_FALSE (store->topology.exists (txn, { 2, hash_a }));
		ASSERT_EQ (2, store->topology.count (txn));
	}
	{
		auto txn = store->tx_begin_write ();
		store->topology.del (txn, { 1, hash_a });
	}
	{
		auto txn = store->tx_begin_read ();
		ASSERT_FALSE (store->topology.exists (txn, { 1, hash_a }));
		ASSERT_TRUE (store->topology.exists (txn, { 2, hash_b }));
		ASSERT_EQ (1, store->topology.count (txn));
	}
}

// Deleting a non-existing key is a silent no-op
TEST (block_store, topology_view_del_nonexisting)
{
	auto store = nano::test::make_store ();
	nano::block_hash hash_a{ 100 };
	nano::block_hash hash_b{ 200 };

	// Empty table: del must not assert
	{
		auto txn = store->tx_begin_write ();
		store->topology.del (txn, { 1, hash_a });
	}
	{
		auto txn = store->tx_begin_read ();
		ASSERT_EQ (0, store->topology.count (txn));
	}

	// Populated table: del of an unrelated key leaves existing rows untouched
	{
		auto txn = store->tx_begin_write ();
		store->topology.put (txn, { 1, hash_a });
		store->topology.del (txn, { 1, hash_b }); // same height, different hash
		store->topology.del (txn, { 2, hash_a }); // different height, same hash
		store->topology.del (txn, { 99, nano::block_hash{ 999 } }); // unrelated key
	}
	{
		auto txn = store->tx_begin_read ();
		ASSERT_TRUE (store->topology.exists (txn, { 1, hash_a }));
		ASSERT_EQ (1, store->topology.count (txn));
	}

	// Deleting the same key twice is also a no-op on the second call
	{
		auto txn = store->tx_begin_write ();
		store->topology.del (txn, { 1, hash_a });
		store->topology.del (txn, { 1, hash_a });
	}
	{
		auto txn = store->tx_begin_read ();
		ASSERT_FALSE (store->topology.exists (txn, { 1, hash_a }));
		ASSERT_EQ (0, store->topology.count (txn));
	}
}

// Forward iteration must yield entries ordered by (topo_height, hash)
TEST (block_store, topology_view_iteration_ordered_by_topo_height)
{
	auto store = nano::test::make_store ();
	std::vector<nano::topo_key> inserted;
	inserted.emplace_back (3, nano::block_hash{ 50 });
	inserted.emplace_back (1, nano::block_hash{ 200 });
	inserted.emplace_back (2, nano::block_hash{ 30 });
	inserted.emplace_back (1, nano::block_hash{ 100 });
	inserted.emplace_back (2, nano::block_hash{ 500 });

	{
		auto txn = store->tx_begin_write ();
		for (auto const & key : inserted)
		{
			store->topology.put (txn, key);
		}
	}

	auto txn = store->tx_begin_read ();
	std::vector<nano::topo_key> seen;
	for (auto i = store->topology.begin (txn), end = store->topology.end (txn); i != end; ++i)
	{
		seen.push_back (i->first);
	}
	ASSERT_EQ (inserted.size (), seen.size ());
	ASSERT_TRUE (std::is_sorted (seen.begin (), seen.end ()));

	// `latest()` returns the last entry by full topo key, preserving the hash for restart orientation.
	ASSERT_EQ (nano::topo_key (3, nano::block_hash{ 50 }), store->topology.latest (txn));

	// Seeking to an exact (topo_height, hash) yields that entry first.
	auto seek = store->topology.begin (txn, nano::topo_key{ 2, nano::block_hash{ 30 } });
	ASSERT_EQ (nano::topo_key (2, nano::block_hash{ 30 }), seek->first);

	// Seeking to just `topo_height` lands on the first hash at that height.
	auto seek_height = store->topology.begin (txn, 2);
	ASSERT_EQ (2u, seek_height->first.topo_height);
	ASSERT_EQ (nano::block_hash{ 30 }, seek_height->first.hash);
}

// The topology crawler resolves find () by full (topo_height, hash) order, matching only an exact key
// and parking on the first key >= target, so precheck can test exact membership. Queries must be issued in ascending order (forward-only).
TEST (block_store, topology_view_crawl_find)
{
	auto store = nano::test::make_store ();
	{
		auto txn = store->tx_begin_write ();
		store->topology.put (txn, { 1, nano::block_hash{ 100 } });
		store->topology.put (txn, { 1, nano::block_hash{ 200 } }); // same height, larger hash
		store->topology.put (txn, { 2, nano::block_hash{ 50 } });
		store->topology.put (txn, { 5, nano::block_hash{ 10 } });
	}

	auto txn = store->tx_begin_read ();
	auto crawler = store->topology.crawl (txn);

	// Exact match returns the requested key
	auto const * found = crawler.find ({ 1, nano::block_hash{ 100 } });
	ASSERT_NE (found, nullptr);
	ASSERT_EQ (nano::topo_key (1, nano::block_hash{ 100 }), found->first);

	// Same height, larger hash resolves by full-key order (not by topo_height alone)
	found = crawler.find ({ 1, nano::block_hash{ 200 } });
	ASSERT_NE (found, nullptr);
	ASSERT_EQ (nano::topo_key (1, nano::block_hash{ 200 }), found->first);

	// A missing key is not found, and parks the crawler on the next present key >= target
	ASSERT_EQ (crawler.find ({ 1, nano::block_hash{ 250 } }), nullptr);
	ASSERT_EQ (nano::topo_key (2, nano::block_hash{ 50 }), crawler.key ());

	// A key past the last present one is not found and exhausts the crawler
	ASSERT_EQ (crawler.find ({ 9, nano::block_hash{ 0 } }), nullptr);
	ASSERT_FALSE (crawler);
}

// Mirrors precheck: a single forward crawl tests a sorted query list for membership, including a band
// wider than the crawler's sequential window so the seek fallback (not just sequential advance) is exercised.
TEST (block_store, topology_view_crawl_membership_scan)
{
	auto store = nano::test::make_store ();
	constexpr uint64_t window = nano::store::crawler<nano::store::ledger::topology_view, nano::store::read_transaction>::sequential_attempts;

	{
		auto txn = store->tx_begin_write ();
		store->topology.put (txn, { 1, nano::block_hash{ 1 } });
		// Contiguous band at height 2, wider than the sequential window, so skipping across it must fall back to a seek
		for (uint64_t h = 0; h < window * 2; ++h)
		{
			store->topology.put (txn, { 2, nano::block_hash{ h } });
		}
		store->topology.put (txn, { 3, nano::block_hash{ 7 } });
	}

	// Ascending query list, present and absent interleaved
	std::vector<std::pair<nano::topo_key, bool>> queries{
		{ { 1, nano::block_hash{ 1 } }, true },
		{ { 1, nano::block_hash{ 2 } }, false }, // absent: nothing past hash 1 at height 1
		{ { 2, nano::block_hash{ 0 } }, true },
		{ { 2, nano::block_hash{ window * 2 - 1 } }, true }, // far side of the band -> seek fallback
		{ { 2, nano::block_hash{ window * 2 } }, false }, // absent: just past the band
		{ { 3, nano::block_hash{ 7 } }, true },
		{ { 9, nano::block_hash{ 0 } }, false }, // absent: past the end
	};

	auto txn = store->tx_begin_read ();
	auto crawler = store->topology.crawl (txn, queries.front ().first);
	for (auto const & [key, present] : queries)
	{
		bool const found = crawler.find (key) != nullptr;
		ASSERT_EQ (present, found) << "topo_height=" << key.topo_height << " hash=" << key.hash.to_string ();
	}
}

TEST (block_store, topology_view_clear)
{
	auto store = nano::test::make_store ();

	{
		auto txn = store->tx_begin_write ();
		store->topology.put (txn, { 1, nano::block_hash{ 1 } });
		store->topology.put (txn, { 2, nano::block_hash{ 2 } });
		store->topology.put (txn, { 3, nano::block_hash{ 3 } });
	}
	store->topology.clear ();
	{
		auto txn = store->tx_begin_read ();
		ASSERT_EQ (0, store->topology.count (txn));
		ASSERT_FALSE (store->topology.latest (txn).has_value ());
	}
}

TEST (block_store, topology_view_latest_empty)
{
	auto store = nano::test::make_store ();
	auto txn = store->tx_begin_read ();
	ASSERT_FALSE (store->topology.latest (txn).has_value ());
}

TEST (block_store, reset_renew_existing_transaction)
{
	auto store = nano::test::make_store ();

	nano::keypair key1;
	nano::block_builder builder;
	auto block = builder
				 .open ()
				 .source (0)
				 .representative (1)
				 .account (1)
				 .sign (nano::keypair ().prv, 0)
				 .work (0)
				 .build ();
	block->sideband_set ({});
	auto hash1 (block->hash ());
	auto read_transaction = store->tx_begin_read ();

	// Block shouldn't exist yet
	auto block_non_existing (store->block.get (read_transaction, hash1));
	ASSERT_EQ (nullptr, block_non_existing);

	// Release resources for the transaction
	read_transaction.reset ();

	// Write the block
	{
		auto write_transaction (store->tx_begin_write ());
		store->block.put (write_transaction, hash1, *block);
	}

	read_transaction.renew ();

	// Block should exist now
	auto block_existing (store->block.get (read_transaction, hash1));
	ASSERT_NE (nullptr, block_existing);
}

TEST (block_store, default_database_backend)
{
	auto backend = nano::default_database_backend ();

	auto store = nano::test::make_store ();

	auto vendor = store->get_vendor ();
	if (backend == nano::database_backend::rocksdb)
	{
		ASSERT_TRUE (vendor.find ("RocksDB") != std::string::npos);
	}
	else
	{
		ASSERT_TRUE (vendor.find ("LMDB") != std::string::npos);
	}
}

TEST (block_store, lmdb_bad_path)
{
	if (nano::default_database_backend () != nano::database_backend::lmdb)
	{
		GTEST_SKIP ();
	}

	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	auto db_path = path / "data.ldb";
	// Create a dummy file and make it inaccessible
	{
		std::ofstream stream (db_path.c_str ());
	}
	std::filesystem::permissions (db_path, std::filesystem::perms::none);
	ASSERT_THROW (nano::test::make_store (path), std::runtime_error);
	std::filesystem::permissions (db_path, std::filesystem::perms::all); // Cleanup
}

TEST (block_store, rocksdb_bad_path)
{
	if (nano::default_database_backend () != nano::database_backend::rocksdb)
	{
		GTEST_SKIP ();
	}

	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	auto db_path = path / "rocksdb";
	// Create a file where RocksDB expects a directory
	{
		std::ofstream stream (db_path.c_str ());
	}
	ASSERT_THROW (nano::test::make_store (path), std::runtime_error);
}

// This test ensures the tombstone_count is increased when there is a delete.
// The tombstone_count is part of a flush logic bound to the way RocksDB is used by the node.
TEST (block_store, rocksdb_tombstone_count)
{
	if (nano::default_database_backend () != nano::database_backend::rocksdb)
	{
		GTEST_SKIP ();
	}

	nano::logger logger;
	nano::stats stats{ logger };
	auto path = nano::unique_path () / "rocksdb";
	nano::rocksdb_config config{};

	// Create backend directly and keep pointer for tombstone access
	auto backend = std::make_unique<nano::store::rocksdb::backend_rocksdb> (path, config, logger);
	auto * rocksdb_backend = backend.get ();

	nano::store::ledger_store store (std::move (backend), nano::store::open_mode::read_write, stats, logger);

	auto tx = store.tx_begin_write ();
	nano::ledger::seed_genesis (store, tx, nano::dev::constants);

	nano::account account{ 1 };
	store.account.put (tx, account, nano::account_info{});

	// Verify account exists
	ASSERT_TRUE (store.account.exists (tx, account));
	ASSERT_EQ (rocksdb_backend->get_tombstone_map ().at (nano::store::table::accounts).num_since_last_flush.load (), 0);

	// Perform delete and check tombstone counter
	store.account.del (tx, account);
	ASSERT_EQ (rocksdb_backend->get_tombstone_map ().at (nano::store::table::accounts).num_since_last_flush.load (), 1);
}

TEST (block_store, meta_flags)
{
	auto store = nano::test::make_store ();
	auto const key = static_cast<nano::store::meta_key> (99);
	{
		auto txn = store->tx_begin_read ();
		ASSERT_FALSE (store->meta.get_flag (txn, key));
	}
	{
		auto txn = store->tx_begin_write ();
		store->meta.put_flag (txn, key, true);
	}
	{
		auto txn = store->tx_begin_read ();
		ASSERT_TRUE (store->meta.get_flag (txn, key));
	}
	{
		auto txn = store->tx_begin_write ();
		store->meta.put_flag (txn, key, false);
	}
	{
		auto txn = store->tx_begin_read ();
		ASSERT_FALSE (store->meta.get_flag (txn, key));
	}
}

/*
 * An account's record keeps its bytes in the database: head, representative and open block, the balance, the modified time and block count in the byte order of the machine, then the epoch; the version 22 record the upgrade to version 23 reads has the same layout
 */
TEST (block_store, account_info_known_answer)
{
	// An account with fields of different bytes, its modified time and block count of eight different bytes each
	nano::account_info const info{ nano::block_hash{ std::string (64, '1') }, nano::account{ std::string (64, '2') }, nano::block_hash{ std::string (64, '3') }, nano::amount{ 0x0102'0304'0506'0708 }, /* modified */ 0x1112'1314'1516'1718, /* block_count */ 0x2122'2324'2526'2728, nano::epoch::epoch_2 };
	auto const expected = std::string (64, '1') // head
	+ std::string (64, '2') // representative
	+ std::string (64, '3') // open block
	+ "00000000000000000102030405060708" // balance
	+ nano::test::to_hex (std::bit_cast<std::array<uint8_t, 8>> (info.modified)) // modified, in the byte order of the machine
	+ nano::test::to_hex (std::bit_cast<std::array<uint8_t, 8>> (info.block_count)) // block count, the same
	+ "04"; // epoch 2

	// The bytes the store writes for it
	ASSERT_EQ (expected, nano::test::to_hex (nano::store::db_val{ info }.span_view));

	// The same bytes read back as the same account, through the store's reader and through db_val
	auto const bytes = nano::test::from_hex (expected);
	nano::stream_reader stream{ bytes };
	nano::account_info const read{ stream };
	ASSERT_TRUE (stream.at_end ());
	ASSERT_EQ (info, read);
	ASSERT_EQ (info, static_cast<nano::account_info> (nano::store::db_val{ std::span<uint8_t const>{ bytes } }));

	// The version 22 record reads the same fields out of the same bytes
	auto const v22 = static_cast<nano::account_info_v22> (nano::store::db_val{ std::span<uint8_t const>{ bytes } });
	ASSERT_EQ (info.head, v22.head);
	ASSERT_EQ (info.representative, v22.representative);
	ASSERT_EQ (info.open_block, v22.open_block);
	ASSERT_EQ (info.balance, v22.balance);
	ASSERT_EQ (info.modified, v22.modified);
	ASSERT_EQ (info.block_count, v22.block_count);
	ASSERT_EQ (info.epoch_m, v22.epoch_m);
}

/*
 * A confirmation height keeps its bytes in the database: the height in the byte order of the machine, then the frontier
 */
TEST (block_store, confirmation_height_known_answer)
{
	// A height of eight different bytes and a frontier
	nano::confirmation_height_info const info{ 0x0102'0304'0506'0708, nano::block_hash{ std::string (64, '1') } };
	auto const expected = nano::test::to_hex (std::bit_cast<std::array<uint8_t, 8>> (info.height)) // height, in the byte order of the machine
	+ std::string (64, '1'); // frontier

	// The bytes the store writes for it
	ASSERT_EQ (expected, nano::test::to_hex (nano::store::db_val{ info }.span_view));

	// The same bytes read back as the same height and frontier
	auto const bytes = nano::test::from_hex (expected);
	auto const read = static_cast<nano::confirmation_height_info> (nano::store::db_val{ std::span<uint8_t const>{ bytes } });
	ASSERT_EQ (info.height, read.height);
	ASSERT_EQ (info.frontier, read.frontier);
}

/*
 * A receivable entry keeps its bytes in the database: the key is the account and the send block's hash, the value the source, the amount and the epoch
 */
TEST (block_store, pending_known_answer)
{
	// A key and a value of different bytes
	nano::pending_key const key{ nano::account{ std::string (64, '1') }, nano::block_hash{ std::string (64, '2') } };
	nano::pending_info const info{ nano::account{ std::string (64, '3') }, nano::amount{ 0x0102'0304'0506'0708 }, nano::epoch::epoch_1 };
	auto const key_hex = std::string (64, '1') + std::string (64, '2');
	auto const info_hex = std::string (64, '3') + "00000000000000000102030405060708" + "03";

	// The bytes the store writes for them
	ASSERT_EQ (key_hex, nano::test::to_hex (nano::store::db_val{ key }.span_view));
	ASSERT_EQ (info_hex, nano::test::to_hex (nano::store::db_val{ info }.span_view));

	// The same bytes read back as the same key and value, the value through the store's reader as well
	auto const key_bytes = nano::test::from_hex (key_hex);
	auto const info_bytes = nano::test::from_hex (info_hex);
	ASSERT_EQ (key, static_cast<nano::pending_key> (nano::store::db_val{ std::span<uint8_t const>{ key_bytes } }));
	ASSERT_EQ (info, static_cast<nano::pending_info> (nano::store::db_val{ std::span<uint8_t const>{ info_bytes } }));
	nano::stream_reader stream{ info_bytes };
	nano::pending_info const read{ stream };
	ASSERT_TRUE (stream.at_end ());
	ASSERT_EQ (info, read);
}

/*
 * The keys and the value of the extended indexes keep their bytes in the database: an account with a height in big endian, a representative with a weight and a delegator, an account with an amount and a send block, and a source with its epoch
 */
TEST (block_store, extended_index_known_answer)
{
	// One of each, with fields of different bytes
	nano::account_block_by_height_key const by_height{ nano::account{ std::string (64, '1') }, 0x0102'0304'0506'0708 };
	nano::account_delegator_by_weight_key const by_weight{ nano::account{ std::string (64, '2') }, nano::amount{ 0x1112'1314'1516'1718 }, nano::account{ std::string (64, '3') } };
	nano::account_receivable_by_amount_key const by_amount{ nano::account{ std::string (64, '4') }, nano::amount{ 0x2122'2324'2526'2728 }, nano::block_hash{ std::string (64, '5') } };
	nano::account_receivable_by_amount_info const receivable{ nano::account{ std::string (64, '6') }, nano::epoch::epoch_2 };
	auto const by_height_hex = std::string (64, '1') + "0102030405060708";
	auto const by_weight_hex = std::string (64, '2') + "00000000000000001112131415161718" + std::string (64, '3');
	auto const by_amount_hex = std::string (64, '4') + "00000000000000002122232425262728" + std::string (64, '5');
	auto const receivable_hex = std::string (64, '6') + "04";

	// The bytes the store writes for them
	ASSERT_EQ (by_height_hex, nano::test::to_hex (nano::store::db_val{ by_height }.span_view));
	ASSERT_EQ (by_weight_hex, nano::test::to_hex (nano::store::db_val{ by_weight }.span_view));
	ASSERT_EQ (by_amount_hex, nano::test::to_hex (nano::store::db_val{ by_amount }.span_view));
	ASSERT_EQ (receivable_hex, nano::test::to_hex (nano::store::db_val{ receivable }.span_view));

	// The same bytes read back as the same keys and value
	auto const by_height_bytes = nano::test::from_hex (by_height_hex);
	auto const by_weight_bytes = nano::test::from_hex (by_weight_hex);
	auto const by_amount_bytes = nano::test::from_hex (by_amount_hex);
	auto const receivable_bytes = nano::test::from_hex (receivable_hex);
	ASSERT_EQ (by_height, static_cast<nano::account_block_by_height_key> (nano::store::db_val{ std::span<uint8_t const>{ by_height_bytes } }));
	ASSERT_EQ (by_weight, static_cast<nano::account_delegator_by_weight_key> (nano::store::db_val{ std::span<uint8_t const>{ by_weight_bytes } }));
	ASSERT_EQ (by_amount, static_cast<nano::account_receivable_by_amount_key> (nano::store::db_val{ std::span<uint8_t const>{ by_amount_bytes } }));
	ASSERT_EQ (receivable, static_cast<nano::account_receivable_by_amount_info> (nano::store::db_val{ std::span<uint8_t const>{ receivable_bytes } }));
}

/*
 * An integer stored as a value of its own keeps its bytes in the database in big endian
 */
TEST (block_store, integer_known_answer)
{
	// An integer of eight different bytes, written and read back
	auto const bytes = nano::test::from_hex ("0102030405060708");
	ASSERT_EQ ("0102030405060708", nano::test::to_hex (nano::store::db_val{ uint64_t{ 0x0102'0304'0506'0708 } }.span_view));
	ASSERT_EQ (0x0102'0304'0506'0708, static_cast<uint64_t> (nano::store::db_val{ std::span<uint8_t const>{ bytes } }));
}

/*
 * A block's sideband keeps its bytes in the database: by block type the account, the height in big endian and the balance where the block lacks them, then the topological height and the timestamp in big endian, and for a state block the packed details and the source epoch
 */
TEST (block_store, sideband_known_answer)
{
	// A sideband with different bytes in every field, with the details of a send in epoch 1 and a source in epoch 2
	nano::block_sideband const sideband{ nano::account{ std::string (64, 'A') }, nano::amount{ 0x0102'0304'0506'0708 }, /* height */ 0x1112'1314'1516'1718, /* timestamp */ 0x2122'2324'2526'2728, nano::block_details{ nano::epoch::epoch_1, /* is_send */ true, /* is_receive */ false, /* is_epoch */ false }, nano::epoch::epoch_2, /* topo_height */ 0x3132'3334'3536'3738 };
	auto const account = std::string (64, 'A');
	auto const height = std::string{ "1112131415161718" };
	auto const balance = std::string{ "00000000000000000102030405060708" };
	auto const topo_height_and_timestamp = std::string{ "3132333435363738" } + "2122232425262728";
	auto const details_and_source_epoch = std::string{ "83" } + "04"; // epoch 1 in the low bits, the send flag in the top one, then epoch 2

	// Writes the sideband for a block type and compares its bytes, then reads them back with the fields the type leaves out at their defaults
	auto check = [&] (nano::block_type type, std::string const & expected) {
		SCOPED_TRACE (nano::to_string (type));
		std::vector<uint8_t> bytes;
		{
			nano::stream_writer stream;
			sideband.serialize (stream, type);
			bytes = stream.release ();
		}
		ASSERT_EQ (expected, nano::test::to_hex (bytes));
		ASSERT_EQ (nano::block_sideband::size (type), bytes.size ());

		nano::stream_reader stream{ bytes };
		nano::block_sideband const read{ stream, type };
		ASSERT_TRUE (stream.at_end ());
		ASSERT_EQ (nano::block_sideband::includes_account (type) ? sideband.account : nano::account{}, read.account);
		ASSERT_EQ (nano::block_sideband::includes_height (type) ? sideband.height : 1, read.height);
		ASSERT_EQ (nano::block_sideband::includes_balance (type) ? sideband.balance : nano::amount{ 0 }, read.balance);
		ASSERT_EQ (sideband.topo_height, read.topo_height);
		ASSERT_EQ (sideband.timestamp, read.timestamp);
		ASSERT_EQ (nano::block_sideband::includes_details (type) ? sideband.details : nano::block_details{}, read.details);
		ASSERT_EQ (nano::block_sideband::includes_details (type) ? sideband.source_epoch : nano::epoch::epoch_0, read.source_epoch);
	};

	// Each block type keeps the fields its block lacks
	check (nano::block_type::send, account + height + topo_height_and_timestamp);
	check (nano::block_type::receive, account + height + balance + topo_height_and_timestamp);
	check (nano::block_type::open, balance + topo_height_and_timestamp);
	check (nano::block_type::change, account + height + balance + topo_height_and_timestamp);
	check (nano::block_type::state, height + topo_height_and_timestamp + details_and_source_epoch);
}

/*
 * A sideband of database version 25, which the upgrade to version 26 reads, keeps its bytes: the successor, then the fields of the current layout without the topological height
 */
TEST (block_store, sideband_v25_known_answer)
{
	// A version 25 sideband with different bytes in every field, with the details of a send in epoch 1 and a source in epoch 2
	nano::block_sideband_v25 sideband;
	sideband.successor = nano::block_hash{ std::string (64, 'B') };
	sideband.account = nano::account{ std::string (64, 'A') };
	sideband.balance = nano::amount{ 0x0102'0304'0506'0708 };
	sideband.height = 0x1112'1314'1516'1718;
	sideband.timestamp = 0x2122'2324'2526'2728;
	sideband.details = nano::block_details{ nano::epoch::epoch_1, /* is_send */ true, /* is_receive */ false, /* is_epoch */ false };
	sideband.source_epoch = nano::epoch::epoch_2;
	auto const successor = std::string (64, 'B');
	auto const account = std::string (64, 'A');
	auto const height = std::string{ "1112131415161718" };
	auto const balance = std::string{ "00000000000000000102030405060708" };
	auto const timestamp = std::string{ "2122232425262728" };
	auto const details_and_source_epoch = std::string{ "83" } + "04"; // epoch 1 in the low bits, the send flag in the top one, then epoch 2

	// Writes the sideband for a block type and compares its bytes, then reads them back with the fields the type leaves out at their defaults
	auto check = [&] (nano::block_type type, std::string const & expected) {
		SCOPED_TRACE (nano::to_string (type));
		std::vector<uint8_t> bytes;
		{
			nano::stream_writer stream;
			sideband.serialize (stream, type);
			bytes = stream.release ();
		}
		ASSERT_EQ (expected, nano::test::to_hex (bytes));
		ASSERT_EQ (nano::block_sideband_v25::size (type), bytes.size ());

		nano::stream_reader stream{ bytes };
		nano::block_sideband_v25 const read{ stream, type };
		ASSERT_TRUE (stream.at_end ());
		ASSERT_EQ (sideband.successor, read.successor);
		ASSERT_EQ (nano::block_sideband::includes_account (type) ? sideband.account : nano::account{}, read.account);
		ASSERT_EQ (nano::block_sideband::includes_height (type) ? sideband.height : 1, read.height);
		ASSERT_EQ (nano::block_sideband::includes_balance (type) ? sideband.balance : nano::amount{ 0 }, read.balance);
		ASSERT_EQ (sideband.timestamp, read.timestamp);
		ASSERT_EQ (nano::block_sideband::includes_details (type) ? sideband.details : nano::block_details{}, read.details);
		ASSERT_EQ (nano::block_sideband::includes_details (type) ? sideband.source_epoch : nano::epoch::epoch_0, read.source_epoch);
	};

	// Each block type keeps the successor and the fields its block lacks
	check (nano::block_type::send, successor + account + height + timestamp);
	check (nano::block_type::receive, successor + account + height + balance + timestamp);
	check (nano::block_type::open, successor + balance + timestamp);
	check (nano::block_type::change, successor + account + height + balance + timestamp);
	check (nano::block_type::state, successor + height + timestamp + details_and_source_epoch);
}

/*
 * A block's details keep their byte in the database: the epoch in the low five bits, then the epoch flag, the receive flag and the send flag in the top three
 */
TEST (block_store, block_details_known_answer)
{
	// Writes the details and compares their byte, then reads it back as the same details
	auto check = [] (nano::block_details const & details, std::string const & expected) {
		std::vector<uint8_t> bytes;
		{
			nano::stream_writer stream;
			details.serialize (stream);
			bytes = stream.release ();
		}
		ASSERT_EQ (expected, nano::test::to_hex (bytes));

		nano::block_details read;
		nano::stream_reader stream{ bytes };
		read.deserialize (stream);
		ASSERT_EQ (details, read);
	};

	// A send in epoch 1, a receive in epoch 2, an epoch block in epoch 1 and a block with no flag in epoch 0
	check (nano::block_details{ nano::epoch::epoch_1, /* is_send */ true, /* is_receive */ false, /* is_epoch */ false }, "83");
	check (nano::block_details{ nano::epoch::epoch_2, /* is_send */ false, /* is_receive */ true, /* is_epoch */ false }, "44");
	check (nano::block_details{ nano::epoch::epoch_1, /* is_send */ false, /* is_receive */ false, /* is_epoch */ true }, "23");
	check (nano::block_details{ nano::epoch::epoch_0, /* is_send */ false, /* is_receive */ false, /* is_epoch */ false }, "02");
}

/*
 * Peers are found by when they were last seen, and a peer last seen exactly at either end of the range is inside it
 */
TEST (block_store, peers_find_outside)
{
	auto store = nano::test::make_store ();

	// One peer on each end of the range and one just beyond each end, told apart by their ports
	auto const address = boost::asio::ip::address_v6::loopback ().to_bytes ();
	{
		auto transaction = store->tx_begin_write ();
		store->peer.put (transaction, nano::endpoint_key{ address, 1 }, /* timestamp */ 99);
		store->peer.put (transaction, nano::endpoint_key{ address, 2 }, /* timestamp */ 100);
		store->peer.put (transaction, nano::endpoint_key{ address, 3 }, /* timestamp */ 200);
		store->peer.put (transaction, nano::endpoint_key{ address, 4 }, /* timestamp */ 201);
	}

	// Only the two beyond the ends are found
	auto const found = store->peer.find_outside (store->tx_begin_read (), /* from */ 100, /* to */ 200);
	ASSERT_EQ (2, found.size ());
	ASSERT_EQ (1, found[0].port ());
	ASSERT_EQ (4, found[1].port ());
}

/*
 * Ledgers from V26 and older hold peers with an empty value, which can be walked like any other and read as last seen at time zero
 */
TEST (block_store, peers_empty_value)
{
	auto store = nano::test::make_store ();

	// A peer stored the way those releases did it
	nano::endpoint_key const peer{ boost::asio::ip::address_v6::loopback ().to_bytes (), 1 };
	{
		auto transaction = store->tx_begin_write ();
		auto const status = store->backend.put (transaction, nano::store::table::peers, peer, nullptr);
		ASSERT_TRUE (store->backend.success (status));
	}

	// Walking the table gives its endpoint
	auto const transaction = store->tx_begin_read ();
	auto const it = store->peer.begin (transaction);
	ASSERT_FALSE (it.is_end ());
	ASSERT_EQ (1, it->first.port ());

	// It counts as last seen before any real time
	ASSERT_EQ (0, store->peer.get (transaction, peer));
	ASSERT_EQ (1, store->peer.find_outside (transaction, /* from */ 1, /* to */ 2).size ());
}

/*
 * A sideband cut short anywhere does not read, in the current layout and in the one of database version 25, for every block type
 */
TEST (block_store, sideband_truncated)
{
	// Writes a sideband for the block type, reads it whole, then at every length short of the whole
	auto check = [] (auto const & sideband, nano::block_type type) {
		using sideband_type = std::decay_t<decltype (sideband)>;
		SCOPED_TRACE (nano::to_string (type));
		std::vector<uint8_t> bytes;
		{
			nano::stream_writer stream;
			sideband.serialize (stream, type);
			bytes = stream.release ();
		}
		nano::stream_reader whole{ bytes };
		ASSERT_TRUE (nano::try_deserialize<sideband_type> (whole, type).has_value ());

		for (std::size_t length = 0; length < bytes.size (); ++length)
		{
			nano::stream_reader cut{ std::span{ bytes }.first (length) };
			ASSERT_FALSE (nano::try_deserialize<sideband_type> (cut, type).has_value ()) << length;
		}
	};

	for (auto const type : { nano::block_type::send, nano::block_type::receive, nano::block_type::open, nano::block_type::change, nano::block_type::state })
	{
		check (nano::block_sideband{}, type);
		check (nano::block_sideband_v25{}, type);
	}
}

/*
 * A stored value or key cut short anywhere does not read, while the bytes the store writes for it do
 */
TEST (block_store, stored_values_truncated)
{
	// Takes the bytes the store writes for the value, reads them whole, then at every length short of the whole
	auto check = [] (auto const & value) {
		using value_type = std::decay_t<decltype (value)>;
		nano::store::db_val const stored{ value };
		auto const bytes = stored.span_view;
		nano::stream_reader whole{ bytes };
		auto const read = nano::try_deserialize<value_type> (whole);
		ASSERT_TRUE (read.has_value ());
		ASSERT_TRUE (value == read.value ());
		ASSERT_TRUE (whole.at_end ());

		for (std::size_t length = 0; length < bytes.size (); ++length)
		{
			nano::stream_reader cut{ bytes.first (length) };
			ASSERT_FALSE (nano::try_deserialize<value_type> (cut).has_value ()) << length;
		}
	};

	// The accounts, pending and confirmation height tables, and the keys of the topological index
	check (nano::account_info{ nano::block_hash{ 1 }, nano::account{ 2 }, nano::block_hash{ 3 }, nano::amount{ 4 }, /* modified */ 5, /* block_count */ 6, nano::epoch::epoch_1 });
	check (nano::pending_info{ nano::account{ 1 }, nano::amount{ 2 }, nano::epoch::epoch_1 });
	check (nano::confirmation_height_info{ /* height */ 1, nano::block_hash{ 2 } });
	check (nano::topo_key{ /* topo_height */ 1, nano::block_hash{ 2 } });

	// The extended indexes
	check (nano::account_block_by_height_key{ nano::account{ 1 }, /* height */ 2 });
	check (nano::account_delegator_by_weight_key{ nano::account{ 1 }, nano::amount{ 2 }, nano::account{ 3 } });
	check (nano::account_receivable_by_amount_key{ nano::account{ 1 }, nano::amount{ 2 }, nano::block_hash{ 3 } });
	check (nano::account_receivable_by_amount_info{ nano::account{ 1 }, nano::epoch::epoch_1 });
}
