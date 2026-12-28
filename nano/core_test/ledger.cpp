#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/threading.hpp>
#include <nano/node/active_elections.hpp>
#include <nano/node/backlog_scan.hpp>
#include <nano/node/block_processor.hpp>
#include <nano/node/election.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/scheduler/component.hpp>
#include <nano/node/scheduler/priority.hpp>
#include <nano/node/transport/inproc.hpp>
#include <nano/node/unchecked_map.hpp>
#include <nano/node/vote_processor.hpp>
#include <nano/node/vote_router.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/secure/ledger_set_cemented.hpp>
#include <nano/secure/vote.hpp>
#include <nano/store/ledger/account.hpp>
#include <nano/store/ledger/block.hpp>
#include <nano/store/ledger/confirmation_height.hpp>
#include <nano/store/ledger/final_vote.hpp>
#include <nano/store/ledger/online_weight.hpp>
#include <nano/store/ledger/peer.hpp>
#include <nano/store/ledger/pending.hpp>
#include <nano/store/ledger/pruned.hpp>
#include <nano/store/ledger/rep_weight.hpp>
#include <nano/store/ledger/topology.hpp>
#include <nano/store/ledger/version.hpp>
#include <nano/store/lmdb/backend_lmdb.hpp>
#include <nano/store/rocksdb/backend_rocksdb.hpp>
#include <nano/test_common/hooked_backend.hpp>
#include <nano/test_common/ledger_context.hpp>
#include <nano/test_common/make_store.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>
#include <nano/weights/bootstrap_weights.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <latch>
#include <limits>
#include <map>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

// Init returns an error if it can't open files at the path
TEST (ledger, construct)
{
	auto ctx = nano::test::ledger_empty ();
}

// Ledger can be initialized and returns a basic query for an empty account
TEST (ledger, empty)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_read ();
	nano::account account;
	auto balance (ledger.any.account_balance (transaction, account));
	ASSERT_FALSE (balance);
}

// Ledger can be initialized and returns a basic query for an empty account
TEST (ledger, confirmed_unconfirmed_view)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & unconfirmed = ledger;
	auto & cemented = ledger.cemented;
}

// Genesis account should have the max balance on empty initialization
TEST (ledger, genesis_balance)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto balance = ledger.any.account_balance (transaction, nano::dev::genesis_key.pub);
	ASSERT_EQ (nano::dev::constants.genesis_amount, balance);
	auto info = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info);
	ASSERT_EQ (1, ledger.account_count ());
	// Frontier time should have been updated when genesis balance was added
	ASSERT_GE (nano::seconds_since_epoch (), info->modified);
	ASSERT_LT (nano::seconds_since_epoch () - info->modified, 10);
	// Genesis block should be confirmed by default
	auto const confirmation_height_info = store.confirmation_height.get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (confirmation_height_info);
	ASSERT_EQ (confirmation_height_info.value ().height, 1);
	ASSERT_EQ (confirmation_height_info.value ().frontier, nano::dev::genesis->hash ());
}

TEST (ledger, process_modifies_sideband)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (ledger.tx_begin_write (), send1));
	ASSERT_EQ (send1->sideband ().timestamp, ledger.any.block_get (ledger.tx_begin_read (), send1->hash ())->sideband ().timestamp);
}

// Create a send block and publish it.
TEST (ledger, process_send)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	auto info1 = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info1);
	nano::keypair key2;
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (info1->head)
				.destination (key2.pub)
				.balance (50)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (info1->head))
				.build ();
	nano::block_hash hash1 = send->hash ();
	ASSERT_EQ (1, info1->block_count);
	// This was a valid block, it should progress.
	auto return1 = ledger.process (transaction, send);
	ASSERT_EQ (nano::block_status::progress, return1);
	ASSERT_EQ (nano::dev::genesis_key.pub, send->sideband ().account);
	ASSERT_EQ (2, send->sideband ().height);
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, ledger.any.block_amount (transaction, hash1));
	ASSERT_EQ (nano::dev::genesis_key.pub, send->account ());
	ASSERT_EQ (50, ledger.any.account_balance (transaction, nano::dev::genesis_key.pub).value ().number ());
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, ledger.account_receivable (transaction, key2.pub));
	auto info2 = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info2);
	ASSERT_EQ (2, info2->block_count);
	auto latest6 = ledger.any.block_get (transaction, info2->head);
	ASSERT_NE (nullptr, latest6);
	auto latest7 = dynamic_cast<nano::send_block *> (latest6.get ());
	ASSERT_NE (nullptr, latest7);
	ASSERT_EQ (*send, *latest7);
	// Create an open block opening an account accepting the send we just created
	auto open = builder
				.open ()
				.source (hash1)
				.representative (key2.pub)
				.account (key2.pub)
				.sign (key2.prv, key2.pub)
				.work (*pool.generate (key2.pub))
				.build ();
	nano::block_hash hash2 (open->hash ());
	// This was a valid block, it should progress.
	auto return2 = ledger.process (transaction, open);
	ASSERT_EQ (nano::block_status::progress, return2);
	ASSERT_EQ (key2.pub, open->sideband ().account);
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, open->sideband ().balance.number ());
	ASSERT_EQ (1, open->sideband ().height);
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, ledger.any.block_amount (transaction, hash2));
	ASSERT_EQ (nano::block_status::progress, return2);
	ASSERT_EQ (key2.pub, open->account ());
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, ledger.any.block_amount (transaction, hash2));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, ledger.any.account_balance (transaction, key2.pub));
	ASSERT_EQ (0, ledger.account_receivable (transaction, key2.pub));
	ASSERT_EQ (50, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, ledger.weight (key2.pub));
	auto info3 = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info3);
	auto latest2 = ledger.any.block_get (transaction, info3->head);
	ASSERT_NE (nullptr, latest2);
	auto latest3 = dynamic_cast<nano::send_block *> (latest2.get ());
	ASSERT_NE (nullptr, latest3);
	ASSERT_EQ (*send, *latest3);
	auto info4 = ledger.any.account_get (transaction, key2.pub);
	ASSERT_TRUE (info4);
	auto latest4 = ledger.any.block_get (transaction, info4->head);
	ASSERT_NE (nullptr, latest4);
	auto latest5 = dynamic_cast<nano::open_block *> (latest4.get ());
	ASSERT_NE (nullptr, latest5);
	ASSERT_EQ (*open, *latest5);
	ASSERT_FALSE (ledger.rollback (transaction, hash2));
	auto info5 = ledger.any.account_get (transaction, key2.pub);
	ASSERT_FALSE (info5);
	auto pending1 = ledger.any.pending_get (transaction, nano::pending_key (key2.pub, hash1));
	ASSERT_TRUE (pending1);
	ASSERT_EQ (nano::dev::genesis_key.pub, pending1->source);
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, pending1->amount.number ());
	ASSERT_FALSE (ledger.any.account_balance (transaction, key2.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, ledger.account_receivable (transaction, key2.pub));
	ASSERT_EQ (50, ledger.any.account_balance (transaction, nano::dev::genesis_key.pub).value ().number ());
	ASSERT_EQ (50, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, ledger.weight (key2.pub));
	auto info6 = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info6);
	ASSERT_EQ (hash1, info6->head);
	ASSERT_FALSE (ledger.rollback (transaction, info6->head));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (nano::dev::genesis_key.pub));
	auto info7 = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info7);
	ASSERT_EQ (1, info7->block_count);
	ASSERT_EQ (info1->head, info7->head);
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key (key2.pub, hash1)));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.any.account_balance (transaction, nano::dev::genesis_key.pub).value ().number ());
	ASSERT_EQ (0, ledger.account_receivable (transaction, key2.pub));
	ASSERT_EQ (store.account.count (transaction), ledger.account_count ());
}

TEST (ledger, process_receive)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	auto info1 = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info1);
	nano::keypair key2;
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (info1->head)
				.destination (key2.pub)
				.balance (50)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (info1->head))
				.build ();
	nano::block_hash hash1 (send->hash ());
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
	nano::keypair key3;
	auto open = builder
				.open ()
				.source (hash1)
				.representative (key3.pub)
				.account (key2.pub)
				.sign (key2.prv, key2.pub)
				.work (*pool.generate (key2.pub))
				.build ();
	nano::block_hash hash2 (open->hash ());
	auto return1 = ledger.process (transaction, open);
	ASSERT_EQ (nano::block_status::progress, return1);
	ASSERT_EQ (key2.pub, open->account ());
	ASSERT_EQ (key2.pub, open->sideband ().account);
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, open->sideband ().balance.number ());
	ASSERT_EQ (1, open->sideband ().height);
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, ledger.any.block_amount (transaction, hash2));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, ledger.weight (key3.pub));
	auto send2 = builder
				 .send ()
				 .previous (hash1)
				 .destination (key2.pub)
				 .balance (25)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (hash1))
				 .build ();
	nano::block_hash hash3 = send2->hash ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	auto receive = builder
				   .receive ()
				   .previous (hash2)
				   .source (hash3)
				   .sign (key2.prv, key2.pub)
				   .work (*pool.generate (hash2))
				   .build ();
	auto hash4 = receive->hash ();
	auto return2 = ledger.process (transaction, receive);
	ASSERT_EQ (key2.pub, receive->sideband ().account);
	ASSERT_EQ (nano::dev::constants.genesis_amount - 25, receive->sideband ().balance.number ());
	ASSERT_EQ (2, receive->sideband ().height);
	ASSERT_EQ (25, ledger.any.block_amount (transaction, hash4).value ().number ());
	ASSERT_EQ (nano::block_status::progress, return2);
	ASSERT_EQ (key2.pub, receive->account ());
	ASSERT_EQ (hash4, ledger.any.account_head (transaction, key2.pub));
	ASSERT_EQ (25, ledger.any.account_balance (transaction, nano::dev::genesis_key.pub).value ().number ());
	ASSERT_EQ (0, ledger.account_receivable (transaction, key2.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 25, ledger.any.account_balance (transaction, key2.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 25, ledger.weight (key3.pub));
	ASSERT_FALSE (ledger.rollback (transaction, hash4));
	ASSERT_FALSE (ledger.any.block_successor (transaction, hash2));
	ASSERT_EQ (25, ledger.any.account_balance (transaction, nano::dev::genesis_key.pub).value ().number ());
	ASSERT_EQ (25, ledger.account_receivable (transaction, key2.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, ledger.any.account_balance (transaction, key2.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, ledger.weight (key3.pub));
	ASSERT_EQ (hash2, ledger.any.account_head (transaction, key2.pub));
	auto pending1 = ledger.any.pending_get (transaction, nano::pending_key (key2.pub, hash3));
	ASSERT_TRUE (pending1);
	ASSERT_EQ (nano::dev::genesis_key.pub, pending1->source);
	ASSERT_EQ (25, pending1->amount.number ());
	ASSERT_EQ (store.account.count (transaction), ledger.account_count ());
}

TEST (ledger, rollback_receiver)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	auto info1 = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info1);
	nano::keypair key2;
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (info1->head)
				.destination (key2.pub)
				.balance (50)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (info1->head))
				.build ();
	nano::block_hash hash1 (send->hash ());
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
	nano::keypair key3;
	auto open = builder
				.open ()
				.source (hash1)
				.representative (key3.pub)
				.account (key2.pub)
				.sign (key2.prv, key2.pub)
				.work (*pool.generate (key2.pub))
				.build ();
	nano::block_hash hash2 (open->hash ());
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));
	ASSERT_EQ (hash2, ledger.any.account_head (transaction, key2.pub));
	ASSERT_EQ (50, ledger.any.account_balance (transaction, nano::dev::genesis_key.pub).value ().number ());
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, ledger.any.account_balance (transaction, key2.pub));
	ASSERT_EQ (50, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, ledger.weight (key2.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, ledger.weight (key3.pub));
	ASSERT_FALSE (ledger.rollback (transaction, hash1));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.any.account_balance (transaction, nano::dev::genesis_key.pub));
	ASSERT_FALSE (ledger.any.account_balance (transaction, key2.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, ledger.weight (key2.pub));
	ASSERT_EQ (0, ledger.weight (key3.pub));
	ASSERT_FALSE (ledger.any.account_get (transaction, key2.pub));
	ASSERT_EQ (store.account.count (transaction), ledger.account_count ());
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key{ key2.pub, hash1 }));
}

TEST (ledger, receive_rollback)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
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
	ASSERT_FALSE (ledger.rollback (transaction, receive->hash ()));
}

TEST (ledger, process_duplicate)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	auto info1 = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info1);
	nano::keypair key2;
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (info1->head)
				.destination (key2.pub)
				.balance (50)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (info1->head))
				.build ();
	nano::block_hash hash1 (send->hash ());
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
	ASSERT_EQ (nano::block_status::old, ledger.process (transaction, send));
	auto open = builder
				.open ()
				.source (hash1)
				.representative (1)
				.account (key2.pub)
				.sign (key2.prv, key2.pub)
				.work (*pool.generate (key2.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));
	ASSERT_EQ (nano::block_status::old, ledger.process (transaction, open));
}

TEST (ledger, representative_genesis)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto latest = ledger.any.account_head (transaction, nano::dev::genesis_key.pub);
	ASSERT_FALSE (latest.is_zero ());
	ASSERT_EQ (nano::dev::genesis->hash (), ledger.representative_block (transaction, latest));
}

/*
 * A fresh ledger delegates the whole supply to the genesis representative.
 */
TEST (ledger, weight)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();

	// The genesis account opens as its own representative with the whole supply
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (nano::dev::genesis_key.pub));
}

/*
 * The batch read answers every requested representative from the same source as the single read.
 * With the bootstrap height reached it reads the cache: delegated weights come back exactly, unknown reps and the zero account come back as zero.
 * Before that it reads the preconfigured bootstrap weights and ignores the cache entirely, and it switches back to the cache once the height is reached.
 */
TEST (ledger, weights)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	nano::keypair key1, key2, rep1, rep2, unknown;
	nano::uint128_t const amount1{ 1000 };
	nano::uint128_t const amount2{ 500 };

	// Delegate part of the genesis balance to two representatives
	nano::block_builder builder;
	auto send1 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - amount1)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto open1 = builder.state ()
				 .account (key1.pub)
				 .previous (0)
				 .representative (rep1.pub)
				 .balance (amount1)
				 .link (send1->hash ())
				 .sign (key1.prv, key1.pub)
				 .work (*pool.generate (key1.pub))
				 .build ();
	auto send2 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - amount1 - amount2)
				 .link (key2.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	auto open2 = builder.state ()
				 .account (key2.pub)
				 .previous (0)
				 .representative (rep2.pub)
				 .balance (amount2)
				 .link (send2->hash ())
				 .sign (key2.prv, key2.pub)
				 .work (*pool.generate (key2.pub))
				 .build ();
	{
		auto transaction = ledger.tx_begin_write ();
		for (auto const & block : { send1, open1, send2, open2 })
		{
			ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block));
		}
	}

	std::vector<nano::account> const reps{ nano::dev::genesis_key.pub, rep1.pub, rep2.pub, unknown.pub, 0 };

	// Cached weights agree with the single read and with the database for every requested rep
	ASSERT_TRUE (ledger.bootstrap_height_reached ());
	{
		auto weights = ledger.weights (reps);
		ASSERT_EQ (reps.size (), weights.size ());
		ASSERT_EQ (nano::dev::constants.genesis_amount - amount1 - amount2, weights.at (nano::dev::genesis_key.pub));
		ASSERT_EQ (amount1, weights.at (rep1.pub));
		ASSERT_EQ (amount2, weights.at (rep2.pub));
		ASSERT_EQ (0, weights.at (unknown.pub));
		ASSERT_EQ (0, weights.at (0));

		auto transaction = ledger.tx_begin_read ();
		for (auto const & rep : reps)
		{
			ASSERT_EQ (ledger.weight (rep), weights.at (rep));
			ASSERT_EQ (ledger.weight_exact (transaction, rep), weights.at (rep));
		}
	}

	// Duplicates collapse, an empty request yields an empty result
	ASSERT_EQ (1, ledger.weights (std::vector<nano::account>{ rep1.pub, rep1.pub }).size ());
	ASSERT_TRUE (ledger.weights (std::vector<nano::account>{}).empty ());

	// The positional form answers slot by slot: a repeated rep is answered every time and whatever a slot held is overwritten
	{
		std::vector<nano::account> const positional_reps{ rep1.pub, unknown.pub, rep1.pub, rep2.pub, 0 };
		std::vector<nano::uint128_t> positional (positional_reps.size (), 123);
		ledger.weights (positional_reps, positional);
		ASSERT_EQ ((std::vector<nano::uint128_t>{ amount1, 0, amount1, amount2, 0 }), positional);
	}

	// Bootstrap weights replace the cache entirely: a preconfigured rep is answered from the table even where the ledger disagrees, and a rep known only to the ledger reads zero
	nano::keypair rep_bootstrap;
	ledger.bootstrap_weights.max_blocks = ledger.block_count () + 1;
	ledger.bootstrap_weights.representatives[rep1.pub] = 42;
	ledger.bootstrap_weights.representatives[rep_bootstrap.pub] = 7;
	ASSERT_FALSE (ledger.bootstrap_height_reached ());
	{
		std::vector<nano::account> const bootstrap_reps{ nano::dev::genesis_key.pub, rep1.pub, rep2.pub, rep_bootstrap.pub, unknown.pub };
		auto weights = ledger.weights (bootstrap_reps);
		ASSERT_EQ (bootstrap_reps.size (), weights.size ());
		ASSERT_EQ (0, weights.at (nano::dev::genesis_key.pub));
		ASSERT_EQ (42, weights.at (rep1.pub));
		ASSERT_EQ (0, weights.at (rep2.pub));
		ASSERT_EQ (7, weights.at (rep_bootstrap.pub));
		ASSERT_EQ (0, weights.at (unknown.pub));
		for (auto const & rep : bootstrap_reps)
		{
			ASSERT_EQ (ledger.weight (rep), weights.at (rep));
		}

		// The positional form reads the same table
		std::vector<nano::uint128_t> positional (bootstrap_reps.size (), 123);
		ledger.weights (bootstrap_reps, positional);
		for (size_t index = 0; index < bootstrap_reps.size (); ++index)
		{
			ASSERT_EQ (weights.at (bootstrap_reps[index]), positional[index]);
		}

		// The exact database weights are untouched by the bootstrap table
		auto transaction = ledger.tx_begin_read ();
		ASSERT_EQ (amount1, ledger.weight_exact (transaction, rep1.pub));
		ASSERT_EQ (amount2, ledger.weight_exact (transaction, rep2.pub));
		ASSERT_EQ (0, ledger.weight_exact (transaction, rep_bootstrap.pub));
	}

	// Reaching the bootstrap height switches the batch read back to the cache
	auto send3 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send2->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - amount1 - amount2 - 1)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send2->hash ()))
				 .build ();
	{
		auto transaction = ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send3));
	}
	ASSERT_TRUE (ledger.bootstrap_height_reached ());
	{
		auto weights = ledger.weights (reps);
		ASSERT_EQ (nano::dev::constants.genesis_amount - amount1 - amount2 - 1, weights.at (nano::dev::genesis_key.pub));
		ASSERT_EQ (amount1, weights.at (rep1.pub));
		ASSERT_EQ (amount2, weights.at (rep2.pub));
		ASSERT_EQ (0, weights.at (unknown.pub));
	}
}

/*
 * The cache minimum applies to the batch read exactly as to the single read: a representative below it reads zero from the cache while the database still holds its exact weight.
 */
TEST (ledger, weights_min_rep_weight)
{
	nano::uint128_t const min_weight{ 100 };
	auto ctx = nano::test::ledger_empty ({ .min_rep_weight = min_weight });
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	nano::keypair key1, key2, rep_below, rep_at;

	// One representative lands just below the minimum, the other exactly on it
	nano::block_builder builder;
	auto send1 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - (min_weight - 1))
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto open1 = builder.state ()
				 .account (key1.pub)
				 .previous (0)
				 .representative (rep_below.pub)
				 .balance (min_weight - 1)
				 .link (send1->hash ())
				 .sign (key1.prv, key1.pub)
				 .work (*pool.generate (key1.pub))
				 .build ();
	auto send2 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - (min_weight - 1) - min_weight)
				 .link (key2.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	auto open2 = builder.state ()
				 .account (key2.pub)
				 .previous (0)
				 .representative (rep_at.pub)
				 .balance (min_weight)
				 .link (send2->hash ())
				 .sign (key2.prv, key2.pub)
				 .work (*pool.generate (key2.pub))
				 .build ();
	{
		auto transaction = ledger.tx_begin_write ();
		for (auto const & block : { send1, open1, send2, open2 })
		{
			ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block));
		}
	}

	std::vector<nano::account> const reps{ nano::dev::genesis_key.pub, rep_below.pub, rep_at.pub };
	auto weights = ledger.weights (reps);
	ASSERT_EQ (reps.size (), weights.size ());
	ASSERT_EQ (0, weights.at (rep_below.pub));
	ASSERT_EQ (min_weight, weights.at (rep_at.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - (min_weight - 1) - min_weight, weights.at (nano::dev::genesis_key.pub));
	for (auto const & rep : reps)
	{
		ASSERT_EQ (ledger.weight (rep), weights.at (rep));
	}

	// The database keeps the exact weight of the rep the cache drops
	auto transaction = ledger.tx_begin_read ();
	ASSERT_EQ (min_weight - 1, ledger.weight_exact (transaction, rep_below.pub));
	ASSERT_EQ (min_weight, ledger.weight_exact (transaction, rep_at.pub));
}

/*
 * Until the ledger reaches the bootstrap height, the single read and the whole-cache snapshot answer from the preconfigured bootstrap weights instead of the cache.
 * Processing up to the height switches both of them to the cache.
 */
TEST (ledger, weights_bootstrap)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();

	nano::keypair rep_key1, rep_key2, throwaway;

	// Genesis starts with the whole supply
	ASSERT_EQ (std::numeric_limits<nano::uint128_t>::max (), ledger.weight (nano::dev::genesis_key.pub));

	// A send of 50 raw leaves two blocks in the ledger, short of the bootstrap height set below
	{
		auto transaction = ledger.tx_begin_write ();
		auto genesis_info = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
		ASSERT_TRUE (genesis_info);
		nano::block_builder builder;
		auto send = builder
					.send ()
					.previous (genesis_info->head)
					.destination (throwaway.pub)
					.balance (std::numeric_limits<nano::uint128_t>::max () - 50)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*pool.generate (genesis_info->head))
					.build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
	}

	// The bootstrap table knows only rep_key1 and holds until the ledger has four blocks
	ledger.bootstrap_weights.max_blocks = 4;
	ledger.bootstrap_weights.representatives[rep_key1.pub] = 1000;

	// Below the height the single read and the snapshot answer from the table alone, so genesis reads zero
	ASSERT_EQ (2, ledger.block_count ());
	ASSERT_FALSE (ledger.bootstrap_height_reached ());
	ASSERT_EQ (0, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (1000, ledger.weight (rep_key1.pub));
	{
		auto snapshot = ledger.rep_weights_snapshot ();
		ASSERT_EQ (1, snapshot.size ());
		ASSERT_EQ (1000, snapshot[rep_key1.pub]);
	}

	// A send to rep_key2 and its open bring the ledger to the bootstrap height
	{
		auto transaction = ledger.tx_begin_write ();
		auto genesis_info = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
		ASSERT_TRUE (genesis_info);
		nano::block_builder builder;
		auto send = builder
					.send ()
					.previous (genesis_info->head)
					.destination (rep_key2.pub)
					.balance (std::numeric_limits<nano::uint128_t>::max () - 100)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*pool.generate (genesis_info->head))
					.build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));

		auto open = builder
					.open ()
					.source (send->hash ())
					.representative (rep_key2.pub)
					.account (rep_key2.pub)
					.sign (rep_key2.prv, rep_key2.pub)
					.work (*pool.generate (rep_key2.pub))
					.build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));
	}

	// From the height on both reads answer from the cache, which knows nothing of rep_key1
	ASSERT_EQ (4, ledger.block_count ());
	ASSERT_TRUE (ledger.bootstrap_height_reached ());
	ASSERT_EQ (std::numeric_limits<nano::uint128_t>::max () - 100, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, ledger.weight (rep_key1.pub));
	ASSERT_EQ (50, ledger.weight (rep_key2.pub));
	{
		auto snapshot = ledger.rep_weights_snapshot ();
		ASSERT_EQ (2, snapshot.size ());
		ASSERT_EQ (std::numeric_limits<nano::uint128_t>::max () - 100, snapshot[nano::dev::genesis_key.pub]);
		ASSERT_EQ (50, snapshot[rep_key2.pub]);
	}
}

/*
 * An account delegating to the zero account gives its weight to no representative: its former representative loses the balance and the zero account still reads zero.
 * Picking a real representative again moves the whole balance to it.
 */
TEST (ledger, weights_zero_representative)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto transaction = ledger.tx_begin_write ();

	// Genesis keeps its balance but delegates it to the zero account
	auto block1 = builder.state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (nano::dev::genesis->hash ())
				  .representative (0)
				  .balance (nano::dev::constants.genesis_amount)
				  .link (0)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block1));
	ASSERT_EQ (0, ledger.rep_weights.get (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, ledger.rep_weights.get (0));

	// Delegating back to genesis restores its weight, the zero account still reads zero
	auto block2 = builder.state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (block1->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (nano::dev::constants.genesis_amount)
				  .link (0)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block1->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block2));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.rep_weights.get (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, ledger.rep_weights.get (0));
}

/*
 * A representative change moves only the balance the account holds at that moment, so after sending everything away the change gives the new representative nothing.
 * The amount sent goes to the representative the receiving account opens with.
 */
TEST (ledger, weights_change_without_balance)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	nano::keypair key1;
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();

	// Genesis starts with the whole supply
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (nano::dev::genesis_key.pub));

	// Genesis sends everything to key1, the amount is pending and counts for no representative
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (nano::dev::genesis->hash ())
				.destination (key1.pub)
				.balance (0)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
	ASSERT_EQ (0, ledger.weight (nano::dev::genesis_key.pub));

	// Changing the representative of the emptied genesis account gives key2 nothing
	nano::keypair key2;
	auto change = builder
				  .change ()
				  .previous (send->hash ())
				  .representative (key2.pub)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (send->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, change));
	ASSERT_EQ (0, ledger.weight (key2.pub));

	// Opening key1 gives the whole amount to the representative it opens with
	nano::keypair key3;
	auto open = builder
				.open ()
				.source (send->hash ())
				.representative (key3.pub)
				.account (key1.pub)
				.sign (key1.prv, key1.pub)
				.work (*pool.generate (key1.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (key3.pub));
}

/*
 * Weights follow every legacy block type as it is processed: a send takes the amount from the sender's representative, an open and a receive give it to the receiver's, and a change moves the whole balance.
 * Accounts hold no weight themselves, only their representatives do, and a representative whose last delegator sends everything away drops to zero.
 */
TEST (ledger, weights_legacy_blocks)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & rep_weights = ledger.rep_weights;
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();

	// Genesis starts with the whole supply
	ASSERT_EQ (nano::dev::constants.genesis_amount, rep_weights.get (nano::dev::genesis_key.pub));

	// A send takes its amount from the sender's representative at once
	nano::keypair key2;
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (key2.pub)
				  .balance (nano::dev::constants.genesis_amount - 100)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block1));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 100, rep_weights.get (nano::dev::genesis_key.pub));

	// The open gives the amount to the representative key2 opens with, never to key2 itself
	nano::keypair key3;
	auto block2 = builder
				  .open ()
				  .source (block1->hash ())
				  .representative (key3.pub)
				  .account (key2.pub)
				  .sign (key2.prv, key2.pub)
				  .work (*pool.generate (key2.pub))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block2));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 100, rep_weights.get (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, rep_weights.get (key2.pub));
	ASSERT_EQ (100, rep_weights.get (key3.pub));

	// A second send is pending until received, so only the sender's representative changes
	auto block3 = builder
				  .send ()
				  .previous (block1->hash ())
				  .destination (key2.pub)
				  .balance (nano::dev::constants.genesis_amount - 200)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block1->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block3));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 200, rep_weights.get (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, rep_weights.get (key2.pub));
	ASSERT_EQ (100, rep_weights.get (key3.pub));

	// The receive adds the amount to key2's representative
	auto block4 = builder
				  .receive ()
				  .previous (block2->hash ())
				  .source (block3->hash ())
				  .sign (key2.prv, key2.pub)
				  .work (*pool.generate (block2->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block4));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 200, rep_weights.get (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, rep_weights.get (key2.pub));
	ASSERT_EQ (200, rep_weights.get (key3.pub));

	// A change moves key2's whole balance from key3 to key4
	nano::keypair key4;
	auto block5 = builder
				  .change ()
				  .previous (block4->hash ())
				  .representative (key4.pub)
				  .sign (key2.prv, key2.pub)
				  .work (*pool.generate (block4->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block5));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 200, rep_weights.get (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, rep_weights.get (key2.pub));
	ASSERT_EQ (0, rep_weights.get (key3.pub));
	ASSERT_EQ (200, rep_weights.get (key4.pub));

	// A send from key2 takes its amount from key4
	nano::keypair key5;
	auto block6 = builder
				  .send ()
				  .previous (block5->hash ())
				  .destination (key5.pub)
				  .balance (100)
				  .sign (key2.prv, key2.pub)
				  .work (*pool.generate (block5->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block6));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 200, rep_weights.get (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, rep_weights.get (key2.pub));
	ASSERT_EQ (0, rep_weights.get (key3.pub));
	ASSERT_EQ (100, rep_weights.get (key4.pub));
	ASSERT_EQ (0, rep_weights.get (key5.pub));

	// Opening key5 gives the amount to key6
	nano::keypair key6;
	auto block7 = builder
				  .open ()
				  .source (block6->hash ())
				  .representative (key6.pub)
				  .account (key5.pub)
				  .sign (key5.prv, key5.pub)
				  .work (*pool.generate (key5.pub))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block7));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 200, rep_weights.get (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, rep_weights.get (key2.pub));
	ASSERT_EQ (0, rep_weights.get (key3.pub));
	ASSERT_EQ (100, rep_weights.get (key4.pub));
	ASSERT_EQ (0, rep_weights.get (key5.pub));
	ASSERT_EQ (100, rep_weights.get (key6.pub));

	// Sending everything key2 has left leaves key4 without weight
	auto block8 = builder
				  .send ()
				  .previous (block6->hash ())
				  .destination (key5.pub)
				  .balance (0)
				  .sign (key2.prv, key2.pub)
				  .work (*pool.generate (block6->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block8));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 200, rep_weights.get (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, rep_weights.get (key2.pub));
	ASSERT_EQ (0, rep_weights.get (key3.pub));
	ASSERT_EQ (0, rep_weights.get (key4.pub));
	ASSERT_EQ (0, rep_weights.get (key5.pub));
	ASSERT_EQ (100, rep_weights.get (key6.pub));

	// Receiving it hands the amount to key6
	auto block9 = builder
				  .receive ()
				  .previous (block7->hash ())
				  .source (block8->hash ())
				  .sign (key5.prv, key5.pub)
				  .work (*pool.generate (block7->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block9));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 200, rep_weights.get (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, rep_weights.get (key2.pub));
	ASSERT_EQ (0, rep_weights.get (key3.pub));
	ASSERT_EQ (0, rep_weights.get (key4.pub));
	ASSERT_EQ (0, rep_weights.get (key5.pub));
	ASSERT_EQ (200, rep_weights.get (key6.pub));
}

/*
 * Rolling blocks back returns exactly the weight they moved.
 * Undoing a receive takes the amount back from the receiver's representative, and undoing an open takes the opened balance away from it.
 * Undoing a send returns its amount to the sender's representative together with a later send that depends on it, and undoing a change moves the whole balance back to the previous representative.
 */
TEST (ledger, weights_rollback)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();

	// Genesis delegates to key5 and then to key3, so undoing the second change has a representative to return to
	nano::keypair key5;
	nano::block_builder builder;
	auto change1 = builder
				   .change ()
				   .previous (nano::dev::genesis->hash ())
				   .representative (key5.pub)
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*pool.generate (nano::dev::genesis->hash ()))
				   .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, change1));
	nano::keypair key3;
	auto change2 = builder
				   .change ()
				   .previous (change1->hash ())
				   .representative (key3.pub)
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*pool.generate (change1->hash ()))
				   .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, change2));

	// Genesis sends all but 50 raw to key2
	nano::keypair key2;
	auto send1 = builder
				 .send ()
				 .previous (change2->hash ())
				 .destination (key2.pub)
				 .balance (50)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (change2->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));

	// key2 opens with key4, which takes the opened amount
	nano::keypair key4;
	auto open = builder
				.open ()
				.source (send1->hash ())
				.representative (key4.pub)
				.account (key2.pub)
				.sign (key2.prv, key2.pub)
				.work (*pool.generate (key2.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));

	// A second send of 49 raw and its receive leave 1 raw with key3 and the rest with key4
	auto send2 = builder
				 .send ()
				 .previous (send1->hash ())
				 .destination (key2.pub)
				 .balance (1)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	auto receive1 = builder
					.receive ()
					.previous (open->hash ())
					.source (send2->hash ())
					.sign (key2.prv, key2.pub)
					.work (*pool.generate (open->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
	ASSERT_EQ (1, ledger.weight (key3.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 1, ledger.weight (key4.pub));
	auto info1 = ledger.any.account_get (transaction, key2.pub);
	ASSERT_TRUE (info1);
	ASSERT_EQ (key4.pub, info1->representative);

	// Undoing the receive takes its 49 raw back from key4 while key2 keeps its representative
	ASSERT_FALSE (ledger.rollback (transaction, receive1->hash ()));
	auto info2 = ledger.any.account_get (transaction, key2.pub);
	ASSERT_TRUE (info2);
	ASSERT_EQ (key4.pub, info2->representative);
	ASSERT_EQ (0, ledger.weight (key2.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, ledger.weight (key4.pub));

	// Undoing the open takes the opened amount away from key4
	ASSERT_FALSE (ledger.rollback (transaction, open->hash ()));
	ASSERT_EQ (1, ledger.weight (key3.pub));
	ASSERT_EQ (0, ledger.weight (key4.pub));

	// Undoing the first send also undoes the second one on top of it and returns everything to key3
	ASSERT_FALSE (ledger.rollback (transaction, send1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (key3.pub));
	auto info3 = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info3);
	ASSERT_EQ (key3.pub, info3->representative);

	// Undoing the second change moves the whole balance back to key5
	ASSERT_FALSE (ledger.rollback (transaction, change2->hash ()));
	auto info4 = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info4);
	ASSERT_EQ (key5.pub, info4->representative);
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (key5.pub));
	ASSERT_EQ (0, ledger.weight (key3.pub));
}

/*
 * A representative change moves the account's whole balance from one rep to the other in a single ledger step, and the batch read never observes it half way.
 * The genesis account flips its representative back and forth while a reader keeps batch-reading both reps; the two weights must always add up to the genesis balance.
 * Two single reads could see the old rep before the move and the new rep after it, counting the balance twice or not at all.
 */
TEST (ledger, weights_snapshot)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	nano::keypair rep1, rep2;

	// Change blocks alternating the genesis representative between the two reps, prepared up front so the writer runs back to back
	nano::block_builder builder;
	std::deque<std::shared_ptr<nano::block>> changes;
	nano::block_hash previous = nano::dev::genesis->hash ();
	for (size_t i = 0; i < 100; ++i)
	{
		auto const & rep = i % 2 == 0 ? rep1 : rep2;
		auto change = builder.state ()
					  .account (nano::dev::genesis_key.pub)
					  .previous (previous)
					  .representative (rep.pub)
					  .balance (nano::dev::constants.genesis_amount)
					  .link (0)
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (*pool.generate (previous))
					  .build ();
		previous = change->hash ();
		changes.push_back (change);
	}

	// The first change brings the whole balance under one of the two reps, so from here on their weights always sum to it
	{
		auto transaction = ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, changes.front ()));
	}
	changes.pop_front ();

	std::vector<nano::account> const reps{ rep1.pub, rep2.pub };
	std::atomic<bool> done{ false };
	std::atomic<bool> processed{ true };
	std::atomic<size_t> reads{ 0 };
	std::atomic<size_t> inconsistent{ 0 };

	// Each update is followed by at least one snapshot before the next, so the reader keeps pace with the writer and cannot miss the run
	auto await_read = [&] {
		auto const target = reads.load () + 1;
		while (reads.load () < target)
		{
			std::this_thread::yield ();
		}
	};

	// The write transaction is opened on the writer thread, as the store requires
	std::thread writer ([&] {
		auto transaction = ledger.tx_begin_write ();
		for (auto const & change : changes)
		{
			if (ledger.process (transaction, change) != nano::block_status::progress)
			{
				processed = false;
				break;
			}
			await_read ();
		}
		done = true;
	});

	std::thread reader ([&] {
		while (!done)
		{
			auto weights = ledger.weights (reps);
			++reads;
			if (weights.at (rep1.pub) + weights.at (rep2.pub) != nano::dev::constants.genesis_amount)
			{
				++inconsistent;
			}
		}
	});

	writer.join ();
	reader.join ();

	ASSERT_TRUE (processed);
	ASSERT_EQ (0, inconsistent.load ());
	ASSERT_GE (reads.load (), changes.size ());

	// The last change leaves the whole balance with the second rep
	ASSERT_EQ (0, ledger.weight (rep1.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (rep2.pub));
}

/*
 * A block that switches representative and sends in one step takes the old balance from one rep and gives the new balance to the other, and the batch read never observes it half applied.
 * The genesis account alternates its representative while sending one raw per block, then the chain is rolled back to its first block, so the update runs in both directions under a reader.
 * Every observed state must be the exact state after some block: the weight held says how many blocks are applied, and the rep chosen by the last of them must hold all of it.
 */
TEST (ledger, weights_snapshot_send_change)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	nano::keypair rep1, rep2, destination;
	size_t const count = 100;

	// Block j sends one raw and delegates the rest to rep1 when j is odd and to rep2 when j is even
	nano::block_builder builder;
	std::deque<std::shared_ptr<nano::block>> blocks;
	nano::block_hash previous = nano::dev::genesis->hash ();
	for (size_t j = 1; j <= count; ++j)
	{
		auto const & rep = j % 2 == 1 ? rep1 : rep2;
		auto block = builder.state ()
					 .account (nano::dev::genesis_key.pub)
					 .previous (previous)
					 .representative (rep.pub)
					 .balance (nano::dev::constants.genesis_amount - j)
					 .link (destination.pub)
					 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					 .work (*pool.generate (previous))
					 .build ();
		previous = block->hash ();
		blocks.push_back (block);
	}

	// The first block brings the balance under one of the two reps, from here on exactly one of them holds all of it
	{
		auto transaction = ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, blocks.front ()));
	}
	auto const committed_before = ledger.rep_weights.get_weight_committed ();
	auto const unused_before = ledger.rep_weights.get_weight_unused ();

	std::vector<nano::account> const reps{ rep1.pub, rep2.pub };
	std::atomic<bool> done{ false };
	std::atomic<bool> processed{ true };
	std::atomic<bool> rolled_back{ false };
	std::atomic<size_t> reads{ 0 };
	std::atomic<size_t> inconsistent{ 0 };

	// Each update is followed by at least one snapshot before the next, so the reader keeps pace with the writer and cannot miss the run
	auto await_read = [&] {
		auto const target = reads.load () + 1;
		while (reads.load () < target)
		{
			std::this_thread::yield ();
		}
	};

	// The remaining blocks are applied to the end and then rolled back to the first block, all on the writer's transaction
	std::thread writer ([&] {
		auto transaction = ledger.tx_begin_write ();
		for (auto it = std::next (blocks.begin ()); it != blocks.end () && processed; ++it)
		{
			processed = ledger.process (transaction, *it) == nano::block_status::progress;
			await_read ();
		}
		if (processed)
		{
			rolled_back = !ledger.rollback (transaction, blocks[1]->hash ());
			await_read ();
		}
		done = true;
	});

	std::thread reader ([&] {
		while (!done)
		{
			auto weights = ledger.weights (reps);
			++reads;
			auto const held = weights.at (rep1.pub) + weights.at (rep2.pub);
			auto const applied = nano::dev::constants.genesis_amount - held;
			auto const & holder = applied % 2 == 1 ? rep1.pub : rep2.pub;
			if (applied < 1 || applied > count || weights.at (holder) != held)
			{
				++inconsistent;
			}
		}
	});

	writer.join ();
	reader.join ();

	ASSERT_TRUE (processed);
	ASSERT_TRUE (rolled_back);
	ASSERT_EQ (0, inconsistent.load ());
	ASSERT_GE (reads.load (), count);

	// Only the first block remains, and the totals are back where they started
	ASSERT_EQ (nano::dev::constants.genesis_amount - 1, ledger.weight (rep1.pub));
	ASSERT_EQ (0, ledger.weight (rep2.pub));
	ASSERT_EQ (committed_before, ledger.rep_weights.get_weight_committed ());
	ASSERT_EQ (unused_before, ledger.rep_weights.get_weight_unused ());
	ledger.rep_weights.verify_consistency (0);
}

/*
 * Deterministic counterpart of the send and change snapshot test: the store is hooked so that every table access while a block is processed or rolled back also batch-reads both reps, as a reader interleaving at exactly that point would.
 * The chain and the invariant are the same, so at every access exactly one rep must hold the balance and it must be the rep chosen by the last applied block.
 */
TEST (ledger, weights_snapshot_mid_update)
{
	auto hooked = nano::test::make_hooked_store ();
	nano::logger logger;
	nano::stats stats{ logger };
	nano::ledger ledger (*hooked.store, nano::dev::network_params, stats, logger);
	nano::work_pool pool{ nano::dev::network_params.network, 1 };
	nano::keypair rep1, rep2, destination;
	size_t const count = 20;

	// Block j sends one raw and delegates the rest to rep1 when j is odd and to rep2 when j is even
	nano::block_builder builder;
	std::deque<std::shared_ptr<nano::block>> blocks;
	nano::block_hash previous = nano::dev::genesis->hash ();
	for (size_t j = 1; j <= count; ++j)
	{
		auto const & rep = j % 2 == 1 ? rep1 : rep2;
		auto block = builder.state ()
					 .account (nano::dev::genesis_key.pub)
					 .previous (previous)
					 .representative (rep.pub)
					 .balance (nano::dev::constants.genesis_amount - j)
					 .link (destination.pub)
					 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					 .work (*pool.generate (previous))
					 .build ();
		previous = block->hash ();
		blocks.push_back (block);
	}

	// The first block brings the balance under one of the two reps, from here on exactly one of them holds all of it
	{
		auto transaction = ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, blocks.front ()));
	}

	std::vector<nano::account> const reps{ rep1.pub, rep2.pub };
	size_t observations{ 0 };
	size_t inconsistent{ 0 };
	hooked.backend.before_access = [&] (nano::store::table) {
		auto weights = ledger.weights (reps);
		++observations;
		auto const held = weights.at (rep1.pub) + weights.at (rep2.pub);
		auto const applied = nano::dev::constants.genesis_amount - held;
		auto const & holder = applied % 2 == 1 ? rep1.pub : rep2.pub;
		if (applied < 1 || applied > count || weights.at (holder) != held)
		{
			++inconsistent;
		}
	};

	{
		auto transaction = ledger.tx_begin_write ();
		for (auto it = std::next (blocks.begin ()); it != blocks.end (); ++it)
		{
			ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, *it));
		}
		ASSERT_FALSE (ledger.rollback (transaction, blocks[1]->hash ()));
	}
	hooked.backend.before_access = nullptr;

	// Every block and every rollback reads and writes both reps in the store, and every access saw a whole state
	ASSERT_GE (observations, 8 * (count - 1));
	ASSERT_EQ (0, inconsistent);
	ASSERT_EQ (nano::dev::constants.genesis_amount - 1, ledger.weight (rep1.pub));
	ASSERT_EQ (0, ledger.weight (rep2.pub));
}

/*
 * Every block type feeds the same few rep weight operations, so this drives all of them through the ledger against a model of who holds what.
 * The model records each account's representative and balance; after every block and every rollback the cache and the store must show the weights it implies,
 * the committed total must equal the sum of balances, the unused total must have grown by exactly what became pending, and a ledger rebuilt from the store must agree with the live one.
 * The chain covers legacy send, open, receive and change, state send, open, receive with a rep change, send with a rep change and a plain rep change,
 * an epoch upgrade, an epoch open and a receive into it, whose previous representative is the zero account.
 */
TEST (ledger, weights_all_block_types)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	nano::keypair key1, key2, key3, rep1, rep2, rep3, rep4;
	auto const & genesis = nano::dev::genesis_key;
	auto const total = nano::dev::constants.genesis_amount;
	auto const unit = nano::Knano_ratio;
	std::vector<nano::account> const reps{ genesis.pub, rep1.pub, rep2.pub, rep3.pub, rep4.pub };

	// Who holds what: each account's balance sits with its representative
	struct holding
	{
		nano::account representative;
		nano::uint128_t balance;
	};
	using model_t = std::map<nano::account, holding>;
	model_t model{ { genesis.pub, { genesis.pub, total } } };
	auto const unused_initial = ledger.rep_weights.get_weight_unused ();

	auto check = [&] (nano::ledger const & ledger_l, nano::secure::transaction const & transaction) {
		nano::rep_weight_map expected;
		nano::uint128_t balances{ 0 };
		for (auto const & [account, held] : model)
		{
			expected[held.representative] += held.balance;
			balances += held.balance;
		}
		auto const weights = ledger_l.weights (reps);
		for (auto const & rep : reps)
		{
			ASSERT_EQ (expected[rep], weights.at (rep));
			ASSERT_EQ (expected[rep], ledger_l.weight_exact (transaction, rep));
		}
		// Whatever no account holds is pending, and pending weight is unused
		ASSERT_EQ (balances, ledger_l.rep_weights.get_weight_committed ());
		ASSERT_EQ (unused_initial + (total - balances), ledger_l.rep_weights.get_weight_unused ());
		ledger_l.rep_weights.verify_consistency (0);
	};

	auto send1 = builder.send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key1.pub)
				 .balance (total - unit)
				 .sign (genesis.prv, genesis.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto open1 = builder.open ()
				 .source (send1->hash ())
				 .representative (rep1.pub)
				 .account (key1.pub)
				 .sign (key1.prv, key1.pub)
				 .work (*pool.generate (key1.pub))
				 .build ();
	auto send2 = builder.send ()
				 .previous (send1->hash ())
				 .destination (key1.pub)
				 .balance (total - 3 * unit)
				 .sign (genesis.prv, genesis.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	auto receive1 = builder.receive ()
					.previous (open1->hash ())
					.source (send2->hash ())
					.sign (key1.prv, key1.pub)
					.work (*pool.generate (open1->hash ()))
					.build ();
	auto change1 = builder.change ()
				   .previous (receive1->hash ())
				   .representative (rep2.pub)
				   .sign (key1.prv, key1.pub)
				   .work (*pool.generate (receive1->hash ()))
				   .build ();
	auto send3 = builder.state ()
				 .account (genesis.pub)
				 .previous (send2->hash ())
				 .representative (genesis.pub)
				 .balance (total - 7 * unit)
				 .link (key2.pub)
				 .sign (genesis.prv, genesis.pub)
				 .work (*pool.generate (send2->hash ()))
				 .build ();
	auto open2 = builder.state ()
				 .account (key2.pub)
				 .previous (0)
				 .representative (rep3.pub)
				 .balance (4 * unit)
				 .link (send3->hash ())
				 .sign (key2.prv, key2.pub)
				 .work (*pool.generate (key2.pub))
				 .build ();
	auto send4 = builder.state ()
				 .account (genesis.pub)
				 .previous (send3->hash ())
				 .representative (genesis.pub)
				 .balance (total - 12 * unit)
				 .link (key2.pub)
				 .sign (genesis.prv, genesis.pub)
				 .work (*pool.generate (send3->hash ()))
				 .build ();
	auto receive2 = builder.state () // Receive and change representative at once
					.account (key2.pub)
					.previous (open2->hash ())
					.representative (rep4.pub)
					.balance (9 * unit)
					.link (send4->hash ())
					.sign (key2.prv, key2.pub)
					.work (*pool.generate (open2->hash ()))
					.build ();
	auto send5 = builder.state () // Send and change representative at once
				 .account (key2.pub)
				 .previous (receive2->hash ())
				 .representative (rep3.pub)
				 .balance (3 * unit)
				 .link (key3.pub)
				 .sign (key2.prv, key2.pub)
				 .work (*pool.generate (receive2->hash ()))
				 .build ();
	auto change2 = builder.state ()
				   .account (key2.pub)
				   .previous (send5->hash ())
				   .representative (rep4.pub)
				   .balance (3 * unit)
				   .link (0)
				   .sign (key2.prv, key2.pub)
				   .work (*pool.generate (send5->hash ()))
				   .build ();
	auto epoch1 = builder.state ()
				  .account (key2.pub)
				  .previous (change2->hash ())
				  .representative (rep4.pub)
				  .balance (3 * unit)
				  .link (ledger.epoch_link (nano::epoch::epoch_1))
				  .sign (genesis.prv, genesis.pub)
				  .work (*pool.generate (change2->hash ()))
				  .build ();
	auto epoch_open = builder.state ()
					  .account (key3.pub)
					  .previous (0)
					  .representative (0)
					  .balance (0)
					  .link (ledger.epoch_link (nano::epoch::epoch_1))
					  .sign (genesis.prv, genesis.pub)
					  .work (*pool.generate (key3.pub))
					  .build ();
	auto receive3 = builder.state () // The previous representative is the zero account of the epoch open
					.account (key3.pub)
					.previous (epoch_open->hash ())
					.representative (rep1.pub)
					.balance (6 * unit)
					.link (send5->hash ())
					.sign (key3.prv, key3.pub)
					.work (*pool.generate (epoch_open->hash ()))
					.build ();

	// Each block with the holding it leaves its account in
	struct step
	{
		std::shared_ptr<nano::block> block;
		nano::account account;
		holding after;
	};
	std::vector<step> const steps{
		{ send1, genesis.pub, { genesis.pub, total - unit } },
		{ open1, key1.pub, { rep1.pub, unit } },
		{ send2, genesis.pub, { genesis.pub, total - 3 * unit } },
		{ receive1, key1.pub, { rep1.pub, 3 * unit } },
		{ change1, key1.pub, { rep2.pub, 3 * unit } },
		{ send3, genesis.pub, { genesis.pub, total - 7 * unit } },
		{ open2, key2.pub, { rep3.pub, 4 * unit } },
		{ send4, genesis.pub, { genesis.pub, total - 12 * unit } },
		{ receive2, key2.pub, { rep4.pub, 9 * unit } },
		{ send5, key2.pub, { rep3.pub, 3 * unit } },
		{ change2, key2.pub, { rep4.pub, 3 * unit } },
		{ epoch1, key2.pub, { rep4.pub, 3 * unit } },
		{ epoch_open, key3.pub, { 0, 0 } },
		{ receive3, key3.pub, { rep1.pub, 6 * unit } },
	};

	// The model after each step, so a rollback can be checked against the state before the block
	std::vector<model_t> snapshots{ model };
	{
		auto transaction = ledger.tx_begin_write ();
		check (ledger, transaction);
		for (size_t i = 0; i < steps.size (); ++i)
		{
			SCOPED_TRACE ("block " + std::to_string (i + 1));
			ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, steps[i].block));
			model[steps[i].account] = steps[i].after;
			snapshots.push_back (model);
			check (ledger, transaction);
		}
	}
	{
		SCOPED_TRACE ("reload after processing");
		nano::ledger reloaded (store, nano::dev::network_params, ctx.stats (), ctx.logger ());
		check (reloaded, reloaded.tx_begin_read ());
	}
	{
		auto transaction = ledger.tx_begin_write ();
		for (size_t i = steps.size (); i > 0; --i)
		{
			SCOPED_TRACE ("rollback of block " + std::to_string (i));
			ASSERT_FALSE (ledger.rollback (transaction, steps[i - 1].block->hash ()));
			model = snapshots[i - 1];
			check (ledger, transaction);
		}
	}
	{
		SCOPED_TRACE ("reload after rollback");
		nano::ledger reloaded (store, nano::dev::network_params, ctx.stats (), ctx.logger ());
		check (reloaded, reloaded.tx_begin_read ());
	}
}

TEST (ledger, representative_change)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	nano::keypair key2;
	auto & pool = ctx.pool ();
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, ledger.weight (key2.pub));
	auto info1 = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info1);
	nano::block_builder builder;
	auto block = builder
				 .change ()
				 .previous (info1->head)
				 .representative (key2.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (info1->head))
				 .build ();
	auto return1 (ledger.process (transaction, block));
	ASSERT_EQ (nano::block_status::progress, return1);
	ASSERT_EQ (0, ledger.any.block_amount (transaction, block->hash ()).value ().number ());
	ASSERT_EQ (nano::dev::genesis_key.pub, block->account ());
	ASSERT_EQ (0, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (key2.pub));
	auto info2 = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info2);
	ASSERT_EQ (block->hash (), info2->head);
	ASSERT_FALSE (ledger.rollback (transaction, info2->head));
	auto info3 = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info3);
	ASSERT_EQ (info1->head, info3->head);
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, ledger.weight (key2.pub));
}

TEST (ledger, send_fork)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	nano::keypair key2;
	nano::keypair key3;
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	auto info1 = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info1);
	nano::block_builder builder;
	auto block = builder
				 .send ()
				 .previous (info1->head)
				 .destination (key2.pub)
				 .balance (100)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (info1->head))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block));
	auto block2 = builder
				  .send ()
				  .previous (info1->head)
				  .destination (key3.pub)
				  .balance (0)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (info1->head))
				  .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, block2));
}

TEST (ledger, receive_fork)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	nano::keypair key2;
	nano::keypair key3;
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	auto info1 = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info1);
	nano::block_builder builder;
	auto block = builder
				 .send ()
				 .previous (info1->head)
				 .destination (key2.pub)
				 .balance (100)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (info1->head))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block));
	auto block2 = builder
				  .open ()
				  .source (block->hash ())
				  .representative (key2.pub)
				  .account (key2.pub)
				  .sign (key2.prv, key2.pub)
				  .work (*pool.generate (key2.pub))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block2));
	auto block3 = builder
				  .change ()
				  .previous (block2->hash ())
				  .representative (key3.pub)
				  .sign (key2.prv, key2.pub)
				  .work (*pool.generate (block2->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block3));
	auto block4 = builder
				  .send ()
				  .previous (block->hash ())
				  .destination (key2.pub)
				  .balance (0)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block4));
	auto block5 = builder
				  .receive ()
				  .previous (block2->hash ())
				  .source (block4->hash ())
				  .sign (key2.prv, key2.pub)
				  .work (*pool.generate (block2->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, block5));
}

TEST (ledger, open_fork)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	nano::keypair key2;
	nano::keypair key3;
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	auto info1 = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info1);
	nano::block_builder builder;
	auto block = builder
				 .send ()
				 .previous (info1->head)
				 .destination (key2.pub)
				 .balance (100)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (info1->head))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block));
	auto block2 = builder
				  .open ()
				  .source (block->hash ())
				  .representative (key2.pub)
				  .account (key2.pub)
				  .sign (key2.prv, key2.pub)
				  .work (*pool.generate (key2.pub))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block2));
	auto block3 = builder
				  .open ()
				  .source (block->hash ())
				  .representative (key3.pub)
				  .account (key2.pub)
				  .sign (key2.prv, key2.pub)
				  .work (*pool.generate (key2.pub))
				  .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, block3));
}

/*
 * put loads a weight straight into the cache without touching the store, which is how the cache is filled from the database table at startup, and a later put for the same rep overwrites the earlier value.
 * A cache counts as empty until it is loaded, which the ledger checks before loading it.
 */
TEST (ledger, rep_weights_put)
{
	auto store{ nano::test::make_store () };
	nano::rep_weights rep_weights{ store->rep_weight };
	nano::account const rep{ 1 };

	// A new cache holds no weight and counts as empty
	ASSERT_EQ (0, rep_weights.get (rep));
	ASSERT_TRUE (rep_weights.empty ());

	// The first put creates the entry, so the cache is no longer empty
	rep_weights.put (rep, 1);
	ASSERT_EQ (1, rep_weights.get (rep));
	ASSERT_EQ (1, rep_weights.size ());
	ASSERT_FALSE (rep_weights.empty ());

	// A second put for the same rep replaces its weight
	rep_weights.put (rep, 2);
	ASSERT_EQ (2, rep_weights.get (rep));
	ASSERT_EQ (1, rep_weights.size ());

	// The store is not written
	auto txn{ store->tx_begin_read () };
	ASSERT_EQ (0, store->rep_weight.count (txn));
}

/*
 * append_from folds a cache built from one slice of the store table into another, which is how the cache is assembled in parallel at startup: weights are summed per rep and both totals are carried over.
 */
TEST (ledger, rep_weights_append_from)
{
	auto store{ nano::test::make_store () };
	nano::rep_weights target{ store->rep_weight };
	nano::rep_weights slice{ store->rep_weight };
	nano::account const rep1{ 1 };
	nano::account const rep2{ 2 };

	target.put (rep1, 100);
	target.put_unused (5);
	slice.put (rep1, 50);
	slice.put (rep2, 200);
	slice.put_unused (7);

	target.append_from (slice);
	ASSERT_EQ (150, target.get (rep1));
	ASSERT_EQ (200, target.get (rep2));
	ASSERT_EQ (2, target.size ());
	ASSERT_EQ (350, target.get_weight_committed ());
	ASSERT_EQ (12, target.get_weight_unused ());

	// The appended cache is left as it was
	ASSERT_EQ (50, slice.get (rep1));
	ASSERT_EQ (200, slice.get (rep2));
	ASSERT_EQ (250, slice.get_weight_committed ());
	ASSERT_EQ (7, slice.get_weight_unused ());
}

/*
 * A rep whose weight drops to zero is removed from both the cache and the store, whether it gets there through sub or through move_add_sub, and a rep receiving weight for the first time is created in both.
 * An update carrying no weight, as an account without balance changing its representative produces, leaves both untouched.
 */
TEST (ledger, rep_weights_zero_weight)
{
	auto store{ nano::test::make_store () };
	nano::rep_weights rep_weights{ store->rep_weight };
	nano::account const rep1{ 1 };
	nano::account const rep2{ 2 };
	nano::account const rep3{ 3 };
	auto txn{ store->tx_begin_write () };

	rep_weights.add (txn, rep1, 100);
	rep_weights.add (txn, rep2, 200);
	ASSERT_EQ (2, rep_weights.size ());
	ASSERT_EQ (2, store->rep_weight.count (txn));

	// Moving weight into a rep that has none creates it
	rep_weights.move_add_sub (txn, rep2, 100, rep3, 120);
	ASSERT_EQ (120, rep_weights.get (rep3));
	ASSERT_EQ (120, store->rep_weight.get (txn, rep3));
	ASSERT_EQ (3, rep_weights.size ());
	ASSERT_EQ (3, store->rep_weight.count (txn));

	// Subtracting all of a rep's weight removes it
	rep_weights.sub (txn, rep1, 100);
	ASSERT_EQ (0, rep_weights.get (rep1));
	ASSERT_EQ (0, store->rep_weight.get (txn, rep1));
	ASSERT_EQ (2, rep_weights.size ());
	ASSERT_EQ (2, store->rep_weight.count (txn));

	// Moving all of a rep's weight away removes it
	rep_weights.move_add_sub (txn, rep3, 120, rep2, 100);
	ASSERT_EQ (0, rep_weights.get (rep3));
	ASSERT_EQ (0, store->rep_weight.get (txn, rep3));
	ASSERT_EQ (200, rep_weights.get (rep2));
	ASSERT_EQ (1, rep_weights.size ());
	ASSERT_EQ (1, store->rep_weight.count (txn));

	rep_weights.sub (txn, rep2, 200);
	ASSERT_EQ (0, rep_weights.size ());
	ASSERT_EQ (0, store->rep_weight.count (txn));

	// An account without balance changing its representative touches neither rep
	rep_weights.move_add_sub (txn, rep1, 0, rep3, 0);
	ASSERT_EQ (0, rep_weights.size ());
	ASSERT_EQ (0, store->rep_weight.count (txn));
}

/*
 * The cache only holds reps at or above the minimum weight while the store always keeps the exact weight, so a rep enters the cache when it reaches the minimum and leaves it when it falls below.
 */
TEST (ledger, rep_weights_cache_min_weight)
{
	auto store{ nano::test::make_store () };
	nano::uint128_t const min_weight{ 10 };
	nano::rep_weights rep_weights{ store->rep_weight, min_weight };
	nano::account const rep{ 1 };
	auto txn{ store->tx_begin_write () };

	// Below the minimum: stored but not cached
	rep_weights.add (txn, rep, 9);
	ASSERT_EQ (0, rep_weights.get (rep));
	ASSERT_EQ (9, store->rep_weight.get (txn, rep));
	ASSERT_EQ (0, rep_weights.size ());
	ASSERT_EQ (1, store->rep_weight.count (txn));

	// Exactly the minimum enters the cache
	rep_weights.add (txn, rep, 1);
	ASSERT_EQ (10, rep_weights.get (rep));
	ASSERT_EQ (10, store->rep_weight.get (txn, rep));
	ASSERT_EQ (1, rep_weights.size ());

	// Above the minimum stays cached
	rep_weights.add (txn, rep, 1);
	ASSERT_EQ (11, rep_weights.get (rep));
	ASSERT_EQ (1, rep_weights.size ());

	// Falling below the minimum leaves the cache but not the store
	rep_weights.sub (txn, rep, 5);
	ASSERT_EQ (0, rep_weights.get (rep));
	ASSERT_EQ (6, store->rep_weight.get (txn, rep));
	ASSERT_EQ (0, rep_weights.size ());
	ASSERT_EQ (1, store->rep_weight.count (txn));
}

/*
 * move_add_sub takes the old balance from the old representative and gives the new balance to the new one, which is how a block changing both is applied and rolled back.
 * Store and cache agree after every step, reps dropping to zero disappear from both, and the committed and unused totals shift by the balance difference.
 * Equal amounts are a plain move, and a rep shared by both sides only sees the balance difference.
 */
TEST (ledger, rep_weights_move_add_sub)
{
	auto store{ nano::test::make_store () };
	nano::rep_weights rep_weights{ store->rep_weight };
	nano::account const rep1{ 1 };
	nano::account const rep2{ 2 };
	auto txn{ store->tx_begin_write () };

	// Account for the whole supply up front so the totals can be verified after every step
	auto const supply = std::numeric_limits<nano::uint128_t>::max ();
	rep_weights.put_unused (supply);
	rep_weights.add (txn, rep1, 100);
	rep_weights.add (txn, rep2, 50);

	auto expect = [&] (nano::uint128_t const & weight1, nano::uint128_t const & weight2) {
		ASSERT_EQ (weight1, rep_weights.get (rep1));
		ASSERT_EQ (weight2, rep_weights.get (rep2));
		ASSERT_EQ (weight1, store->rep_weight.get (txn, rep1));
		ASSERT_EQ (weight2, store->rep_weight.get (txn, rep2));
		size_t const held = (weight1 != 0) + (weight2 != 0);
		ASSERT_EQ (held, rep_weights.size ());
		ASSERT_EQ (held, store->rep_weight.count (txn));
		ASSERT_EQ (weight1 + weight2, rep_weights.get_weight_committed ());
		ASSERT_EQ (supply - weight1 - weight2, rep_weights.get_weight_unused ());
		rep_weights.verify_consistency (0);
	};
	expect (100, 50);

	// Receive with a representative change: the destination gains more than the source loses
	rep_weights.move_add_sub (txn, rep1, 100, rep2, 120);
	expect (0, 170);

	// Send with a representative change: the destination gains less than the source loses
	rep_weights.move_add_sub (txn, rep2, 120, rep1, 100);
	expect (100, 50);

	// Equal amounts are a plain move
	rep_weights.move_add_sub (txn, rep1, 100, rep2, 100);
	expect (0, 150);

	// The same rep on both sides only sees the balance difference, and nothing when the balance is unchanged
	rep_weights.move_add_sub (txn, rep2, 150, rep2, 180);
	expect (0, 180);
	rep_weights.move_add_sub (txn, rep2, 180, rep2, 130);
	expect (0, 130);
	rep_weights.move_add_sub (txn, rep2, 130, rep2, 130);
	expect (0, 130);
}

/*
 * With a cache minimum, move_add_sub keeps the exact weights in the store while the cache only follows reps at or above the minimum.
 */
TEST (ledger, rep_weights_move_add_sub_min_weight)
{
	auto store{ nano::test::make_store () };
	nano::uint128_t const min_weight{ 10 };
	nano::rep_weights rep_weights{ store->rep_weight, min_weight };
	nano::account const rep1{ 1 };
	nano::account const rep2{ 2 };
	auto txn{ store->tx_begin_write () };

	rep_weights.add (txn, rep1, 15);
	rep_weights.add (txn, rep2, 5); // Below the minimum: stored but not cached
	ASSERT_EQ (1, rep_weights.size ());
	ASSERT_EQ (2, store->rep_weight.count (txn));

	// The destination crosses the minimum and enters the cache while the source drops out of both
	rep_weights.move_add_sub (txn, rep1, 15, rep2, 12);
	ASSERT_EQ (0, rep_weights.get (rep1));
	ASSERT_EQ (17, rep_weights.get (rep2));
	ASSERT_EQ (0, store->rep_weight.get (txn, rep1));
	ASSERT_EQ (17, store->rep_weight.get (txn, rep2));
	ASSERT_EQ (1, rep_weights.size ());
	ASSERT_EQ (1, store->rep_weight.count (txn));

	// The source falls below the minimum: dropped from the cache but kept in the store
	rep_weights.move_add_sub (txn, rep2, 10, rep1, 12);
	ASSERT_EQ (12, rep_weights.get (rep1));
	ASSERT_EQ (0, rep_weights.get (rep2));
	ASSERT_EQ (12, store->rep_weight.get (txn, rep1));
	ASSERT_EQ (7, store->rep_weight.get (txn, rep2));
	ASSERT_EQ (1, rep_weights.size ());
	ASSERT_EQ (2, store->rep_weight.count (txn));
}

/*
 * The batch read answers every requested rep, mirroring the single read: unknown reps, the zero account and reps below the cache minimum all come back as zero.
 */
TEST (ledger, rep_weights_batch)
{
	auto store{ nano::test::make_store () };
	nano::uint128_t min_weight{ 10 };
	nano::rep_weights rep_weights{ store->rep_weight, min_weight };
	auto txn{ store->tx_begin_write () };

	rep_weights.add (txn, 1, 100);
	rep_weights.add (txn, 2, 200);
	rep_weights.add (txn, 3, 9); // Below the cache minimum

	std::vector<nano::account> reps{ 1, 2, 3, 4, 0 };
	auto weights = rep_weights.get (reps);
	ASSERT_EQ (5, weights.size ());
	ASSERT_EQ (100, weights.at (1));
	ASSERT_EQ (200, weights.at (2));
	ASSERT_EQ (0, weights.at (3));
	ASSERT_EQ (0, weights.at (4));
	ASSERT_EQ (0, weights.at (0));

	// Every entry matches the single read
	for (auto const & rep : reps)
	{
		ASSERT_EQ (rep_weights.get (rep), weights.at (rep));
	}

	// Duplicates collapse, an empty request yields an empty result
	std::vector<nano::account> duplicates{ 1, 1 };
	ASSERT_EQ (1, rep_weights.get (duplicates).size ());
	ASSERT_TRUE (rep_weights.get (std::vector<nano::account>{}).empty ());
}

/*
 * A batch read is one consistent snapshot: a move between two reps, which updates both under one lock, is either fully visible or not at all.
 * A writer shuffles weight back and forth between two reps while a reader keeps reading both; the sum must never drift.
 * Reading the reps one at a time could observe the source before the move and the destination after it, double counting the moved amount or losing it.
 */
TEST (ledger, rep_weights_batch_snapshot)
{
	auto store{ nano::test::make_store () };
	nano::rep_weights rep_weights{ store->rep_weight };
	nano::account const rep1{ 1 };
	nano::account const rep2{ 2 };
	nano::uint128_t const total{ 150 };
	nano::uint128_t const amount{ 50 };
	std::vector<nano::account> const reps{ rep1, rep2 };

	{
		auto txn{ store->tx_begin_write () };
		rep_weights.add (txn, rep1, 100);
		rep_weights.add (txn, rep2, 50);
	}

	size_t const rounds{ 100 };
	std::atomic<bool> done{ false };
	std::atomic<size_t> reads{ 0 };
	std::atomic<size_t> inconsistent{ 0 };

	// Each update is followed by at least one snapshot before the next, so the reader keeps pace with the writer and cannot miss the run
	auto await_read = [&] {
		auto const target = reads.load () + 1;
		while (reads.load () < target)
		{
			std::this_thread::yield ();
		}
	};

	// The write transaction is opened on the writer thread, as the store requires
	std::thread writer ([&] {
		auto txn{ store->tx_begin_write () };
		for (size_t i = 0; i < rounds; ++i)
		{
			rep_weights.move (txn, rep1, rep2, amount);
			await_read ();
			rep_weights.move (txn, rep2, rep1, amount);
			await_read ();
		}
		done = true;
	});

	std::thread reader ([&] {
		while (!done)
		{
			auto weights = rep_weights.get (reps);
			++reads;
			if (weights.at (rep1) + weights.at (rep2) != total)
			{
				++inconsistent;
			}
		}
	});

	writer.join ();
	reader.join ();

	ASSERT_EQ (0, inconsistent.load ());
	ASSERT_GE (reads.load (), 2 * rounds);
	ASSERT_EQ (100, rep_weights.get (rep1));
	ASSERT_EQ (50, rep_weights.get (rep2));
}

/*
 * A block that changes representative and balance at once updates two reps and the totals as one cache update: a batch read sees the old state or the new state, never a hybrid.
 * A writer applies such an update back and forth between two reps while a reader keeps batch-reading both; every observed pair must be one of the two legitimate states.
 * Applying it as a move followed by a separate add or sub would expose the state between the two steps, where the balance difference is missing from or left behind on one rep.
 */
TEST (ledger, rep_weights_move_add_sub_snapshot)
{
	auto store{ nano::test::make_store () };
	nano::rep_weights rep_weights{ store->rep_weight };
	nano::account const rep1{ 1 };
	nano::account const rep2{ 2 };
	std::vector<nano::account> const reps{ rep1, rep2 };

	{
		auto txn{ store->tx_begin_write () };
		rep_weights.add (txn, rep1, 100);
		rep_weights.add (txn, rep2, 50);
	}

	// The update moves everything from rep1 to rep2 and adds 20 on the way, the reverse takes the 20 away again, so exactly two states are legitimate
	auto legitimate = [] (nano::uint128_t const & weight1, nano::uint128_t const & weight2) {
		return (weight1 == 100 && weight2 == 50) || (weight1 == 0 && weight2 == 170);
	};

	size_t const rounds{ 100 };
	std::atomic<bool> done{ false };
	std::atomic<size_t> reads{ 0 };
	std::atomic<size_t> inconsistent{ 0 };

	// Each update is followed by at least one snapshot before the next, so the reader keeps pace with the writer and cannot miss the run
	auto await_read = [&] {
		auto const target = reads.load () + 1;
		while (reads.load () < target)
		{
			std::this_thread::yield ();
		}
	};

	// The write transaction is opened on the writer thread, as the store requires
	std::thread writer ([&] {
		auto txn{ store->tx_begin_write () };
		for (size_t i = 0; i < rounds; ++i)
		{
			rep_weights.move_add_sub (txn, rep1, 100, rep2, 120);
			await_read ();
			rep_weights.move_add_sub (txn, rep2, 120, rep1, 100);
			await_read ();
		}
		done = true;
	});

	std::thread reader ([&] {
		while (!done)
		{
			auto weights = rep_weights.get (reps);
			++reads;
			if (!legitimate (weights.at (rep1), weights.at (rep2)))
			{
				++inconsistent;
			}
		}
	});

	writer.join ();
	reader.join ();

	ASSERT_EQ (0, inconsistent.load ());
	ASSERT_GE (reads.load (), 2 * rounds);
	ASSERT_EQ (100, rep_weights.get (rep1));
	ASSERT_EQ (50, rep_weights.get (rep2));
}

/*
 * Deterministic counterpart of the snapshot test above: the store is hooked so that every access to the rep weights table during an update also batch-reads the cache, as a reader interleaving at exactly that point would.
 * Those accesses all happen before the cache lock is taken, so each read must show the state before the update or the state after it, never anything in between.
 * The former implementation applied an unequal update as a move followed by a separate add or sub, and the store accesses of the second step ran with the cache half updated.
 */
TEST (ledger, rep_weights_move_add_sub_mid_update)
{
	auto hooked = nano::test::make_hooked_store ();
	auto & store = *hooked.store;
	nano::rep_weights rep_weights{ store.rep_weight };
	nano::account const rep1{ 1 };
	nano::account const rep2{ 2 };
	std::vector<nano::account> const reps{ rep1, rep2 };
	auto txn{ store.tx_begin_write () };
	rep_weights.add (txn, rep1, 100);
	rep_weights.add (txn, rep2, 50);

	// The same two legitimate states as in the snapshot test
	auto legitimate = [] (nano::uint128_t const & weight1, nano::uint128_t const & weight2) {
		return (weight1 == 100 && weight2 == 50) || (weight1 == 0 && weight2 == 170);
	};

	size_t observations{ 0 };
	size_t inconsistent{ 0 };
	hooked.backend.before_access = [&] (nano::store::table table) {
		if (table == nano::store::table::rep_weights)
		{
			auto weights = rep_weights.get (reps);
			++observations;
			if (!legitimate (weights.at (rep1), weights.at (rep2)))
			{
				++inconsistent;
			}
		}
	};

	rep_weights.move_add_sub (txn, rep1, 100, rep2, 120);
	ASSERT_EQ (0, rep_weights.get (rep1));
	ASSERT_EQ (170, rep_weights.get (rep2));
	rep_weights.move_add_sub (txn, rep2, 120, rep1, 100);
	ASSERT_EQ (100, rep_weights.get (rep1));
	ASSERT_EQ (50, rep_weights.get (rep2));
	hooked.backend.before_access = nullptr;

	// Each update reads and writes both reps in the store, and every one of those accesses saw a whole state
	ASSERT_GE (observations, 8);
	ASSERT_EQ (0, inconsistent);
}

/*
 * The whole-cache snapshot holds every representative at or above the cache minimum with its exact weight, and nothing for a representative below it or one whose weight dropped to zero.
 * It is a copy, so a snapshot already taken stays as it was while the cache moves on.
 */
TEST (ledger, rep_weights_get_all)
{
	auto store{ nano::test::make_store () };
	nano::uint128_t const min_weight{ 10 };
	nano::rep_weights rep_weights{ store->rep_weight, min_weight };
	nano::account const rep_at{ 1 };
	nano::account const rep_above{ 2 };
	nano::account const rep_below{ 3 };
	nano::account const rep_emptied{ 4 };
	auto txn{ store->tx_begin_write () };

	// One rep exactly on the minimum, one above it, one below it and one that loses all its weight
	rep_weights.add (txn, rep_at, 10);
	rep_weights.add (txn, rep_above, 200);
	rep_weights.add (txn, rep_below, 9);
	rep_weights.add (txn, rep_emptied, 50);
	rep_weights.sub (txn, rep_emptied, 50);

	// The snapshot holds exactly the cached reps, with the weights the single read returns
	auto const snapshot = rep_weights.get_all ();
	ASSERT_EQ ((nano::rep_weight_map{ { rep_at, 10 }, { rep_above, 200 } }), snapshot);
	ASSERT_EQ (rep_weights.size (), snapshot.size ());
	for (auto const & [rep, weight] : snapshot)
	{
		ASSERT_EQ (rep_weights.get (rep), weight);
	}

	// A later move lifts the rep below the minimum into the cache, the snapshot taken before keeps the old state
	rep_weights.move (txn, rep_above, rep_below, 100);
	ASSERT_EQ ((nano::rep_weight_map{ { rep_at, 10 }, { rep_above, 200 } }), snapshot);
	ASSERT_EQ ((nano::rep_weight_map{ { rep_at, 10 }, { rep_above, 100 }, { rep_below, 109 } }), rep_weights.get_all ());
}

/*
 * The consistency check stops the node when committed and unused weight no longer add up to the whole supply, as a weight update applied twice or lost would leave them.
 */
TEST (ledger_DeathTest, rep_weights_verify_consistency_supply)
{
	testing::FLAGS_gtest_death_test_style = "threadsafe";

	auto store{ nano::test::make_store () };
	nano::rep_weights rep_weights{ store->rep_weight };
	auto const supply = std::numeric_limits<nano::uint128_t>::max ();

	// Committed and unused weight make up the whole supply, so the check passes
	rep_weights.put (1, 100);
	rep_weights.put_unused (supply - 100);
	rep_weights.verify_consistency (0);

	// One more loaded weight puts the totals above the supply
	rep_weights.put (2, 100);
	ASSERT_DEATH_IF_SUPPORTED (rep_weights.verify_consistency (0), "total_weight == ");
}

/*
 * Burned funds stay receivable forever, so their weight can only be unused, and the check stops the node when the committed weight leaves no room for the burned balance.
 */
TEST (ledger_DeathTest, rep_weights_verify_consistency_burn)
{
	testing::FLAGS_gtest_death_test_style = "threadsafe";

	auto store{ nano::test::make_store () };
	nano::rep_weights rep_weights{ store->rep_weight };

	// The whole supply is committed, which is consistent as long as nothing is burned
	rep_weights.put (1, std::numeric_limits<nano::uint128_t>::max ());
	rep_weights.verify_consistency (0);

	// A burned balance would have to be part of the committed weight
	ASSERT_DEATH_IF_SUPPORTED (rep_weights.verify_consistency (1), "weight_committed <= expected_total");
}

TEST (ledger, double_open)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto store = nano::test::make_store (logger, stats);
	nano::ledger ledger (*store, nano::dev::network_params, stats, logger);
	auto transaction = ledger.tx_begin_write ();
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	nano::keypair key2;
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key2.pub)
				 .balance (1)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto open1 = builder
				 .open ()
				 .source (send1->hash ())
				 .representative (key2.pub)
				 .account (key2.pub)
				 .sign (key2.prv, key2.pub)
				 .work (*pool.generate (key2.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open1));
	auto open2 = builder
				 .open ()
				 .source (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .account (key2.pub)
				 .sign (key2.prv, key2.pub)
				 .work (*pool.generate (key2.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, open2));
}

TEST (ledger, double_receive)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key2;
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key2.pub)
				 .balance (1)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto open1 = builder
				 .open ()
				 .source (send1->hash ())
				 .representative (key2.pub)
				 .account (key2.pub)
				 .sign (key2.prv, key2.pub)
				 .work (*pool.generate (key2.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open1));
	auto receive1 = builder
					.receive ()
					.previous (open1->hash ())
					.source (send1->hash ())
					.sign (key2.prv, key2.pub)
					.work (*pool.generate (open1->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::unreceivable, ledger.process (transaction, receive1));
}

TEST (votes, check_signature)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.online_weight_minimum = std::numeric_limits<nano::uint128_t>::max ();
	auto & node1 = *system.add_node (node_config);
	nano::keypair key1;
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key1.pub)
				 .balance (nano::dev::constants.genesis_amount - 100)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*send1);
	{
		auto transaction = node1.ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, node1.ledger.process (transaction, send1));
	}
	auto election1 = nano::test::start_election (system, node1, send1->hash ());
	ASSERT_EQ (0, election1->votes ().size ());
	auto vote1 = nano::test::make_vote (nano::dev::genesis_key, { send1 }, nano::vote::timestamp_min * 1, 0);
	vote1->signature.bytes[0] ^= 1;
	ASSERT_EQ (nano::vote_code::invalid, node1.vote_processor.vote_blocking (vote1, std::make_shared<nano::transport::inproc::channel> (node1, node1)));
	vote1->signature.bytes[0] ^= 1;
	ASSERT_EQ (nano::vote_code::vote, node1.vote_processor.vote_blocking (vote1, std::make_shared<nano::transport::inproc::channel> (node1, node1)));
	ASSERT_EQ (nano::vote_code::replay, node1.vote_processor.vote_blocking (vote1, std::make_shared<nano::transport::inproc::channel> (node1, node1)));
}

TEST (votes, add_one)
{
	nano::test::system system (1);
	auto & node1 (*system.nodes[0]);
	nano::keypair key1;
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key1.pub)
				 .balance (nano::dev::constants.genesis_amount - 100)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*send1);
	auto transaction = node1.ledger.tx_begin_write ();
	ASSERT_EQ (nano::block_status::progress, node1.ledger.process (transaction, send1));
	node1.start_election (send1);
	ASSERT_TIMELY (5s, node1.active.election (send1->qualified_root ()));
	auto election1 = node1.active.election (send1->qualified_root ());
	ASSERT_EQ (0, election1->votes ().size ());
	auto vote1 = nano::test::make_vote (nano::dev::genesis_key, { send1 }, nano::vote::timestamp_min * 1, 0);
	ASSERT_EQ (nano::vote_code::vote, node1.vote_router.vote (vote1).at (send1->hash ()));
	auto vote2 = nano::test::make_vote (nano::dev::genesis_key, { send1 }, nano::vote::timestamp_min * 2, 0);
	ASSERT_EQ (nano::vote_code::ignored, node1.vote_router.vote (vote2).at (send1->hash ())); // Ignored due to vote cooldown
	ASSERT_EQ (1, election1->votes ().size ());
	auto votes1 (election1->votes ());
	auto existing1 (votes1.find (nano::dev::genesis_key.pub));
	ASSERT_NE (votes1.end (), existing1);
	ASSERT_EQ (send1->hash (), existing1->second.hash);
	auto winner (*election1->tally ().begin ());
	ASSERT_EQ (*send1, *winner.second);
	ASSERT_EQ (nano::dev::constants.genesis_amount - 100, winner.first.weight);
}

// Higher timestamps change the vote
TEST (votes, add_existing)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.online_weight_minimum = nano::dev::constants.genesis_amount;
	node_config.backlog_scan->enable = false;
	auto & node1 = *system.add_node (node_config);
	nano::keypair key1;
	nano::block_builder builder;
	std::shared_ptr<nano::block> send1 = builder.state ()
										 .account (nano::dev::genesis_key.pub)
										 .previous (nano::dev::genesis->hash ())
										 .representative (nano::dev::genesis_key.pub) // No representative, blocks can't confirm
										 .balance (nano::dev::constants.genesis_amount / 2 - nano::Knano_ratio)
										 .link (key1.pub)
										 .work (0)
										 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
										 .build ();
	node1.work_generate_blocking (*send1);
	ASSERT_EQ (nano::block_status::progress, node1.ledger.process (node1.ledger.tx_begin_write (), send1));
	auto election1 = nano::test::start_election (system, node1, send1->hash ());
	auto vote1 = nano::test::make_vote (nano::dev::genesis_key, { send1 }, nano::vote::timestamp_min * 1, 0);
	ASSERT_EQ (nano::vote_code::vote, node1.vote_router.vote (vote1).at (send1->hash ()));
	// Block is already processed from vote
	ASSERT_FALSE (node1.active.publish (send1));
	ASSERT_EQ (nano::vote::timestamp_min * 1, election1->votes ()[nano::dev::genesis_key.pub].timestamp);
	nano::keypair key2;
	std::shared_ptr<nano::block> send2 = builder.state ()
										 .account (nano::dev::genesis_key.pub)
										 .previous (nano::dev::genesis->hash ())
										 .representative (nano::dev::genesis_key.pub) // No representative, blocks can't confirm
										 .balance (nano::dev::constants.genesis_amount / 2 - nano::Knano_ratio)
										 .link (key2.pub)
										 .work (0)
										 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
										 .build ();
	node1.work_generate_blocking (*send2);
	ASSERT_TRUE (node1.active.publish (send2));
	ASSERT_TIMELY (5s, node1.active.active (*send2));
	auto vote2 = nano::test::make_vote (nano::dev::genesis_key, { send2 }, nano::vote::timestamp_min * 2, 0);
	// The higher-timestamp vote is recorded once the vote cooldown has passed, resend until then
	ASSERT_TIMELY (5s, [&] () {
		node1.vote_router.vote (vote2);
		return election1->votes ()[nano::dev::genesis_key.pub].timestamp == nano::vote::timestamp_min * 2;
	}());
	// Also resend the old vote, and see if we respect the timestamp
	ASSERT_EQ (nano::vote_code::replay, node1.vote_router.vote (vote1).at (send1->hash ()));
	ASSERT_EQ (nano::vote::timestamp_min * 2, election1->votes ()[nano::dev::genesis_key.pub].timestamp);
	auto votes (election1->votes ());
	ASSERT_EQ (1, votes.size ());
	ASSERT_NE (votes.end (), votes.find (nano::dev::genesis_key.pub));
	ASSERT_EQ (send2->hash (), votes[nano::dev::genesis_key.pub].hash);
	ASSERT_EQ (*send2, *election1->tally ().begin ()->second);
}

// Lower timestamps are ignored
TEST (votes, add_old)
{
	nano::test::system system (1);
	auto & node1 (*system.nodes[0]);
	nano::keypair key1;
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key1.pub)
				 .balance (0)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*send1);
	auto transaction = node1.ledger.tx_begin_write ();
	ASSERT_EQ (nano::block_status::progress, node1.ledger.process (transaction, send1));
	node1.start_election (send1);
	ASSERT_TIMELY (5s, node1.active.election (send1->qualified_root ()));
	auto election1 = node1.active.election (send1->qualified_root ());
	auto vote1 = nano::test::make_vote (nano::dev::genesis_key, { send1 }, nano::vote::timestamp_min * 2, 0);
	auto channel (std::make_shared<nano::transport::inproc::channel> (node1, node1));
	node1.vote_processor.vote_blocking (vote1, channel);
	nano::keypair key2;
	auto send2 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key2.pub)
				 .balance (0)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*send2);
	auto vote2 = std::make_shared<nano::vote> (nano::dev::genesis_key.pub, nano::dev::genesis_key.prv, nano::vote::timestamp_min * 1, 0, nano::test::unrooted ({ send2->hash () }));
	node1.vote_processor.vote_blocking (vote2, channel);
	ASSERT_EQ (1, election1->votes ().size ());
	auto votes (election1->votes ());
	ASSERT_NE (votes.end (), votes.find (nano::dev::genesis_key.pub));
	ASSERT_EQ (send1->hash (), votes[nano::dev::genesis_key.pub].hash);
	ASSERT_EQ (*send1, *election1->winner ());
}

// Lower timestamps are accepted for different accounts
// Test disabled because it's failing intermittently.
// PR in which it got disabled: https://github.com/nanocurrency/nano-node/pull/3629
// Issue for investigating it: https://github.com/nanocurrency/nano-node/issues/3631
TEST (votes, DISABLED_add_old_different_account)
{
	nano::test::system system (1);
	auto & node1 (*system.nodes[0]);
	nano::keypair key1;
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key1.pub)
				 .balance (0)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*send1);
	auto send2 = builder
				 .send ()
				 .previous (send1->hash ())
				 .destination (key1.pub)
				 .balance (0)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*send2);
	ASSERT_EQ (nano::block_status::progress, node1.process (send1));
	ASSERT_EQ (nano::block_status::progress, node1.process (send2));
	ASSERT_TRUE (nano::test::start_elections (system, node1, { send1, send2 }));
	auto election1 = node1.active.election (send1->qualified_root ());
	ASSERT_NE (nullptr, election1);
	auto election2 = node1.active.election (send2->qualified_root ());
	ASSERT_NE (nullptr, election2);
	ASSERT_EQ (0, election1->votes ().size ());
	ASSERT_EQ (0, election2->votes ().size ());
	auto vote1 = nano::test::make_vote (nano::dev::genesis_key, { send1 }, nano::vote::timestamp_min * 2, 0);
	auto channel (std::make_shared<nano::transport::inproc::channel> (node1, node1));
	auto vote_result1 (node1.vote_processor.vote_blocking (vote1, channel));
	ASSERT_EQ (nano::vote_code::vote, vote_result1);
	ASSERT_EQ (1, election1->votes ().size ());
	ASSERT_EQ (0, election2->votes ().size ());
	auto vote2 = nano::test::make_vote (nano::dev::genesis_key, { send2 }, nano::vote::timestamp_min * 1, 0);
	auto vote_result2 (node1.vote_processor.vote_blocking (vote2, channel));
	ASSERT_EQ (nano::vote_code::vote, vote_result2);
	ASSERT_EQ (1, election1->votes ().size ());
	ASSERT_EQ (1, election2->votes ().size ());
	auto votes1 (election1->votes ());
	auto votes2 (election2->votes ());
	ASSERT_NE (votes1.end (), votes1.find (nano::dev::genesis_key.pub));
	ASSERT_NE (votes2.end (), votes2.find (nano::dev::genesis_key.pub));
	ASSERT_EQ (send1->hash (), votes1[nano::dev::genesis_key.pub].hash);
	ASSERT_EQ (send2->hash (), votes2[nano::dev::genesis_key.pub].hash);
	ASSERT_EQ (*send1, *election1->winner ());
	ASSERT_EQ (*send2, *election2->winner ());
}

// The voting cooldown is respected
TEST (votes, add_cooldown)
{
	nano::test::system system (1);
	auto & node1 (*system.nodes[0]);
	nano::keypair key1;
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key1.pub)
				 .balance (0)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*send1);
	auto transaction = node1.ledger.tx_begin_write ();
	ASSERT_EQ (nano::block_status::progress, node1.ledger.process (transaction, send1));
	node1.start_election (send1);
	ASSERT_TIMELY (5s, node1.active.election (send1->qualified_root ()));
	auto election1 = node1.active.election (send1->qualified_root ());
	auto vote1 = nano::test::make_vote (nano::dev::genesis_key, { send1 }, nano::vote::timestamp_min * 1, 0);
	auto channel (std::make_shared<nano::transport::inproc::channel> (node1, node1));
	node1.vote_processor.vote_blocking (vote1, channel);
	nano::keypair key2;
	auto send2 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key2.pub)
				 .balance (0)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*send2);
	auto vote2 = nano::test::make_vote (nano::dev::genesis_key, { send2 }, nano::vote::timestamp_min * 2, 0);
	node1.vote_processor.vote_blocking (vote2, channel);
	ASSERT_EQ (1, election1->votes ().size ());
	auto votes (election1->votes ());
	ASSERT_NE (votes.end (), votes.find (nano::dev::genesis_key.pub));
	ASSERT_EQ (send1->hash (), votes[nano::dev::genesis_key.pub].hash);
	ASSERT_EQ (*send1, *election1->winner ());
}

// Query for block successor
TEST (ledger, successor)
{
	nano::test::system system (1);
	auto & node1 (*system.nodes[0]);
	nano::keypair key1;
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key1.pub)
				 .balance (0)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*send1);
	auto transaction = node1.ledger.tx_begin_write ();
	ASSERT_EQ (nano::block_status::progress, node1.ledger.process (transaction, send1));
	ASSERT_EQ (*send1, *node1.ledger.any.block_get (transaction, node1.ledger.any.block_successor (transaction, nano::qualified_root (nano::root (0), nano::dev::genesis->hash ())).value ()));
	ASSERT_EQ (*nano::dev::genesis, *node1.ledger.any.block_get (transaction, node1.ledger.any.block_successor (transaction, nano::dev::genesis->qualified_root ()).value ()));
	ASSERT_FALSE (node1.ledger.any.block_successor (transaction, nano::qualified_root (0)));
}

TEST (ledger, fail_change_old)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block = builder
				 .change ()
				 .previous (nano::dev::genesis->hash ())
				 .representative (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto result1 = ledger.process (transaction, block);
	ASSERT_EQ (nano::block_status::progress, result1);
	auto result2 = ledger.process (transaction, block);
	ASSERT_EQ (nano::block_status::old, result2);
}

TEST (ledger, fail_change_gap_previous)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block = builder
				 .change ()
				 .previous (1)
				 .representative (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::root (1)))
				 .build ();
	auto result1 = ledger.process (transaction, block);
	ASSERT_EQ (nano::block_status::gap_previous, result1);
}

TEST (ledger, fail_state_bad_signature)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto block = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (0)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::keypair ().prv, 0)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto result1 = ledger.process (transaction, block);
	ASSERT_EQ (nano::block_status::bad_signature, result1);
}

TEST (ledger, fail_epoch_bad_signature)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto block = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount)
				 .link (ledger.epoch_link (nano::epoch::epoch_1))
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	block->signature.bytes[0] ^= 1;
	auto result1 = ledger.process (transaction, block);
	ASSERT_EQ (nano::block_status::bad_signature, result1); // Fails epoch signature
	block->signature.bytes[0] ^= 1;
	auto result2 = ledger.process (transaction, block);
	ASSERT_EQ (nano::block_status::progress, result2); // Succeeds with epoch signature
}

TEST (ledger, fail_change_bad_signature)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block = builder
				 .change ()
				 .previous (nano::dev::genesis->hash ())
				 .representative (key1.pub)
				 .sign (nano::keypair ().prv, 0)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto result1 = ledger.process (transaction, block);
	ASSERT_EQ (nano::block_status::bad_signature, result1);
}

TEST (ledger, fail_change_fork)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block1 = builder
				  .change ()
				  .previous (nano::dev::genesis->hash ())
				  .representative (key1.pub)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	auto result1 = ledger.process (transaction, block1);
	ASSERT_EQ (nano::block_status::progress, result1);
	nano::keypair key2;
	auto block2 = builder
				  .change ()
				  .previous (nano::dev::genesis->hash ())
				  .representative (key2.pub)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	auto result2 = ledger.process (transaction, block2);
	ASSERT_EQ (nano::block_status::fork, result2);
}

TEST (ledger, fail_send_old)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key1.pub)
				 .balance (1)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto result1 = ledger.process (transaction, block);
	ASSERT_EQ (nano::block_status::progress, result1);
	auto result2 = ledger.process (transaction, block);
	ASSERT_EQ (nano::block_status::old, result2);
}

TEST (ledger, fail_send_gap_previous)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block = builder
				 .send ()
				 .previous (1)
				 .destination (key1.pub)
				 .balance (1)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::root (1)))
				 .build ();
	auto result1 = ledger.process (transaction, block);
	ASSERT_EQ (nano::block_status::gap_previous, result1);
}

TEST (ledger, fail_send_bad_signature)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key1.pub)
				 .balance (1)
				 .sign (nano::keypair ().prv, 0)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto result1 = ledger.process (transaction, block);
	ASSERT_EQ (nano::block_status::bad_signature, result1);
}

TEST (ledger, fail_send_negative_spend)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (key1.pub)
				  .balance (1)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block1));
	nano::keypair key2;
	auto block2 = builder
				  .send ()
				  .previous (block1->hash ())
				  .destination (key2.pub)
				  .balance (2)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block1->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::negative_spend, ledger.process (transaction, block2));
}

TEST (ledger, fail_send_fork)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (key1.pub)
				  .balance (1)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block1));
	nano::keypair key2;
	auto block2 = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (key2.pub)
				  .balance (1)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, block2));
}

TEST (ledger, fail_open_old)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (key1.pub)
				  .balance (1)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block1));
	auto block2 = builder
				  .open ()
				  .source (block1->hash ())
				  .representative (1)
				  .account (key1.pub)
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (key1.pub))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block2));
	ASSERT_EQ (nano::block_status::old, ledger.process (transaction, block2));
}

TEST (ledger, fail_open_gap_source)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block2 = builder
				  .open ()
				  .source (1)
				  .representative (1)
				  .account (key1.pub)
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (key1.pub))
				  .build ();
	auto result2 = ledger.process (transaction, block2);
	ASSERT_EQ (nano::block_status::gap_source, result2);
}

TEST (ledger, fail_open_bad_signature)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (key1.pub)
				  .balance (1)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block1));
	auto block2 = builder
				  .open ()
				  .source (block1->hash ())
				  .representative (1)
				  .account (key1.pub)
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (key1.pub))
				  .build ();
	block2->signature.clear ();
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, block2));
}

TEST (ledger, fail_open_fork_previous)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (key1.pub)
				  .balance (1)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block1));
	auto block2 = builder
				  .send ()
				  .previous (block1->hash ())
				  .destination (key1.pub)
				  .balance (0)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block1->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block2));
	auto block3 = builder
				  .open ()
				  .source (block1->hash ())
				  .representative (1)
				  .account (key1.pub)
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (key1.pub))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block3));
	auto block4 = builder
				  .open ()
				  .source (block2->hash ())
				  .representative (1)
				  .account (key1.pub)
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (key1.pub))
				  .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, block4));
	ASSERT_EQ (store.account.count (transaction), ledger.account_count ());
}

TEST (ledger, fail_open_account_mismatch)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (key1.pub)
				  .balance (1)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block1));
	nano::keypair badkey;
	auto block2 = builder
				  .open ()
				  .source (block1->hash ())
				  .representative (1)
				  .account (badkey.pub)
				  .sign (badkey.prv, badkey.pub)
				  .work (*pool.generate (badkey.pub))
				  .build ();
	ASSERT_NE (nano::block_status::progress, ledger.process (transaction, block2));
	ASSERT_EQ (store.account.count (transaction), ledger.account_count ());
}

TEST (ledger, fail_receive_old)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (key1.pub)
				  .balance (1)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block1));
	auto block2 = builder
				  .send ()
				  .previous (block1->hash ())
				  .destination (key1.pub)
				  .balance (0)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block1->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block2));
	auto block3 = builder
				  .open ()
				  .source (block1->hash ())
				  .representative (1)
				  .account (key1.pub)
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (key1.pub))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block3));
	auto block4 = builder
				  .receive ()
				  .previous (block3->hash ())
				  .source (block2->hash ())
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (block3->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block4));
	ASSERT_EQ (nano::block_status::old, ledger.process (transaction, block4));
}

TEST (ledger, fail_receive_gap_source)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (key1.pub)
				  .balance (1)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	auto result1 = ledger.process (transaction, block1);
	ASSERT_EQ (nano::block_status::progress, result1);
	auto block2 = builder
				  .send ()
				  .previous (block1->hash ())
				  .destination (key1.pub)
				  .balance (0)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block1->hash ()))
				  .build ();
	auto result2 = ledger.process (transaction, block2);
	ASSERT_EQ (nano::block_status::progress, result2);
	auto block3 = builder
				  .open ()
				  .source (block1->hash ())
				  .representative (1)
				  .account (key1.pub)
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (key1.pub))
				  .build ();
	auto result3 = ledger.process (transaction, block3);
	ASSERT_EQ (nano::block_status::progress, result3);
	auto block4 = builder
				  .receive ()
				  .previous (block3->hash ())
				  .source (1)
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (block3->hash ()))
				  .build ();
	auto result4 = ledger.process (transaction, block4);
	ASSERT_EQ (nano::block_status::gap_source, result4);
}

TEST (ledger, fail_receive_overreceive)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (key1.pub)
				  .balance (1)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	auto result1 = ledger.process (transaction, block1);
	ASSERT_EQ (nano::block_status::progress, result1);
	auto block2 = builder
				  .open ()
				  .source (block1->hash ())
				  .representative (1)
				  .account (key1.pub)
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (key1.pub))
				  .build ();
	auto result3 = ledger.process (transaction, block2);
	ASSERT_EQ (nano::block_status::progress, result3);
	auto block3 = builder
				  .receive ()
				  .previous (block2->hash ())
				  .source (block1->hash ())
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (block2->hash ()))
				  .build ();
	auto result4 = ledger.process (transaction, block3);
	ASSERT_EQ (nano::block_status::unreceivable, result4);
}

TEST (ledger, fail_receive_bad_signature)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (key1.pub)
				  .balance (1)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	auto result1 = ledger.process (transaction, block1);
	ASSERT_EQ (nano::block_status::progress, result1);
	auto block2 = builder
				  .send ()
				  .previous (block1->hash ())
				  .destination (key1.pub)
				  .balance (0)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block1->hash ()))
				  .build ();
	auto result2 = ledger.process (transaction, block2);
	ASSERT_EQ (nano::block_status::progress, result2);
	auto block3 = builder
				  .open ()
				  .source (block1->hash ())
				  .representative (1)
				  .account (key1.pub)
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (key1.pub))
				  .build ();
	auto result3 = ledger.process (transaction, block3);
	ASSERT_EQ (nano::block_status::progress, result3);
	auto block4 = builder
				  .receive ()
				  .previous (block3->hash ())
				  .source (block2->hash ())
				  .sign (nano::keypair ().prv, 0)
				  .work (*pool.generate (block3->hash ()))
				  .build ();
	auto result4 = ledger.process (transaction, block4);
	ASSERT_EQ (nano::block_status::bad_signature, result4);
}

TEST (ledger, fail_receive_gap_previous_opened)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (key1.pub)
				  .balance (1)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	auto result1 = ledger.process (transaction, block1);
	ASSERT_EQ (nano::block_status::progress, result1);
	auto block2 = builder
				  .send ()
				  .previous (block1->hash ())
				  .destination (key1.pub)
				  .balance (0)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block1->hash ()))
				  .build ();
	auto result2 = ledger.process (transaction, block2);
	ASSERT_EQ (nano::block_status::progress, result2);
	auto block3 = builder
				  .open ()
				  .source (block1->hash ())
				  .representative (1)
				  .account (key1.pub)
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (key1.pub))
				  .build ();
	auto result3 = ledger.process (transaction, block3);
	ASSERT_EQ (nano::block_status::progress, result3);
	auto block4 = builder
				  .receive ()
				  .previous (1)
				  .source (block2->hash ())
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (nano::root (1)))
				  .build ();
	auto result4 = ledger.process (transaction, block4);
	ASSERT_EQ (nano::block_status::gap_previous, result4);
}

TEST (ledger, fail_receive_gap_previous_unopened)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (key1.pub)
				  .balance (1)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	auto result1 = ledger.process (transaction, block1);
	ASSERT_EQ (nano::block_status::progress, result1);
	auto block2 = builder
				  .send ()
				  .previous (block1->hash ())
				  .destination (key1.pub)
				  .balance (0)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block1->hash ()))
				  .build ();
	auto result2 = ledger.process (transaction, block2);
	ASSERT_EQ (nano::block_status::progress, result2);
	auto block3 = builder
				  .receive ()
				  .previous (1)
				  .source (block2->hash ())
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (nano::root (1)))
				  .build ();
	auto result3 = ledger.process (transaction, block3);
	ASSERT_EQ (nano::block_status::gap_previous, result3);
}

TEST (ledger, fail_receive_fork_previous)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (key1.pub)
				  .balance (1)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	auto result1 = ledger.process (transaction, block1);
	ASSERT_EQ (nano::block_status::progress, result1);
	auto block2 = builder
				  .send ()
				  .previous (block1->hash ())
				  .destination (key1.pub)
				  .balance (0)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block1->hash ()))
				  .build ();
	auto result2 = ledger.process (transaction, block2);
	ASSERT_EQ (nano::block_status::progress, result2);
	auto block3 = builder
				  .open ()
				  .source (block1->hash ())
				  .representative (1)
				  .account (key1.pub)
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (key1.pub))
				  .build ();
	auto result3 = ledger.process (transaction, block3);
	ASSERT_EQ (nano::block_status::progress, result3);
	nano::keypair key2;
	auto block4 = builder
				  .send ()
				  .previous (block3->hash ())
				  .destination (key1.pub)
				  .balance (1)
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (block3->hash ()))
				  .build ();
	auto result4 = ledger.process (transaction, block4);
	ASSERT_EQ (nano::block_status::progress, result4);
	auto block5 = builder
				  .receive ()
				  .previous (block3->hash ())
				  .source (block2->hash ())
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (block3->hash ()))
				  .build ();
	auto result5 = ledger.process (transaction, block5);
	ASSERT_EQ (nano::block_status::fork, result5);
}

TEST (ledger, fail_receive_received_source)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (key1.pub)
				  .balance (2)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	auto result1 = ledger.process (transaction, block1);
	ASSERT_EQ (nano::block_status::progress, result1);
	auto block2 = builder
				  .send ()
				  .previous (block1->hash ())
				  .destination (key1.pub)
				  .balance (1)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block1->hash ()))
				  .build ();
	auto result2 = ledger.process (transaction, block2);
	ASSERT_EQ (nano::block_status::progress, result2);
	auto block6 = builder
				  .send ()
				  .previous (block2->hash ())
				  .destination (key1.pub)
				  .balance (0)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block2->hash ()))
				  .build ();
	auto result6 = ledger.process (transaction, block6);
	ASSERT_EQ (nano::block_status::progress, result6);
	auto block3 = builder
				  .open ()
				  .source (block1->hash ())
				  .representative (1)
				  .account (key1.pub)
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (key1.pub))
				  .build ();
	auto result3 = ledger.process (transaction, block3);
	ASSERT_EQ (nano::block_status::progress, result3);
	nano::keypair key2;
	auto block4 = builder
				  .send ()
				  .previous (block3->hash ())
				  .destination (key1.pub)
				  .balance (1)
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (block3->hash ()))
				  .build ();
	auto result4 = ledger.process (transaction, block4);
	ASSERT_EQ (nano::block_status::progress, result4);
	auto block5 = builder
				  .receive ()
				  .previous (block4->hash ())
				  .source (block2->hash ())
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (block4->hash ()))
				  .build ();
	auto result5 = ledger.process (transaction, block5);
	ASSERT_EQ (nano::block_status::progress, result5);
	auto block7 = builder
				  .receive ()
				  .previous (block3->hash ())
				  .source (block2->hash ())
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (block3->hash ()))
				  .build ();
	auto result7 = ledger.process (transaction, block7);
	ASSERT_EQ (nano::block_status::fork, result7);
}

TEST (ledger, latest_empty)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	nano::keypair key;
	auto transaction = ledger.tx_begin_read ();
	auto latest = ledger.any.account_head (transaction, key.pub);
	ASSERT_TRUE (latest.is_zero ());
}

TEST (ledger, latest_root)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key;
	ASSERT_EQ (key.pub, ledger.latest_root (transaction, key.pub).as_account ());
	auto hash1 = ledger.any.account_head (transaction, nano::dev::genesis_key.pub);
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (hash1)
				.destination (0)
				.balance (1)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (hash1))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
	ASSERT_EQ (send->hash (), ledger.latest_root (transaction, nano::dev::genesis_key.pub).as_block_hash ());
}

TEST (ledger, send_open_receive_rollback)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	auto info1 = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info1);
	nano::keypair key1;
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (info1->head)
				 .destination (key1.pub)
				 .balance (nano::dev::constants.genesis_amount - 50)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (info1->head))
				 .build ();
	auto return1 = ledger.process (transaction, send1);
	ASSERT_EQ (nano::block_status::progress, return1);
	auto send2 = builder
				 .send ()
				 .previous (send1->hash ())
				 .destination (key1.pub)
				 .balance (nano::dev::constants.genesis_amount - 100)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	auto return2 = ledger.process (transaction, send2);
	ASSERT_EQ (nano::block_status::progress, return2);
	nano::keypair key2;
	auto open = builder
				.open ()
				.source (send2->hash ())
				.representative (key2.pub)
				.account (key1.pub)
				.sign (key1.prv, key1.pub)
				.work (*pool.generate (key1.pub))
				.build ();
	auto return4 = ledger.process (transaction, open);
	ASSERT_EQ (nano::block_status::progress, return4);
	auto receive = builder
				   .receive ()
				   .previous (open->hash ())
				   .source (send1->hash ())
				   .sign (key1.prv, key1.pub)
				   .work (*pool.generate (open->hash ()))
				   .build ();
	auto return5 = ledger.process (transaction, receive);
	ASSERT_EQ (nano::block_status::progress, return5);
	nano::keypair key3;
	ASSERT_EQ (100, ledger.weight (key2.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 100, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, ledger.weight (key3.pub));
	auto change1 = builder
				   .change ()
				   .previous (send2->hash ())
				   .representative (key3.pub)
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*pool.generate (send2->hash ()))
				   .build ();
	auto return6 = ledger.process (transaction, change1);
	ASSERT_EQ (nano::block_status::progress, return6);
	ASSERT_EQ (100, ledger.weight (key2.pub));
	ASSERT_EQ (0, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 100, ledger.weight (key3.pub));
	ASSERT_FALSE (ledger.rollback (transaction, receive->hash ()));
	ASSERT_EQ (50, ledger.weight (key2.pub));
	ASSERT_EQ (0, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 100, ledger.weight (key3.pub));
	ASSERT_FALSE (ledger.rollback (transaction, open->hash ()));
	ASSERT_EQ (0, ledger.weight (key2.pub));
	ASSERT_EQ (0, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 100, ledger.weight (key3.pub));
	ASSERT_FALSE (ledger.rollback (transaction, change1->hash ()));
	ASSERT_EQ (0, ledger.weight (key2.pub));
	ASSERT_EQ (0, ledger.weight (key3.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 100, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_FALSE (ledger.rollback (transaction, send2->hash ()));
	ASSERT_EQ (0, ledger.weight (key2.pub));
	ASSERT_EQ (0, ledger.weight (key3.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 50, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_FALSE (ledger.rollback (transaction, send1->hash ()));
	ASSERT_EQ (0, ledger.weight (key2.pub));
	ASSERT_EQ (0, ledger.weight (key3.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - 0, ledger.weight (nano::dev::genesis_key.pub));
}

TEST (ledger, block_destination_source)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair dest;
	nano::uint128_t balance (nano::dev::constants.genesis_amount);
	balance -= nano::Knano_ratio;
	nano::block_builder builder;
	auto block1 = builder
				  .send ()
				  .previous (nano::dev::genesis->hash ())
				  .destination (dest.pub)
				  .balance (balance)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	balance -= nano::Knano_ratio;
	auto block2 = builder
				  .send ()
				  .previous (block1->hash ())
				  .destination (nano::dev::genesis_key.pub)
				  .balance (balance)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block1->hash ()))
				  .build ();
	balance += nano::Knano_ratio;
	auto block3 = builder
				  .receive ()
				  .previous (block2->hash ())
				  .source (block2->hash ())
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block2->hash ()))
				  .build ();
	balance -= nano::Knano_ratio;
	auto block4 = builder
				  .state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (block3->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (balance)
				  .link (dest.pub)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block3->hash ()))
				  .build ();
	balance -= nano::Knano_ratio;
	auto block5 = builder
				  .state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (block4->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (balance)
				  .link (nano::dev::genesis_key.pub)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block4->hash ()))
				  .build ();
	balance += nano::Knano_ratio;
	auto block6 = builder
				  .state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (block5->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (balance)
				  .link (block5->hash ())
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (block5->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block2));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block3));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block4));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block5));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, block6));
	ASSERT_EQ (balance, ledger.any.block_balance (transaction, block6->hash ()));
	ASSERT_EQ (dest.pub, block1->destination ());
	ASSERT_FALSE (block1->source_field ());
	ASSERT_EQ (nano::dev::genesis_key.pub, block2->destination ());
	ASSERT_FALSE (block2->source_field ());
	ASSERT_FALSE (block3->destination_field ());
	ASSERT_EQ (block2->hash (), block3->source ());
	ASSERT_EQ (dest.pub, block4->destination ());
	ASSERT_FALSE (block4->source_field ());
	ASSERT_EQ (nano::dev::genesis_key.pub, block5->destination ());
	ASSERT_FALSE (block5->source_field ());
	ASSERT_FALSE (block6->destination_field ());
	ASSERT_EQ (block5->hash (), block6->source ());
}

TEST (ledger, state_account)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_EQ (nano::dev::genesis_key.pub, ledger.any.block_account (transaction, send1->hash ()).value ());
}

TEST (ledger, state_send_receive)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send1->hash ()));
	auto send2 = ledger.any.block_get (transaction, send1->hash ());
	ASSERT_NE (nullptr, send2);
	ASSERT_EQ (*send1, *send2);
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.any.block_balance (transaction, send1->hash ()));
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_amount (transaction, send1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_TRUE (ledger.any.pending_get (transaction, nano::pending_key{ nano::dev::genesis_key.pub, send1->hash () }));
	ASSERT_EQ (2, send2->sideband ().height);
	ASSERT_TRUE (send2->is_send ());
	ASSERT_FALSE (send2->is_receive ());
	ASSERT_FALSE (send2->sideband ().details.is_epoch);
	auto receive1 = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (send1->hash ())
					.representative (nano::dev::genesis_key.pub)
					.balance (nano::dev::constants.genesis_amount)
					.link (send1->hash ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*pool.generate (send1->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, receive1->hash ()));
	auto receive2 = ledger.any.block_get (transaction, receive1->hash ());
	ASSERT_NE (nullptr, receive2);
	ASSERT_EQ (*receive1, *receive2);
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.any.block_balance (transaction, receive1->hash ()));
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_amount (transaction, receive1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key{ nano::dev::genesis_key.pub, send1->hash () }));
	ASSERT_EQ (store.account.count (transaction), ledger.account_count ());
	ASSERT_EQ (3, receive2->sideband ().height);
	ASSERT_FALSE (receive2->is_send ());
	ASSERT_TRUE (receive2->is_receive ());
	ASSERT_FALSE (receive2->sideband ().details.is_epoch);
}

TEST (ledger, state_receive)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send1->hash ()));
	auto send2 = ledger.any.block_get (transaction, send1->hash ());
	ASSERT_NE (nullptr, send2);
	ASSERT_EQ (*send1, *send2);
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.any.block_balance (transaction, send1->hash ()));
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_amount (transaction, send1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.weight (nano::dev::genesis_key.pub));
	auto receive1 = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (send1->hash ())
					.representative (nano::dev::genesis_key.pub)
					.balance (nano::dev::constants.genesis_amount)
					.link (send1->hash ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*pool.generate (send1->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, receive1->hash ()));
	auto receive2 = ledger.any.block_get (transaction, receive1->hash ());
	ASSERT_NE (nullptr, receive2);
	ASSERT_EQ (*receive1, *receive2);
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.any.block_balance (transaction, receive1->hash ()));
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_amount (transaction, receive1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (3, receive2->sideband ().height);
	ASSERT_FALSE (receive2->is_send ());
	ASSERT_TRUE (receive2->is_receive ());
	ASSERT_FALSE (receive2->sideband ().details.is_epoch);
}

TEST (ledger, state_rep_change)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair rep;
	nano::block_builder builder;
	auto change1 = builder
				   .state ()
				   .account (nano::dev::genesis_key.pub)
				   .previous (nano::dev::genesis->hash ())
				   .representative (rep.pub)
				   .balance (nano::dev::constants.genesis_amount)
				   .link (0)
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*pool.generate (nano::dev::genesis->hash ()))
				   .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, change1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, change1->hash ()));
	auto change2 = ledger.any.block_get (transaction, change1->hash ());
	ASSERT_NE (nullptr, change2);
	ASSERT_EQ (*change1, *change2);
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.any.block_balance (transaction, change1->hash ()));
	ASSERT_EQ (0, ledger.any.block_amount (transaction, change1->hash ()).value ().number ());
	ASSERT_EQ (0, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (rep.pub));
	ASSERT_EQ (2, change2->sideband ().height);
	ASSERT_FALSE (change2->is_send ());
	ASSERT_FALSE (change2->is_receive ());
	ASSERT_FALSE (change2->sideband ().details.is_epoch);
}

TEST (ledger, state_open)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair destination;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send1->hash ()));
	auto send2 = ledger.any.block_get (transaction, send1->hash ());
	ASSERT_NE (nullptr, send2);
	ASSERT_EQ (*send1, *send2);
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.any.block_balance (transaction, send1->hash ()));
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_amount (transaction, send1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_TRUE (ledger.any.pending_get (transaction, nano::pending_key{ destination.pub, send1->hash () }));
	auto open1 = builder
				 .state ()
				 .account (destination.pub)
				 .previous (0)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::Knano_ratio)
				 .link (send1->hash ())
				 .sign (destination.prv, destination.pub)
				 .work (*pool.generate (destination.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open1));
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key{ destination.pub, send1->hash () }));
	ASSERT_TRUE (ledger.any.block_exists (transaction, open1->hash ()));
	auto open2 = ledger.any.block_get (transaction, open1->hash ());
	ASSERT_NE (nullptr, open2);
	ASSERT_EQ (*open1, *open2);
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_balance (transaction, open1->hash ()));
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_amount (transaction, open1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (ledger.account_count (), store.account.count (transaction));
	ASSERT_EQ (1, open2->sideband ().height);
	ASSERT_FALSE (open2->is_send ());
	ASSERT_TRUE (open2->is_receive ());
	ASSERT_FALSE (open2->sideband ().details.is_epoch);
}

// Make sure old block types can't be inserted after a state block.
TEST (ledger, send_after_state_fail)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto send2 = builder
				 .send ()
				 .previous (send1->hash ())
				 .destination (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - (2 * nano::Knano_ratio))
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, send2));
}

// Make sure old block types can't be inserted after a state block.
TEST (ledger, receive_after_state_fail)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto receive1 = builder
					.receive ()
					.previous (send1->hash ())
					.source (send1->hash ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*pool.generate (send1->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, receive1));
}

// Make sure old block types can't be inserted after a state block.
TEST (ledger, change_after_state_fail)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	nano::keypair rep;
	auto change1 = builder
				   .change ()
				   .previous (send1->hash ())
				   .representative (rep.pub)
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*pool.generate (send1->hash ()))
				   .build ();
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, change1));
}

TEST (ledger, state_unreceivable_fail)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send1->hash ()));
	auto send2 = ledger.any.block_get (transaction, send1->hash ());
	ASSERT_NE (nullptr, send2);
	ASSERT_EQ (*send1, *send2);
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.any.block_balance (transaction, send1->hash ()));
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_amount (transaction, send1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.weight (nano::dev::genesis_key.pub));
	auto receive1 = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (send1->hash ())
					.representative (nano::dev::genesis_key.pub)
					.balance (nano::dev::constants.genesis_amount)
					.link (1)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*pool.generate (send1->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::gap_source, ledger.process (transaction, receive1));
}

TEST (ledger, state_receive_bad_amount_fail)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send1->hash ()));
	auto send2 = ledger.any.block_get (transaction, send1->hash ());
	ASSERT_NE (nullptr, send2);
	ASSERT_EQ (*send1, *send2);
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.any.block_balance (transaction, send1->hash ()));
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_amount (transaction, send1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.weight (nano::dev::genesis_key.pub));
	auto receive1 = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (send1->hash ())
					.representative (nano::dev::genesis_key.pub)
					.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
					.link (send1->hash ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*pool.generate (send1->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::balance_mismatch, ledger.process (transaction, receive1));
}

TEST (ledger, state_no_link_amount_fail)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	nano::keypair rep;
	auto change1 = builder
				   .state ()
				   .account (nano::dev::genesis_key.pub)
				   .previous (send1->hash ())
				   .representative (rep.pub)
				   .balance (nano::dev::constants.genesis_amount)
				   .link (0)
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*pool.generate (send1->hash ()))
				   .build ();
	ASSERT_EQ (nano::block_status::balance_mismatch, ledger.process (transaction, change1));
}

TEST (ledger, state_receive_wrong_account_fail)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send1->hash ()));
	auto send2 = ledger.any.block_get (transaction, send1->hash ());
	ASSERT_NE (nullptr, send2);
	ASSERT_EQ (*send1, *send2);
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.any.block_balance (transaction, send1->hash ()));
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_amount (transaction, send1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.weight (nano::dev::genesis_key.pub));
	nano::keypair key;
	auto receive1 = builder
					.state ()
					.account (key.pub)
					.previous (0)
					.representative (nano::dev::genesis_key.pub)
					.balance (nano::Knano_ratio)
					.link (send1->hash ())
					.sign (key.prv, key.pub)
					.work (*pool.generate (key.pub))
					.build ();
	ASSERT_EQ (nano::block_status::unreceivable, ledger.process (transaction, receive1));
}

TEST (ledger, state_open_state_fork)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair destination;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto open1 = builder
				 .state ()
				 .account (destination.pub)
				 .previous (0)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::Knano_ratio)
				 .link (send1->hash ())
				 .sign (destination.prv, destination.pub)
				 .work (*pool.generate (destination.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open1));
	auto open2 = builder
				 .open ()
				 .source (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .account (destination.pub)
				 .sign (destination.prv, destination.pub)
				 .work (*pool.generate (destination.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, open2));
	ASSERT_EQ (open1->root (), open2->root ());
}

TEST (ledger, state_state_open_fork)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair destination;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto open1 = builder
				 .open ()
				 .source (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .account (destination.pub)
				 .sign (destination.prv, destination.pub)
				 .work (*pool.generate (destination.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open1));
	auto open2 = builder
				 .state ()
				 .account (destination.pub)
				 .previous (0)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::Knano_ratio)
				 .link (send1->hash ())
				 .sign (destination.prv, destination.pub)
				 .work (*pool.generate (destination.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, open2));
	ASSERT_EQ (open1->root (), open2->root ());
	ASSERT_EQ (store.account.count (transaction), ledger.account_count ());
}

TEST (ledger, state_open_previous_fail)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair destination;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto open1 = builder
				 .state ()
				 .account (destination.pub)
				 .previous (1)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::Knano_ratio)
				 .link (send1->hash ())
				 .sign (destination.prv, destination.pub)
				 .work (*pool.generate (1))
				 .build ();
	ASSERT_EQ (nano::block_status::gap_previous, ledger.process (transaction, open1));
}

TEST (ledger, state_open_source_fail)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair destination;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto open1 = builder
				 .state ()
				 .account (destination.pub)
				 .previous (0)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (0)
				 .link (0)
				 .sign (destination.prv, destination.pub)
				 .work (*pool.generate (destination.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::gap_source, ledger.process (transaction, open1));
}

TEST (ledger, state_send_change)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair rep;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (rep.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send1->hash ()));
	auto send2 = ledger.any.block_get (transaction, send1->hash ());
	ASSERT_NE (nullptr, send2);
	ASSERT_EQ (*send1, *send2);
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.any.block_balance (transaction, send1->hash ()));
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_amount (transaction, send1->hash ()));
	ASSERT_EQ (0, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.weight (rep.pub));
	ASSERT_EQ (2, send2->sideband ().height);
	ASSERT_TRUE (send2->is_send ());
	ASSERT_FALSE (send2->is_receive ());
	ASSERT_FALSE (send2->sideband ().details.is_epoch);
}

TEST (ledger, state_receive_change)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send1->hash ()));
	auto send2 = ledger.any.block_get (transaction, send1->hash ());
	ASSERT_NE (nullptr, send2);
	ASSERT_EQ (*send1, *send2);
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.any.block_balance (transaction, send1->hash ()));
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_amount (transaction, send1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.weight (nano::dev::genesis_key.pub));
	nano::keypair rep;
	auto receive1 = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (send1->hash ())
					.representative (rep.pub)
					.balance (nano::dev::constants.genesis_amount)
					.link (send1->hash ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*pool.generate (send1->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, receive1->hash ()));
	auto receive2 = ledger.any.block_get (transaction, receive1->hash ());
	ASSERT_NE (nullptr, receive2);
	ASSERT_EQ (*receive1, *receive2);
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.any.block_balance (transaction, receive1->hash ()));
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_amount (transaction, receive1->hash ()));
	ASSERT_EQ (0, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (rep.pub));
	ASSERT_EQ (3, receive2->sideband ().height);
	ASSERT_FALSE (receive2->is_send ());
	ASSERT_TRUE (receive2->is_receive ());
	ASSERT_FALSE (receive2->sideband ().details.is_epoch);
}

TEST (ledger, state_open_old)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair destination;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto open1 = builder
				 .open ()
				 .source (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .account (destination.pub)
				 .sign (destination.prv, destination.pub)
				 .work (*pool.generate (destination.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open1));
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_balance (transaction, open1->hash ()));
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_amount (transaction, open1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (nano::dev::genesis_key.pub));
}

TEST (ledger, state_receive_old)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair destination;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - (2 * nano::Knano_ratio))
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	auto open1 = builder
				 .open ()
				 .source (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .account (destination.pub)
				 .sign (destination.prv, destination.pub)
				 .work (*pool.generate (destination.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open1));
	auto receive1 = builder
					.receive ()
					.previous (open1->hash ())
					.source (send2->hash ())
					.sign (destination.prv, destination.pub)
					.work (*pool.generate (open1->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
	ASSERT_EQ (2 * nano::Knano_ratio, ledger.any.block_balance (transaction, receive1->hash ()));
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_amount (transaction, receive1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (nano::dev::genesis_key.pub));
}

TEST (ledger, state_rollback_send)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send1->hash ()));
	auto send2 = ledger.any.block_get (transaction, send1->hash ());
	ASSERT_NE (nullptr, send2);
	ASSERT_EQ (*send1, *send2);
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.any.account_balance (transaction, nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.weight (nano::dev::genesis_key.pub));
	auto info = ledger.any.pending_get (transaction, nano::pending_key (nano::dev::genesis_key.pub, send1->hash ()));
	ASSERT_TRUE (info);
	ASSERT_EQ (nano::dev::genesis_key.pub, info->source);
	ASSERT_EQ (nano::Knano_ratio, info->amount.number ());
	ASSERT_FALSE (ledger.rollback (transaction, send1->hash ()));
	ASSERT_FALSE (ledger.any.block_exists (transaction, send1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.any.account_balance (transaction, nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key{ nano::dev::genesis_key.pub, send1->hash () }));
	ASSERT_FALSE (ledger.any.block_successor (transaction, nano::dev::genesis->hash ()));
	ASSERT_EQ (store.account.count (transaction), ledger.account_count ());
}

TEST (ledger, state_rollback_receive)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto receive1 = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (send1->hash ())
					.representative (nano::dev::genesis_key.pub)
					.balance (nano::dev::constants.genesis_amount)
					.link (send1->hash ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*pool.generate (send1->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key{ nano::dev::genesis_key.pub, receive1->hash () }));
	ASSERT_FALSE (ledger.rollback (transaction, receive1->hash ()));
	auto info = ledger.any.pending_get (transaction, nano::pending_key (nano::dev::genesis_key.pub, send1->hash ()));
	ASSERT_TRUE (info);
	ASSERT_EQ (nano::dev::genesis_key.pub, info->source);
	ASSERT_EQ (nano::Knano_ratio, info->amount.number ());
	ASSERT_FALSE (ledger.any.block_exists (transaction, receive1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.any.account_balance (transaction, nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (store.account.count (transaction), ledger.account_count ());
}

TEST (ledger, state_rollback_received_send)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto receive1 = builder
					.state ()
					.account (key.pub)
					.previous (0)
					.representative (key.pub)
					.balance (nano::Knano_ratio)
					.link (send1->hash ())
					.sign (key.prv, key.pub)
					.work (*pool.generate (key.pub))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key{ nano::dev::genesis_key.pub, receive1->hash () }));
	ASSERT_FALSE (ledger.rollback (transaction, send1->hash ()));
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key{ nano::dev::genesis_key.pub, send1->hash () }));
	ASSERT_FALSE (ledger.any.block_exists (transaction, send1->hash ()));
	ASSERT_FALSE (ledger.any.block_exists (transaction, receive1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.any.account_balance (transaction, nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_FALSE (ledger.any.account_balance (transaction, key.pub));
	ASSERT_EQ (0, ledger.weight (key.pub));
	ASSERT_EQ (store.account.count (transaction), ledger.account_count ());
}

TEST (ledger, state_rep_change_rollback)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair rep;
	nano::block_builder builder;
	auto change1 = builder
				   .state ()
				   .account (nano::dev::genesis_key.pub)
				   .previous (nano::dev::genesis->hash ())
				   .representative (rep.pub)
				   .balance (nano::dev::constants.genesis_amount)
				   .link (0)
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*pool.generate (nano::dev::genesis->hash ()))
				   .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, change1));
	ASSERT_FALSE (ledger.rollback (transaction, change1->hash ()));
	ASSERT_FALSE (ledger.any.block_exists (transaction, change1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.any.account_balance (transaction, nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, ledger.weight (rep.pub));
}

TEST (ledger, state_open_rollback)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair destination;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto open1 = builder
				 .state ()
				 .account (destination.pub)
				 .previous (0)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::Knano_ratio)
				 .link (send1->hash ())
				 .sign (destination.prv, destination.pub)
				 .work (*pool.generate (destination.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open1));
	ASSERT_FALSE (ledger.rollback (transaction, open1->hash ()));
	ASSERT_FALSE (ledger.any.block_exists (transaction, open1->hash ()));
	ASSERT_FALSE (ledger.any.account_balance (transaction, destination.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.weight (nano::dev::genesis_key.pub));
	auto info = ledger.any.pending_get (transaction, nano::pending_key (destination.pub, send1->hash ()));
	ASSERT_TRUE (info);
	ASSERT_EQ (nano::dev::genesis_key.pub, info->source);
	ASSERT_EQ (nano::Knano_ratio, info->amount.number ());
	ASSERT_EQ (store.account.count (transaction), ledger.account_count ());
}

TEST (ledger, state_send_change_rollback)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair rep;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (rep.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_FALSE (ledger.rollback (transaction, send1->hash ()));
	ASSERT_FALSE (ledger.any.block_exists (transaction, send1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.any.account_balance (transaction, nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, ledger.weight (rep.pub));
	ASSERT_EQ (store.account.count (transaction), ledger.account_count ());
}

TEST (ledger, state_receive_change_rollback)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	nano::keypair rep;
	auto receive1 = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (send1->hash ())
					.representative (rep.pub)
					.balance (nano::dev::constants.genesis_amount)
					.link (send1->hash ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*pool.generate (send1->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
	ASSERT_FALSE (ledger.rollback (transaction, receive1->hash ()));
	ASSERT_FALSE (ledger.any.block_exists (transaction, receive1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.any.account_balance (transaction, nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, ledger.weight (rep.pub));
	ASSERT_EQ (store.account.count (transaction), ledger.account_count ());
}

TEST (ledger, rollback_depth_exceeded)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();

	// Chain: G->A0->A1
	nano::keypair key1, key2;
	nano::keypair rep1, rep2;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto receive1 = builder
					.state ()
					.account (key1.pub)
					.previous (0)
					.representative (rep1.pub)
					.balance (nano::Knano_ratio)
					.link (send1->hash ())
					.sign (key1.prv, key1.pub)
					.work (*pool.generate (key1.pub))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
	auto send2 = builder
				 .state ()
				 .account (key1.pub)
				 .previous (receive1->hash ())
				 .representative (rep1.pub)
				 .balance (0)
				 .link (key2.pub)
				 .sign (key1.prv, key1.pub)
				 .work (*pool.generate (receive1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	auto receive2 = builder
					.state ()
					.account (key2.pub)
					.previous (0)
					.representative (rep2.pub)
					.balance (nano::Knano_ratio)
					.link (send2->hash ())
					.sign (key2.prv, key2.pub)
					.work (*pool.generate (key2.pub))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive2));

	// This call should fail because the rollback depth exceeds the limit
	std::deque<std::shared_ptr<nano::block>> rollback_list;
	ASSERT_TRUE (ledger.rollback (transaction, send1->hash (), rollback_list, 0, 1));
	ASSERT_EQ (rollback_list.size (), 0);
	ASSERT_EQ (ledger.any.account_balance (transaction, key1.pub), 0);
	ASSERT_EQ (ledger.any.account_balance (transaction, key2.pub), nano::Knano_ratio);
	ASSERT_EQ (ledger.any.account_balance (transaction, nano::dev::genesis_key.pub), nano::dev::constants.genesis_amount - nano::Knano_ratio);
	ASSERT_EQ (ledger.weight (rep1.pub), 0);
	ASSERT_EQ (ledger.weight (rep2.pub), nano::Knano_ratio);
	ASSERT_EQ (ledger.weight (nano::dev::genesis_key.pub), nano::dev::constants.genesis_amount - nano::Knano_ratio);
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key (key1.pub, send1->hash ())));
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key (key2.pub, send2->hash ())));
}

TEST (ledger, epoch_blocks_v1_general)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair destination;
	nano::block_builder builder;
	auto epoch1 = builder
				  .state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (nano::dev::genesis->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (nano::dev::constants.genesis_amount)
				  .link (ledger.epoch_link (nano::epoch::epoch_1))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch1));
	ASSERT_FALSE (epoch1->is_send ());
	ASSERT_FALSE (epoch1->is_receive ());
	ASSERT_TRUE (epoch1->sideband ().details.is_epoch);
	ASSERT_EQ (nano::epoch::epoch_1, epoch1->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_0, epoch1->sideband ().source_epoch); // Not used for epoch blocks
	auto epoch2 = builder
				  .state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (epoch1->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (nano::dev::constants.genesis_amount)
				  .link (ledger.epoch_link (nano::epoch::epoch_1))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (epoch1->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, epoch2));
	auto genesis_info = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (genesis_info);
	ASSERT_EQ (genesis_info->epoch (), nano::epoch::epoch_1);
	ASSERT_FALSE (ledger.rollback (transaction, epoch1->hash ()));
	genesis_info = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (genesis_info);
	ASSERT_EQ (genesis_info->epoch (), nano::epoch::epoch_0);
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch1));
	genesis_info = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (genesis_info);
	ASSERT_EQ (genesis_info->epoch (), nano::epoch::epoch_1);
	ASSERT_FALSE (epoch1->is_send ());
	ASSERT_FALSE (epoch1->is_receive ());
	ASSERT_TRUE (epoch1->sideband ().details.is_epoch);
	ASSERT_EQ (nano::epoch::epoch_1, epoch1->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_0, epoch1->sideband ().source_epoch); // Not used for epoch blocks
	auto change1 = builder
				   .change ()
				   .previous (epoch1->hash ())
				   .representative (nano::dev::genesis_key.pub)
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*pool.generate (epoch1->hash ()))
				   .build ();
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, change1));
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (epoch1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (epoch1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_TRUE (send1->is_send ());
	ASSERT_FALSE (send1->is_receive ());
	ASSERT_FALSE (send1->sideband ().details.is_epoch);
	ASSERT_EQ (nano::epoch::epoch_1, send1->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_0, send1->sideband ().source_epoch); // Not used for send blocks
	auto open1 = builder
				 .open ()
				 .source (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .account (destination.pub)
				 .sign (destination.prv, destination.pub)
				 .work (*pool.generate (destination.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::unreceivable, ledger.process (transaction, open1));
	auto epoch3 = builder
				  .state ()
				  .account (destination.pub)
				  .previous (0)
				  .representative (nano::dev::genesis_key.pub)
				  .balance (0)
				  .link (ledger.epoch_link (nano::epoch::epoch_1))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (destination.pub))
				  .build ();
	ASSERT_EQ (nano::block_status::representative_mismatch, ledger.process (transaction, epoch3));
	auto epoch4 = builder
				  .state ()
				  .account (destination.pub)
				  .previous (0)
				  .representative (0)
				  .balance (0)
				  .link (ledger.epoch_link (nano::epoch::epoch_1))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (destination.pub))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch4));
	ASSERT_FALSE (epoch4->is_send ());
	ASSERT_FALSE (epoch4->is_receive ());
	ASSERT_TRUE (epoch4->sideband ().details.is_epoch);
	ASSERT_EQ (nano::epoch::epoch_1, epoch4->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_0, epoch4->sideband ().source_epoch); // Not used for epoch blocks
	auto receive1 = builder
					.receive ()
					.previous (epoch4->hash ())
					.source (send1->hash ())
					.sign (destination.prv, destination.pub)
					.work (*pool.generate (epoch4->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, receive1));
	auto receive2 = builder
					.state ()
					.account (destination.pub)
					.previous (epoch4->hash ())
					.representative (destination.pub)
					.balance (nano::Knano_ratio)
					.link (send1->hash ())
					.sign (destination.prv, destination.pub)
					.work (*pool.generate (epoch4->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive2));
	ASSERT_EQ (nano::epoch::epoch_1, receive2->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_1, receive2->sideband ().source_epoch);
	ASSERT_EQ (0, ledger.any.block_balance (transaction, epoch4->hash ()).value ().number ());
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_balance (transaction, receive2->hash ()));
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_amount (transaction, receive2->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::Knano_ratio, ledger.weight (destination.pub));
	ASSERT_FALSE (receive2->is_send ());
	ASSERT_TRUE (receive2->is_receive ());
	ASSERT_FALSE (receive2->sideband ().details.is_epoch);
}

TEST (ledger, epoch_blocks_v2_general)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair destination;
	nano::block_builder builder;
	auto epoch1 = builder
				  .state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (nano::dev::genesis->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (nano::dev::constants.genesis_amount)
				  .link (ledger.epoch_link (nano::epoch::epoch_2))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	// Trying to upgrade from epoch 0 to epoch 2. It is a requirement epoch upgrades are sequential unless the account is unopened
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, epoch1));
	// Set it to the first epoch and it should now succeed
	epoch1 = builder
			 .state ()
			 .account (nano::dev::genesis_key.pub)
			 .previous (nano::dev::genesis->hash ())
			 .representative (nano::dev::genesis_key.pub)
			 .balance (nano::dev::constants.genesis_amount)
			 .link (ledger.epoch_link (nano::epoch::epoch_1))
			 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
			 .work (epoch1->work)
			 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch1));
	ASSERT_EQ (nano::epoch::epoch_1, epoch1->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_0, epoch1->sideband ().source_epoch); // Not used for epoch blocks
	auto epoch2 = builder
				  .state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (epoch1->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (nano::dev::constants.genesis_amount)
				  .link (ledger.epoch_link (nano::epoch::epoch_2))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (epoch1->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch2));
	ASSERT_EQ (nano::epoch::epoch_2, epoch2->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_0, epoch2->sideband ().source_epoch); // Not used for epoch blocks
	auto epoch3 = builder
				  .state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (epoch2->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (nano::dev::constants.genesis_amount)
				  .link (ledger.epoch_link (nano::epoch::epoch_2))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (epoch2->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, epoch3));
	auto genesis_info = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (genesis_info);
	ASSERT_EQ (genesis_info->epoch (), nano::epoch::epoch_2);
	ASSERT_FALSE (ledger.rollback (transaction, epoch1->hash ()));
	genesis_info = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (genesis_info);
	ASSERT_EQ (genesis_info->epoch (), nano::epoch::epoch_0);
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch1));
	genesis_info = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (genesis_info);
	ASSERT_EQ (genesis_info->epoch (), nano::epoch::epoch_1);
	auto change1 = builder
				   .change ()
				   .previous (epoch1->hash ())
				   .representative (nano::dev::genesis_key.pub)
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*pool.generate (epoch1->hash ()))
				   .build ();
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, change1));
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (epoch1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (epoch1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_EQ (nano::epoch::epoch_1, send1->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_0, send1->sideband ().source_epoch); // Not used for send blocks
	auto open1 = builder
				 .open ()
				 .source (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .account (destination.pub)
				 .sign (destination.prv, destination.pub)
				 .work (*pool.generate (destination.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::unreceivable, ledger.process (transaction, open1));
	auto epoch4 = builder
				  .state ()
				  .account (destination.pub)
				  .previous (0)
				  .representative (0)
				  .balance (0)
				  .link (ledger.epoch_link (nano::epoch::epoch_1))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (destination.pub))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch4));
	ASSERT_EQ (nano::epoch::epoch_1, epoch4->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_0, epoch4->sideband ().source_epoch); // Not used for epoch blocks
	auto epoch5 = builder
				  .state ()
				  .account (destination.pub)
				  .previous (epoch4->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (0)
				  .link (ledger.epoch_link (nano::epoch::epoch_2))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (epoch4->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::representative_mismatch, ledger.process (transaction, epoch5));
	auto epoch6 = builder
				  .state ()
				  .account (destination.pub)
				  .previous (epoch4->hash ())
				  .representative (0)
				  .balance (0)
				  .link (ledger.epoch_link (nano::epoch::epoch_2))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (epoch4->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch6));
	ASSERT_EQ (nano::epoch::epoch_2, epoch6->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_0, epoch6->sideband ().source_epoch); // Not used for epoch blocks
	auto receive1 = builder
					.receive ()
					.previous (epoch6->hash ())
					.source (send1->hash ())
					.sign (destination.prv, destination.pub)
					.work (*pool.generate (epoch6->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, receive1));
	auto receive2 = builder
					.state ()
					.account (destination.pub)
					.previous (epoch6->hash ())
					.representative (destination.pub)
					.balance (nano::Knano_ratio)
					.link (send1->hash ())
					.sign (destination.prv, destination.pub)
					.work (*pool.generate (epoch6->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive2));
	ASSERT_EQ (nano::epoch::epoch_2, receive2->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_1, receive2->sideband ().source_epoch);
	ASSERT_EQ (0, ledger.any.block_balance (transaction, epoch6->hash ()).value ().number ());
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_balance (transaction, receive2->hash ()));
	ASSERT_EQ (nano::Knano_ratio, ledger.any.block_amount (transaction, receive2->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio, ledger.weight (nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::Knano_ratio, ledger.weight (destination.pub));
}

TEST (ledger, epoch_blocks_receive_upgrade)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair destination;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto epoch1 = builder
				  .state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (send1->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				  .link (ledger.epoch_link (nano::epoch::epoch_1))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (send1->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch1));
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (epoch1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio * 2)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (epoch1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	ASSERT_EQ (nano::epoch::epoch_1, send2->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_0, send2->sideband ().source_epoch); // Not used for send blocks
	auto open1 = builder
				 .open ()
				 .source (send1->hash ())
				 .representative (destination.pub)
				 .account (destination.pub)
				 .sign (destination.prv, destination.pub)
				 .work (*pool.generate (destination.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open1));
	ASSERT_EQ (nano::epoch::epoch_0, open1->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_0, open1->sideband ().source_epoch);
	auto receive1 = builder
					.receive ()
					.previous (open1->hash ())
					.source (send2->hash ())
					.sign (destination.prv, destination.pub)
					.work (*pool.generate (open1->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::unreceivable, ledger.process (transaction, receive1));
	auto receive2 = builder
					.state ()
					.account (destination.pub)
					.previous (open1->hash ())
					.representative (destination.pub)
					.balance (nano::Knano_ratio * 2)
					.link (send2->hash ())
					.sign (destination.prv, destination.pub)
					.work (*pool.generate (open1->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive2));
	ASSERT_EQ (nano::epoch::epoch_1, receive2->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_1, receive2->sideband ().source_epoch);
	auto destination_info = ledger.any.account_get (transaction, destination.pub);
	ASSERT_TRUE (destination_info);
	ASSERT_EQ (destination_info->epoch (), nano::epoch::epoch_1);
	ASSERT_FALSE (ledger.rollback (transaction, receive2->hash ()));
	destination_info = ledger.any.account_get (transaction, destination.pub);
	ASSERT_TRUE (destination_info);
	ASSERT_EQ (destination_info->epoch (), nano::epoch::epoch_0);
	auto pending_send2 = ledger.any.pending_get (transaction, nano::pending_key (destination.pub, send2->hash ()));
	ASSERT_TRUE (pending_send2);
	ASSERT_EQ (nano::dev::genesis_key.pub, pending_send2->source);
	ASSERT_EQ (nano::Knano_ratio, pending_send2->amount.number ());
	ASSERT_EQ (nano::epoch::epoch_1, pending_send2->epoch);
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive2));
	ASSERT_EQ (nano::epoch::epoch_1, receive2->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_1, receive2->sideband ().source_epoch);
	destination_info = ledger.any.account_get (transaction, destination.pub);
	ASSERT_TRUE (destination_info);
	ASSERT_EQ (destination_info->epoch (), nano::epoch::epoch_1);
	nano::keypair destination2;
	auto send3 = builder
				 .state ()
				 .account (destination.pub)
				 .previous (receive2->hash ())
				 .representative (destination.pub)
				 .balance (nano::Knano_ratio)
				 .link (destination2.pub)
				 .sign (destination.prv, destination.pub)
				 .work (*pool.generate (receive2->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send3));
	auto open2 = builder
				 .open ()
				 .source (send3->hash ())
				 .representative (destination2.pub)
				 .account (destination2.pub)
				 .sign (destination2.prv, destination2.pub)
				 .work (*pool.generate (destination2.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::unreceivable, ledger.process (transaction, open2));
	// Upgrade to epoch 2 and send to destination. Try to create an open block from an epoch 2 source block.
	nano::keypair destination3;
	auto epoch2 = builder
				  .state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (send2->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio * 2)
				  .link (ledger.epoch_link (nano::epoch::epoch_2))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (send2->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch2));
	auto send4 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (epoch2->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio * 3)
				 .link (destination3.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (epoch2->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send4));
	auto open3 = builder
				 .open ()
				 .source (send4->hash ())
				 .representative (destination3.pub)
				 .account (destination3.pub)
				 .sign (destination3.prv, destination3.pub)
				 .work (*pool.generate (destination3.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::unreceivable, ledger.process (transaction, open3));
	// Send it to an epoch 1 account
	auto send5 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send4->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio * 4)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send4->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send5));
	destination_info = ledger.any.account_get (transaction, destination.pub);
	ASSERT_TRUE (destination_info);
	ASSERT_EQ (destination_info->epoch (), nano::epoch::epoch_1);
	auto receive3 = builder
					.state ()
					.account (destination.pub)
					.previous (send3->hash ())
					.representative (destination.pub)
					.balance (nano::Knano_ratio * 2)
					.link (send5->hash ())
					.sign (destination.prv, destination.pub)
					.work (*pool.generate (send3->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive3));
	ASSERT_EQ (nano::epoch::epoch_2, receive3->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_2, receive3->sideband ().source_epoch);
	destination_info = ledger.any.account_get (transaction, destination.pub);
	ASSERT_TRUE (destination_info);
	ASSERT_EQ (destination_info->epoch (), nano::epoch::epoch_2);
	// Upgrade an unopened account straight to epoch 2
	nano::keypair destination4;
	auto send6 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send5->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio * 5)
				 .link (destination4.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send5->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send6));
	auto epoch4 = builder
				  .state ()
				  .account (destination4.pub)
				  .previous (0)
				  .representative (0)
				  .balance (0)
				  .link (ledger.epoch_link (nano::epoch::epoch_2))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (destination4.pub))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch4));
	ASSERT_EQ (nano::epoch::epoch_2, epoch4->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_0, epoch4->sideband ().source_epoch); // Not used for epoch blocks
	ASSERT_EQ (store.account.count (transaction), ledger.account_count ());
}

TEST (ledger, epoch_blocks_fork)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair destination;
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (nano::account{})
				 .balance (nano::dev::constants.genesis_amount)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto epoch1 = builder
				  .state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (nano::dev::genesis->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (nano::dev::constants.genesis_amount)
				  .link (ledger.epoch_link (nano::epoch::epoch_1))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, epoch1));
	auto epoch2 = builder
				  .state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (nano::dev::genesis->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (nano::dev::constants.genesis_amount)
				  .link (ledger.epoch_link (nano::epoch::epoch_2))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, epoch2));
	auto epoch3 = builder
				  .state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (send1->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (nano::dev::constants.genesis_amount)
				  .link (ledger.epoch_link (nano::epoch::epoch_1))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (send1->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch3));
	ASSERT_EQ (nano::epoch::epoch_1, epoch3->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_0, epoch3->sideband ().source_epoch); // Not used for epoch state blocks
	auto epoch4 = builder
				  .state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (send1->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (nano::dev::constants.genesis_amount)
				  .link (ledger.epoch_link (nano::epoch::epoch_2))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (send1->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, epoch2));
}

TEST (ledger, successor_epoch)
{
	nano::test::system system (1);
	auto & node1 (*system.nodes[0]);
	nano::keypair key1;
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key1.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto open = builder
				.state ()
				.account (key1.pub)
				.previous (0)
				.representative (key1.pub)
				.balance (1)
				.link (send1->hash ())
				.sign (key1.prv, key1.pub)
				.work (*pool.generate (key1.pub))
				.build ();
	auto change = builder
				  .state ()
				  .account (key1.pub)
				  .previous (open->hash ())
				  .representative (key1.pub)
				  .balance (1)
				  .link (0)
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (open->hash ()))
				  .build ();
	auto open_hash = open->hash ();
	auto send2 = builder
				 .send ()
				 .previous (send1->hash ())
				 .destination (reinterpret_cast<nano::account const &> (open_hash))
				 .balance (nano::dev::constants.genesis_amount - 2)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	auto epoch_open = builder
					  .state ()
					  .account (reinterpret_cast<nano::account const &> (open_hash))
					  .previous (0)
					  .representative (0)
					  .balance (0)
					  .link (node1.ledger.epoch_link (nano::epoch::epoch_1))
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (*pool.generate (open->hash ()))
					  .build ();
	auto transaction = node1.ledger.tx_begin_write ();
	ASSERT_EQ (nano::block_status::progress, node1.ledger.process (transaction, send1));
	ASSERT_EQ (nano::block_status::progress, node1.ledger.process (transaction, open));
	ASSERT_EQ (nano::block_status::progress, node1.ledger.process (transaction, change));
	ASSERT_EQ (nano::block_status::progress, node1.ledger.process (transaction, send2));
	ASSERT_EQ (nano::block_status::progress, node1.ledger.process (transaction, epoch_open));
	ASSERT_EQ (*change, *node1.ledger.any.block_get (transaction, node1.ledger.any.block_successor (transaction, change->qualified_root ()).value ()));
	ASSERT_EQ (*epoch_open, *node1.ledger.any.block_get (transaction, node1.ledger.any.block_successor (transaction, epoch_open->qualified_root ()).value ()));
	ASSERT_EQ (nano::epoch::epoch_1, epoch_open->sideband ().details.epoch);
	ASSERT_EQ (nano::epoch::epoch_0, epoch_open->sideband ().source_epoch); // Not used for epoch state blocks
}

TEST (ledger, epoch_open_pending)
{
	nano::block_builder builder{};
	nano::test::system system{ 1 };
	auto & node1 = *system.nodes[0];
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	nano::keypair key1{};
	// Epoch open should succeed even without pending entries
	auto epoch_open = builder.state ()
					  .account (key1.pub)
					  .previous (0)
					  .representative (0)
					  .balance (0)
					  .link (node1.ledger.epoch_link (nano::epoch::epoch_1))
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (*pool.generate (key1.pub))
					  .build ();
	auto transaction = node1.ledger.tx_begin_write ();
	ASSERT_FALSE (node1.ledger.any.receivable_exists (transaction, key1.pub));
	ASSERT_EQ (nano::block_status::progress, node1.ledger.process (transaction, epoch_open));
	// Block should be stored and the account opened at epoch 1 with zero balance
	ASSERT_TRUE (node1.ledger.any.block_exists (transaction, epoch_open->hash ()));
	ASSERT_EQ (nano::epoch::epoch_1, epoch_open->sideband ().details.epoch);
	auto info = node1.ledger.any.account_get (transaction, key1.pub);
	ASSERT_TRUE (info);
	ASSERT_EQ (nano::epoch::epoch_1, info->epoch ());
	ASSERT_EQ (0, info->balance.number ());
	ASSERT_EQ (epoch_open->hash (), info->head);
}

TEST (ledger, block_hash_account_conflict)
{
	nano::block_builder builder;
	nano::test::system system (1);
	auto & node1 (*system.nodes[0]);
	nano::keypair key1;
	nano::keypair key2;
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };

	/*
	 * Generate a send block whose destination is a block hash already
	 * in the ledger and not an account
	 */
	auto send1 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 100)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();

	auto receive1 = builder.state ()
					.account (key1.pub)
					.previous (0)
					.representative (nano::dev::genesis_key.pub)
					.balance (100)
					.link (send1->hash ())
					.sign (key1.prv, key1.pub)
					.work (*pool.generate (key1.pub))
					.build ();

	/*
	 * Note that the below link is a block hash when this is intended
	 * to represent a send state block. This can generally never be
	 * received , except by epoch blocks, which can sign an open block
	 * for arbitrary accounts.
	 */
	auto send2 = builder.state ()
				 .account (key1.pub)
				 .previous (receive1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (90)
				 .link (receive1->hash ())
				 .sign (key1.prv, key1.pub)
				 .work (*pool.generate (receive1->hash ()))
				 .build ();

	/*
	 * Generate an epoch open for the account with the same value as the block hash
	 */
	auto receive1_hash = receive1->hash ();
	auto open_epoch1 = builder.state ()
					   .account (reinterpret_cast<nano::account const &> (receive1_hash))
					   .previous (0)
					   .representative (0)
					   .balance (0)
					   .link (node1.ledger.epoch_link (nano::epoch::epoch_1))
					   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					   .work (*pool.generate (receive1->hash ()))
					   .build ();

	node1.work_generate_blocking (*send1);
	node1.work_generate_blocking (*receive1);
	node1.work_generate_blocking (*send2);
	node1.work_generate_blocking (*open_epoch1);
	ASSERT_EQ (nano::block_status::progress, node1.process (send1));
	ASSERT_EQ (nano::block_status::progress, node1.process (receive1));
	ASSERT_EQ (nano::block_status::progress, node1.process (send2));
	ASSERT_EQ (nano::block_status::progress, node1.process (open_epoch1));
	ASSERT_TRUE (nano::test::start_elections (system, node1, { send1, receive1, send2, open_epoch1 }));
	auto election1 = node1.active.election (send1->qualified_root ());
	ASSERT_NE (nullptr, election1);
	auto election2 = node1.active.election (receive1->qualified_root ());
	ASSERT_NE (nullptr, election2);
	auto election3 = node1.active.election (send2->qualified_root ());
	ASSERT_NE (nullptr, election3);
	auto election4 = node1.active.election (open_epoch1->qualified_root ());
	ASSERT_NE (nullptr, election4);
	auto winner1 (election1->winner ());
	auto winner2 (election2->winner ());
	auto winner3 (election3->winner ());
	auto winner4 (election4->winner ());
	ASSERT_EQ (*send1, *winner1);
	ASSERT_EQ (*receive1, *winner2);
	ASSERT_EQ (*send2, *winner3);
	ASSERT_EQ (*open_epoch1, *winner4);
}

TEST (ledger, unchecked_epoch)
{
	nano::test::system system (1);
	auto & node1 (*system.nodes[0]);
	nano::keypair destination;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*send1);
	auto open1 = builder
				 .state ()
				 .account (destination.pub)
				 .previous (0)
				 .representative (destination.pub)
				 .balance (nano::Knano_ratio)
				 .link (send1->hash ())
				 .sign (destination.prv, destination.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*open1);
	auto epoch1 = builder
				  .state ()
				  .account (destination.pub)
				  .previous (open1->hash ())
				  .representative (destination.pub)
				  .balance (nano::Knano_ratio)
				  .link (node1.ledger.epoch_link (nano::epoch::epoch_1))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (0)
				  .build ();
	node1.work_generate_blocking (*epoch1);
	node1.block_processor.add (epoch1, nano::block_source::test);
	{
		// Waits for the epoch1 block to pass through block_processor and unchecked.put queues
		ASSERT_TIMELY_EQ (10s, 1, node1.unchecked.count ());
		auto blocks = node1.unchecked.get (epoch1->previous ());
		ASSERT_EQ (blocks.size (), 1);
	}
	node1.block_processor.add (send1, nano::block_source::test);
	node1.block_processor.add (open1, nano::block_source::test);
	ASSERT_TIMELY (5s, node1.ledger.any.block_exists (node1.ledger.tx_begin_read (), epoch1->hash ()));
	{
		// Waits for the last blocks to pass through block_processor and unchecked.put queues
		ASSERT_TIMELY_EQ (10s, 0, node1.unchecked.count ());
		auto info = node1.ledger.any.account_get (node1.ledger.tx_begin_read (), destination.pub);
		ASSERT_TRUE (info);
		ASSERT_EQ (info->epoch (), nano::epoch::epoch_1);
	}
}

TEST (ledger, unchecked_epoch_invalid)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.backlog_scan->enable = false;
	auto & node1 (*system.add_node (node_config));
	nano::keypair destination;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*send1);
	auto open1 = builder
				 .state ()
				 .account (destination.pub)
				 .previous (0)
				 .representative (destination.pub)
				 .balance (nano::Knano_ratio)
				 .link (send1->hash ())
				 .sign (destination.prv, destination.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*open1);
	// Epoch block with account own signature
	auto epoch1 = builder
				  .state ()
				  .account (destination.pub)
				  .previous (open1->hash ())
				  .representative (destination.pub)
				  .balance (nano::Knano_ratio)
				  .link (node1.ledger.epoch_link (nano::epoch::epoch_1))
				  .sign (destination.prv, destination.pub)
				  .work (0)
				  .build ();
	node1.work_generate_blocking (*epoch1);
	// Pseudo epoch block (send subtype, destination - epoch link)
	auto epoch2 = builder
				  .state ()
				  .account (destination.pub)
				  .previous (open1->hash ())
				  .representative (destination.pub)
				  .balance (nano::Knano_ratio - 1)
				  .link (node1.ledger.epoch_link (nano::epoch::epoch_1))
				  .sign (destination.prv, destination.pub)
				  .work (0)
				  .build ();
	node1.work_generate_blocking (*epoch2);
	node1.block_processor.add (epoch1, nano::block_source::test);
	node1.block_processor.add (epoch2, nano::block_source::test);
	{
		// Waits for the last blocks to pass through block_processor and unchecked.put queues
		ASSERT_TIMELY_EQ (10s, 2, node1.unchecked.count ());
		auto blocks = node1.unchecked.get (epoch1->previous ());
		ASSERT_EQ (blocks.size (), 2);
	}
	node1.block_processor.add (send1, nano::block_source::test);
	node1.block_processor.add (open1, nano::block_source::test);
	// Waits for the last blocks to pass through block_processor and unchecked.put queues
	ASSERT_TIMELY (10s, node1.ledger.any.block_exists (node1.ledger.tx_begin_read (), epoch2->hash ()));
	{
		auto transaction = node1.ledger.tx_begin_read ();
		ASSERT_FALSE (node1.ledger.any.block_exists (transaction, epoch1->hash ()));
		auto unchecked_count = node1.unchecked.count ();
		ASSERT_EQ (unchecked_count, 0);
		ASSERT_EQ (unchecked_count, node1.unchecked.count ());
		auto info = node1.ledger.any.account_get (transaction, destination.pub);
		ASSERT_TRUE (info);
		ASSERT_NE (info->epoch (), nano::epoch::epoch_1);
		auto epoch2_store = node1.ledger.any.block_get (transaction, epoch2->hash ());
		ASSERT_NE (nullptr, epoch2_store);
		ASSERT_EQ (nano::epoch::epoch_0, epoch2_store->sideband ().details.epoch);
		ASSERT_TRUE (epoch2_store->is_send ());
		ASSERT_FALSE (epoch2_store->sideband ().details.is_epoch);
		ASSERT_FALSE (epoch2_store->is_receive ());
	}
}

TEST (ledger, unchecked_open)
{
	nano::test::system system (1);
	auto & node1 (*system.nodes[0]);
	nano::keypair destination;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*send1);
	auto open1 = builder
				 .open ()
				 .source (send1->hash ())
				 .representative (destination.pub)
				 .account (destination.pub)
				 .sign (destination.prv, destination.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*open1);
	// Invalid signature for open block
	auto open2 = builder
				 .open ()
				 .source (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .account (destination.pub)
				 .sign (destination.prv, destination.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*open2);
	open2->signature.bytes[0] ^= 1;
	node1.block_processor.add (open2, nano::block_source::test); // Insert open2 in to the queue before open1
	node1.block_processor.add (open1, nano::block_source::test);
	{
		// Waits for the last blocks to pass through block_processor and unchecked.put queues
		ASSERT_TIMELY_EQ (10s, 1, node1.unchecked.count ());
		// Get the next peer for attempting a tcp bootstrap connection
		auto blocks = node1.unchecked.get (open1->source_field ().value ());
		ASSERT_EQ (blocks.size (), 1);
	}
	node1.block_processor.add (send1, nano::block_source::test);
	// Waits for the send1 block to pass through block_processor and unchecked.put queues
	ASSERT_TIMELY (5s, node1.ledger.any.block_exists (node1.ledger.tx_begin_read (), open1->hash ()));
	ASSERT_EQ (0, node1.unchecked.count ());
}

TEST (ledger, unchecked_receive)
{
	nano::test::system system{ 1 };
	auto & node1 = *system.nodes[0];
	nano::keypair destination{};
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*send1);
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 2 * nano::Knano_ratio)
				 .link (destination.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*send2);
	auto open1 = builder
				 .open ()
				 .source (send1->hash ())
				 .representative (destination.pub)
				 .account (destination.pub)
				 .sign (destination.prv, destination.pub)
				 .work (0)
				 .build ();
	node1.work_generate_blocking (*open1);
	auto receive1 = builder
					.receive ()
					.previous (open1->hash ())
					.source (send2->hash ())
					.sign (destination.prv, destination.pub)
					.work (0)
					.build ();
	node1.work_generate_blocking (*receive1);
	node1.block_processor.add (send1, nano::block_source::test);
	node1.block_processor.add (receive1, nano::block_source::test);
	auto check_block_is_listed = [&] (nano::store::transaction const & transaction_a, nano::block_hash const & block_hash_a) {
		return !node1.unchecked.get (block_hash_a).empty ();
	};
	// Previous block for receive1 is unknown, signature cannot be validated
	{
		// Waits for the last blocks to pass through block_processor and unchecked.put queues
		ASSERT_TIMELY (15s, check_block_is_listed (node1.store.tx_begin_read (), receive1->previous ()));
		auto blocks = node1.unchecked.get (receive1->previous ());
		ASSERT_EQ (blocks.size (), 1);
	}
	// Waits for the open1 block to pass through block_processor and unchecked.put queues
	node1.block_processor.add (open1, nano::block_source::test);
	ASSERT_TIMELY (15s, check_block_is_listed (node1.store.tx_begin_read (), receive1->source_field ().value ()));
	// Previous block for receive1 is known, signature was validated
	{
		auto transaction = node1.store.tx_begin_read ();
		auto blocks (node1.unchecked.get (receive1->source_field ().value ()));
		ASSERT_EQ (blocks.size (), 1);
	}
	node1.block_processor.add (send2, nano::block_source::test);
	ASSERT_TIMELY (10s, node1.ledger.any.block_exists (node1.ledger.tx_begin_read (), receive1->hash ()));
	ASSERT_EQ (0, node1.unchecked.count ());
}

TEST (ledger, confirmation_height_not_updated)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	auto account_info = ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (account_info);
	nano::keypair key;
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (account_info->head)
				 .destination (key.pub)
				 .balance (50)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (account_info->head))
				 .build ();
	auto const before_send = store.confirmation_height.get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (before_send);
	ASSERT_EQ (1, before_send.value ().height);
	ASSERT_EQ (nano::dev::genesis->hash (), before_send.value ().frontier);
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto const after_send = store.confirmation_height.get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (after_send);
	ASSERT_EQ (1, after_send.value ().height);
	ASSERT_EQ (nano::dev::genesis->hash (), after_send.value ().frontier);
	auto open1 = builder
				 .open ()
				 .source (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .account (key.pub)
				 .sign (key.prv, key.pub)
				 .work (*pool.generate (key.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open1));
	ASSERT_FALSE (store.confirmation_height.get (transaction, key.pub));
}

TEST (ledger, work_validation)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	auto gen = nano::dev::genesis_key;
	nano::keypair key;

	// With random work the block doesn't pass, then modifies the block with sufficient work and ensures a correct result
	auto process_block = [&store, &ledger, &pool] (std::shared_ptr<nano::block> block_a, nano::block_details const details_a) {
		auto threshold = nano::dev::network_params.work.threshold (block_a->work_version (), details_a);
		// Rarely failed with random work, so modify until it doesn't have enough difficulty
		while (nano::dev::network_params.work.difficulty (*block_a) >= threshold)
		{
			block_a->block_work_set (block_a->block_work () + 1);
		}
		EXPECT_EQ (nano::block_status::insufficient_work, ledger.process (ledger.tx_begin_write (), block_a));
		block_a->block_work_set (*pool.generate (block_a->root (), threshold));
		EXPECT_EQ (nano::block_status::progress, ledger.process (ledger.tx_begin_write (), block_a));
	};

	std::error_code ec;

	auto send = builder.send ()
				.previous (nano::dev::genesis->hash ())
				.destination (gen.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.sign (gen.prv, gen.pub)
				.work (0)
				.build (ec);
	ASSERT_FALSE (ec);

	auto receive = builder.receive ()
				   .previous (send->hash ())
				   .source (send->hash ())
				   .sign (gen.prv, gen.pub)
				   .work (0)
				   .build (ec);
	ASSERT_FALSE (ec);

	auto change = builder.change ()
				  .previous (receive->hash ())
				  .representative (key.pub)
				  .sign (gen.prv, gen.pub)
				  .work (0)
				  .build (ec);
	ASSERT_FALSE (ec);

	auto state = builder.state ()
				 .account (gen.pub)
				 .previous (change->hash ())
				 .representative (gen.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key.pub)
				 .sign (gen.prv, gen.pub)
				 .work (0)
				 .build (ec);
	ASSERT_FALSE (ec);

	auto open = builder.open ()
				.account (key.pub)
				.source (state->hash ())
				.representative (key.pub)
				.sign (key.prv, key.pub)
				.work (0)
				.build (ec);
	ASSERT_FALSE (ec);

	auto epoch = builder.state ()
				 .account (key.pub)
				 .previous (open->hash ())
				 .balance (1)
				 .representative (key.pub)
				 .link (ledger.epoch_link (nano::epoch::epoch_1))
				 .sign (gen.prv, gen.pub)
				 .work (0)
				 .build (ec);
	ASSERT_FALSE (ec);

	process_block (send, {});
	process_block (receive, {});
	process_block (change, {});
	process_block (state, nano::block_details (nano::epoch::epoch_0, true, false, false));
	process_block (open, {});
	process_block (epoch, nano::block_details (nano::epoch::epoch_1, false, false, true));
}

TEST (ledger, block_dependencies)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto transaction = ledger.tx_begin_write ();
	nano::block_builder builder;
	nano::block_hash zero{ 0 };

	// Genesis open block has no dependencies
	{
		auto deps = nano::dev::genesis->dependencies ();
		ASSERT_EQ (deps[0], zero);
		ASSERT_EQ (deps[1], zero);
	}

	nano::keypair key1;

	// Legacy send
	auto legacy_send = builder
					   .send ()
					   .previous (nano::dev::genesis->hash ())
					   .destination (key1.pub)
					   .balance (nano::dev::constants.genesis_amount - 100)
					   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					   .work (*pool.generate (nano::dev::genesis->hash ()))
					   .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, legacy_send));
	{
		auto deps = legacy_send->dependencies ();
		ASSERT_EQ (deps[0], nano::dev::genesis->hash ());
		ASSERT_EQ (deps[1], zero);
	}

	// Legacy open (non-genesis)
	auto legacy_open = builder
					   .open ()
					   .source (legacy_send->hash ())
					   .representative (key1.pub)
					   .account (key1.pub)
					   .sign (key1.prv, key1.pub)
					   .work (*pool.generate (key1.pub))
					   .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, legacy_open));
	{
		auto deps = legacy_open->dependencies ();
		ASSERT_EQ (deps[0], zero);
		ASSERT_EQ (deps[1], legacy_send->hash ());
	}

	auto legacy_send2 = builder
						.send ()
						.previous (legacy_send->hash ())
						.destination (key1.pub)
						.balance (nano::dev::constants.genesis_amount - 200)
						.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
						.work (*pool.generate (legacy_send->hash ()))
						.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, legacy_send2));

	// Legacy receive
	auto legacy_receive = builder
						  .receive ()
						  .previous (legacy_open->hash ())
						  .source (legacy_send2->hash ())
						  .sign (key1.prv, key1.pub)
						  .work (*pool.generate (legacy_open->hash ()))
						  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, legacy_receive));
	{
		auto deps = legacy_receive->dependencies ();
		ASSERT_EQ (deps[0], legacy_open->hash ());
		ASSERT_EQ (deps[1], legacy_send2->hash ());
	}

	// Legacy change
	auto legacy_change = builder
						 .change ()
						 .previous (legacy_receive->hash ())
						 .representative (nano::dev::genesis_key.pub)
						 .sign (key1.prv, key1.pub)
						 .work (*pool.generate (legacy_receive->hash ()))
						 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, legacy_change));
	{
		auto deps = legacy_change->dependencies ();
		ASSERT_EQ (deps[0], legacy_receive->hash ());
		ASSERT_EQ (deps[1], zero);
	}

	nano::keypair key2;

	// State send
	auto state_send = builder.state ()
					  .account (nano::dev::genesis_key.pub)
					  .previous (legacy_send2->hash ())
					  .representative (nano::dev::genesis_key.pub)
					  .balance (nano::dev::constants.genesis_amount - 300)
					  .link (key2.pub)
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (*pool.generate (legacy_send2->hash ()))
					  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, state_send));
	{
		ASSERT_TRUE (state_send->is_send ());
		auto deps = state_send->dependencies ();
		ASSERT_EQ (deps[0], legacy_send2->hash ());
		ASSERT_EQ (deps[1], zero);
	}

	// State receive opening an account
	auto state_open_receive = builder.state ()
							  .account (key2.pub)
							  .previous (0)
							  .representative (key2.pub)
							  .balance (100)
							  .link (state_send->hash ())
							  .sign (key2.prv, key2.pub)
							  .work (*pool.generate (key2.pub))
							  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, state_open_receive));
	{
		ASSERT_TRUE (state_open_receive->is_receive ());
		auto deps = state_open_receive->dependencies ();
		ASSERT_EQ (deps[0], zero);
		ASSERT_EQ (deps[1], state_send->hash ());
	}

	auto state_send2 = builder.state ()
					   .account (nano::dev::genesis_key.pub)
					   .previous (state_send->hash ())
					   .representative (nano::dev::genesis_key.pub)
					   .balance (nano::dev::constants.genesis_amount - 400)
					   .link (key2.pub)
					   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					   .work (*pool.generate (state_send->hash ()))
					   .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, state_send2));

	// State receive on existing account
	auto state_receive = builder.state ()
						 .account (key2.pub)
						 .previous (state_open_receive->hash ())
						 .representative (key2.pub)
						 .balance (200)
						 .link (state_send2->hash ())
						 .sign (key2.prv, key2.pub)
						 .work (*pool.generate (state_open_receive->hash ()))
						 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, state_receive));
	{
		ASSERT_TRUE (state_receive->is_receive ());
		auto deps = state_receive->dependencies ();
		ASSERT_EQ (deps[0], state_open_receive->hash ());
		ASSERT_EQ (deps[1], state_send2->hash ());
	}

	// State change
	auto state_change = builder.state ()
						.account (key2.pub)
						.previous (state_receive->hash ())
						.representative (nano::dev::genesis_key.pub)
						.balance (200)
						.link (0)
						.sign (key2.prv, key2.pub)
						.work (*pool.generate (state_receive->hash ()))
						.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, state_change));
	{
		ASSERT_TRUE (state_change->is_change ());
		auto deps = state_change->dependencies ();
		ASSERT_EQ (deps[0], state_receive->hash ());
		ASSERT_EQ (deps[1], zero);
	}

	// Epoch v1 on existing account
	auto epoch1 = builder.state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (state_send2->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (nano::dev::constants.genesis_amount - 400)
				  .link (ledger.epoch_link (nano::epoch::epoch_1))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (state_send2->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch1));
	{
		ASSERT_TRUE (epoch1->is_epoch ());
		ASSERT_FALSE (epoch1->is_receive ());
		auto deps = epoch1->dependencies ();
		ASSERT_EQ (deps[0], state_send2->hash ());
		ASSERT_EQ (deps[1], zero);
	}

	// Epoch v2 on existing account
	auto epoch2 = builder.state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (epoch1->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (nano::dev::constants.genesis_amount - 400)
				  .link (ledger.epoch_link (nano::epoch::epoch_2))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (epoch1->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch2));
	{
		ASSERT_TRUE (epoch2->is_epoch ());
		auto deps = epoch2->dependencies ();
		ASSERT_EQ (deps[0], epoch1->hash ());
		ASSERT_EQ (deps[1], zero);
	}

	nano::keypair key3;

	// Send to key3 to create a pending entry for epoch open
	auto send_for_epoch = builder.state ()
						  .account (nano::dev::genesis_key.pub)
						  .previous (epoch2->hash ())
						  .representative (nano::dev::genesis_key.pub)
						  .balance (nano::dev::constants.genesis_amount - 500)
						  .link (key3.pub)
						  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
						  .work (*pool.generate (epoch2->hash ()))
						  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send_for_epoch));

	// Epoch v1 opening an account
	auto epoch_open = builder.state ()
					  .account (key3.pub)
					  .previous (0)
					  .representative (0)
					  .balance (0)
					  .link (ledger.epoch_link (nano::epoch::epoch_1))
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (*pool.generate (key3.pub))
					  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch_open));
	{
		ASSERT_TRUE (epoch_open->is_epoch ());
		ASSERT_FALSE (epoch_open->is_receive ());
		auto deps = epoch_open->dependencies ();
		ASSERT_EQ (deps[0], zero);
		ASSERT_EQ (deps[1], zero);
	}

	// Send to an account whose public key equals the epoch v1 link
	auto send_to_epoch_link = builder.state ()
							  .account (nano::dev::genesis_key.pub)
							  .previous (send_for_epoch->hash ())
							  .representative (nano::dev::genesis_key.pub)
							  .balance (nano::dev::constants.genesis_amount - 600)
							  .link (ledger.epoch_link (nano::epoch::epoch_1))
							  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
							  .work (*pool.generate (send_for_epoch->hash ()))
							  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send_to_epoch_link));
	{
		ASSERT_TRUE (send_to_epoch_link->is_send ());
		ASSERT_FALSE (send_to_epoch_link->is_epoch ());
		auto deps = send_to_epoch_link->dependencies ();
		ASSERT_EQ (deps[0], send_for_epoch->hash ());
		ASSERT_EQ (deps[1], zero);
	}
}

TEST (ledger, dependencies_cemented)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	nano::block_builder builder;
	ASSERT_TRUE (ledger.dependencies_cemented (transaction, *nano::dev::genesis));
	auto & pool = ctx.pool ();
	nano::keypair key1;
	auto send1 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 100)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_TRUE (ledger.dependencies_cemented (transaction, *send1));
	auto send2 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 200)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	ASSERT_FALSE (ledger.dependencies_cemented (transaction, *send2));
	auto receive1 = builder.state ()
					.account (key1.pub)
					.previous (0)
					.representative (nano::dev::genesis_key.pub)
					.balance (100)
					.link (send1->hash ())
					.sign (key1.prv, key1.pub)
					.work (*pool.generate (key1.pub))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
	ASSERT_FALSE (ledger.dependencies_cemented (transaction, *receive1));
	ledger.cement (transaction, send1->hash ());
	ASSERT_TRUE (ledger.dependencies_cemented (transaction, *receive1));
	auto receive2 = builder.state ()
					.account (key1.pub)
					.previous (receive1->hash ())
					.representative (nano::dev::genesis_key.pub)
					.balance (200)
					.link (send2->hash ())
					.sign (key1.prv, key1.pub)
					.work (*pool.generate (receive1->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive2));
	ASSERT_FALSE (ledger.dependencies_cemented (transaction, *receive2));
	ledger.cement (transaction, receive1->hash ());
	ASSERT_FALSE (ledger.dependencies_cemented (transaction, *receive2));
	ledger.cement (transaction, send2->hash ());
	ASSERT_TRUE (ledger.dependencies_cemented (transaction, *receive2));
}

TEST (ledger, dependencies_cemented_pruning)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto store = nano::test::make_store (logger, stats);
	nano::ledger ledger (*store, nano::dev::network_params, stats, logger, nano::ledger_options{ .enable_pruning = true, .enable_topo_index = false });
	auto transaction = ledger.tx_begin_write ();
	nano::block_builder builder;
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	nano::keypair key1;
	auto send1 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 100)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	auto send2 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 200)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	ledger.cement (transaction, send2->hash ());
	ASSERT_TRUE (ledger.cemented.block_exists_or_pruned (transaction, send1->hash ()));
	ASSERT_EQ (2, ledger.pruning_action (transaction, send2->hash (), 1));
	auto receive1 = builder.state ()
					.account (key1.pub)
					.previous (0)
					.representative (nano::dev::genesis_key.pub)
					.balance (100)
					.link (send1->hash ())
					.sign (key1.prv, key1.pub)
					.work (*pool.generate (key1.pub))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
	ASSERT_TRUE (ledger.dependencies_cemented (transaction, *receive1));
}

TEST (ledger, block_confirmed)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto transaction = ledger.tx_begin_write ();
	nano::block_builder builder;
	ASSERT_TRUE (ledger.cemented.block_exists_or_pruned (transaction, nano::dev::genesis->hash ()));
	auto & pool = ctx.pool ();
	nano::keypair key1;
	auto send1 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 100)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	// Must be safe against non-existing blocks
	ASSERT_FALSE (ledger.cemented.block_exists_or_pruned (transaction, send1->hash ()));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_FALSE (ledger.cemented.block_exists_or_pruned (transaction, send1->hash ()));
	ledger.cement (transaction, send1->hash ());
	ASSERT_TRUE (ledger.cemented.block_exists_or_pruned (transaction, send1->hash ()));
}

TEST (ledger, cache)
{
	// Pruning-enabled so the pruned count cache can be exercised as well
	auto ctx = nano::test::ledger_empty (nano::ledger_options{ .enable_pruning = true, .enable_topo_index = false });
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto & stats = ctx.stats ();
	auto & logger = ctx.logger ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;

	size_t const total = 100;

	// Check existing ledger (incremental cache update) and reload on a new ledger
	for (size_t i (0); i < total; ++i)
	{
		auto account_count = 1 + i;
		auto block_count = 1 + 2 * (i + 1) - 2;
		auto cemented_count = 1 + 2 * (i + 1) - 2;
		auto genesis_weight = nano::dev::constants.genesis_amount - i;
		auto pruned_count = i;

		auto cache_check = [&, i] (nano::ledger const & ledger) {
			ASSERT_EQ (account_count, ledger.account_count ());
			ASSERT_EQ (block_count, ledger.block_count ());
			ASSERT_EQ (cemented_count, ledger.cemented_count ());
			ASSERT_EQ (genesis_weight, ledger.rep_weights.get (nano::dev::genesis_key.pub));
			ASSERT_EQ (pruned_count, ledger.pruned_count ());
		};

		cache_check (ledger);
		cache_check (nano::ledger (store, nano::dev::network_params, stats, logger));

		nano::keypair key;
		auto const latest = ledger.any.account_head (ledger.tx_begin_read (), nano::dev::genesis_key.pub);
		auto send = builder.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (latest)
					.representative (nano::dev::genesis_key.pub)
					.balance (nano::dev::constants.genesis_amount - (i + 1))
					.link (key.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*pool.generate (latest))
					.build ();
		auto open = builder.state ()
					.account (key.pub)
					.previous (0)
					.representative (key.pub)
					.balance (1)
					.link (send->hash ())
					.sign (key.prv, key.pub)
					.work (*pool.generate (key.pub))
					.build ();
		{
			auto transaction = ledger.tx_begin_write ();
			ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
		}

		++block_count;
		--genesis_weight;
		cache_check (ledger);
		cache_check (nano::ledger (store, nano::dev::network_params, stats, logger));

		{
			auto transaction = ledger.tx_begin_write ();
			ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));
		}

		++block_count;
		++account_count;
		cache_check (ledger);
		cache_check (nano::ledger (store, nano::dev::network_params, stats, logger));

		{
			auto transaction = ledger.tx_begin_write ();
			ledger.cement (transaction, send->hash ());
			ASSERT_TRUE (ledger.cemented.block_exists_or_pruned (transaction, send->hash ()));
		}

		++cemented_count;
		cache_check (ledger);
		cache_check (nano::ledger (store, nano::dev::network_params, stats, logger));

		{
			auto transaction = ledger.tx_begin_write ();
			ledger.cement (transaction, open->hash ());
			ASSERT_TRUE (ledger.cemented.block_exists_or_pruned (transaction, open->hash ()));
		}

		++cemented_count;
		cache_check (ledger);
		cache_check (nano::ledger (store, nano::dev::network_params, stats, logger));

		{
			auto transaction = ledger.tx_begin_write ();
			ledger.pruning_action (transaction, open->hash (), 1);
		}
		++pruned_count;
		cache_check (ledger);
		cache_check (nano::ledger (store, nano::dev::network_params, stats, logger));
	}
}

// Test that seeding a fresh ledger as pruned persists the pruning flag across reopens
TEST (ledger, pruning_flag_persists)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto path (nano::unique_path ());

	// Fresh ledger seeded as pruned, without the topo index
	{
		auto store = nano::test::make_store (logger, stats, path);
		nano::ledger ledger (*store, nano::dev::network_params, stats, logger, nano::ledger_options{ .enable_pruning = true, .enable_topo_index = false });
		ASSERT_TRUE (ledger.flags.pruning);
		ASSERT_FALSE (ledger.flags.topo_index);
	}

	// Reopening without any options keeps the ledger pruned, the persisted flag is authoritative
	{
		auto store = nano::test::make_store (logger, stats, path);
		nano::ledger ledger (*store, nano::dev::network_params, stats, logger);
		ASSERT_TRUE (ledger.flags.pruning);
		ASSERT_FALSE (ledger.flags.topo_index);
	}
}

// Test that requesting pruning on an existing compatible ledger performs a persistent one-way transition
TEST (ledger, pruning_flag_transition)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto path (nano::unique_path ());

	// Seed a fresh ledger without the topo index and without pruning
	{
		auto store = nano::test::make_store (logger, stats, path);
		nano::ledger ledger (*store, nano::dev::network_params, stats, logger, nano::ledger_options{ .enable_topo_index = false });
		ASSERT_FALSE (ledger.flags.pruning);
	}

	// Reopening with pruning requested permanently marks the ledger as pruned
	// The topo option is irrelevant here, it only matters when seeding a fresh ledger
	{
		auto store = nano::test::make_store (logger, stats, path);
		nano::ledger ledger (*store, nano::dev::network_params, stats, logger, nano::ledger_options{ .enable_pruning = true });
		ASSERT_TRUE (ledger.flags.pruning);
	}

	// The transition must be persisted, not just reflected in the in-memory flags
	{
		auto store = nano::test::make_store (logger, stats, path);
		nano::ledger ledger (*store, nano::dev::network_params, stats, logger);
		ASSERT_TRUE (ledger.flags.pruning);
	}
}

// Test that a ledger with conflicting pruning and topo index flags can be recovered with drop_topo_index
TEST (ledger, pruning_flag_recovery_topo)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto path (nano::unique_path ());

	// Seed a normal ledger with the topo index, then fabricate the invalid state by marking it as pruned directly
	{
		auto store = nano::test::make_store (logger, stats, path);
		nano::ledger ledger (*store, nano::dev::network_params, stats, logger);
		ASSERT_TRUE (ledger.flags.topo_index);

		auto txn = store->tx_begin_write ();
		store->meta.put_flag (txn, nano::store::meta_key::pruning_enabled, true);
	}

	// Recovery tooling opens without load-time checks and drops the offending index
	{
		auto store = nano::test::make_store (logger, stats, path);
		nano::ledger ledger (*store, nano::dev::network_params, stats, logger, nano::ledger_options{ .generate_cache = nano::generate_cache_flags::all_disabled () });
		ASSERT_TRUE (ledger.flags.pruning);
		ASSERT_TRUE (ledger.flags.topo_index);
		ledger.drop_topo_index ();
	}

	// A regular checked open now succeeds with only pruning enabled
	{
		auto store = nano::test::make_store (logger, stats, path);
		nano::ledger ledger (*store, nano::dev::network_params, stats, logger);
		ASSERT_TRUE (ledger.flags.pruning);
		ASSERT_FALSE (ledger.flags.topo_index);
	}
}

// Test that a ledger with conflicting pruning and extended index flags can be recovered with drop_extended_ledger_indices
TEST (ledger, pruning_flag_recovery_extended)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto path (nano::unique_path ());

	// Seed a ledger with extended indices, then fabricate the invalid state by marking it as pruned directly
	{
		auto store = nano::test::make_store (logger, stats, path);
		nano::ledger ledger (*store, nano::dev::network_params, stats, logger, nano::ledger_options{ .enable_topo_index = false, .enable_extended_ledger_index = true });
		ASSERT_TRUE (ledger.flags.all_extended_ledger_indices_enabled ());

		auto txn = store->tx_begin_write ();
		store->meta.put_flag (txn, nano::store::meta_key::pruning_enabled, true);
	}

	// Recovery tooling opens without load-time checks and drops the offending indices
	{
		auto store = nano::test::make_store (logger, stats, path);
		nano::ledger ledger (*store, nano::dev::network_params, stats, logger, nano::ledger_options{ .generate_cache = nano::generate_cache_flags::all_disabled () });
		ASSERT_TRUE (ledger.flags.pruning);
		ASSERT_TRUE (ledger.flags.any_extended_ledger_index_enabled ());
		ledger.drop_extended_ledger_indices ();
	}

	// A regular checked open now succeeds with only pruning enabled
	{
		auto store = nano::test::make_store (logger, stats, path);
		nano::ledger ledger (*store, nano::dev::network_params, stats, logger);
		ASSERT_TRUE (ledger.flags.pruning);
		ASSERT_FALSE (ledger.flags.any_extended_ledger_index_enabled ());
	}
}

TEST (ledger, pruning_action)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto store = nano::test::make_store (logger, stats);
	nano::ledger ledger (*store, nano::dev::network_params, stats, logger, nano::ledger_options{ .enable_pruning = true, .enable_topo_index = false });
	auto transaction = ledger.tx_begin_write ();
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send1->hash ()));
	auto send1_stored (store->block.get (transaction, send1->hash ()));
	ASSERT_NE (nullptr, send1_stored);
	ASSERT_EQ (*send1, *send1_stored);
	ASSERT_TRUE (ledger.any.pending_get (transaction, nano::pending_key{ nano::dev::genesis_key.pub, send1->hash () }));
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio * 2)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send2->hash ()));
	// Pruning action
	ledger.cement (transaction, send1->hash ());
	ASSERT_EQ (1, ledger.pruning_action (transaction, send1->hash (), 1));
	ASSERT_EQ (0, ledger.pruning_action (transaction, nano::dev::genesis->hash (), 1));
	ASSERT_TRUE (ledger.any.pending_get (transaction, nano::pending_key{ nano::dev::genesis_key.pub, send1->hash () }));
	ASSERT_FALSE (ledger.any.block_exists (transaction, send1->hash ()));
	ASSERT_TRUE (ledger.any.block_exists_or_pruned (transaction, send1->hash ()));
	ASSERT_TRUE (store->pruned.exists (transaction, send1->hash ()));
	ASSERT_TRUE (ledger.any.block_exists (transaction, nano::dev::genesis->hash ()));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send2->hash ()));
	// Receiving pruned block
	auto receive1 = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (send2->hash ())
					.representative (nano::dev::genesis_key.pub)
					.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
					.link (send1->hash ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*pool.generate (send2->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, receive1->hash ()));
	auto receive1_stored (store->block.get (transaction, receive1->hash ()));
	ASSERT_NE (nullptr, receive1_stored);
	ASSERT_EQ (*receive1, *receive1_stored);
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key{ nano::dev::genesis_key.pub, send1->hash () }));
	ASSERT_EQ (4, receive1_stored->sideband ().height);
	ASSERT_FALSE (receive1_stored->is_send ());
	ASSERT_TRUE (receive1_stored->is_receive ());
	ASSERT_FALSE (receive1_stored->sideband ().details.is_epoch);
	// Middle block pruning
	ASSERT_TRUE (ledger.any.block_exists (transaction, send2->hash ()));
	ledger.cement (transaction, send2->hash ());
	ASSERT_EQ (1, ledger.pruning_action (transaction, send2->hash (), 1));
	ASSERT_TRUE (store->pruned.exists (transaction, send2->hash ()));
	ASSERT_FALSE (ledger.any.block_exists (transaction, send2->hash ()));
	ASSERT_EQ (store->account.count (transaction), ledger.account_count ());
	ASSERT_EQ (store->pruned.count (transaction), ledger.pruned_count ());
	ASSERT_EQ (store->block.count (transaction), ledger.block_count () - ledger.pruned_count ());
}

TEST (ledger, pruning_large_chain)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto store = nano::test::make_store (logger, stats);
	nano::ledger ledger (*store, nano::dev::network_params, stats, logger, nano::ledger_options{ .enable_pruning = true, .enable_topo_index = false });
	auto transaction = ledger.tx_begin_write ();
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	size_t send_receive_pairs (20);
	auto last_hash (nano::dev::genesis->hash ());
	nano::block_builder builder;
	for (auto i (0); i < send_receive_pairs; i++)
	{
		auto send = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (last_hash)
					.representative (nano::dev::genesis_key.pub)
					.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
					.link (nano::dev::genesis_key.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*pool.generate (last_hash))
					.build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
		ASSERT_TRUE (ledger.any.block_exists (transaction, send->hash ()));
		auto receive = builder
					   .state ()
					   .account (nano::dev::genesis_key.pub)
					   .previous (send->hash ())
					   .representative (nano::dev::genesis_key.pub)
					   .balance (nano::dev::constants.genesis_amount)
					   .link (send->hash ())
					   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					   .work (*pool.generate (send->hash ()))
					   .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive));
		ASSERT_TRUE (ledger.any.block_exists (transaction, receive->hash ()));
		last_hash = receive->hash ();
	}
	ASSERT_EQ (0, store->pruned.count (transaction));
	ASSERT_EQ (send_receive_pairs * 2 + 1, store->block.count (transaction));
	ledger.cement (transaction, last_hash);
	// Pruning action
	ASSERT_EQ (send_receive_pairs * 2, ledger.pruning_action (transaction, last_hash, 5));
	ASSERT_TRUE (store->pruned.exists (transaction, last_hash));
	ASSERT_TRUE (ledger.any.block_exists (transaction, nano::dev::genesis->hash ()));
	ASSERT_FALSE (ledger.any.block_exists (transaction, last_hash));
	ASSERT_EQ (store->pruned.count (transaction), ledger.pruned_count ());
	ASSERT_EQ (store->block.count (transaction), ledger.block_count () - ledger.pruned_count ());
	ASSERT_EQ (send_receive_pairs * 2, store->pruned.count (transaction));
	ASSERT_EQ (1, store->block.count (transaction)); // Genesis
}

TEST (ledger, pruning_source_rollback)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto store = nano::test::make_store (logger, stats);
	nano::ledger ledger (*store, nano::dev::network_params, stats, logger, nano::ledger_options{ .enable_pruning = true, .enable_topo_index = false });
	auto transaction = ledger.tx_begin_write ();
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	nano::block_builder builder;
	auto epoch1 = builder
				  .state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (nano::dev::genesis->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (nano::dev::constants.genesis_amount)
				  .link (ledger.epoch_link (nano::epoch::epoch_1))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch1));
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (epoch1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (epoch1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_TRUE (ledger.any.pending_get (transaction, nano::pending_key{ nano::dev::genesis_key.pub, send1->hash () }));
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio * 2)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send2->hash ()));
	ledger.cement (transaction, send1->hash ());
	// Pruning action
	ASSERT_EQ (2, ledger.pruning_action (transaction, send1->hash (), 1));
	ASSERT_FALSE (ledger.any.block_exists (transaction, send1->hash ()));
	ASSERT_TRUE (store->pruned.exists (transaction, send1->hash ()));
	ASSERT_FALSE (ledger.any.block_exists (transaction, epoch1->hash ()));
	ASSERT_TRUE (store->pruned.exists (transaction, epoch1->hash ()));
	ASSERT_TRUE (ledger.any.block_exists (transaction, nano::dev::genesis->hash ()));
	auto info = ledger.any.pending_get (transaction, nano::pending_key (nano::dev::genesis_key.pub, send1->hash ()));
	ASSERT_TRUE (info);
	ASSERT_EQ (nano::dev::genesis_key.pub, info->source);
	ASSERT_EQ (nano::Knano_ratio, info->amount.number ());
	ASSERT_EQ (nano::epoch::epoch_1, info->epoch);
	// Receiving pruned block
	auto receive1 = builder
					.state ()
					.account (nano::dev::genesis_key.pub)
					.previous (send2->hash ())
					.representative (nano::dev::genesis_key.pub)
					.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
					.link (send1->hash ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*pool.generate (send2->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key{ nano::dev::genesis_key.pub, send1->hash () }));
	ASSERT_EQ (2, ledger.pruned_count ());
	ASSERT_EQ (5, ledger.block_count ());
	// Rollback receive block
	ASSERT_FALSE (ledger.rollback (transaction, receive1->hash ()));
	auto info2 = ledger.any.pending_get (transaction, nano::pending_key (nano::dev::genesis_key.pub, send1->hash ()));
	ASSERT_TRUE (info2);
	ASSERT_NE (nano::dev::genesis_key.pub, info2->source); // Tradeoff to not store pruned blocks accounts
	ASSERT_EQ (nano::Knano_ratio, info2->amount.number ());
	ASSERT_EQ (nano::epoch::epoch_1, info2->epoch);
	// Process receive block again
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key{ nano::dev::genesis_key.pub, send1->hash () }));
	ASSERT_EQ (2, ledger.pruned_count ());
	ASSERT_EQ (5, ledger.block_count ());
}

TEST (ledger, pruning_source_rollback_legacy)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto store = nano::test::make_store (logger, stats);
	nano::ledger ledger (*store, nano::dev::network_params, stats, logger, nano::ledger_options{ .enable_pruning = true, .enable_topo_index = false });
	auto transaction = ledger.tx_begin_write ();
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_TRUE (ledger.any.pending_get (transaction, nano::pending_key{ nano::dev::genesis_key.pub, send1->hash () }));
	nano::keypair key1;
	auto send2 = builder
				 .send ()
				 .previous (send1->hash ())
				 .destination (key1.pub)
				 .balance (nano::dev::constants.genesis_amount - 2 * nano::Knano_ratio)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send2->hash ()));
	ASSERT_TRUE (ledger.any.pending_get (transaction, nano::pending_key{ key1.pub, send2->hash () }));
	auto send3 = builder
				 .send ()
				 .previous (send2->hash ())
				 .destination (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 3 * nano::Knano_ratio)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send2->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send3));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send3->hash ()));
	ASSERT_TRUE (ledger.any.pending_get (transaction, nano::pending_key{ nano::dev::genesis_key.pub, send3->hash () }));
	ledger.cement (transaction, send2->hash ());
	// Pruning action
	ASSERT_EQ (2, ledger.pruning_action (transaction, send2->hash (), 1));
	ASSERT_FALSE (ledger.any.block_exists (transaction, send2->hash ()));
	ASSERT_TRUE (store->pruned.exists (transaction, send2->hash ()));
	ASSERT_FALSE (ledger.any.block_exists (transaction, send1->hash ()));
	ASSERT_TRUE (store->pruned.exists (transaction, send1->hash ()));
	ASSERT_TRUE (ledger.any.block_exists (transaction, nano::dev::genesis->hash ()));
	auto info1 = ledger.any.pending_get (transaction, nano::pending_key (nano::dev::genesis_key.pub, send1->hash ()));
	ASSERT_TRUE (info1);
	ASSERT_EQ (nano::dev::genesis_key.pub, info1->source);
	ASSERT_EQ (nano::Knano_ratio, info1->amount.number ());
	ASSERT_EQ (nano::epoch::epoch_0, info1->epoch);
	auto info2 = ledger.any.pending_get (transaction, nano::pending_key (key1.pub, send2->hash ()));
	ASSERT_TRUE (info2);
	ASSERT_EQ (nano::dev::genesis_key.pub, info2->source);
	ASSERT_EQ (nano::Knano_ratio, info2->amount.number ());
	ASSERT_EQ (nano::epoch::epoch_0, info2->epoch);
	// Receiving pruned block
	auto receive1 = builder
					.receive ()
					.previous (send3->hash ())
					.source (send1->hash ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*pool.generate (send3->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key{ nano::dev::genesis_key.pub, send1->hash () }));
	ASSERT_EQ (2, ledger.pruned_count ());
	ASSERT_EQ (5, ledger.block_count ());
	// Rollback receive block
	ASSERT_FALSE (ledger.rollback (transaction, receive1->hash ()));
	auto info3 = ledger.any.pending_get (transaction, nano::pending_key (nano::dev::genesis_key.pub, send1->hash ()));
	ASSERT_TRUE (info3);
	ASSERT_NE (nano::dev::genesis_key.pub, info3->source); // Tradeoff to not store pruned blocks accounts
	ASSERT_EQ (nano::Knano_ratio, info3->amount.number ());
	ASSERT_EQ (nano::epoch::epoch_0, info3->epoch);
	// Process receive block again
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key{ nano::dev::genesis_key.pub, send1->hash () }));
	ASSERT_EQ (2, ledger.pruned_count ());
	ASSERT_EQ (5, ledger.block_count ());
	// Receiving pruned block (open)
	auto open1 = builder
				 .open ()
				 .source (send2->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .account (key1.pub)
				 .sign (key1.prv, key1.pub)
				 .work (*pool.generate (key1.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open1));
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key{ key1.pub, send2->hash () }));
	ASSERT_EQ (2, ledger.pruned_count ());
	ASSERT_EQ (6, ledger.block_count ());
	// Rollback open block
	ASSERT_FALSE (ledger.rollback (transaction, open1->hash ()));
	auto info4 = ledger.any.pending_get (transaction, nano::pending_key (key1.pub, send2->hash ()));
	ASSERT_TRUE (info4);
	ASSERT_NE (nano::dev::genesis_key.pub, info4->source); // Tradeoff to not store pruned blocks accounts
	ASSERT_EQ (nano::Knano_ratio, info4->amount.number ());
	ASSERT_EQ (nano::epoch::epoch_0, info4->epoch);
	// Process open block again
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open1));
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key{ key1.pub, send2->hash () }));
	ASSERT_EQ (2, ledger.pruned_count ());
	ASSERT_EQ (6, ledger.block_count ());
}

TEST (ledger, pruning_legacy_blocks)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto store = nano::test::make_store (logger, stats);
	nano::ledger ledger (*store, nano::dev::network_params, stats, logger, nano::ledger_options{ .enable_pruning = true, .enable_topo_index = false });
	nano::keypair key1;
	auto transaction = ledger.tx_begin_write ();
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_TRUE (ledger.any.pending_get (transaction, nano::pending_key{ nano::dev::genesis_key.pub, send1->hash () }));
	auto receive1 = builder
					.receive ()
					.previous (send1->hash ())
					.source (send1->hash ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*pool.generate (send1->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
	auto change1 = builder
				   .change ()
				   .previous (receive1->hash ())
				   .representative (key1.pub)
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*pool.generate (receive1->hash ()))
				   .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, change1));
	auto send2 = builder
				 .send ()
				 .previous (change1->hash ())
				 .destination (key1.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (change1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	auto open1 = builder
				 .open ()
				 .source (send2->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .account (key1.pub)
				 .sign (key1.prv, key1.pub)
				 .work (*pool.generate (key1.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open1));
	auto send3 = builder
				 .send ()
				 .previous (open1->hash ())
				 .destination (nano::dev::genesis_key.pub)
				 .balance (0)
				 .sign (key1.prv, key1.pub)
				 .work (*pool.generate (open1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send3));
	ledger.cement (transaction, open1->hash ());
	// Pruning action
	ASSERT_EQ (3, ledger.pruning_action (transaction, change1->hash (), 2));
	ASSERT_EQ (1, ledger.pruning_action (transaction, open1->hash (), 1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, nano::dev::genesis->hash ()));
	ASSERT_FALSE (ledger.any.block_exists (transaction, send1->hash ()));
	ASSERT_TRUE (store->pruned.exists (transaction, send1->hash ()));
	ASSERT_FALSE (ledger.any.block_exists (transaction, receive1->hash ()));
	ASSERT_TRUE (store->pruned.exists (transaction, receive1->hash ()));
	ASSERT_FALSE (ledger.any.block_exists (transaction, change1->hash ()));
	ASSERT_TRUE (store->pruned.exists (transaction, change1->hash ()));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send2->hash ()));
	ASSERT_FALSE (ledger.any.block_exists (transaction, open1->hash ()));
	ASSERT_TRUE (store->pruned.exists (transaction, open1->hash ()));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send3->hash ()));
	ASSERT_EQ (4, ledger.pruned_count ());
	ASSERT_EQ (7, ledger.block_count ());
	ASSERT_EQ (store->pruned.count (transaction), ledger.pruned_count ());
	ASSERT_EQ (store->block.count (transaction), ledger.block_count () - ledger.pruned_count ());
}

TEST (ledger, pruning_safe_functions)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto store = nano::test::make_store (logger, stats);
	nano::ledger ledger (*store, nano::dev::network_params, stats, logger, nano::ledger_options{ .enable_pruning = true, .enable_topo_index = false });
	auto transaction = ledger.tx_begin_write ();
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send1->hash ()));
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio * 2)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send2->hash ()));
	ledger.cement (transaction, send1->hash ());
	// Pruning action
	ASSERT_EQ (1, ledger.pruning_action (transaction, send1->hash (), 1));
	ASSERT_FALSE (ledger.any.block_exists (transaction, send1->hash ()));
	ASSERT_TRUE (ledger.any.block_exists_or_pruned (transaction, send1->hash ())); // true for pruned
	ASSERT_TRUE (store->pruned.exists (transaction, send1->hash ()));
	ASSERT_TRUE (ledger.any.block_exists (transaction, nano::dev::genesis->hash ()));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send2->hash ()));
	// Safe ledger actions
	ASSERT_FALSE (ledger.any.block_balance (transaction, send1->hash ()));
	ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio * 2, ledger.any.block_balance (transaction, send2->hash ()).value ().number ());
	ASSERT_FALSE (ledger.any.block_amount (transaction, send2->hash ()));
	ASSERT_FALSE (ledger.any.block_account (transaction, send1->hash ()));
	ASSERT_EQ (nano::dev::genesis_key.pub, ledger.any.block_account (transaction, send2->hash ()).value ());
}

TEST (ledger, random_blocks)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto store = nano::test::make_store (logger, stats);
	nano::ledger ledger (*store, nano::dev::network_params, stats, logger, nano::ledger_options{ .enable_pruning = true, .enable_topo_index = false });
	auto transaction = ledger.tx_begin_write ();
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send1->hash ()));
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio * 2)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send2->hash ()));
	ledger.cement (transaction, send1->hash ());
	// Pruning action
	ASSERT_EQ (1, ledger.pruning_action (transaction, send1->hash (), 1));
	ASSERT_FALSE (ledger.any.block_exists (transaction, send1->hash ()));
	ASSERT_TRUE (store->pruned.exists (transaction, send1->hash ()));
	ASSERT_TRUE (ledger.any.block_exists (transaction, nano::dev::genesis->hash ()));
	ASSERT_TRUE (ledger.any.block_exists (transaction, send2->hash ()));
	// Prunned block will not be included in the random selection because it's not in the blocks set
	{
		bool done = false;
		size_t iteration = 0;
		while (!done && iteration < 42)
		{
			++iteration;
			auto blocks = ledger.random_blocks (transaction, 10);
			ASSERT_EQ (blocks.size (), 10); // Random blocks should repeat if the ledger is smaller than the requested count
			auto first = blocks.front ();
			done = (first->hash () == send1->hash ());
		}
		ASSERT_FALSE (done);
	}
	// Genesis and send2 should be included in the random selection
	{
		bool done = false;
		size_t iteration = 0;
		while (!done)
		{
			++iteration;
			auto blocks = ledger.random_blocks (transaction, 1);
			ASSERT_EQ (blocks.size (), 1);
			auto first = blocks.front ();
			done = (first->hash () == send2->hash ());
			ASSERT_LE (iteration, 1000);
		}
	}
	{
		bool done = false;
		size_t iteration = 0;
		while (!done)
		{
			++iteration;
			auto blocks = ledger.random_blocks (transaction, 1);
			ASSERT_EQ (blocks.size (), 1);
			auto first = blocks.front ();
			done = (first->hash () == nano::dev::genesis->hash ());
			ASSERT_LE (iteration, 1000);
		}
	}
}

TEST (ledger, is_send_genesis)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto tx = store.tx_begin_read ();
	ASSERT_FALSE (nano::dev::genesis->is_send ());
}

TEST (ledger, is_send_state)
{
	auto ctx = nano::test::ledger_send_receive ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto tx = store.tx_begin_read ();
	ASSERT_TRUE (ctx.blocks ()[0]->is_send ());
	ASSERT_FALSE (ctx.blocks ()[1]->is_send ());
}

TEST (ledger, is_send_legacy)
{
	auto ctx = nano::test::ledger_send_receive_legacy ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto tx = store.tx_begin_read ();
	ASSERT_TRUE (ctx.blocks ()[0]->is_send ());
	ASSERT_FALSE (ctx.blocks ()[1]->is_send ());
}

TEST (ledger, head_block)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto tx = ledger.tx_begin_read ();
	ASSERT_EQ (*nano::dev::genesis, *ledger.any.block_get (tx, ledger.any.account_head (tx, nano::dev::genesis_key.pub)));
}

TEST (ledger, copy_to_rocksdb)
{
	auto path = nano::unique_path ();
	nano::logger logger;
	nano::stats stats{ logger };
	boost::asio::ip::address_v6 address (boost::asio::ip::make_address_v6 ("::ffff:127.0.0.1"));
	uint16_t port = 100;
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };

	// Create default backend and store
	auto store = nano::test::make_store (logger, stats, path);
	nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };

	auto send = nano::state_block_builder ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (0)
				.link (nano::account (10))
				.balance (nano::dev::constants.genesis_amount - 100)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();

	nano::endpoint_key endpoint_key (address.to_bytes (), port);
	auto version = nano::store::ledger_store::version_current;

	{
		auto transaction = ledger.tx_begin_write ();

		store->confirmation_height.put (transaction, nano::dev::genesis_key.pub, { 2, send->hash () });
		store->online_weight.put (transaction, 100, nano::amount (2));
		store->peer.put (transaction, endpoint_key, 37);
		store->pending.put (transaction, nano::pending_key (nano::dev::genesis_key.pub, send->hash ()), nano::pending_info (nano::dev::genesis_key.pub, 100, nano::epoch::epoch_0));
		store->pruned.put (transaction, send->hash ());
		store->meta.put_version (transaction, version);
		send->sideband_set ({});
		store->block.put (transaction, send->hash (), *send);
		store->final_vote.put (transaction, send->qualified_root (), nano::block_hash (2));
	}

	// Create RocksDB backend and copy data
	{
		auto rocksdb_backend = std::make_unique<nano::store::rocksdb::backend_rocksdb> (path / "rocksdb_copy", nano::rocksdb_config{}, logger);
		rocksdb_backend->open (nano::store::ledger_store::schema_current, nano::store::open_mode::read_write);

		// Copy the backend
		store->backend.copy_to (*rocksdb_backend);
	}

	// Open RocksDB store for verification (creates new backend)
	{
		auto rocksdb_backend = std::make_unique<nano::store::rocksdb::backend_rocksdb> (path / "rocksdb_copy", nano::rocksdb_config{}, logger);
		auto rocksdb_store = std::make_unique<nano::store::ledger_store> (std::move (rocksdb_backend), nano::store::open_mode::read_only, stats, logger);

		auto rocksdb_transaction = rocksdb_store->tx_begin_read ();

		ASSERT_TRUE (rocksdb_store->pending.get (rocksdb_transaction, nano::pending_key (nano::dev::genesis_key.pub, send->hash ())));

		for (auto i = rocksdb_store->online_weight.begin (rocksdb_transaction); i != rocksdb_store->online_weight.end (rocksdb_transaction); ++i)
		{
			ASSERT_EQ (i->first, 100);
			ASSERT_EQ (i->second, 2);
		}

		ASSERT_EQ (rocksdb_store->online_weight.count (rocksdb_transaction), 1);

		auto block1 = rocksdb_store->block.get (rocksdb_transaction, send->hash ());
		ASSERT_NE (block1, nullptr);
		ASSERT_EQ (*send, *block1);

		ASSERT_TRUE (rocksdb_store->peer.exists (rocksdb_transaction, endpoint_key));
		ASSERT_EQ (rocksdb_store->meta.get_version (rocksdb_transaction), version);

		auto const confirmation_height_info = rocksdb_store->confirmation_height.get (rocksdb_transaction, nano::dev::genesis_key.pub);
		ASSERT_TRUE (confirmation_height_info);
		ASSERT_EQ (confirmation_height_info.value ().height, 2);
		ASSERT_EQ (confirmation_height_info.value ().frontier, send->hash ());

		ASSERT_TRUE (rocksdb_store->final_vote.get (rocksdb_transaction, send->qualified_root ()).has_value ());
		ASSERT_EQ (rocksdb_store->final_vote.get (rocksdb_transaction, send->qualified_root ()).value (), nano::block_hash (2));
	}
}

// Tests that a fairly complex ledger topology can be cemented in a single batch
TEST (ledger, cement_unbounded)
{
	auto ctx = nano::test::ledger_diamond (5);
	auto & ledger = ctx.ledger ();
	auto bottom = ctx.blocks ().back ();

	std::deque<std::shared_ptr<nano::block>> confirmed;
	{
		auto tx = ledger.tx_begin_write ();
		confirmed = ledger.cement (tx, bottom->hash ());
	}
	ASSERT_TRUE (ledger.cemented.block_exists (ledger.tx_begin_read (), bottom->hash ()));
	// Check that all blocks got confirmed in a single call
	ASSERT_TRUE (std::all_of (ctx.blocks ().begin (), ctx.blocks ().end (), [&] (auto const & block) {
		return std::find_if (confirmed.begin (), confirmed.end (), [&] (auto const & block2) {
			return block2->hash () == block->hash ();
		})
		!= confirmed.end ();
	}));
}

// Tests that bounded cementing works when recursion stack is large
TEST (ledger, cement_bounded)
{
	auto ctx = nano::test::ledger_single_chain (64);
	auto & ledger = ctx.ledger ();
	auto bottom = ctx.blocks ().back ();

	std::deque<std::shared_ptr<nano::block>> confirmed1, confirmed2, confirmed3;

	{
		// This should only cement some of the dependencies
		auto tx = ledger.tx_begin_write ();
		confirmed1 = ledger.cement (tx, bottom->hash (), /* max cementing batch size */ 3);
	}
	ASSERT_FALSE (ledger.cemented.block_exists (ledger.tx_begin_read (), bottom->hash ()));
	ASSERT_EQ (confirmed1.size (), 3);
	// Only topmost dependencies should get cemented during this call
	ASSERT_TRUE (std::all_of (confirmed1.begin (), confirmed1.end (), [&] (auto const & block) {
		return ledger.dependencies_cemented (ledger.tx_begin_read (), *block);
	}));

	{
		// This should cement a few more dependencies
		auto tx = ledger.tx_begin_write ();
		confirmed2 = ledger.cement (tx, bottom->hash (), /* max cementing batch size */ 16);
	}
	ASSERT_FALSE (ledger.cemented.block_exists (ledger.tx_begin_read (), bottom->hash ()));
	ASSERT_EQ (confirmed2.size (), 16);
	// Only topmost dependencies should get cemented during this call
	ASSERT_TRUE (std::all_of (confirmed2.begin (), confirmed2.end (), [&] (auto const & block) {
		return ledger.dependencies_cemented (ledger.tx_begin_read (), *block);
	}));

	{
		// This should cement the remaining dependencies
		auto tx = ledger.tx_begin_write ();
		confirmed3 = ledger.cement (tx, bottom->hash (), /* max cementing batch size */ 64);
	}
	ASSERT_TRUE (ledger.cemented.block_exists (ledger.tx_begin_read (), bottom->hash ()));
	ASSERT_LE (confirmed3.size (), 64);
	// Every block in the ledger should be cemented
	ASSERT_TRUE (std::all_of (ctx.blocks ().begin (), ctx.blocks ().end (), [&] (auto const & block) {
		return ledger.cemented.block_exists (ledger.tx_begin_read (), block->hash ());
	}));
}

// Tests that bounded cementing works when number of blocks is large but tree height is small (recursion stack is small)
TEST (ledger, cement_bounded_diamond)
{
	auto ctx = nano::test::ledger_diamond (4);
	auto & ledger = ctx.ledger ();
	auto bottom = ctx.blocks ().back ();

	std::deque<std::shared_ptr<nano::block>> confirmed1, confirmed2, confirmed3, confirmed4;

	{
		// This should only cement some of the dependencies
		auto tx = ledger.tx_begin_write ();
		confirmed1 = ledger.cement (tx, bottom->hash (), /* max cementing batch size */ 3);
	}
	ASSERT_FALSE (ledger.cemented.block_exists (ledger.tx_begin_read (), bottom->hash ()));
	ASSERT_EQ (confirmed1.size (), 3);
	// Only topmost dependencies should get cemented during this call
	ASSERT_TRUE (std::all_of (confirmed1.begin (), confirmed1.end (), [&] (auto const & block) {
		return ledger.dependencies_cemented (ledger.tx_begin_read (), *block);
	}));

	{
		// This should cement a few more dependencies
		auto tx = ledger.tx_begin_write ();
		confirmed2 = ledger.cement (tx, bottom->hash (), /* max cementing batch size */ 16);
	}
	ASSERT_FALSE (ledger.cemented.block_exists (ledger.tx_begin_read (), bottom->hash ()));
	ASSERT_EQ (confirmed2.size (), 16);
	// Only topmost dependencies should get cemented during this call
	ASSERT_TRUE (std::all_of (confirmed2.begin (), confirmed2.end (), [&] (auto const & block) {
		return ledger.dependencies_cemented (ledger.tx_begin_read (), *block);
	}));

	{
		// A few more bounded calls should confirm the whole tree
		auto tx = ledger.tx_begin_write ();
		confirmed3 = ledger.cement (tx, bottom->hash (), /* max cementing batch size */ 64);
	}
	ASSERT_FALSE (ledger.cemented.block_exists (ledger.tx_begin_read (), bottom->hash ()));
	ASSERT_EQ (confirmed3.size (), 64);
	// Only topmost dependencies should get cemented during this call
	ASSERT_TRUE (std::all_of (confirmed2.begin (), confirmed2.end (), [&] (auto const & block) {
		return ledger.dependencies_cemented (ledger.tx_begin_read (), *block);
	}));

	{
		auto tx = ledger.tx_begin_write ();
		confirmed4 = ledger.cement (tx, bottom->hash (), /* max cementing batch size */ 64);
	}
	ASSERT_TRUE (ledger.cemented.block_exists (ledger.tx_begin_read (), bottom->hash ()));
	ASSERT_LT (confirmed4.size (), 64);
	// Every block in the ledger should be cemented
	ASSERT_TRUE (std::all_of (ctx.blocks ().begin (), ctx.blocks ().end (), [&] (auto const & block) {
		return ledger.cemented.block_exists (ledger.tx_begin_read (), block->hash ());
	}));
}

// Test that nullopt can be returned when there are no receivable entries
TEST (ledger_receivable, upper_bound_account_none)
{
	auto ctx = nano::test::ledger_empty ();
	ASSERT_EQ (ctx.ledger ().any.receivable_end (), ctx.ledger ().any.receivable_upper_bound (ctx.ledger ().tx_begin_read (), 0));
}

// Test behavior of ledger::receivable_upper_bound when there are receivable entries for multiple accounts
TEST (ledger_receivable, upper_bound_account_key)
{
	auto ctx = nano::test::ledger_empty ();
	nano::block_builder builder;
	nano::keypair key;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*ctx.pool ().generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ctx.ledger ().process (ctx.ledger ().tx_begin_write (), send1));
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 2 * nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*ctx.pool ().generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ctx.ledger ().process (ctx.ledger ().tx_begin_write (), send2));
	auto tx = ctx.ledger ().tx_begin_read ();
	auto & ledger = ctx.ledger ();
	auto next1 = ledger.any.receivable_upper_bound (tx, nano::dev::genesis_key.pub);
	auto next2 = ledger.any.receivable_upper_bound (tx, key.pub);
	// Depending on which is greater but only one should have a value
	ASSERT_TRUE (next1 == ledger.any.receivable_end () xor next2 == ledger.any.receivable_end ());
	// The account returned should be after the one we searched for
	ASSERT_TRUE (next1 == ledger.any.receivable_end () || next1->first.account == key.pub);
	ASSERT_TRUE (next2 == ledger.any.receivable_end () || next2->first.account == nano::dev::genesis_key.pub);
	auto next3 = ledger.any.receivable_upper_bound (tx, nano::dev::genesis_key.pub, 0);
	auto next4 = ledger.any.receivable_upper_bound (tx, key.pub, 0);
	// Neither account has more than one receivable
	ASSERT_TRUE (next3 != ledger.any.receivable_end () && next4 != ledger.any.receivable_end ());
	auto next5 = ledger.any.receivable_upper_bound (tx, next3->first.account, next3->first.hash);
	auto next6 = ledger.any.receivable_upper_bound (tx, next4->first.account, next4->first.hash);
	ASSERT_TRUE (next5 == ledger.any.receivable_end () && next6 == ledger.any.receivable_end ());
	ASSERT_EQ (ledger.any.receivable_end (), ++next3);
	ASSERT_EQ (ledger.any.receivable_end (), ++next4);
}

// Test that multiple receivable entries for the same account
TEST (ledger_receivable, key_two)
{
	auto ctx = nano::test::ledger_empty ();
	nano::block_builder builder;
	nano::keypair key;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*ctx.pool ().generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ctx.ledger ().process (ctx.ledger ().tx_begin_write (), send1));
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 2 * nano::Knano_ratio)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*ctx.pool ().generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ctx.ledger ().process (ctx.ledger ().tx_begin_write (), send2));
	auto tx = ctx.ledger ().tx_begin_read ();
	auto & ledger = ctx.ledger ();
	auto next1 = ledger.any.receivable_upper_bound (tx, key.pub, 0);
	ASSERT_TRUE (next1 != ledger.any.receivable_end () && next1->first.account == key.pub);
	auto next2 = ledger.any.receivable_upper_bound (tx, key.pub, next1->first.hash);
	ASSERT_TRUE (next2 != ledger.any.receivable_end () && next2->first.account == key.pub);
	ASSERT_NE (next1->first.hash, next2->first.hash);
	ASSERT_EQ (next2, ++next1);
	ASSERT_EQ (ledger.any.receivable_end (), ++next1);
	ASSERT_EQ (ledger.any.receivable_end (), ++next2);
}

TEST (ledger_receivable, any_none)
{
	auto ctx = nano::test::ledger_empty ();
	ASSERT_FALSE (ctx.ledger ().any.receivable_exists (ctx.ledger ().tx_begin_read (), nano::dev::genesis_key.pub));
}

TEST (ledger_receivable, any_one)
{
	auto ctx = nano::test::ledger_empty ();
	nano::block_builder builder;
	nano::keypair key;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*ctx.pool ().generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ctx.ledger ().process (ctx.ledger ().tx_begin_write (), send1));
	ASSERT_TRUE (ctx.ledger ().any.receivable_exists (ctx.ledger ().tx_begin_read (), nano::dev::genesis_key.pub));
	ASSERT_FALSE (ctx.ledger ().any.receivable_exists (ctx.ledger ().tx_begin_read (), key.pub));
}

TEST (ledger_transaction, write_refresh)
{
	auto ctx = nano::test::ledger_empty ();
	nano::block_builder builder;
	nano::keypair key;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*ctx.pool ().generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 2 * nano::Knano_ratio)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*ctx.pool ().generate (send1->hash ()))
				 .build ();

	auto transaction = ctx.ledger ().tx_begin_write ();
	ASSERT_EQ (nano::block_status::progress, ctx.ledger ().process (transaction, send1));
	// Force refresh
	ASSERT_TRUE (transaction.refresh_if_needed (0ms));
	ASSERT_FALSE (transaction.refresh_if_needed ()); // Should not refresh again too soon
	// Refreshed transaction should work just fine
	ASSERT_EQ (nano::block_status::progress, ctx.ledger ().process (transaction, send2));
}

TEST (ledger_transaction, write_wait_order)
{
	nano::test::system system;

	auto ctx = nano::test::ledger_empty ();

	std::atomic<bool> acquired1{ false };
	std::atomic<bool> acquired2{ false };
	std::atomic<bool> acquired3{ false };

	std::latch latch1{ 1 };
	std::latch latch2{ 1 };
	std::latch latch3{ 1 };

	auto fut1 = std::async (std::launch::async, [&] {
		auto tx = ctx.ledger ().tx_begin_write (nano::store::writer::generic);
		acquired1 = true;
		latch1.wait (); // Wait for the signal to drop tx
	});
	WAIT (250ms); // Allow thread to start

	auto fut2 = std::async (std::launch::async, [&ctx, &acquired2, &latch2] {
		auto tx = ctx.ledger ().tx_begin_write (nano::store::writer::block_processor);
		acquired2 = true;
		latch2.wait (); // Wait for the signal to drop tx
	});
	WAIT (250ms); // Allow thread to start

	auto fut3 = std::async (std::launch::async, [&ctx, &acquired3, &latch3] {
		auto tx = ctx.ledger ().tx_begin_write (nano::store::writer::confirmation_height);
		acquired3 = true;
		latch3.wait (); // Wait for the signal to drop tx
	});
	WAIT (250ms); // Allow thread to start

	// First transaction should be ready immediately, others should be waiting
	ASSERT_TIMELY (5s, acquired1.load ());
	ASSERT_NEVER (250ms, acquired2.load ());
	ASSERT_NEVER (250ms, acquired3.load ());

	// Signal to continue and drop the first transaction
	latch1.count_down ();
	ASSERT_TIMELY (5s, acquired2.load ());
	ASSERT_NEVER (250ms, acquired3.load ());

	// Signal to continue and drop the second transaction
	latch2.count_down ();
	ASSERT_TIMELY (5s, acquired3.load ());

	// Signal to continue and drop the third transaction
	latch3.count_down ();
}

TEST (ledger_transaction, multithreaded_interleaving)
{
	nano::test::system system;

	auto ctx = nano::test::ledger_empty ();

	int constexpr num_threads = 2;
	int constexpr num_iterations = 10;
	int constexpr num_blocks = 10;

	std::deque<std::thread> threads;
	for (int i = 0; i < num_threads; ++i)
	{
		threads.emplace_back ([&] {
			for (int n = 0; n < num_iterations; ++n)
			{
				auto tx = ctx.ledger ().tx_begin_write (nano::store::writer::testing);
				for (unsigned k = 0; k < num_blocks; ++k)
				{
					ctx.store ().account.put (tx, nano::account{ k }, nano::account_info{});
				}
				for (unsigned k = 0; k < num_blocks; ++k)
				{
					ctx.store ().account.del (tx, nano::account{ k });
				}
			}
		});
	}

	for (auto & thread : threads)
	{
		thread.join ();
	}
}

TEST (bootstrap_weights, bootstrap_weights)
{
	// Live network should return non-empty weights with sane values
	{
		auto weights = nano::get_bootstrap_weights (nano::network_type::nano_live_network);
		ASSERT_GT (weights.max_blocks, 100'000'000); // Should be at least 100M blocks
		ASSERT_GT (weights.representatives.size (), 100); // Should have many representatives
		ASSERT_LT (weights.representatives.size (), 10000);
		nano::uint128_t total_weight{ 0 };
		for (auto const & [account, weight] : weights.representatives)
		{
			ASSERT_GT (weight, 0);
			total_weight += weight;
		}
		ASSERT_GT (total_weight, nano::nano_ratio * 100'000'000); // Should represent significant voting weight (>100M nano)
		ASSERT_LT (total_weight, nano::nano_ratio * 340'000'000); // Should not exceed max supply (~340M nano)
	}
	// Beta network should return non-empty weights
	{
		auto weights = nano::get_bootstrap_weights (nano::network_type::nano_beta_network);
		ASSERT_GT (weights.max_blocks, 0);
		ASSERT_FALSE (weights.representatives.empty ());
		for (auto const & [account, weight] : weights.representatives)
		{
			ASSERT_GT (weight, 0);
		}
	}
	// Dev/test/invalid networks should return empty weights
	{
		auto weights = nano::get_bootstrap_weights (nano::network_type::nano_dev_network);
		ASSERT_EQ (weights.max_blocks, 0);
		ASSERT_TRUE (weights.representatives.empty ());
	}
	{
		auto weights = nano::get_bootstrap_weights (nano::network_type::nano_test_network);
		ASSERT_EQ (weights.max_blocks, 0);
		ASSERT_TRUE (weights.representatives.empty ());
	}
	{
		auto weights = nano::get_bootstrap_weights (nano::network_type::invalid);
		ASSERT_EQ (weights.max_blocks, 0);
		ASSERT_TRUE (weights.representatives.empty ());
	}
}

TEST (ledger, block_find_by_hash)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	nano::keypair key1;

	// send1 to key1, open1 opens key1's account
	auto send1 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 100)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto open1 = builder.state ()
				 .account (key1.pub)
				 .previous (0)
				 .representative (key1.pub)
				 .balance (100)
				 .link (send1->hash ())
				 .sign (key1.prv, key1.pub)
				 .work (*pool.generate (key1.pub))
				 .build ();

	auto txn = ledger.tx_begin_write ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, open1));

	// Hash finds send1, root would find open1 via account lookup — hash must win
	auto result = ledger.block_find (txn, send1->hash (), nano::root (key1.pub));
	ASSERT_NE (nullptr, result);
	ASSERT_EQ (*result, *send1);
}

TEST (ledger, block_find_by_successor)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;

	auto send1 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();

	auto txn = ledger.tx_begin_write ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send1));

	// Wrong hash but root is the predecessor — finds successor (send1)
	auto result = ledger.block_find (txn, nano::block_hash (1), nano::root (nano::dev::genesis->hash ()));
	ASSERT_NE (nullptr, result);
	ASSERT_EQ (*result, *send1);
}

TEST (ledger, block_find_by_account)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	nano::keypair key1;

	auto send1 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 100)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();

	auto open1 = builder.state ()
				 .account (key1.pub)
				 .previous (0)
				 .representative (key1.pub)
				 .balance (100)
				 .link (send1->hash ())
				 .sign (key1.prv, key1.pub)
				 .work (*pool.generate (key1.pub))
				 .build ();

	auto txn = ledger.tx_begin_write ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, open1));

	// Wrong hash but root matches account — finds the open block
	auto result = ledger.block_find (txn, nano::block_hash (1), nano::root (key1.pub));
	ASSERT_NE (nullptr, result);
	ASSERT_EQ (*result, *open1);
}

TEST (ledger, block_find_not_found)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	nano::keypair key1;

	// Add blocks to the ledger that could confuse the search
	auto send1 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 100)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto open1 = builder.state ()
				 .account (key1.pub)
				 .previous (0)
				 .representative (key1.pub)
				 .balance (100)
				 .link (send1->hash ())
				 .sign (key1.prv, key1.pub)
				 .work (*pool.generate (key1.pub))
				 .build ();

	auto txn = ledger.tx_begin_write ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, open1));

	// Unknown hash and zero root
	ASSERT_EQ (nullptr, ledger.block_find (txn, nano::block_hash (1), nano::root (0)));

	// Unknown hash and root that doesn't match any account or predecessor
	nano::keypair key2;
	ASSERT_EQ (nullptr, ledger.block_find (txn, nano::block_hash (1), nano::root (key2.pub)));

	// Existing root but wrong hash — root has no successor (open1 is the head)
	ASSERT_EQ (nullptr, ledger.block_find (txn, nano::block_hash (1), nano::root (open1->hash ())));
}

// Epoch open blocks can be created without the account's private key.
// block_find should return the epoch open when searching by root-as-account.
TEST (ledger, block_find_epoch_open)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	nano::keypair key1;

	// Send to key1 so there's a pending entry (required for epoch open)
	auto send1 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 100)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();

	// Epoch open for key1 — signed by epoch signer, not by key1
	auto epoch_open = builder.state ()
					  .account (key1.pub)
					  .previous (0)
					  .representative (0)
					  .balance (0)
					  .link (ledger.epoch_link (nano::epoch::epoch_1))
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (*pool.generate (key1.pub))
					  .build ();

	auto txn = ledger.tx_begin_write ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, epoch_open));

	// Direct hash lookup finds the epoch open
	auto result1 = ledger.block_find (txn, epoch_open->hash (), nano::root (0));
	ASSERT_NE (nullptr, result1);
	ASSERT_EQ (*result1, *epoch_open);

	// Root-as-account lookup finds the epoch open (unknown hash)
	auto result2 = ledger.block_find (txn, nano::block_hash (1), nano::root (key1.pub));
	ASSERT_NE (nullptr, result2);
	ASSERT_EQ (*result2, *epoch_open);
}

// When both a regular open and a subsequent block exist for an account that was epoch-opened,
// block_find should return the correct block based on the search criteria.
TEST (ledger, block_find_epoch_open_then_receive)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;
	nano::keypair key1;

	auto send1 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 100)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();

	// Epoch open for key1
	auto epoch_open = builder.state ()
					  .account (key1.pub)
					  .previous (0)
					  .representative (0)
					  .balance (0)
					  .link (ledger.epoch_link (nano::epoch::epoch_1))
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (*pool.generate (key1.pub))
					  .build ();

	// Receive on key1 after epoch open
	auto receive1 = builder.state ()
					.account (key1.pub)
					.previous (epoch_open->hash ())
					.representative (key1.pub)
					.balance (100)
					.link (send1->hash ())
					.sign (key1.prv, key1.pub)
					.work (*pool.generate (epoch_open->hash ()))
					.build ();

	auto txn = ledger.tx_begin_write ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, epoch_open));
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, receive1));

	// Direct hash lookup for epoch_open
	auto result1 = ledger.block_find (txn, epoch_open->hash (), nano::root (0));
	ASSERT_NE (nullptr, result1);
	ASSERT_EQ (*result1, *epoch_open);

	// Direct hash lookup for receive1
	auto result2 = ledger.block_find (txn, receive1->hash (), nano::root (0));
	ASSERT_NE (nullptr, result2);
	ASSERT_EQ (*result2, *receive1);

	// Root-as-account lookup returns the open block (epoch_open)
	auto result3 = ledger.block_find (txn, nano::block_hash (1), nano::root (key1.pub));
	ASSERT_NE (nullptr, result3);
	ASSERT_EQ (*result3, *epoch_open);

	// Root as predecessor (epoch_open hash) returns successor (receive1)
	auto result4 = ledger.block_find (txn, nano::block_hash (1), nano::root (epoch_open->hash ()));
	ASSERT_NE (nullptr, result4);
	ASSERT_EQ (*result4, *receive1);
}

// A block hash can collide with an account public key.
// When root matches both a block hash (successor path) and an account (open block path), the successor lookup takes priority.
TEST (ledger, block_find_root_hash_account_collision)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	nano::block_builder builder;

	// Create send1 from genesis — its hash will also be used as an "account" public key
	auto send1 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 100)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();

	// send1->hash() is now a valid block hash in the ledger
	// Use it as an account public key: send funds to "account" send1->hash()
	auto send2 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 200)
				 .link (send1->hash ()) // send to "account" whose pub key == send1's hash
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();

	// Epoch open the account whose public key == send1->hash()
	// This doesn't require the private key
	nano::account colliding_account{ send1->hash () };
	auto epoch_open = builder.state ()
					  .account (colliding_account)
					  .previous (0)
					  .representative (0)
					  .balance (0)
					  .link (ledger.epoch_link (nano::epoch::epoch_1))
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (*pool.generate (send1->hash ()))
					  .build ();

	auto txn = ledger.tx_begin_write ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send2));
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, epoch_open));

	// Now send1->hash() is both:
	// - A block hash (send1) whose successor is send2
	// - An account public key whose open block is epoch_open

	// Root = send1->hash(), unknown hash:
	// Successor path finds send2 (successor of send1)
	auto result = ledger.block_find (txn, nano::block_hash (1), nano::root (send1->hash ()));
	ASSERT_NE (nullptr, result);
	ASSERT_EQ (*result, *send2); // successor wins over account lookup

	// But providing the correct hash for epoch_open finds it directly
	auto result2 = ledger.block_find (txn, epoch_open->hash (), nano::root (send1->hash ()));
	ASSERT_NE (nullptr, result2);
	ASSERT_EQ (*result2, *epoch_open);
}

/*
 * A freshly-initialized ledger must have `topo_index` enabled, and the flag
 * must survive closing and reopening the store
 */
TEST (ledger, topo_index_flag_persists)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto const path = nano::unique_path ();

	// Ledger initialization should create the store with topo_index enabled
	{
		auto store = nano::test::make_store (logger, stats, path);
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
		ASSERT_TRUE (ledger.flags.topo_index);
	}
	// Reopen store and ledger, confirm flag is still set
	{
		auto store = nano::test::make_store (logger, stats, path);
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
		ASSERT_TRUE (ledger.flags.topo_index);
	}
}

/*
 * Genesis block must carry topo_height = 1 in its sideband and have a topology entry.
 * Every subsequently-processed block must satisfy topo_height = 1 + max(deps' topo_height)
 * and have a matching entry in the topology table.
 */
TEST (ledger, topo_height_legacy_chain)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	ASSERT_TRUE (ledger.flags.topo_index);

	// Genesis, confirm both the sideband value and the matching topology row
	{
		auto txn = ledger.tx_begin_read ();
		auto genesis = ledger.any.block_get (txn, nano::dev::genesis->hash ());
		ASSERT_TRUE (genesis);
		ASSERT_EQ (1, genesis->sideband ().topo_height);
		ASSERT_TRUE (store.topology.exists (txn, { 1, nano::dev::genesis->hash () }));
	}

	auto txn = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	auto info1 = ledger.any.account_get (txn, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info1);
	nano::keypair key2;
	nano::block_builder builder;

	// Genesis → send. dep is genesis (topo=1) → send.topo = 2
	auto send = builder.send ()
				.previous (info1->head)
				.destination (key2.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (info1->head))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send));
	ASSERT_EQ (2, send->sideband ().topo_height);
	ASSERT_TRUE (store.topology.exists (txn, { 2, send->hash () }));

	// Open is a pure receive: dep is the send (topo=2) → open.topo = 3
	auto open = builder.open ()
				.source (send->hash ())
				.representative (key2.pub)
				.account (key2.pub)
				.sign (key2.prv, key2.pub)
				.work (*pool.generate (key2.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, open));
	ASSERT_EQ (3, open->sideband ().topo_height);
	ASSERT_TRUE (store.topology.exists (txn, { 3, open->hash () }));

	// A second genesis send → dep is the first send (topo=2) → send2.topo = 3
	auto send2 = builder.send ()
				 .previous (send->hash ())
				 .destination (key2.pub)
				 .balance (nano::dev::constants.genesis_amount - 2 * nano::Knano_ratio)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send2));
	ASSERT_EQ (3, send2->sideband ().topo_height);
	ASSERT_TRUE (store.topology.exists (txn, { 3, send2->hash () }));

	// Receive on key2 has two deps: previous = open (topo=3), source = send2 (topo=3) -> receive.topo = max(3, 3) + 1 = 4
	auto receive = builder.receive ()
				   .previous (open->hash ())
				   .source (send2->hash ())
				   .sign (key2.prv, key2.pub)
				   .work (*pool.generate (open->hash ()))
				   .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, receive));
	ASSERT_EQ (4, receive->sideband ().topo_height);
	ASSERT_TRUE (store.topology.exists (txn, { 4, receive->hash () }));

	// Change on key2's chain: only dep is previous = receive (topo=4) → topo = 5
	nano::keypair key3;
	auto change = builder.change ()
				  .previous (receive->hash ())
				  .representative (key3.pub)
				  .sign (key2.prv, key2.pub)
				  .work (*pool.generate (receive->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, change));
	ASSERT_EQ (5, change->sideband ().topo_height);
	ASSERT_TRUE (store.topology.exists (txn, { 5, change->hash () }));
}

/*
 * State blocks must carry topo_height computed over their dependencies.
 * For send/change subtypes only `previous` is a dep;
 * For receive subtypes (including state open) both `previous` and `link` are deps.
 */
TEST (ledger, topo_height_state_blocks)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	ASSERT_TRUE (ledger.flags.topo_index);

	auto txn = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key2;
	nano::block_builder builder;

	// State send from genesis. dep is genesis (topo=1) → topo = 2
	auto send = builder.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.link (key2.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send));
	ASSERT_EQ (2, send->sideband ().topo_height);
	ASSERT_TRUE (store.topology.exists (txn, { 2, send->hash () }));

	// State open (receive subtype, no previous). dep is the send (topo=2) → topo = 3
	auto open = builder.state ()
				.account (key2.pub)
				.previous (0)
				.representative (key2.pub)
				.balance (nano::Knano_ratio)
				.link (send->hash ())
				.sign (key2.prv, key2.pub)
				.work (*pool.generate (key2.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, open));
	ASSERT_EQ (3, open->sideband ().topo_height);
	ASSERT_TRUE (store.topology.exists (txn, { 3, open->hash () }));

	// Second state send from genesis. dep is the first send (topo=2) → topo = 3
	auto send2 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 2 * nano::Knano_ratio)
				 .link (key2.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send2));
	ASSERT_EQ (3, send2->sideband ().topo_height);
	ASSERT_TRUE (store.topology.exists (txn, { 3, send2->hash () }));

	// State receive on key2 (mid-chain)
	// two deps: previous = open (topo=3), link source = send2 (topo=3). Result is max(3, 3) + 1 = 4
	auto receive = builder.state ()
				   .account (key2.pub)
				   .previous (open->hash ())
				   .representative (key2.pub)
				   .balance (2 * nano::Knano_ratio)
				   .link (send2->hash ())
				   .sign (key2.prv, key2.pub)
				   .work (*pool.generate (open->hash ()))
				   .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, receive));
	ASSERT_EQ (4, receive->sideband ().topo_height);
	ASSERT_TRUE (store.topology.exists (txn, { 4, receive->hash () }));

	// State change on key2 (no balance change, link == 0)
	// Only dep is previous = receive (topo=4) → topo = 5
	nano::keypair key3;
	auto change = builder.state ()
				  .account (key2.pub)
				  .previous (receive->hash ())
				  .representative (key3.pub)
				  .balance (2 * nano::Knano_ratio)
				  .link (0)
				  .sign (key2.prv, key2.pub)
				  .work (*pool.generate (receive->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, change));
	ASSERT_EQ (5, change->sideband ().topo_height);
	ASSERT_TRUE (store.topology.exists (txn, { 5, change->hash () }));
}

/*
 * Rollback must remove the topology entry
 */
TEST (ledger, topo_height_rollback_removes_topology_entry)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	ASSERT_TRUE (ledger.flags.topo_index);

	auto txn = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	auto info1 = ledger.any.account_get (txn, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info1);
	nano::keypair key2;
	nano::block_builder builder;

	auto send = builder.send ()
				.previous (info1->head)
				.destination (key2.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (info1->head))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send));
	auto const send_topo = send->sideband ().topo_height;
	ASSERT_EQ (2, send_topo);
	ASSERT_TRUE (store.topology.exists (txn, { send_topo, send->hash () }));

	ASSERT_FALSE (ledger.rollback (txn, send->hash ()));
	ASSERT_FALSE (store.topology.exists (txn, { send_topo, send->hash () }));

	// Genesis's entry must remain untouched
	ASSERT_TRUE (store.topology.exists (txn, { 1, nano::dev::genesis->hash () }));
}

/*
 * Epoch upgrade on an existing account chain.
 * The block has `previous` pointer, so its topo_height must be `previous.topo_height + 1`
 */
TEST (ledger, topo_height_epoch_upgrade)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	ASSERT_TRUE (ledger.flags.topo_index);

	auto txn = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;

	// Genesis (topo=1) → state send to key1 (topo=2)
	auto send = builder.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.link (key1.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send));
	ASSERT_EQ (2, send->sideband ().topo_height);

	// State open for key1 (topo=3, source = send)
	auto open = builder.state ()
				.account (key1.pub)
				.previous (0)
				.representative (key1.pub)
				.balance (nano::Knano_ratio)
				.link (send->hash ())
				.sign (key1.prv, key1.pub)
				.work (*pool.generate (key1.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, open));
	ASSERT_EQ (3, open->sideband ().topo_height);

	// Epoch upgrade on key1: previous = open. topo must be open.topo + 1 = 4
	auto epoch1 = builder.state ()
				  .account (key1.pub)
				  .previous (open->hash ())
				  .representative (key1.pub)
				  .balance (nano::Knano_ratio)
				  .link (ledger.epoch_link (nano::epoch::epoch_1))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (open->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, epoch1));
	ASSERT_EQ (nano::epoch::epoch_1, epoch1->sideband ().details.epoch);
	ASSERT_EQ (4, epoch1->sideband ().topo_height);
	ASSERT_TRUE (store.topology.exists (txn, { 4, epoch1->hash () }));

	// Sequential epoch upgrade on the same chain: previous = epoch1. topo must be epoch1.topo + 1 = 5
	auto epoch2 = builder.state ()
				  .account (key1.pub)
				  .previous (epoch1->hash ())
				  .representative (key1.pub)
				  .balance (nano::Knano_ratio)
				  .link (ledger.epoch_link (nano::epoch::epoch_2))
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (epoch1->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, epoch2));
	ASSERT_EQ (nano::epoch::epoch_2, epoch2->sideband ().details.epoch);
	ASSERT_EQ (5, epoch2->sideband ().topo_height);
	ASSERT_TRUE (store.topology.exists (txn, { 5, epoch2->hash () }));
}

/*
 * Epoch open on an unopened account is the one block type with no usable
 * block-graph dependency: `previous == 0` and `link` carries the epoch payload
 * (not a block hash). The protocol still anchors it to the dependency graph
 * implicitly (it requires pending entries), so this case is treated as a known
 * rootless chain start and indexed at topo_height = 1.
 */
TEST (ledger, topo_height_epoch_open)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	ASSERT_TRUE (ledger.flags.topo_index);

	auto txn = ledger.tx_begin_write ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::block_builder builder;

	// Genesis → send to key1 (creates the pending entry)
	auto send = builder.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.link (key1.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send));
	ASSERT_EQ (2, send->sideband ().topo_height);

	// Epoch open on the still-unopened key1 account — rootless in the graph
	auto epoch_open = builder.state ()
					  .account (key1.pub)
					  .previous (0)
					  .representative (0)
					  .balance (0)
					  .link (ledger.epoch_link (nano::epoch::epoch_1))
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (*pool.generate (key1.pub))
					  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, epoch_open));

	// Anchored at 1 so the rest of the chain remains indexable
	ASSERT_EQ (1, epoch_open->sideband ().topo_height);
	ASSERT_TRUE (store.topology.exists (txn, { 1, epoch_open->hash () }));

	// With epoch_open=1 and send=2, the receive's max(prev=1, source=2) + 1 = 3
	auto receive = builder.state ()
				   .account (key1.pub)
				   .previous (epoch_open->hash ())
				   .representative (key1.pub)
				   .balance (nano::Knano_ratio)
				   .link (send->hash ())
				   .sign (key1.prv, key1.pub)
				   .work (*pool.generate (epoch_open->hash ()))
				   .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, receive));
	ASSERT_EQ (3, receive->sideband ().topo_height);
	ASSERT_TRUE (store.topology.exists (txn, { 3, receive->hash () }));
}

/*
 * When a dependency has topo_height = 0 (the "unindexed" sentinel — produced
 * e.g. by processing under a disabled flag, by partial migration, or by a
 * pruned dep), the new block must also be assigned topo_height = 0.
 *
 * Setup: process a block with the flag disabled (so it lands with topo=0),
 * then re-enable the flag and process a successor. The successor's `previous`
 * has topo=0 → poison must propagate
 */
TEST (ledger, topo_height_unindexed_dependency_propagates_zero)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto store = nano::test::make_store (logger, stats);
	nano::work_pool pool{ nano::dev::network_params.network, 1 };
	nano::block_builder builder;
	nano::keypair key2;

	// Initialize the ledger with topo index disabled
	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
	}
	{
		auto txn = store->tx_begin_write ();
		store->meta.put_flag (txn, nano::store::meta_key::topo_index_enabled, false);
	}

	std::shared_ptr<nano::block> send;
	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
		ASSERT_FALSE (ledger.flags.topo_index);
		auto txn = ledger.tx_begin_write ();
		auto info1 = ledger.any.account_get (txn, nano::dev::genesis_key.pub);
		ASSERT_TRUE (info1);
		send = builder.send ()
			   .previous (info1->head)
			   .destination (key2.pub)
			   .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
			   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
			   .work (*pool.generate (info1->head))
			   .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send));

		// Sanity: while disabled, the send lands with the unindexed sentinel
		ASSERT_EQ (0, send->sideband ().topo_height);
	}

	{
		auto txn = store->tx_begin_write ();
		store->meta.put_flag (txn, nano::store::meta_key::topo_index_enabled, true);
	}
	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
		ASSERT_TRUE (ledger.flags.topo_index);
		auto txn = ledger.tx_begin_write ();
		auto open = builder.open ()
					.source (send->hash ())
					.representative (key2.pub)
					.account (key2.pub)
					.sign (key2.prv, key2.pub)
					.work (*pool.generate (key2.pub))
					.build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, open));

		// Source has topo=0 → propagates regardless of flag state
		ASSERT_EQ (0, open->sideband ().topo_height);
		ASSERT_FALSE (store->topology.exists (txn, { 0, open->hash () }));
	}
}

/*
 * When the topology index is disabled (e.g. an older ledger that hasn't been migrated yet),
 * the processor must not compute topo_heights and must not write to the topology table
 */
TEST (ledger, topo_height_disabled_flag_skips_indexing)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto store = nano::test::make_store (logger, stats);

	// Initialize the ledger with topo index disabled
	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
	}
	{
		auto txn = store->tx_begin_write ();
		store->meta.put_flag (txn, nano::store::meta_key::topo_index_enabled, false);
	}

	nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
	ASSERT_FALSE (ledger.flags.topo_index);

	auto txn = ledger.tx_begin_write ();
	nano::work_pool pool{ nano::dev::network_params.network, 1 };
	auto info1 = ledger.any.account_get (txn, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info1);
	nano::keypair key2;
	nano::block_builder builder;

	auto send = builder.send ()
				.previous (info1->head)
				.destination (key2.pub)
				.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (info1->head))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send));

	// Zero topo_height; no topology row written
	ASSERT_EQ (0, send->sideband ().topo_height);
	ASSERT_FALSE (store->topology.exists (txn, { 0, send->hash () }));
}

/*
 * Migrating a legacy chain (send/open/send/receive/change) must produce the same topo_heights
 * a freshly-indexed ledger would have, and write matching topology entries
 * The flag and topology entries must also survive closing and reopening the store
 */
TEST (ledger, populate_topo_index_legacy_chain)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto const path = nano::unique_path ();
	nano::work_pool pool{ nano::dev::network_params.network, 1 };
	nano::block_builder builder;
	nano::keypair key2;
	nano::keypair key3;

	std::shared_ptr<nano::block> send;
	std::shared_ptr<nano::block> open;
	std::shared_ptr<nano::block> send2;
	std::shared_ptr<nano::block> receive;
	std::shared_ptr<nano::block> change;

	auto store = nano::test::make_store (logger, stats, path);
	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
	}
	{
		auto txn = store->tx_begin_write ();
		store->meta.put_flag (txn, nano::store::meta_key::topo_index_enabled, false);
	}

	// Build the chain with the flag disabled so every block lands with topo_height = 0
	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
		ASSERT_FALSE (ledger.flags.topo_index);

		auto txn = ledger.tx_begin_write ();
		auto info1 = ledger.any.account_get (txn, nano::dev::genesis_key.pub);
		ASSERT_TRUE (info1);

		send = builder.send ()
			   .previous (info1->head)
			   .destination (key2.pub)
			   .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
			   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
			   .work (*pool.generate (info1->head))
			   .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send));

		open = builder.open ()
			   .source (send->hash ())
			   .representative (key2.pub)
			   .account (key2.pub)
			   .sign (key2.prv, key2.pub)
			   .work (*pool.generate (key2.pub))
			   .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, open));

		send2 = builder.send ()
				.previous (send->hash ())
				.destination (key2.pub)
				.balance (nano::dev::constants.genesis_amount - 2 * nano::Knano_ratio)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (send->hash ()))
				.build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send2));

		receive = builder.receive ()
				  .previous (open->hash ())
				  .source (send2->hash ())
				  .sign (key2.prv, key2.pub)
				  .work (*pool.generate (open->hash ()))
				  .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, receive));

		change = builder.change ()
				 .previous (receive->hash ())
				 .representative (key3.pub)
				 .sign (key2.prv, key2.pub)
				 .work (*pool.generate (receive->hash ()))
				 .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, change));
	}

	// Sanity: every non-genesis block landed unindexed
	{
		auto txn = store->tx_begin_read ();
		ASSERT_EQ (0, store->block.get (txn, send->hash ())->sideband ().topo_height);
		ASSERT_EQ (0, store->block.get (txn, open->hash ())->sideband ().topo_height);
		ASSERT_EQ (0, store->block.get (txn, send2->hash ())->sideband ().topo_height);
		ASSERT_EQ (0, store->block.get (txn, receive->hash ())->sideband ().topo_height);
		ASSERT_EQ (0, store->block.get (txn, change->hash ())->sideband ().topo_height);
	}

	// Run migration
	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
		ASSERT_FALSE (ledger.flags.topo_index);
		ledger.populate_topo_index ();
		ASSERT_TRUE (ledger.flags.topo_index);
	}

	auto txn = store->tx_begin_read ();

	// Genesis: kept at 1 (set during initialize, not touched)
	auto genesis = store->block.get (txn, nano::dev::genesis->hash ());
	ASSERT_EQ (1, genesis->sideband ().topo_height);
	ASSERT_TRUE (store->topology.exists (txn, { 1, nano::dev::genesis->hash () }));

	// genesis(1) → send(2) → open(3) → send2(3) → receive(4) → change(5)
	ASSERT_EQ (2, store->block.get (txn, send->hash ())->sideband ().topo_height);
	ASSERT_TRUE (store->topology.exists (txn, { 2, send->hash () }));
	ASSERT_EQ (3, store->block.get (txn, open->hash ())->sideband ().topo_height);
	ASSERT_TRUE (store->topology.exists (txn, { 3, open->hash () }));
	ASSERT_EQ (3, store->block.get (txn, send2->hash ())->sideband ().topo_height);
	ASSERT_TRUE (store->topology.exists (txn, { 3, send2->hash () }));
	ASSERT_EQ (4, store->block.get (txn, receive->hash ())->sideband ().topo_height);
	ASSERT_TRUE (store->topology.exists (txn, { 4, receive->hash () }));
	ASSERT_EQ (5, store->block.get (txn, change->hash ())->sideband ().topo_height);
	ASSERT_TRUE (store->topology.exists (txn, { 5, change->hash () }));
}

/*
 * State-block ledger built before migration is correctly indexed
 * Covers state send / state open (receive) / state send / state receive / state change
 */
TEST (ledger, populate_topo_index_state_blocks)
{
	nano::logger logger;
	nano::stats stats{ logger };
	nano::work_pool pool{ nano::dev::network_params.network, 1 };
	nano::block_builder builder;
	nano::keypair key2;

	auto store = nano::test::make_store (logger, stats);
	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
	}
	{
		auto txn = store->tx_begin_write ();
		store->meta.put_flag (txn, nano::store::meta_key::topo_index_enabled, false);
	}

	std::shared_ptr<nano::block> send;
	std::shared_ptr<nano::block> open;
	std::shared_ptr<nano::block> send2;
	std::shared_ptr<nano::block> receive;
	std::shared_ptr<nano::block> change;
	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
		ASSERT_FALSE (ledger.flags.topo_index);
		auto txn = ledger.tx_begin_write ();

		send = builder.state ()
			   .account (nano::dev::genesis_key.pub)
			   .previous (nano::dev::genesis->hash ())
			   .representative (nano::dev::genesis_key.pub)
			   .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
			   .link (key2.pub)
			   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
			   .work (*pool.generate (nano::dev::genesis->hash ()))
			   .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send));

		open = builder.state ()
			   .account (key2.pub)
			   .previous (0)
			   .representative (key2.pub)
			   .balance (nano::Knano_ratio)
			   .link (send->hash ())
			   .sign (key2.prv, key2.pub)
			   .work (*pool.generate (key2.pub))
			   .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, open));

		send2 = builder.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (send->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 2 * nano::Knano_ratio)
				.link (key2.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (send->hash ()))
				.build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send2));

		receive = builder.state ()
				  .account (key2.pub)
				  .previous (open->hash ())
				  .representative (key2.pub)
				  .balance (2 * nano::Knano_ratio)
				  .link (send2->hash ())
				  .sign (key2.prv, key2.pub)
				  .work (*pool.generate (open->hash ()))
				  .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, receive));

		nano::keypair key3;
		change = builder.state ()
				 .account (key2.pub)
				 .previous (receive->hash ())
				 .representative (key3.pub)
				 .balance (2 * nano::Knano_ratio)
				 .link (0)
				 .sign (key2.prv, key2.pub)
				 .work (*pool.generate (receive->hash ()))
				 .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, change));
	}

	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
		ledger.populate_topo_index ();
		ASSERT_TRUE (ledger.flags.topo_index);
	}

	auto txn = store->tx_begin_read ();

	// genesis(1) → send(2) → open(3) [open's prev=0, link=send(2) → max(0,2)+1 = 3]
	// send2(3) [prev=send(2)] → receive(4) [prev=open(3), link=send2(3)] → change(5) [prev=receive(4)]
	ASSERT_EQ (2, store->block.get (txn, send->hash ())->sideband ().topo_height);
	ASSERT_EQ (3, store->block.get (txn, open->hash ())->sideband ().topo_height);
	ASSERT_EQ (3, store->block.get (txn, send2->hash ())->sideband ().topo_height);
	ASSERT_EQ (4, store->block.get (txn, receive->hash ())->sideband ().topo_height);
	ASSERT_EQ (5, store->block.get (txn, change->hash ())->sideband ().topo_height);
	ASSERT_TRUE (store->topology.exists (txn, { 2, send->hash () }));
	ASSERT_TRUE (store->topology.exists (txn, { 3, open->hash () }));
	ASSERT_TRUE (store->topology.exists (txn, { 3, send2->hash () }));
	ASSERT_TRUE (store->topology.exists (txn, { 4, receive->hash () }));
	ASSERT_TRUE (store->topology.exists (txn, { 5, change->hash () }));
}

/*
 * Migration must handle epoch upgrades on existing chains and rootless epoch open on unopened accounts
 * Rootless epoch open must be anchored at topo=1, mirroring the live processor behavior
 */
TEST (ledger, populate_topo_index_with_epoch_blocks)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto store = nano::test::make_store (logger, stats);
	nano::work_pool pool{ nano::dev::network_params.network, 1 };
	nano::block_builder builder;
	nano::keypair key1;

	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
	}
	{
		auto txn = store->tx_begin_write ();
		store->meta.put_flag (txn, nano::store::meta_key::topo_index_enabled, false);
	}

	std::shared_ptr<nano::block> send;
	std::shared_ptr<nano::block> epoch_upgrade;
	std::shared_ptr<nano::block> epoch_open;
	std::shared_ptr<nano::block> receive;
	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
		ASSERT_FALSE (ledger.flags.topo_index);
		auto txn = ledger.tx_begin_write ();

		// Genesis send to key1
		send = builder.state ()
			   .account (nano::dev::genesis_key.pub)
			   .previous (nano::dev::genesis->hash ())
			   .representative (nano::dev::genesis_key.pub)
			   .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
			   .link (key1.pub)
			   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
			   .work (*pool.generate (nano::dev::genesis->hash ()))
			   .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send));

		// Epoch upgrade on the genesis chain (still has prev = send)
		epoch_upgrade = builder.state ()
						.account (nano::dev::genesis_key.pub)
						.previous (send->hash ())
						.representative (nano::dev::genesis_key.pub)
						.balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
						.link (ledger.epoch_link (nano::epoch::epoch_1))
						.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
						.work (*pool.generate (send->hash ()))
						.build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, epoch_upgrade));

		// Rootless epoch open on key1 (still unopened)
		epoch_open = builder.state ()
					 .account (key1.pub)
					 .previous (0)
					 .representative (0)
					 .balance (0)
					 .link (ledger.epoch_link (nano::epoch::epoch_1))
					 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					 .work (*pool.generate (key1.pub))
					 .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, epoch_open));

		// Receive on key1 chain after the epoch open
		receive = builder.state ()
				  .account (key1.pub)
				  .previous (epoch_open->hash ())
				  .representative (key1.pub)
				  .balance (nano::Knano_ratio)
				  .link (send->hash ())
				  .sign (key1.prv, key1.pub)
				  .work (*pool.generate (epoch_open->hash ()))
				  .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, receive));
	}

	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
		ledger.populate_topo_index ();
		ASSERT_TRUE (ledger.flags.topo_index);
	}

	auto txn = store->tx_begin_read ();
	// genesis(1) → send(2) → epoch_upgrade(3) [prev=send(2)]
	// epoch_open(1) [rootless: prev=0, link=epoch] → receive(3) [prev=epoch_open(1), link=send(2) → max(1,2)+1=3]
	ASSERT_EQ (2, store->block.get (txn, send->hash ())->sideband ().topo_height);
	ASSERT_EQ (3, store->block.get (txn, epoch_upgrade->hash ())->sideband ().topo_height);
	ASSERT_EQ (1, store->block.get (txn, epoch_open->hash ())->sideband ().topo_height);
	ASSERT_EQ (3, store->block.get (txn, receive->hash ())->sideband ().topo_height);
	ASSERT_TRUE (store->topology.exists (txn, { 2, send->hash () }));
	ASSERT_TRUE (store->topology.exists (txn, { 3, epoch_upgrade->hash () }));
	ASSERT_TRUE (store->topology.exists (txn, { 1, epoch_open->hash () }));
	ASSERT_TRUE (store->topology.exists (txn, { 3, receive->hash () }));
}

/*
 * Migration over a ledger where some blocks are pre-indexed (topo_height != 0) and others are not
 * The DFS must skip already-indexed blocks via the outer-loop fast path, and must use
 * pre-indexed blocks' topo_height as deps when resolving their unindexed descendants
 *
 * Setup:
 *   Phase A (flag ON):  genesis(1) → send(2) → open(3)
 *   Phase B (flag OFF): send2(0) → receive(0) → change(0)
 *
 * After migration:
 *   genesis(1), send(2), open(3) unchanged; send2(3), receive(4), change(5) freshly computed
 */
TEST (ledger, populate_topo_index_mixed_indexed_and_unindexed)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto store = nano::test::make_store (logger, stats);
	nano::work_pool pool{ nano::dev::network_params.network, 1 };
	nano::block_builder builder;
	nano::keypair key2;
	nano::keypair key3;

	std::shared_ptr<nano::block> send;
	std::shared_ptr<nano::block> open;
	std::shared_ptr<nano::block> send2;
	std::shared_ptr<nano::block> receive;
	std::shared_ptr<nano::block> change;

	// Phase A: process the head of each chain with the flag ON so they pick up real topo_heights
	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
		ASSERT_TRUE (ledger.flags.topo_index);
		auto txn = ledger.tx_begin_write ();
		auto info1 = ledger.any.account_get (txn, nano::dev::genesis_key.pub);
		ASSERT_TRUE (info1);

		send = builder.send ()
			   .previous (info1->head)
			   .destination (key2.pub)
			   .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
			   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
			   .work (*pool.generate (info1->head))
			   .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send));
		ASSERT_EQ (2, send->sideband ().topo_height);

		open = builder.open ()
			   .source (send->hash ())
			   .representative (key2.pub)
			   .account (key2.pub)
			   .sign (key2.prv, key2.pub)
			   .work (*pool.generate (key2.pub))
			   .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, open));
		ASSERT_EQ (3, open->sideband ().topo_height);
	}

	// Flip the flag off so the next batch lands unindexed
	{
		auto txn = store->tx_begin_write ();
		store->meta.put_flag (txn, nano::store::meta_key::topo_index_enabled, false);
	}

	// Phase B: process more blocks with the flag off -- topo_height must stay 0
	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
		ASSERT_FALSE (ledger.flags.topo_index);
		auto txn = ledger.tx_begin_write ();

		send2 = builder.send ()
				.previous (send->hash ())
				.destination (key2.pub)
				.balance (nano::dev::constants.genesis_amount - 2 * nano::Knano_ratio)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (send->hash ()))
				.build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send2));
		ASSERT_EQ (0, send2->sideband ().topo_height);

		receive = builder.receive ()
				  .previous (open->hash ())
				  .source (send2->hash ())
				  .sign (key2.prv, key2.pub)
				  .work (*pool.generate (open->hash ()))
				  .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, receive));
		ASSERT_EQ (0, receive->sideband ().topo_height);

		change = builder.change ()
				 .previous (receive->hash ())
				 .representative (key3.pub)
				 .sign (key2.prv, key2.pub)
				 .work (*pool.generate (receive->hash ()))
				 .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, change));
		ASSERT_EQ (0, change->sideband ().topo_height);
	}

	// Run migration
	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
		ASSERT_FALSE (ledger.flags.topo_index);
		ledger.populate_topo_index ();
		ASSERT_TRUE (ledger.flags.topo_index);
	}

	auto txn = store->tx_begin_read ();

	// Pre-indexed blocks: untouched
	ASSERT_EQ (1, store->block.get (txn, nano::dev::genesis->hash ())->sideband ().topo_height);
	ASSERT_EQ (2, store->block.get (txn, send->hash ())->sideband ().topo_height);
	ASSERT_EQ (3, store->block.get (txn, open->hash ())->sideband ().topo_height);

	// Unindexed blocks: freshly computed against the pre-indexed deps
	// send2: prev = send(2) → 3
	// receive: max(prev = open(3), src = send2(3)) → 4
	// change: prev = receive(4) → 5
	ASSERT_EQ (3, store->block.get (txn, send2->hash ())->sideband ().topo_height);
	ASSERT_EQ (4, store->block.get (txn, receive->hash ())->sideband ().topo_height);
	ASSERT_EQ (5, store->block.get (txn, change->hash ())->sideband ().topo_height);

	// Topology table populated for every block
	ASSERT_TRUE (store->topology.exists (txn, { 1, nano::dev::genesis->hash () }));
	ASSERT_TRUE (store->topology.exists (txn, { 2, send->hash () }));
	ASSERT_TRUE (store->topology.exists (txn, { 3, open->hash () }));
	ASSERT_TRUE (store->topology.exists (txn, { 3, send2->hash () }));
	ASSERT_TRUE (store->topology.exists (txn, { 4, receive->hash () }));
	ASSERT_TRUE (store->topology.exists (txn, { 5, change->hash () }));
}

/*
 * After dropping, blocks remain in the ledger and `populate_topo_index` can re-build the index
 */
TEST (ledger, drop_topo_index)
{
	nano::logger logger;
	nano::stats stats{ logger };
	auto const path = nano::unique_path ();
	nano::work_pool pool{ nano::dev::network_params.network, 1 };
	nano::block_builder builder;
	nano::keypair key2;

	std::shared_ptr<nano::block> send;
	std::shared_ptr<nano::block> open;

	auto store = nano::test::make_store (logger, stats, path);

	// Build a small chain on a fresh ledger (topo_index enabled by default)
	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
		ASSERT_TRUE (ledger.flags.topo_index);

		auto txn = ledger.tx_begin_write ();
		auto info1 = ledger.any.account_get (txn, nano::dev::genesis_key.pub);
		ASSERT_TRUE (info1);

		send = builder.send ()
			   .previous (info1->head)
			   .destination (key2.pub)
			   .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
			   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
			   .work (*pool.generate (info1->head))
			   .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, send));

		open = builder.open ()
			   .source (send->hash ())
			   .representative (key2.pub)
			   .account (key2.pub)
			   .sign (key2.prv, key2.pub)
			   .work (*pool.generate (key2.pub))
			   .build ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (txn, open));
	}

	// Sanity: topology table populated, flag set
	{
		auto txn = store->tx_begin_read ();
		ASSERT_LT (0, store->topology.count (txn));
		ASSERT_TRUE (store->topology.exists (txn, { 1, nano::dev::genesis->hash () }));
		ASSERT_TRUE (store->topology.exists (txn, { 2, send->hash () }));
		ASSERT_TRUE (store->topology.exists (txn, { 3, open->hash () }));
	}

	// Drop the index
	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
		ASSERT_TRUE (ledger.flags.topo_index);
		ledger.drop_topo_index ();
		ASSERT_FALSE (ledger.flags.topo_index);
	}

	// Topology table empty, meta flag false, blocks still present
	{
		auto txn = store->tx_begin_read ();
		ASSERT_EQ (0, store->topology.count (txn));
		ASSERT_FALSE (store->topology.exists (txn, { 1, nano::dev::genesis->hash () }));
		ASSERT_FALSE (store->topology.exists (txn, { 2, send->hash () }));
		ASSERT_FALSE (store->topology.exists (txn, { 3, open->hash () }));
		ASSERT_FALSE (store->meta.get_flag (txn, nano::store::meta_key::topo_index_enabled));
		ASSERT_TRUE (store->block.exists (txn, send->hash ()));
		ASSERT_TRUE (store->block.exists (txn, open->hash ()));
	}

	// Re-populate after drop: round-trip restores the index
	{
		nano::ledger ledger{ *store, nano::dev::network_params, stats, logger };
		ASSERT_FALSE (ledger.flags.topo_index);
		ledger.populate_topo_index ();
		ASSERT_TRUE (ledger.flags.topo_index);
	}
	{
		auto txn = store->tx_begin_read ();
		ASSERT_TRUE (store->topology.exists (txn, { 1, nano::dev::genesis->hash () }));
		ASSERT_TRUE (store->topology.exists (txn, { 2, send->hash () }));
		ASSERT_TRUE (store->topology.exists (txn, { 3, open->hash () }));
	}
}
namespace
{
// A fresh account funded with 1 raw from the genesis head, the send and open still need processing
struct fresh_account
{
	nano::keypair key;
	std::shared_ptr<nano::block> send;
	std::shared_ptr<nano::block> open;
};

fresh_account build_fresh_account (nano::work_pool & pool, nano::block_hash const & genesis_head, nano::uint128_t const & genesis_balance)
{
	fresh_account account;
	nano::block_builder builder;
	account.send = builder
				   .state ()
				   .account (nano::dev::genesis_key.pub)
				   .previous (genesis_head)
				   .representative (nano::dev::genesis_key.pub)
				   .balance (genesis_balance - 1)
				   .link (account.key.pub)
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*pool.generate (genesis_head))
				   .build ();
	account.open = builder
				   .state ()
				   .account (account.key.pub)
				   .previous (0)
				   .representative (account.key.pub)
				   .balance (1)
				   .link (account.send->hash ())
				   .sign (account.key.prv, account.key.pub)
				   .work (*pool.generate (account.key.pub))
				   .build ();
	return account;
}
}

/*
 * ledger::block_signer must name the account the ledger checks each block type against: the predecessor's owner for legacy blocks,
 * the account for open and state blocks, the epoch signer for epoch blocks, and nothing when the predecessor is unknown
 * A second account is opened so that account and epoch signer differ, which they do not on the dev genesis account
 */
TEST (ledger, block_signer)
{
	auto ctx = nano::test::ledger_send_receive_legacy ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const & receive = ctx.blocks ().back ();
	auto const epoch_link = ledger.epoch_link (nano::epoch::epoch_1);
	nano::keypair key;
	nano::block_builder builder;

	// Open a second account, on the dev network the epoch signer is the genesis key, so only a non-genesis account tells the two apart
	auto const account = build_fresh_account (pool, receive->hash (), nano::dev::constants.genesis_amount);
	{
		auto transaction = ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, account.send));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, account.open));
	}
	ASSERT_NE (account.key.pub, ledger.epoch_signer (epoch_link));

	auto transaction = ledger.tx_begin_read ();

	// Legacy blocks are signed by the owner of their predecessor
	auto change = builder
				  .change ()
				  .previous (receive->hash ())
				  .representative (key.pub)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (0)
				  .build ();
	ASSERT_EQ (nano::dev::genesis_key.pub, ledger.block_signer (transaction, *change).value ());

	// A legacy block on an unknown predecessor cannot be resolved
	auto orphan = builder
				  .change ()
				  .previous (1)
				  .representative (key.pub)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (0)
				  .build ();
	ASSERT_FALSE (ledger.block_signer (transaction, *orphan));

	// Open and state blocks name their account
	auto open = builder
				.open ()
				.source (receive->hash ())
				.representative (key.pub)
				.account (key.pub)
				.sign (key.prv, key.pub)
				.work (0)
				.build ();
	ASSERT_EQ (key.pub, ledger.block_signer (transaction, *open).value ());
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (account.send->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 2)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (0)
				.build ();
	ASSERT_EQ (nano::dev::genesis_key.pub, ledger.block_signer (transaction, *send).value ());

	// An epoch block keeps the balance of its predecessor and is signed by the epoch signer
	auto epoch = builder
				 .state ()
				 .account (account.key.pub)
				 .previous (account.open->hash ())
				 .representative (account.key.pub)
				 .balance (1)
				 .link (epoch_link)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();
	ASSERT_EQ (ledger.epoch_signer (epoch_link), ledger.block_signer (transaction, *epoch).value ());

	// A send to the epoch link address changes the balance and is signed by the account
	auto send_to_epoch = builder
						 .state ()
						 .account (account.key.pub)
						 .previous (account.open->hash ())
						 .representative (account.key.pub)
						 .balance (0)
						 .link (epoch_link)
						 .sign (account.key.prv, account.key.pub)
						 .work (0)
						 .build ();
	ASSERT_EQ (account.key.pub, ledger.block_signer (transaction, *send_to_epoch).value ());

	// An epoch open block has no predecessor and a zero balance
	auto epoch_open = builder
					  .state ()
					  .account (key.pub)
					  .previous (0)
					  .representative (0)
					  .balance (0)
					  .link (epoch_link)
					  .sign (key.prv, key.pub)
					  .work (0)
					  .build ();
	ASSERT_EQ (ledger.epoch_signer (epoch_link), ledger.block_signer (transaction, *epoch_open).value ());

	// An epoch block on an unknown predecessor cannot be resolved
	auto epoch_orphan = builder
						.state ()
						.account (key.pub)
						.previous (1)
						.representative (0)
						.balance (0)
						.link (epoch_link)
						.sign (key.prv, key.pub)
						.work (0)
						.build ();
	ASSERT_FALSE (ledger.block_signer (transaction, *epoch_orphan));

	// The burn account names itself like any other account, an epoch block opening it still names the epoch signer
	auto burn = builder
				.state ()
				.account (0)
				.previous (0)
				.representative (0)
				.balance (0)
				.link (key.pub)
				.sign (key.prv, key.pub)
				.work (0)
				.build ();
	ASSERT_TRUE (ledger.block_signer (transaction, *burn).value ().is_zero ());
	auto burn_epoch = builder
					  .state ()
					  .account (0)
					  .previous (0)
					  .representative (0)
					  .balance (0)
					  .link (epoch_link)
					  .sign (key.prv, key.pub)
					  .work (0)
					  .build ();
	ASSERT_EQ (ledger.epoch_signer (epoch_link), ledger.block_signer (transaction, *burn_epoch).value ());
}

/*
 * A pruned predecessor must leave the signer unresolved, so the ledger verifies such blocks itself and they gap as before
 */
TEST (ledger, block_signer_pruned_predecessor)
{
	auto ctx = nano::test::ledger_empty (nano::ledger_options{ .enable_pruning = true, .enable_topo_index = false });
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const epoch_link = ledger.epoch_link (nano::epoch::epoch_1);
	nano::keypair key;
	nano::block_builder builder;
	auto const account = build_fresh_account (pool, nano::dev::genesis->hash (), nano::dev::constants.genesis_amount);
	auto transaction = ledger.tx_begin_write ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, account.send));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, account.open));

	// Cement both and prune the send, the genesis head now points at a block the ledger no longer holds
	ledger.cement (transaction, account.open->hash ());
	ASSERT_EQ (1, ledger.pruning_action (transaction, account.send->hash (), 1));

	// A legacy block on the pruned send cannot be resolved and gaps on its predecessor
	auto change = builder
				  .change ()
				  .previous (account.send->hash ())
				  .representative (key.pub)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (account.send->hash ()))
				  .build ();
	ASSERT_FALSE (ledger.block_signer (transaction, *change));
	ASSERT_EQ (nano::block_status::gap_previous, ledger.process (transaction, change));

	// An epoch block on the pruned send cannot be resolved either
	auto epoch = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (account.send->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (epoch_link)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();
	ASSERT_FALSE (ledger.block_signer (transaction, *epoch));
}

/*
 * The ledger must trust a verdict only when it covers the exact signer, hash and signature it would check
 * A covering failed verdict rejects a good block, a verdict about another signer is set aside, a covering passed verdict lets the block through
 */
TEST (ledger, process_with_verification)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto transaction = ledger.tx_begin_write ();
	nano::keypair key;
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();

	// A verdict covering the expected signature is trusted, so a correctly signed block is rejected when the verdict says it failed
	auto const failed = nano::signature_verification::dummy ({ .signer = nano::dev::genesis_key.pub, .message = send->hash (), .signature = send->block_signature () }, false);
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, send, failed));

	// A verdict about this block but another signer is not reused, the ledger checks the signature itself
	auto forged = builder
				  .state ()
				  .account (nano::dev::genesis_key.pub)
				  .previous (nano::dev::genesis->hash ())
				  .representative (nano::dev::genesis_key.pub)
				  .balance (nano::dev::constants.genesis_amount - 1)
				  .link (key.pub)
				  .sign (key.prv, key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	auto const passed_for_other = nano::signature_verification::dummy ({ .signer = key.pub, .message = forged->hash (), .signature = forged->block_signature () }, true);
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, forged, passed_for_other));

	// A passed verdict covering the expected signature lets the block through
	auto const passed = nano::signature_verification::dummy ({ .signer = nano::dev::genesis_key.pub, .message = send->hash (), .signature = send->block_signature () }, true);
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send, passed));
}

/*
 * A verdict about another block's hash is a caller bug and must abort processing
 */
TEST (ledger_DeathTest, process_with_verification_for_another_block)
{
	testing::FLAGS_gtest_death_test_style = "threadsafe";

	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	nano::keypair key;
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();
	auto other = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 2)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();

	// A genuine verdict, but about the other block, must not be accepted for this one
	auto const verdict = nano::signature_verification::verify ({ .signer = nano::dev::genesis_key.pub, .message = other->hash (), .signature = other->block_signature () });
	ASSERT_DEATH ({
		auto transaction = ledger.tx_begin_write ();
		ledger.process (transaction, send, verdict);
	},
	".*Assertion.*failed.*");
}

/*
 * A verdict about a different signature of the same hash is a caller bug too and must abort processing
 */
TEST (ledger_DeathTest, process_with_verification_for_another_signature)
{
	testing::FLAGS_gtest_death_test_style = "threadsafe";

	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	nano::keypair key;
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();

	// A verdict about a tampered copy of the signature is about another signature, even with the same hash and signer
	auto tampered = send->block_signature ();
	tampered.bytes[0] ^= 1;
	auto const verdict = nano::signature_verification::verify ({ .signer = nano::dev::genesis_key.pub, .message = send->hash (), .signature = tampered });
	ASSERT_DEATH ({
		auto transaction = ledger.tx_begin_write ();
		ledger.process (transaction, send, verdict);
	},
	".*Assertion.*failed.*");
}

/*
 * A verdict made before the ledger writer is taken can name the epoch signer while the write finds the predecessor gone and asks about the account first
 * The block must gap rather than abort, the epoch signer leg must still reuse the verdict, and the verdict must be reused once the predecessor is back
 */
TEST (ledger, process_with_verification_epoch_gap)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const epoch_link = ledger.epoch_link (nano::epoch::epoch_1);
	nano::block_builder builder;
	auto const account = build_fresh_account (pool, nano::dev::genesis->hash (), nano::dev::constants.genesis_amount);
	{
		auto transaction = ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, account.send));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, account.open));
	}

	// An epoch block keeps the open block's balance and representative and is signed by the epoch signer, which is not the account
	ASSERT_NE (account.key.pub, ledger.epoch_signer (epoch_link));
	auto epoch = builder
				 .state ()
				 .account (account.key.pub)
				 .previous (account.open->hash ())
				 .representative (account.key.pub)
				 .balance (1)
				 .link (epoch_link)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (account.open->hash ()))
				 .build ();

	// Resolve the signer under a read snapshot, as the block processor does, and verify against it
	std::optional<nano::signature_verification> genuine;
	{
		auto transaction = ledger.tx_begin_read ();
		auto const signer = ledger.block_signer (transaction, *epoch);
		ASSERT_EQ (ledger.epoch_signer (epoch_link), signer.value ());
		genuine = nano::signature_verification::verify ({ .signer = signer.value (), .message = epoch->hash (), .signature = epoch->block_signature () });
	}
	ASSERT_TRUE (genuine->valid ());

	auto transaction = ledger.tx_begin_write ();

	// The predecessor disappears before the write, so the ledger can no longer tell which signer it expects
	ASSERT_FALSE (ledger.rollback (transaction, account.open->hash ()));
	ASSERT_FALSE (ledger.block_signer (transaction, *epoch));

	// The stale verdict names the epoch signer while the gap path asks about the account first, the block gaps instead of aborting
	ASSERT_EQ (nano::block_status::gap_previous, ledger.process (transaction, epoch, genuine));

	// A forged failed verdict for the epoch signer turns the same block into a bad signature, so the second leg of the gap path reused it
	auto const stale_failed = nano::signature_verification::dummy ({ .signer = ledger.epoch_signer (epoch_link), .message = epoch->hash (), .signature = epoch->block_signature () }, false);
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, epoch, stale_failed));

	// With the predecessor back the verdict is reused on the epoch block path
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, account.open));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch, genuine));
}

/*
 * The mirror of the epoch gap case: a send to the epoch link address carries a verdict for the account, which the gap path asks about first
 * That leg must reuse the verdict and the epoch signer leg must verify on its own
 */
TEST (ledger, process_with_verification_epoch_link_send_gap)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const epoch_link = ledger.epoch_link (nano::epoch::epoch_1);
	nano::block_builder builder;
	auto const account = build_fresh_account (pool, nano::dev::genesis->hash (), nano::dev::constants.genesis_amount);
	{
		auto transaction = ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, account.send));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, account.open));
	}

	// A send to the epoch link address changes the balance and is signed by the account
	auto send_to_epoch = builder
						 .state ()
						 .account (account.key.pub)
						 .previous (account.open->hash ())
						 .representative (account.key.pub)
						 .balance (0)
						 .link (epoch_link)
						 .sign (account.key.prv, account.key.pub)
						 .work (*pool.generate (account.open->hash ()))
						 .build ();

	// Resolve the signer under a read snapshot and verify against it
	std::optional<nano::signature_verification> genuine;
	{
		auto transaction = ledger.tx_begin_read ();
		auto const signer = ledger.block_signer (transaction, *send_to_epoch);
		ASSERT_EQ (account.key.pub, signer.value ());
		genuine = nano::signature_verification::verify ({ .signer = signer.value (), .message = send_to_epoch->hash (), .signature = send_to_epoch->block_signature () });
	}
	ASSERT_TRUE (genuine->valid ());

	auto transaction = ledger.tx_begin_write ();

	// The predecessor disappears before the write
	ASSERT_FALSE (ledger.rollback (transaction, account.open->hash ()));
	ASSERT_FALSE (ledger.block_signer (transaction, *send_to_epoch));

	// The verdict names the account, which the gap path asks about first, the block gaps
	ASSERT_EQ (nano::block_status::gap_previous, ledger.process (transaction, send_to_epoch, genuine));

	// A forged failed verdict for the account is reused on the first leg, the second leg then fails against the epoch signer
	auto const stale_failed = nano::signature_verification::dummy ({ .signer = account.key.pub, .message = send_to_epoch->hash (), .signature = send_to_epoch->block_signature () }, false);
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, send_to_epoch, stale_failed));

	// With the predecessor back the verdict is reused on the state block path
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, account.open));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send_to_epoch, genuine));
}

/*
 * Legacy blocks name their signer through the predecessor, so a block whose predecessor vanished must gap without consulting the verdict,
 * and once the predecessor is back the legacy handler must trust a covering verdict and set aside one for another signer
 */
TEST (ledger, process_with_verification_legacy)
{
	auto ctx = nano::test::ledger_send_receive_legacy ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const & receive = ctx.blocks ().back ();
	nano::keypair key;
	nano::keypair other;
	nano::block_builder builder;
	auto change = builder
				  .change ()
				  .previous (receive->hash ())
				  .representative (key.pub)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (receive->hash ()))
				  .build ();

	// A legacy block names its signer only through the predecessor
	std::optional<nano::signature_verification> genuine;
	{
		auto transaction = ledger.tx_begin_read ();
		auto const signer = ledger.block_signer (transaction, *change);
		ASSERT_EQ (nano::dev::genesis_key.pub, signer.value ());
		genuine = nano::signature_verification::verify ({ .signer = signer.value (), .message = change->hash (), .signature = change->block_signature () });
	}
	ASSERT_TRUE (genuine->valid ());

	auto transaction = ledger.tx_begin_write ();

	// Without the predecessor the block gaps before any signature is looked at
	ASSERT_FALSE (ledger.rollback (transaction, receive->hash ()));
	ASSERT_FALSE (ledger.block_signer (transaction, *change));
	ASSERT_EQ (nano::block_status::gap_previous, ledger.process (transaction, change, genuine));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive));

	// A failed verdict for the right signer is trusted by the legacy handler
	auto const failed = nano::signature_verification::dummy ({ .signer = nano::dev::genesis_key.pub, .message = change->hash (), .signature = change->block_signature () }, false);
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, change, failed));

	// A verdict for another signer is set aside and the genuine signature lets the block through
	auto const other_signer = nano::signature_verification::verify ({ .signer = other.pub, .message = change->hash (), .signature = change->block_signature () });
	ASSERT_FALSE (other_signer.valid ());
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, change, other_signer));
}

/*
 * An epoch open block needs no ledger lookup to name the epoch signer
 * A verdict naming the account instead must be set aside and a covering failed verdict must be trusted on the epoch block path
 */
TEST (ledger, process_with_verification_epoch_open)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const epoch_link = ledger.epoch_link (nano::epoch::epoch_1);
	nano::keypair key1;
	nano::keypair key2;
	nano::block_builder builder;
	auto build_epoch_open = [&] (nano::keypair const & key) {
		return builder
		.state ()
		.account (key.pub)
		.previous (0)
		.representative (0)
		.balance (0)
		.link (epoch_link)
		.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
		.work (*pool.generate (key.pub))
		.build ();
	};
	auto epoch_open1 = build_epoch_open (key1);
	auto epoch_open2 = build_epoch_open (key2);
	auto transaction = ledger.tx_begin_write ();

	// The signer of an epoch open block needs no ledger lookup and is not the account
	ASSERT_NE (key1.pub, ledger.epoch_signer (epoch_link));
	ASSERT_EQ (ledger.epoch_signer (epoch_link), ledger.block_signer (transaction, *epoch_open1).value ());

	// A verdict that names the account instead is set aside and the genuine signature lets the block through
	auto const wrong_signer = nano::signature_verification::verify ({ .signer = key1.pub, .message = epoch_open1->hash (), .signature = epoch_open1->block_signature () });
	ASSERT_FALSE (wrong_signer.valid ());
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch_open1, wrong_signer));

	// A failed verdict for the epoch signer is trusted on the epoch block path
	auto const failed = nano::signature_verification::dummy ({ .signer = ledger.epoch_signer (epoch_link), .message = epoch_open2->hash (), .signature = epoch_open2->block_signature () }, false);
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, epoch_open2, failed));
}

/*
 * A state block names its signer without the ledger, so a verdict made before the predecessor vanished still covers it
 * The state handler checks the signature before the predecessor, so a forged failed verdict rejects the block even while it would gap
 */
TEST (ledger, process_with_verification_state_gap)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	nano::keypair key;
	nano::block_builder builder;
	auto const account = build_fresh_account (pool, nano::dev::genesis->hash (), nano::dev::constants.genesis_amount);
	{
		auto transaction = ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, account.send));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, account.open));
	}
	auto send = builder
				.state ()
				.account (account.key.pub)
				.previous (account.open->hash ())
				.representative (account.key.pub)
				.balance (0)
				.link (key.pub)
				.sign (account.key.prv, account.key.pub)
				.work (*pool.generate (account.open->hash ()))
				.build ();

	// Resolve the signer under a read snapshot and verify against it
	std::optional<nano::signature_verification> genuine;
	{
		auto transaction = ledger.tx_begin_read ();
		auto const signer = ledger.block_signer (transaction, *send);
		ASSERT_EQ (account.key.pub, signer.value ());
		genuine = nano::signature_verification::verify ({ .signer = signer.value (), .message = send->hash (), .signature = send->block_signature () });
	}
	ASSERT_TRUE (genuine->valid ());

	auto transaction = ledger.tx_begin_write ();

	// The predecessor disappears, the signer is still known from the block alone
	ASSERT_FALSE (ledger.rollback (transaction, account.open->hash ()));
	ASSERT_EQ (account.key.pub, ledger.block_signer (transaction, *send).value ());

	// The verdict is reused and the block gaps on its predecessor
	ASSERT_EQ (nano::block_status::gap_previous, ledger.process (transaction, send, genuine));

	// A forged failed verdict is consulted before the predecessor is looked up
	auto const stale_failed = nano::signature_verification::dummy ({ .signer = account.key.pub, .message = send->hash (), .signature = send->block_signature () }, false);
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, send, stale_failed));

	// With the predecessor back the same verdict lets the block through
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, account.open));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send, genuine));
}

/*
 * A forced block has its competitor rolled back right before it is processed, which must not disturb its own verdict
 * A legacy fork of the genesis head resolves its signer through the shared predecessor, which the rollback leaves in place
 */
TEST (ledger, process_with_verification_fork_rollback)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	nano::keypair key1;
	nano::keypair key2;
	nano::block_builder builder;
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key1.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key2.pub)
				 .balance (nano::dev::constants.genesis_amount - 2)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	{
		auto transaction = ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	}

	// The fork's signer resolves through the genesis block, which both competitors share
	std::optional<nano::signature_verification> genuine;
	{
		auto transaction = ledger.tx_begin_read ();
		auto const signer = ledger.block_signer (transaction, *send2);
		ASSERT_EQ (nano::dev::genesis_key.pub, signer.value ());
		genuine = nano::signature_verification::verify ({ .signer = signer.value (), .message = send2->hash (), .signature = send2->block_signature () });
	}
	ASSERT_TRUE (genuine->valid ());

	auto transaction = ledger.tx_begin_write ();

	// While the competitor holds the head the verdict is consulted before the block is reported as a fork
	auto const failed = nano::signature_verification::dummy ({ .signer = nano::dev::genesis_key.pub, .message = send2->hash (), .signature = send2->block_signature () }, /* valid */ false);
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, send2, failed));
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, send2, genuine));

	// Rolling the competitor back, as forcing does, leaves the predecessor and with it the verdict intact
	ASSERT_FALSE (ledger.rollback (transaction, send1->hash ()));
	ASSERT_EQ (nano::dev::genesis_key.pub, ledger.block_signer (transaction, *send2).value ());
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2, genuine));
}

/*
 * On the dev network the genesis account is the epoch signer, so a verdict for its epoch block covers both legs of the gap path
 * The block must gap with a genuine verdict and fail with a forged one, whichever leg runs first
 */
TEST (ledger, process_with_verification_epoch_signer_account)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const epoch_link = ledger.epoch_link (nano::epoch::epoch_1);
	nano::keypair key;
	nano::block_builder builder;
	ASSERT_EQ (nano::dev::genesis_key.pub, ledger.epoch_signer (epoch_link));
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();
	auto epoch = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (epoch_link)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send->hash ()))
				 .build ();
	{
		auto transaction = ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
	}

	// The verdict names the epoch signer, which here is also the account
	std::optional<nano::signature_verification> genuine;
	{
		auto transaction = ledger.tx_begin_read ();
		auto const signer = ledger.block_signer (transaction, *epoch);
		ASSERT_EQ (ledger.epoch_signer (epoch_link), signer.value ());
		genuine = nano::signature_verification::verify ({ .signer = signer.value (), .message = epoch->hash (), .signature = epoch->block_signature () });
	}
	ASSERT_TRUE (genuine->valid ());

	auto transaction = ledger.tx_begin_write ();

	// Without the predecessor the gap path asks about the account first, which the verdict already covers
	ASSERT_FALSE (ledger.rollback (transaction, send->hash ()));
	ASSERT_FALSE (ledger.block_signer (transaction, *epoch));
	ASSERT_EQ (nano::block_status::gap_previous, ledger.process (transaction, epoch, genuine));

	// A forged failed verdict is reused on both legs and fails the block
	auto const stale_failed = nano::signature_verification::dummy ({ .signer = ledger.epoch_signer (epoch_link), .message = epoch->hash (), .signature = epoch->block_signature () }, false);
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, epoch, stale_failed));

	// With the predecessor back the verdict is reused on the epoch block path
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, epoch, genuine));
}

/*
 * An epoch block opening the burn account is checked against the epoch signer before the ledger refuses it as a burn account block
 * A genuine verdict must be reused and the block refused for the burn account, a forged failed verdict must fail the signature first
 */
TEST (ledger, process_with_verification_burn)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto const epoch_link = ledger.epoch_link (nano::epoch::epoch_1);
	nano::block_builder builder;
	auto burn_epoch = builder
					  .state ()
					  .account (0)
					  .previous (0)
					  .representative (0)
					  .balance (0)
					  .link (epoch_link)
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (0)
					  .build ();
	auto transaction = ledger.tx_begin_write ();

	// The burn account's epoch block names the epoch signer like any other epoch open block
	ASSERT_EQ (ledger.epoch_signer (epoch_link), ledger.block_signer (transaction, *burn_epoch).value ());

	// A genuine verdict is reused and the ledger then refuses to open the burn account
	auto const genuine = nano::signature_verification::verify ({ .signer = ledger.epoch_signer (epoch_link), .message = burn_epoch->hash (), .signature = burn_epoch->block_signature () });
	ASSERT_TRUE (genuine.valid ());
	ASSERT_EQ (nano::block_status::opened_burn_account, ledger.process (transaction, burn_epoch, genuine));

	// A forged failed verdict fails the signature before the burn account check
	auto const failed = nano::signature_verification::dummy ({ .signer = ledger.epoch_signer (epoch_link), .message = burn_epoch->hash (), .signature = burn_epoch->block_signature () }, false);
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, burn_epoch, failed));
}

/*
 * A block whose predecessor is missing when the signer is resolved gets no verdict, and once the predecessor lands through another writer
 * the ledger must verify the block itself and accept it
 */
TEST (ledger, process_with_verification_late_predecessor)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	nano::keypair key;
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (nano::dev::genesis->hash ())
				.destination (key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();
	auto change = builder
				  .change ()
				  .previous (send->hash ())
				  .representative (key.pub)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (send->hash ()))
				  .build ();

	// Without the predecessor the signer cannot be resolved, so the block carries no verdict
	{
		auto transaction = ledger.tx_begin_read ();
		ASSERT_FALSE (ledger.block_signer (transaction, *change));
	}

	auto transaction = ledger.tx_begin_write ();

	// The predecessor lands, standing in for another writer, and the block is verified by the ledger itself
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
	ASSERT_EQ (nano::dev::genesis_key.pub, ledger.block_signer (transaction, *change).value ());
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, change));
}

namespace
{
// Work for a block of the burn account at the highest threshold, searched here because the work pool takes no zero root
uint64_t burn_account_work (nano::work_thresholds const & thresholds)
{
	uint64_t result = 0;
	while (thresholds.difficulty (nano::work_version::work_1, nano::root{ 0 }, result) < thresholds.base)
	{
		++result;
	}
	return result;
}
}

/*
 * Nobody holds a key for the burn account, but its all-zero public key is a point of small order, under which a signature made without any key verifies for about one block in four.
 * The signature check therefore cannot keep burned funds burned: a legacy open block that receives into the burn account with such a signature must be refused by the burn account check,
 * leaving the account unopened and the funds receivable forever
 */
TEST (ledger, burn_account_open_legacy)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const burn = ledger.constants.burn_account;
	auto const keyless = nano::test::keyless_signature ();
	nano::block_builder builder;
	auto transaction = ledger.tx_begin_write ();

	// Genesis burns one raw with a legacy send
	auto send = builder
				.send ()
				.previous (nano::dev::genesis->hash ())
				.destination (burn)
				.balance (nano::dev::constants.genesis_amount - 1)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
	ASSERT_TRUE (ledger.any.pending_get (transaction, nano::pending_key{ burn, send->hash () }));

	// Open blocks receiving the raw into the burn account with the work they need, varied by representative until the keyless signature verifies for one
	auto const work = burn_account_work (ledger.work);
	std::shared_ptr<nano::open_block> open;
	for (uint64_t representative = 1; representative <= 64 && open == nullptr; ++representative)
	{
		auto candidate = builder
						 .open ()
						 .source (send->hash ())
						 .representative (nano::account{ representative })
						 .account (burn)
						 .sign_zero ()
						 .work (work)
						 .build ();
		candidate->signature_set (keyless);
		if (!nano::validate_message (burn, candidate->hash (), keyless))
		{
			open = candidate;
		}
	}
	ASSERT_NE (nullptr, open);

	// The signature and the work pass, so the burn account check alone refuses the block
	ASSERT_EQ (nano::block_status::opened_burn_account, ledger.process (transaction, open));

	// The burn account stays unopened and the raw receivable
	ASSERT_FALSE (ledger.any.account_exists (transaction, burn));
	ASSERT_TRUE (ledger.any.pending_get (transaction, nano::pending_key{ burn, send->hash () }));
}

/*
 * The state block is the other way into the burn account, and the signature check protects it no better than it does for a legacy open block.
 * A state block that receives into the burn account with a signature that verifies under the all-zero key must be refused by the burn account check,
 * leaving the account unopened and the funds receivable forever
 */
TEST (ledger, burn_account_open_state)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const burn = ledger.constants.burn_account;
	auto const keyless = nano::test::keyless_signature ();
	nano::block_builder builder;
	auto transaction = ledger.tx_begin_write ();

	// Genesis burns one raw with a state send
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.link (burn)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
	ASSERT_TRUE (ledger.any.pending_get (transaction, nano::pending_key{ burn, send->hash () }));

	// State blocks receiving the raw into the burn account with the work they need, varied by representative until the keyless signature verifies for one
	auto const work = burn_account_work (ledger.work);
	std::shared_ptr<nano::state_block> open;
	for (uint64_t representative = 1; representative <= 64 && open == nullptr; ++representative)
	{
		auto candidate = builder
						 .state ()
						 .account (burn)
						 .previous (0)
						 .representative (nano::account{ representative })
						 .balance (1)
						 .link (send->hash ())
						 .sign_zero ()
						 .work (work)
						 .build ();
		candidate->signature_set (keyless);
		if (!nano::validate_message (burn, candidate->hash (), keyless))
		{
			open = candidate;
		}
	}
	ASSERT_NE (nullptr, open);

	// The signature and the work pass, so the burn account check alone refuses the block
	ASSERT_EQ (nano::block_status::opened_burn_account, ledger.process (transaction, open));

	// The burn account stays unopened and the raw receivable
	ASSERT_FALSE (ledger.any.account_exists (transaction, burn));
	ASSERT_TRUE (ledger.any.pending_get (transaction, nano::pending_key{ burn, send->hash () }));
}

/*
 * A legacy send that does not follow the account head is a fork only when the account signed it
 * With another send at the head, a signed send for the same root is reported as a fork and a copy of it carrying another signature fails on the signature
 */
TEST (ledger, fail_send_fork_bad_signature)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto transaction = ledger.tx_begin_write ();
	nano::keypair key1;
	nano::keypair key2;
	nano::block_builder builder;

	// A send takes the head, so no other block that follows genesis follows the head
	auto send = builder
				.send ()
				.previous (nano::dev::genesis->hash ())
				.destination (key1.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));

	// A second send for the same root, signed by the account
	auto fork = builder
				.send ()
				.previous (nano::dev::genesis->hash ())
				.destination (key2.pub)
				.balance (nano::dev::constants.genesis_amount - 2)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork));

	// The signature is not part of the hash, a copy with another one is the same block as far as the hash goes
	auto copy = fork->clone ();
	auto signature = fork->block_signature ();
	signature.bytes[0] ^= 1;
	copy->signature_set (signature);
	ASSERT_EQ (fork->hash (), copy->hash ());
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, copy));

	// A verdict handed in with the block decides in place of the signature: a failed one refuses the signed block, a passed one lets the copy through as a fork
	auto const failed = nano::signature_verification::dummy ({ .signer = nano::dev::genesis_key.pub, .message = fork->hash (), .signature = fork->block_signature () }, /* valid */ false);
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, fork, failed));
	auto const passed = nano::signature_verification::dummy ({ .signer = nano::dev::genesis_key.pub, .message = copy->hash (), .signature = copy->block_signature () }, /* valid */ true);
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, copy, passed));
}

/*
 * A legacy receive that does not follow the account head is a fork only when the account signed it
 * With a send at the head of the receiving account, a signed receive for the same root is reported as a fork and a copy of it carrying another signature fails on the signature
 */
TEST (ledger, fail_receive_fork_bad_signature)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto transaction = ledger.tx_begin_write ();
	nano::keypair key;
	nano::block_builder builder;

	// Two sends to the same account, the first opens it and the second stays receivable
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key.pub)
				 .balance (nano::dev::constants.genesis_amount - 2)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder
				 .send ()
				 .previous (send1->hash ())
				 .destination (key.pub)
				 .balance (nano::dev::constants.genesis_amount - 3)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	auto open = builder
				.open ()
				.source (send1->hash ())
				.representative (key.pub)
				.account (key.pub)
				.sign (key.prv, key.pub)
				.work (*pool.generate (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));

	// A send takes the head of the opened account
	auto send3 = builder
				 .send ()
				 .previous (open->hash ())
				 .destination (nano::dev::genesis_key.pub)
				 .balance (1)
				 .sign (key.prv, key.pub)
				 .work (*pool.generate (open->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send3));

	// A receive for the same root, signed by the account
	auto fork = builder
				.receive ()
				.previous (open->hash ())
				.source (send2->hash ())
				.sign (key.prv, key.pub)
				.work (*pool.generate (open->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork));

	// The signature is not part of the hash, a copy with another one is the same block as far as the hash goes
	auto copy = fork->clone ();
	auto signature = fork->block_signature ();
	signature.bytes[0] ^= 1;
	copy->signature_set (signature);
	ASSERT_EQ (fork->hash (), copy->hash ());
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, copy));

	// A verdict handed in with the block decides in place of the signature: a failed one refuses the signed block, a passed one lets the copy through as a fork
	auto const failed = nano::signature_verification::dummy ({ .signer = key.pub, .message = fork->hash (), .signature = fork->block_signature () }, /* valid */ false);
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, fork, failed));
	auto const passed = nano::signature_verification::dummy ({ .signer = key.pub, .message = copy->hash (), .signature = copy->block_signature () }, /* valid */ true);
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, copy, passed));
}

/*
 * A legacy change that does not follow the account head is a fork only when the account signed it
 * With another change at the head, a signed change for the same root is reported as a fork and a copy of it carrying another signature fails on the signature
 */
TEST (ledger, fail_change_fork_bad_signature)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto transaction = ledger.tx_begin_write ();
	nano::keypair key1;
	nano::keypair key2;
	nano::block_builder builder;

	// A change takes the head, so no other block that follows genesis follows the head
	auto change = builder
				  .change ()
				  .previous (nano::dev::genesis->hash ())
				  .representative (key1.pub)
				  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				  .work (*pool.generate (nano::dev::genesis->hash ()))
				  .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, change));

	// A second change for the same root, signed by the account
	auto fork = builder
				.change ()
				.previous (nano::dev::genesis->hash ())
				.representative (key2.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork));

	// The signature is not part of the hash, a copy with another one is the same block as far as the hash goes
	auto copy = fork->clone ();
	auto signature = fork->block_signature ();
	signature.bytes[0] ^= 1;
	copy->signature_set (signature);
	ASSERT_EQ (fork->hash (), copy->hash ());
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, copy));

	// A verdict handed in with the block decides in place of the signature: a failed one refuses the signed block, a passed one lets the copy through as a fork
	auto const failed = nano::signature_verification::dummy ({ .signer = nano::dev::genesis_key.pub, .message = fork->hash (), .signature = fork->block_signature () }, /* valid */ false);
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, fork, failed));
	auto const passed = nano::signature_verification::dummy ({ .signer = nano::dev::genesis_key.pub, .message = copy->hash (), .signature = copy->block_signature () }, /* valid */ true);
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, copy, passed));
}

namespace
{
// Work for the root with a difficulty of at least min and below max
uint64_t generate_work_between (nano::work_pool & pool, nano::root const & root, uint64_t min, uint64_t max)
{
	uint64_t work{ 0 };
	do
	{
		work = pool.generate (root, min).value ();
	} while (nano::dev::network_params.work.difficulty (nano::work_version::work_1, root, work) >= max);
	return work;
}

// The same block with the same signature, carrying work with a difficulty of at least min and below max
std::shared_ptr<nano::block> copy_with_work (nano::work_pool & pool, nano::block const & block, uint64_t min, uint64_t max)
{
	auto copy = block.clone ();
	copy->block_work_set (generate_work_between (pool, block.root (), min, max));
	return copy;
}
}

/*
 * A state send that does not follow the account head is reported as a fork only with the work a send needs
 * The competing send leaves the lower balance, so measured against the head the fork would pass for a receive, which needs less work at the last epoch
 */
TEST (ledger, fork_work_send)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const & work = nano::dev::network_params.work;
	nano::keypair key1;
	nano::keypair key2;
	nano::block_builder builder;

	// At the last epoch a send needs more work than a receive
	ASSERT_NE (nullptr, nano::test::upgrade_epoch (pool, ledger, nano::epoch::epoch_1));
	auto const epoch = nano::test::upgrade_epoch (pool, ledger, nano::epoch::epoch_2);
	ASSERT_NE (nullptr, epoch);
	auto transaction = ledger.tx_begin_write ();

	// The competing send takes the head and leaves less than the fork does
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (epoch->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 100)
				.link (key1.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (epoch->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));

	// A send for the same root with the work a send needs
	auto fork = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (epoch->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 50)
				.link (key2.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (epoch->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork));

	// The same block with work that would do for a receive only
	auto const copy = copy_with_work (pool, *fork, work.epoch_2_receive, work.epoch_2);
	ASSERT_EQ (fork->hash (), copy->hash ());
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));

	// Without the competitor both follow the head, where the same work is asked of them
	ASSERT_FALSE (ledger.rollback (transaction, send->hash ()));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, fork));
}

/*
 * A state send that does not follow the account head needs the work of the epoch its predecessor left the account at
 * The competing block is an upgrade to the last epoch, so measured against the head the fork would be asked for that epoch's higher work and be refused
 */
TEST (ledger, fork_work_send_predecessor_epoch)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const & work = nano::dev::network_params.work;
	nano::keypair key;
	nano::block_builder builder;

	// The account reaches the first epoch, then the competing upgrade to the last epoch takes the head
	auto const epoch1 = nano::test::upgrade_epoch (pool, ledger, nano::epoch::epoch_1);
	ASSERT_NE (nullptr, epoch1);
	auto const epoch2 = nano::test::upgrade_epoch (pool, ledger, nano::epoch::epoch_2);
	ASSERT_NE (nullptr, epoch2);
	auto transaction = ledger.tx_begin_write ();

	// A send for the same root as the upgrade, with work that does for the first epoch but not for a send at the last
	auto fork = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (epoch1->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (generate_work_between (pool, epoch1->hash (), work.epoch_1, work.epoch_2))
				.build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork));

	// The same block with less work than the first epoch asks for
	auto const copy = copy_with_work (pool, *fork, work.entry, work.epoch_1);
	ASSERT_EQ (fork->hash (), copy->hash ());
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));

	// Without the competitor both follow the head, where the same work is asked of them
	ASSERT_FALSE (ledger.rollback (transaction, epoch2->hash ()));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, fork));
}

/*
 * A state block with an epoch link that lowers the balance is a send to that link, and one that does not follow the head needs the work of a send
 * Whether the link makes it an epoch block is told by its predecessor's balance: the fork leaves the same balance as the competing send, so told by the head it would pass for an epoch block, which needs less work at the last epoch
 */
TEST (ledger, fork_work_send_epoch_link)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const & work = nano::dev::network_params.work;
	nano::keypair key;
	nano::block_builder builder;

	// At the last epoch a send needs more work than an epoch block
	ASSERT_NE (nullptr, nano::test::upgrade_epoch (pool, ledger, nano::epoch::epoch_1));
	auto const epoch = nano::test::upgrade_epoch (pool, ledger, nano::epoch::epoch_2);
	ASSERT_NE (nullptr, epoch);
	auto transaction = ledger.tx_begin_write ();

	// The competing send takes the head
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (epoch->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (epoch->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));

	// A send of the same amount to the epoch link for the same root, with the work a send needs
	auto fork = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (epoch->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.link (ledger.epoch_link (nano::epoch::epoch_2))
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (epoch->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork));

	// The same block with work that would do for an epoch block only
	auto const copy = copy_with_work (pool, *fork, work.epoch_2_receive, work.epoch_2);
	ASSERT_EQ (fork->hash (), copy->hash ());
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));

	// Without the competitor both follow the head, where the same work is asked of them
	ASSERT_FALSE (ledger.rollback (transaction, send->hash ()));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, fork));
}

/*
 * A state block changing the representative that does not follow the account head is reported as a fork only with the work a send needs
 * It neither sends nor receives, which at the last epoch asks for the higher of the two thresholds
 */
TEST (ledger, fork_work_change)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const & work = nano::dev::network_params.work;
	nano::keypair key;
	nano::block_builder builder;

	// At the last epoch a block that is not a receive needs more work than one that is
	ASSERT_NE (nullptr, nano::test::upgrade_epoch (pool, ledger, nano::epoch::epoch_1));
	auto const epoch = nano::test::upgrade_epoch (pool, ledger, nano::epoch::epoch_2);
	ASSERT_NE (nullptr, epoch);
	auto transaction = ledger.tx_begin_write ();

	// The competing send takes the head
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (epoch->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (epoch->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));

	// A representative change for the same root with the work it needs
	auto fork = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (epoch->hash ())
				.representative (key.pub)
				.balance (nano::dev::constants.genesis_amount)
				.link (0)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (epoch->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork));

	// The same block with work that would do for a receive only
	auto const copy = copy_with_work (pool, *fork, work.epoch_2_receive, work.epoch_2);
	ASSERT_EQ (fork->hash (), copy->hash ());
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));

	// Without the competitor both follow the head, where the same work is asked of them
	ASSERT_FALSE (ledger.rollback (transaction, send->hash ()));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, fork));
}

/*
 * A state receive that does not follow the account head is reported as a fork with the work a receive needs, which at the last epoch is less than a send's
 * The competing receive leaves the higher balance, so measured against the head the fork would pass for a send and be refused
 */
TEST (ledger, fork_work_receive)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const & work = nano::dev::network_params.work;
	nano::block_builder builder;

	// At the last epoch a receive needs less work than a send
	ASSERT_NE (nullptr, nano::test::upgrade_epoch (pool, ledger, nano::epoch::epoch_1));
	auto const epoch = nano::test::upgrade_epoch (pool, ledger, nano::epoch::epoch_2);
	ASSERT_NE (nullptr, epoch);
	auto transaction = ledger.tx_begin_write ();

	// Two amounts the account sends to itself, a small one and a large one
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (epoch->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 10)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (epoch->hash ()))
				 .build ();
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 110)
				 .link (nano::dev::genesis_key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));

	// The competing receive takes the large amount and the head
	auto receive = builder
				   .state ()
				   .account (nano::dev::genesis_key.pub)
				   .previous (send2->hash ())
				   .representative (nano::dev::genesis_key.pub)
				   .balance (nano::dev::constants.genesis_amount - 10)
				   .link (send2->hash ())
				   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				   .work (*pool.generate (send2->hash ()))
				   .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive));

	// A receive of the small amount for the same root, with work that would not do for a send
	auto fork = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (send2->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 100)
				.link (send1->hash ())
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (generate_work_between (pool, send2->hash (), work.epoch_2_receive, work.epoch_2))
				.build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork));

	// The same block with less work than a receive needs
	auto const copy = copy_with_work (pool, *fork, /* min */ 1, work.epoch_2_receive);
	ASSERT_EQ (fork->hash (), copy->hash ());
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));

	// Without the competitor both follow the head, where the same work is asked of them
	ASSERT_FALSE (ledger.rollback (transaction, receive->hash ()));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, fork));
}

/*
 * A state receive on an account below the last epoch takes its epoch from the source, and with it the work it needs
 * A fork receiving a source of the starting epoch needs that epoch's work, one receiving a source of the last epoch only the work of a receive there
 */
TEST (ledger, fork_work_receive_source_epoch)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const & work = nano::dev::network_params.work;
	nano::keypair key;
	nano::block_builder builder;

	// An account opened at the starting epoch, with a second amount of that epoch left to receive
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 3)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (1)
				.link (send1->hash ())
				.sign (key.prv, key.pub)
				.work (*pool.generate (key.pub))
				.build ();
	{
		auto transaction = ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));
	}

	// The sender moves to the last epoch and sends a third amount from there
	ASSERT_NE (nullptr, nano::test::upgrade_epoch (pool, ledger, nano::epoch::epoch_1));
	auto const epoch = nano::test::upgrade_epoch (pool, ledger, nano::epoch::epoch_2);
	ASSERT_NE (nullptr, epoch);
	auto transaction = ledger.tx_begin_write ();
	auto send3 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (epoch->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 7)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (epoch->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send3));

	// The competing send takes the head of the receiving account, which stays at the starting epoch
	auto send4 = builder
				 .state ()
				 .account (key.pub)
				 .previous (open->hash ())
				 .representative (key.pub)
				 .balance (0)
				 .link (nano::dev::genesis_key.pub)
				 .sign (key.prv, key.pub)
				 .work (*pool.generate (open->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send4));

	// A receive of the starting epoch's amount for the same root needs that epoch's work
	auto fork_old = builder
					.state ()
					.account (key.pub)
					.previous (open->hash ())
					.representative (key.pub)
					.balance (3)
					.link (send2->hash ())
					.sign (key.prv, key.pub)
					.work (*pool.generate (open->hash ()))
					.build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork_old));
	auto const copy_old = copy_with_work (pool, *fork_old, work.entry, work.epoch_1);
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy_old));

	// A receive of the last epoch's amount lifts the account there, where a receive needs less work than the starting epoch asks for, and that much it does need
	auto fork_new = builder
					.state ()
					.account (key.pub)
					.previous (open->hash ())
					.representative (key.pub)
					.balance (5)
					.link (send3->hash ())
					.sign (key.prv, key.pub)
					.work (generate_work_between (pool, open->hash (), work.epoch_2_receive, work.epoch_1))
					.build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork_new));
	auto const copy_new = copy_with_work (pool, *fork_new, /* min */ 1, work.epoch_2_receive);
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy_new));

	// Without the competitor all of them follow the head, where the same work is asked of them
	ASSERT_FALSE (ledger.rollback (transaction, send4->hash ()));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy_old));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy_new));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, fork_new));
}

/*
 * A state receive whose source is not in the ledger waits for the source, whether or not it follows the account head
 * Below the last epoch the work a receive needs depends on its source, so off the head it is a fork only once the source is there to tell
 */
TEST (ledger, fork_work_receive_absent_source)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const & work = nano::dev::network_params.work;
	auto transaction = ledger.tx_begin_write ();
	nano::keypair key;
	nano::block_builder builder;

	// An account opened at the starting epoch, and a second send to it that the ledger does not have yet
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 3)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (1)
				.link (send1->hash ())
				.sign (key.prv, key.pub)
				.work (*pool.generate (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));

	// A receive of the second send waits for it while it follows the head
	auto fork = builder
				.state ()
				.account (key.pub)
				.previous (open->hash ())
				.representative (key.pub)
				.balance (3)
				.link (send2->hash ())
				.sign (key.prv, key.pub)
				.work (*pool.generate (open->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::gap_source, ledger.process (transaction, fork));

	// The competing send takes the head, and the receive still waits for its source whatever its work
	auto send3 = builder
				 .state ()
				 .account (key.pub)
				 .previous (open->hash ())
				 .representative (key.pub)
				 .balance (0)
				 .link (nano::dev::genesis_key.pub)
				 .sign (key.prv, key.pub)
				 .work (*pool.generate (open->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send3));
	ASSERT_EQ (nano::block_status::gap_source, ledger.process (transaction, fork));
	auto const copy = copy_with_work (pool, *fork, work.entry, work.epoch_1);
	ASSERT_EQ (fork->hash (), copy->hash ());
	ASSERT_EQ (nano::block_status::gap_source, ledger.process (transaction, copy));

	// With the source in the ledger its epoch tells the work, and only the block that has it is a fork
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));

	// Without the competitor both follow the head, where the same work is asked of them
	ASSERT_FALSE (ledger.rollback (transaction, send3->hash ()));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, fork));
}

/*
 * At the last epoch the work a receive needs does not depend on its source, so a receive that does not follow the head is asked for it without the source
 * It is a fork with the work of a receive and refused with less, even though the ledger does not have the source yet
 */
TEST (ledger, fork_work_receive_absent_source_last_epoch)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const & work = nano::dev::network_params.work;
	nano::keypair key;
	nano::block_builder builder;

	// Both accounts are at the last epoch, where a receive needs less work than a send
	ASSERT_NE (nullptr, nano::test::upgrade_epoch (pool, ledger, nano::epoch::epoch_1));
	auto const epoch = nano::test::upgrade_epoch (pool, ledger, nano::epoch::epoch_2);
	ASSERT_NE (nullptr, epoch);
	auto transaction = ledger.tx_begin_write ();
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (epoch->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 10)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (epoch->hash ()))
				 .build ();
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (10)
				.link (send1->hash ())
				.sign (key.prv, key.pub)
				.work (*pool.generate (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));

	// A send back to the first account that the ledger does not have yet
	auto send2 = builder
				 .state ()
				 .account (key.pub)
				 .previous (open->hash ())
				 .representative (key.pub)
				 .balance (9)
				 .link (nano::dev::genesis_key.pub)
				 .sign (key.prv, key.pub)
				 .work (*pool.generate (open->hash ()))
				 .build ();

	// The competing send takes the head of the first account
	auto send3 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 11)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send3));

	// A receive of the missing send for the same root, with work that does for a receive but not for a send
	auto fork = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (send1->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 9)
				.link (send2->hash ())
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (generate_work_between (pool, send1->hash (), work.epoch_2_receive, work.epoch_2))
				.build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork));

	// The same block with less work than a receive needs
	auto const copy = copy_with_work (pool, *fork, /* min */ 1, work.epoch_2_receive);
	ASSERT_EQ (fork->hash (), copy->hash ());
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));

	// With the source in the ledger and the competitor gone both follow the head, where the same work is asked of them
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	ASSERT_FALSE (ledger.rollback (transaction, send3->hash ()));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, fork));
}

/*
 * A receive that does not follow the head is told the work it needs by its source's receivable entry or by the source block, and a source that a competing block received before it was pruned has left neither
 * Below the last epoch such a receive stays a fork whatever its work, and is asked for the work only once it follows the head, where the source is receivable again
 */
TEST (ledger, fork_work_receive_pruned_source)
{
	auto ctx = nano::test::ledger_empty (nano::ledger_options{ .enable_pruning = true, .enable_topo_index = false });
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const & work = nano::dev::network_params.work;
	auto transaction = ledger.tx_begin_write ();
	nano::keypair key;
	nano::block_builder builder;

	// Three sends from an account at the starting epoch, the third only keeps the second from being the head
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 3)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	auto send3 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send2->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 7)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send2->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send3));

	// The receiving account opens from the first send, and the competing receive takes the second
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (1)
				.link (send1->hash ())
				.sign (key.prv, key.pub)
				.work (*pool.generate (key.pub))
				.build ();
	auto receive = builder
				   .state ()
				   .account (key.pub)
				   .previous (open->hash ())
				   .representative (key.pub)
				   .balance (3)
				   .link (send2->hash ())
				   .sign (key.prv, key.pub)
				   .work (*pool.generate (open->hash ()))
				   .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive));

	// Another receive of the second send for the same root, with less work than the starting epoch asks for
	auto fork = builder
				.state ()
				.account (key.pub)
				.previous (open->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (3)
				.link (send2->hash ())
				.sign (key.prv, key.pub)
				.work (generate_work_between (pool, open->hash (), work.entry, work.epoch_1))
				.build ();

	// While the source block is in the ledger it tells the work, and the block is refused for lacking it
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, fork));

	// The second send is pruned with its receivable entry already gone, which leaves its epoch only in the sideband of the receive that took it
	ASSERT_FALSE (ledger.cement (transaction, send2->hash ()).empty ());
	ASSERT_EQ (2, ledger.pruning_action (transaction, send2->hash (), /* batch size */ 2));
	ASSERT_FALSE (ledger.any.block_exists (transaction, send2->hash ()));
	ASSERT_TRUE (ledger.any.block_exists_or_pruned (transaction, send2->hash ()));
	ASSERT_FALSE (ledger.any.pending_get (transaction, nano::pending_key{ key.pub, send2->hash () }));

	// Neither the entry nor the block is there to tell the work now, and the same block is a fork
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork));

	// Without the competitor the source is receivable again and tells the work, which this block lacks and a copy with more has
	ASSERT_FALSE (ledger.rollback (transaction, receive->hash ()));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, fork));
	auto const copy = fork->clone ();
	copy->block_work_set (*pool.generate (open->hash ()));
	ASSERT_EQ (fork->hash (), copy->hash ());
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, copy));
}

/*
 * A receive that does not follow the head, whose pruned source is still receivable, is told the work it needs by the receivable entry
 * The source block itself is gone, so only the entry carries its epoch, and the receive is a fork only with that epoch's work
 */
TEST (ledger, fork_work_receive_pruned_source_receivable)
{
	auto ctx = nano::test::ledger_empty (nano::ledger_options{ .enable_pruning = true, .enable_topo_index = false });
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const & work = nano::dev::network_params.work;
	auto transaction = ledger.tx_begin_write ();
	nano::keypair key;
	nano::block_builder builder;

	// Three sends from an account at the starting epoch, the third only keeps the second from being the head
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 3)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	auto send3 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send2->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 7)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send2->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send3));

	// The receiving account opens from the first send and the competing send takes its head, the second send stays receivable
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (1)
				.link (send1->hash ())
				.sign (key.prv, key.pub)
				.work (*pool.generate (key.pub))
				.build ();
	auto send4 = builder
				 .state ()
				 .account (key.pub)
				 .previous (open->hash ())
				 .representative (key.pub)
				 .balance (0)
				 .link (nano::dev::genesis_key.pub)
				 .sign (key.prv, key.pub)
				 .work (*pool.generate (open->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send4));

	// The second send is pruned while its receivable entry stays
	ASSERT_FALSE (ledger.cement (transaction, send2->hash ()).empty ());
	ASSERT_EQ (2, ledger.pruning_action (transaction, send2->hash (), /* batch size */ 2));
	ASSERT_FALSE (ledger.any.block_exists (transaction, send2->hash ()));
	ASSERT_TRUE (ledger.any.pending_get (transaction, nano::pending_key{ key.pub, send2->hash () }));

	// A receive of it for the same root as the competing send, with the work the starting epoch asks for
	auto fork = builder
				.state ()
				.account (key.pub)
				.previous (open->hash ())
				.representative (key.pub)
				.balance (3)
				.link (send2->hash ())
				.sign (key.prv, key.pub)
				.work (*pool.generate (open->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork));

	// The same block with less work than that
	auto const copy = copy_with_work (pool, *fork, work.entry, work.epoch_1);
	ASSERT_EQ (fork->hash (), copy->hash ());
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));

	// Without the competitor both follow the head, where the same work is asked of them
	ASSERT_FALSE (ledger.rollback (transaction, send4->hash ()));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, fork));
}

/*
 * A state block opening an account that is already open is reported as a fork only with the work its source's epoch asks for
 * The source's epoch is found through its receivable entry, or through the source block once a competing block received it
 * An open whose source is not in the ledger yet waits for the source, which is what tells the work
 */
TEST (ledger, fork_work_open)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const & work = nano::dev::network_params.work;
	auto transaction = ledger.tx_begin_write ();
	nano::keypair key;
	nano::block_builder builder;

	// Two sends to a new account from an account at the starting epoch
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 3)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));

	// The competing open receives the first send
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (1)
				.link (send1->hash ())
				.sign (key.prv, key.pub)
				.work (*pool.generate (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));

	// Another open from the first send, which is no longer receivable
	auto fork1 = builder
				 .state ()
				 .account (key.pub)
				 .previous (0)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (1)
				 .link (send1->hash ())
				 .sign (key.prv, key.pub)
				 .work (*pool.generate (key.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork1));
	auto const copy1 = copy_with_work (pool, *fork1, work.entry, work.epoch_1);
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy1));

	// An open from the second send, which still is
	auto fork2 = builder
				 .state ()
				 .account (key.pub)
				 .previous (0)
				 .representative (key.pub)
				 .balance (2)
				 .link (send2->hash ())
				 .sign (key.prv, key.pub)
				 .work (*pool.generate (key.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork2));
	auto const copy2 = copy_with_work (pool, *fork2, work.entry, work.epoch_1);
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy2));

	// An open from a third send that the ledger does not have yet waits for it whatever its work
	auto send3 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send2->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 7)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send2->hash ()))
				 .build ();
	auto fork3 = builder
				 .state ()
				 .account (key.pub)
				 .previous (0)
				 .representative (key.pub)
				 .balance (4)
				 .link (send3->hash ())
				 .sign (key.prv, key.pub)
				 .work (*pool.generate (key.pub))
				 .build ();
	auto const copy3 = copy_with_work (pool, *fork3, work.entry, work.epoch_1);
	ASSERT_EQ (nano::block_status::gap_source, ledger.process (transaction, fork3));
	ASSERT_EQ (nano::block_status::gap_source, ledger.process (transaction, copy3));

	// With the send in the ledger its epoch tells the work, and only the block that has it is a fork
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send3));
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork3));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy3));

	// Without the competitor the account is unopened again, where the same work is asked of an open
	ASSERT_FALSE (ledger.rollback (transaction, open->hash ()));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, fork1));
}

/*
 * A second open of a source the first open already received takes the source's epoch from the source block, which here is above the unopened account's
 * The account starts at the starting epoch and the source is of the last one, so the open needs only the work of a receive there and anything asking for more would refuse it
 */
TEST (ledger, fork_work_open_received_source_epoch)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const & work = nano::dev::network_params.work;
	nano::keypair key;
	nano::block_builder builder;

	// The sender is at the last epoch, so what it sends is of that epoch
	ASSERT_NE (nullptr, nano::test::upgrade_epoch (pool, ledger, nano::epoch::epoch_1));
	auto const epoch = nano::test::upgrade_epoch (pool, ledger, nano::epoch::epoch_2);
	ASSERT_NE (nullptr, epoch);
	auto transaction = ledger.tx_begin_write ();
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (epoch->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (epoch->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));

	// The competing open receives the send, which is then no longer receivable
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (1)
				.link (send->hash ())
				.sign (key.prv, key.pub)
				.work (*pool.generate (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));

	// Another open of the same send, with work that does for a receive at the last epoch but not for the starting one
	auto fork = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (nano::dev::genesis_key.pub)
				.balance (1)
				.link (send->hash ())
				.sign (key.prv, key.pub)
				.work (generate_work_between (pool, key.pub, work.epoch_2_receive, work.epoch_1))
				.build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork));

	// The same block with less work than a receive at the last epoch needs
	auto const copy = copy_with_work (pool, *fork, /* min */ 1, work.epoch_2_receive);
	ASSERT_EQ (fork->hash (), copy->hash ());
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));

	// Without the competitor the account is unopened again, where the same work is asked of an open
	ASSERT_FALSE (ledger.rollback (transaction, open->hash ()));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, fork));
}

/*
 * An epoch block that does not follow the account head is reported as a fork only with the work its epoch asks of an epoch block
 * The first epoch asks for more than the last one does, so both are exercised
 */
TEST (ledger, fork_work_epoch)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const & work = nano::dev::network_params.work;
	auto transaction = ledger.tx_begin_write ();
	nano::keypair key;
	nano::block_builder builder;

	// The competing send takes the head of an account at the starting epoch
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));

	// An upgrade to the first epoch for the same root
	auto fork1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount)
				 .link (ledger.epoch_link (nano::epoch::epoch_1))
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork1));
	auto const copy1 = copy_with_work (pool, *fork1, work.entry, work.epoch_1);
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy1));

	// Without the competitor both follow the head, where the same work is asked of them
	ASSERT_FALSE (ledger.rollback (transaction, send1->hash ()));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, fork1));

	// The competing send takes the head again, now of an account at the first epoch
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (fork1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (fork1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));

	// An upgrade to the last epoch for the same root, with work that would not have done for the first
	auto fork2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (fork1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount)
				 .link (ledger.epoch_link (nano::epoch::epoch_2))
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (generate_work_between (pool, fork1->hash (), work.epoch_2_receive, work.epoch_1))
				 .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork2));

	// The same block with less work than the last epoch asks of an epoch block
	auto const copy2 = copy_with_work (pool, *fork2, /* min */ 1, work.epoch_2_receive);
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy2));
}

/*
 * An epoch block without a previous block for an account that is already open is a fork only with the work its epoch asks of an epoch block
 * The epoch is the one its link names, whatever the account is at: the first epoch asks for more than the last one does, so both are exercised
 */
TEST (ledger, fork_work_epoch_open)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto const & work = nano::dev::network_params.work;
	auto transaction = ledger.tx_begin_write ();
	nano::keypair key;
	nano::block_builder builder;

	// The competing open receives a send, which leaves the account at the starting epoch
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (1)
				.link (send->hash ())
				.sign (key.prv, key.pub)
				.work (*pool.generate (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));

	// An upgrade of the unopened account to the first epoch, with the work that epoch asks for
	auto fork1 = builder
				 .state ()
				 .account (key.pub)
				 .previous (0)
				 .representative (0)
				 .balance (0)
				 .link (ledger.epoch_link (nano::epoch::epoch_1))
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (key.pub))
				 .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork1));

	// The same block with less work than that
	auto const copy1 = copy_with_work (pool, *fork1, work.entry, work.epoch_1);
	ASSERT_EQ (fork1->hash (), copy1->hash ());
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy1));

	// An upgrade of the unopened account to the last epoch, with work that would not have done for the first
	auto fork2 = builder
				 .state ()
				 .account (key.pub)
				 .previous (0)
				 .representative (0)
				 .balance (0)
				 .link (ledger.epoch_link (nano::epoch::epoch_2))
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (generate_work_between (pool, key.pub, work.epoch_2_receive, work.epoch_1))
				 .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork2));

	// The same block with less work than the last epoch asks of an epoch block
	auto const copy2 = copy_with_work (pool, *fork2, /* min */ 1, work.epoch_2_receive);
	ASSERT_EQ (fork2->hash (), copy2->hash ());
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy2));

	// Without the competing open the account is unopened, where the same work is asked of each upgrade
	ASSERT_FALSE (ledger.rollback (transaction, open->hash ()));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, fork1));
	ASSERT_FALSE (ledger.rollback (transaction, fork1->hash ()));
	ASSERT_EQ (nano::block_status::insufficient_work, ledger.process (transaction, copy2));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, fork2));
}

/*
 * A state block of an open account whose previous block is not in the ledger waits for that block
 * Until it is there nothing tells where the block stands, and once it is the block follows it
 */
TEST (ledger, state_predecessor_missing)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto transaction = ledger.tx_begin_write ();
	nano::keypair key;
	nano::block_builder builder;

	// Two sends in a row, neither of them in the ledger yet
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 2)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();

	// The second names a previous block that is neither the head nor in the ledger
	ASSERT_EQ (nano::block_status::gap_previous, ledger.process (transaction, send2));

	// With the first one in the ledger the second follows the head
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
}

/*
 * A state block cannot follow a head block the ledger no longer holds, since undoing the block later needs its predecessor
 * Pruning leaves heads alone on its own, so the test prunes one directly
 */
TEST (ledger, state_predecessor_pruned_head)
{
	auto ctx = nano::test::ledger_empty (nano::ledger_options{ .enable_pruning = true, .enable_topo_index = false });
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto transaction = ledger.tx_begin_write ();
	nano::keypair key;
	nano::block_builder builder;

	// The send at the head is cemented and pruned, and the account still names it as its head
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_FALSE (ledger.cement (transaction, send1->hash ()).empty ());
	ASSERT_EQ (1, ledger.pruning_action (transaction, send1->hash (), /* batch size */ 1));
	ASSERT_FALSE (ledger.any.block_exists (transaction, send1->hash ()));
	ASSERT_EQ (send1->hash (), ledger.any.account_head (transaction, nano::dev::genesis_key.pub));

	// A send that follows it, signed and with the work it needs, waits for a block that will not come back
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 2)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::gap_previous, ledger.process (transaction, send2));
}

/*
 * A state block whose previous block belongs to another account can never follow it, so it is in the wrong position and not a fork
 * The blocks are signed by their account and carry enough work, the owner of their previous block is the only thing wrong with them
 * The owner is read from the block itself for open and state blocks and from the sideband for the other legacy blocks, so each kind is the previous block once
 */
TEST (ledger, state_predecessor_other_account)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto transaction = ledger.tx_begin_write ();
	nano::keypair key;
	nano::block_builder builder;

	// The genesis account continues with a legacy send and a state send, neither the genesis block nor the legacy send is its head
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key.pub)
				 .balance (nano::dev::constants.genesis_amount - 10)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 11)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));

	// A second account, with a send at its head
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (10)
				.link (send1->hash ())
				.sign (key.prv, key.pub)
				.work (*pool.generate (key.pub))
				.build ();
	auto send3 = builder
				 .state ()
				 .account (key.pub)
				 .previous (open->hash ())
				 .representative (key.pub)
				 .balance (9)
				 .link (nano::dev::genesis_key.pub)
				 .sign (key.prv, key.pub)
				 .work (*pool.generate (open->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send3));

	// A block of the second account on top of the other account's open block
	auto after_open = builder
					  .state ()
					  .account (key.pub)
					  .previous (nano::dev::genesis->hash ())
					  .representative (key.pub)
					  .balance (5)
					  .link (nano::dev::genesis_key.pub)
					  .sign (key.prv, key.pub)
					  .work (*pool.generate (nano::dev::genesis->hash ()))
					  .build ();
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, after_open));

	// The same on top of the other account's legacy send
	auto after_legacy = builder
						.state ()
						.account (key.pub)
						.previous (send1->hash ())
						.representative (key.pub)
						.balance (5)
						.link (nano::dev::genesis_key.pub)
						.sign (key.prv, key.pub)
						.work (*pool.generate (send1->hash ()))
						.build ();
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, after_legacy));

	// The same on top of the other account's state block, which is its head
	auto after_state = builder
					   .state ()
					   .account (key.pub)
					   .previous (send2->hash ())
					   .representative (key.pub)
					   .balance (5)
					   .link (nano::dev::genesis_key.pub)
					   .sign (key.prv, key.pub)
					   .work (*pool.generate (send2->hash ()))
					   .build ();
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, after_state));

	// A block on top of an earlier state block of its own account is a fork as before
	auto fork_state = builder
					  .state ()
					  .account (key.pub)
					  .previous (open->hash ())
					  .representative (key.pub)
					  .balance (8)
					  .link (nano::dev::genesis_key.pub)
					  .sign (key.prv, key.pub)
					  .work (*pool.generate (open->hash ()))
					  .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork_state));

	// So is one on top of an earlier legacy send of its own account
	auto fork_legacy = builder
					   .state ()
					   .account (nano::dev::genesis_key.pub)
					   .previous (send1->hash ())
					   .representative (nano::dev::genesis_key.pub)
					   .balance (nano::dev::constants.genesis_amount - 12)
					   .link (key.pub)
					   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					   .work (*pool.generate (send1->hash ()))
					   .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork_legacy));
}

/*
 * An epoch block for an account that is not open yet cannot name a previous block, one that is in the ledger belongs to another account
 * The block keeps the zero balance its previous block left and is signed and worked as an epoch block has to be, its previous block is the only thing wrong with it
 */
TEST (ledger, state_predecessor_other_account_epoch_open)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto transaction = ledger.tx_begin_write ();
	nano::keypair key1;
	nano::keypair key2;
	nano::block_builder builder;

	// An account that sends on all it received, so its head leaves the zero balance an unopened account has
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key1.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto open = builder
				.state ()
				.account (key1.pub)
				.previous (0)
				.representative (key1.pub)
				.balance (1)
				.link (send1->hash ())
				.sign (key1.prv, key1.pub)
				.work (*pool.generate (key1.pub))
				.build ();
	auto send2 = builder
				 .state ()
				 .account (key1.pub)
				 .previous (open->hash ())
				 .representative (key1.pub)
				 .balance (0)
				 .link (nano::dev::genesis_key.pub)
				 .sign (key1.prv, key1.pub)
				 .work (*pool.generate (open->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));

	// An upgrade of a second, unopened account that names that head as its previous block
	auto epoch = builder
				 .state ()
				 .account (key2.pub)
				 .previous (send2->hash ())
				 .representative (0)
				 .balance (0)
				 .link (ledger.epoch_link (nano::epoch::epoch_1))
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send2->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, epoch));

	// Nothing was written for it, the account is still unopened and the other account's head has no successor
	ASSERT_FALSE (ledger.any.account_get (transaction, key2.pub));
	ASSERT_FALSE (ledger.any.block_successor (transaction, send2->hash ()));

	// The same upgrade without a previous block opens the account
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
}

/*
 * An epoch block of an open account whose previous block belongs to another account can never follow it, so it is in the wrong position and not a fork
 * The blocks keep the balance their previous block left and are signed and worked as an epoch block has to be, the owner of their previous block is the only thing wrong with them
 * The owner is read from the block itself for open and state blocks and from the sideband for the other legacy blocks, so each kind is the previous block once
 */
TEST (ledger, state_predecessor_other_account_epoch)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto transaction = ledger.tx_begin_write ();
	nano::keypair key;
	nano::block_builder builder;

	// The genesis account continues with a legacy send and a state send, neither the genesis block nor the legacy send is its head
	auto send1 = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key.pub)
				 .balance (nano::dev::constants.genesis_amount - 10)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 11)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));

	// A second account, with a send at its head
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (10)
				.link (send1->hash ())
				.sign (key.prv, key.pub)
				.work (*pool.generate (key.pub))
				.build ();
	auto send3 = builder
				 .state ()
				 .account (key.pub)
				 .previous (open->hash ())
				 .representative (key.pub)
				 .balance (9)
				 .link (nano::dev::genesis_key.pub)
				 .sign (key.prv, key.pub)
				 .work (*pool.generate (open->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send3));

	// An upgrade of the second account on top of the other account's open block, keeping the balance that block left
	auto after_open = builder
					  .state ()
					  .account (key.pub)
					  .previous (nano::dev::genesis->hash ())
					  .representative (key.pub)
					  .balance (nano::dev::constants.genesis_amount)
					  .link (ledger.epoch_link (nano::epoch::epoch_1))
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (*pool.generate (nano::dev::genesis->hash ()))
					  .build ();
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, after_open));

	// The same on top of the other account's legacy send
	auto after_legacy = builder
						.state ()
						.account (key.pub)
						.previous (send1->hash ())
						.representative (key.pub)
						.balance (nano::dev::constants.genesis_amount - 10)
						.link (ledger.epoch_link (nano::epoch::epoch_1))
						.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
						.work (*pool.generate (send1->hash ()))
						.build ();
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, after_legacy));

	// The same on top of the other account's state block, which is its head
	auto after_state = builder
					   .state ()
					   .account (key.pub)
					   .previous (send2->hash ())
					   .representative (key.pub)
					   .balance (nano::dev::constants.genesis_amount - 11)
					   .link (ledger.epoch_link (nano::epoch::epoch_1))
					   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					   .work (*pool.generate (send2->hash ()))
					   .build ();
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, after_state));

	// An upgrade on top of an earlier state block of its own account is a fork as before
	auto fork_state = builder
					  .state ()
					  .account (key.pub)
					  .previous (open->hash ())
					  .representative (key.pub)
					  .balance (10)
					  .link (ledger.epoch_link (nano::epoch::epoch_1))
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (*pool.generate (open->hash ()))
					  .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork_state));

	// So is one on top of an earlier legacy send of its own account
	auto fork_legacy = builder
					   .state ()
					   .account (nano::dev::genesis_key.pub)
					   .previous (send1->hash ())
					   .representative (nano::dev::genesis_key.pub)
					   .balance (nano::dev::constants.genesis_amount - 10)
					   .link (ledger.epoch_link (nano::epoch::epoch_1))
					   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					   .work (*pool.generate (send1->hash ()))
					   .build ();
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork_legacy));
}

/*
 * A state block of an account that is not open yet cannot follow a previous block that is in the ledger, since that block belongs to another account, so it is in the wrong position
 * A previous block that is not in the ledger may be one of the account's own that has not arrived, and a pruned one no longer tells whose it was, so such blocks wait as before
 * The blocks are signed by their account and carry enough work, their previous block is the only thing wrong with them
 */
TEST (ledger, state_predecessor_other_account_open)
{
	auto ctx = nano::test::ledger_empty (nano::ledger_options{ .enable_pruning = true, .enable_topo_index = false });
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto transaction = ledger.tx_begin_write ();
	nano::keypair key;
	nano::block_builder builder;

	// Three sends to an account that stays unopened, the first of them cemented and pruned
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 3)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	auto send3 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send2->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 7)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send2->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send3));
	ASSERT_FALSE (ledger.cement (transaction, send1->hash ()).empty ());
	ASSERT_EQ (1, ledger.pruning_action (transaction, send1->hash (), /* batch size */ 1));
	ASSERT_FALSE (ledger.any.block_exists (transaction, send1->hash ()));
	ASSERT_TRUE (ledger.any.block_exists_or_pruned (transaction, send1->hash ()));

	// A block of the unopened account on top of the other account's second send, which is in the ledger
	auto after_other = builder
					   .state ()
					   .account (key.pub)
					   .previous (send2->hash ())
					   .representative (key.pub)
					   .balance (4)
					   .link (send3->hash ())
					   .sign (key.prv, key.pub)
					   .work (*pool.generate (send2->hash ()))
					   .build ();
	ASSERT_EQ (nano::block_status::block_position, ledger.process (transaction, after_other));

	// The same on top of the pruned send waits, since nothing tells whose block that was
	auto after_pruned = builder
						.state ()
						.account (key.pub)
						.previous (send1->hash ())
						.representative (key.pub)
						.balance (4)
						.link (send3->hash ())
						.sign (key.prv, key.pub)
						.work (*pool.generate (send1->hash ()))
						.build ();
	ASSERT_EQ (nano::block_status::gap_previous, ledger.process (transaction, after_pruned));

	// The account's own second block waits for its first, which is not in the ledger yet
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (2)
				.link (send2->hash ())
				.sign (key.prv, key.pub)
				.work (*pool.generate (key.pub))
				.build ();
	auto receive = builder
				   .state ()
				   .account (key.pub)
				   .previous (open->hash ())
				   .representative (key.pub)
				   .balance (6)
				   .link (send3->hash ())
				   .sign (key.prv, key.pub)
				   .work (*pool.generate (open->hash ()))
				   .build ();
	ASSERT_EQ (nano::block_status::gap_previous, ledger.process (transaction, receive));

	// None of them was written, the account is still unopened
	ASSERT_FALSE (ledger.any.account_get (transaction, key.pub));

	// With its first block in the ledger the second follows it
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive));
}

/*
 * A rollback is counted once, as rolled back or as failed, also when a dependent in another account is rolled back through a nested call
 */
TEST (ledger, rollback_counted_once)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & store = ctx.store ();
	auto & pool = ctx.pool ();
	auto & stats = ctx.stats ();
	auto transaction = ledger.tx_begin_write ();

	// A send received by an open block, so rolling back the send first rolls back the open block through a nested call
	nano::keypair key;
	nano::block_builder builder;
	auto send = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 1)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (1)
				.link (send->hash ())
				.sign (key.prv, key.pub)
				.work (*pool.generate (key.pub))
				.build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));

	// Both blocks go, counted as one rollback
	std::deque<std::shared_ptr<nano::block>> list;
	ASSERT_FALSE (ledger.rollback (transaction, send->hash (), list));
	ASSERT_EQ (2, list.size ());
	ASSERT_EQ (1, stats.count (nano::stat::type::ledger, nano::stat::detail::rollback));
	ASSERT_EQ (0, stats.count (nano::stat::type::ledger, nano::stat::detail::rollback_failed));

	// Processed again with the open block cemented through its account's confirmation height, the nested call fails and the rollback is counted once as failed
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));
	store.confirmation_height.put (transaction, key.pub, { 1, open->hash () });
	ASSERT_TRUE (ledger.rollback (transaction, send->hash ()));
	ASSERT_EQ (1, stats.count (nano::stat::type::ledger, nano::stat::detail::rollback));
	ASSERT_EQ (1, stats.count (nano::stat::type::ledger, nano::stat::detail::rollback_failed));
}

/*
 * Processing counts every outcome under its own detail: a missing previous block, a missing source, a new block, a bad signature, a block already in the ledger and a fork
 */
TEST (ledger, process_outcomes_counted)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto & stats = ctx.stats ();
	auto transaction = ledger.tx_begin_write ();

	// Two sends from genesis, the open block receiving the first, and a fork of the first
	nano::keypair key;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 2)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	auto open = builder
				.state ()
				.account (key.pub)
				.previous (0)
				.representative (key.pub)
				.balance (1)
				.link (send1->hash ())
				.sign (key.prv, key.pub)
				.work (*pool.generate (key.pub))
				.build ();
	auto fork = builder
				.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - 3)
				.link (key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*pool.generate (nano::dev::genesis->hash ()))
				.build ();

	// Ahead of the first send, the second send misses its previous block and the open block its source
	ASSERT_EQ (nano::block_status::gap_previous, ledger.process (transaction, send2));
	ASSERT_EQ (nano::block_status::gap_source, ledger.process (transaction, open));

	// Once the first send is in, the second send with a corrupted signature is refused, the first is old the second time, and another block on its predecessor is a fork
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	send2->signature.bytes[0] ^= 1;
	ASSERT_EQ (nano::block_status::bad_signature, ledger.process (transaction, send2));
	ASSERT_EQ (nano::block_status::old, ledger.process (transaction, send1));
	ASSERT_EQ (nano::block_status::fork, ledger.process (transaction, fork));

	// Each outcome is counted once
	ASSERT_EQ (1, stats.count (nano::stat::type::ledger, nano::stat::detail::gap_previous));
	ASSERT_EQ (1, stats.count (nano::stat::type::ledger, nano::stat::detail::gap_source));
	ASSERT_EQ (1, stats.count (nano::stat::type::ledger, nano::stat::detail::progress));
	ASSERT_EQ (1, stats.count (nano::stat::type::ledger, nano::stat::detail::bad_signature));
	ASSERT_EQ (1, stats.count (nano::stat::type::ledger, nano::stat::detail::old));
	ASSERT_EQ (1, stats.count (nano::stat::type::ledger, nano::stat::detail::fork));
}

/*
 * Cementing counts the blocks it cements: a block and the uncemented block below it count as two, and cementing them again counts nothing
 */
TEST (ledger, cemented_blocks_counted)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	auto & pool = ctx.pool ();
	auto & stats = ctx.stats ();
	auto transaction = ledger.tx_begin_write ();

	// Two sends on top of genesis, neither cemented
	nano::keypair key;
	nano::block_builder builder;
	auto send1 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (nano::dev::genesis->hash ()))
				 .build ();
	auto send2 = builder
				 .state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (send1->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (nano::dev::constants.genesis_amount - 2)
				 .link (key.pub)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*pool.generate (send1->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
	ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));

	// Cementing the second send cements the first along with it, and both are counted
	ASSERT_EQ (2, ledger.cement (transaction, send2->hash ()).size ());
	ASSERT_EQ (2, stats.count (nano::stat::type::ledger, nano::stat::detail::cemented));

	// Nothing is left to cement the second time, so the count stays
	ASSERT_TRUE (ledger.cement (transaction, send2->hash ()).empty ());
	ASSERT_EQ (2, stats.count (nano::stat::type::ledger, nano::stat::detail::cemented));
}

/*
 * ledger::could_be_epoch judges a block by itself alone: a state block could be an epoch block when its link reads like an epoch link, whatever its other fields say
 * A state block with any other link never is one, nor is a block of another type
 */
TEST (ledger, could_be_epoch)
{
	nano::keypair key;
	nano::block_builder builder;
	auto const epoch_link = nano::dev::constants.epochs.link (nano::epoch::epoch_1);

	// A state block with the given link, on a block nobody has
	auto const state = [&builder, &key] (nano::link const & link) {
		return builder
		.state ()
		.account (key.pub)
		.previous (1)
		.representative (key.pub)
		.balance (1)
		.link (link)
		.sign (key.prv, key.pub)
		.work (0)
		.build ();
	};

	// The link of a released epoch and one that reads like it
	ASSERT_TRUE (nano::ledger::could_be_epoch (*state (epoch_link)));
	ASSERT_TRUE (nano::ledger::could_be_epoch (*state (nano::link{ "epoch v99 block" })));

	// A send, a receive and a change carry an account, a block hash and nothing in their link
	ASSERT_FALSE (nano::ledger::could_be_epoch (*state (key.pub)));
	ASSERT_FALSE (nano::ledger::could_be_epoch (*state (nano::dev::genesis->hash ())));
	ASSERT_FALSE (nano::ledger::could_be_epoch (*state (0)));

	// A legacy send is not one even when it goes to the account that an epoch link spells
	auto const send = builder
					  .send ()
					  .previous (1)
					  .destination (epoch_link.as_account ())
					  .balance (1)
					  .sign (key.prv, key.pub)
					  .work (0)
					  .build ();
	ASSERT_FALSE (nano::ledger::could_be_epoch (*send));
}
