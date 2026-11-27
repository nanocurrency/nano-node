#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/node/vote_replier.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/voting_policy.hpp>
#include <nano/test_common/ledger_context.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

namespace
{
// A send from genesis that is not yet confirmed, paying the given amount to its own new key
std::shared_ptr<nano::block> make_genesis_send (nano::work_pool & pool, nano::uint128_t amount)
{
	nano::block_builder builder;
	return builder.state ()
	.account (nano::dev::genesis_key.pub)
	.previous (nano::dev::genesis->hash ())
	.representative (nano::dev::genesis_key.pub)
	.balance (nano::dev::constants.genesis_amount - amount)
	.link (nano::keypair{}.pub)
	.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
	.work (*pool.generate (nano::dev::genesis->hash ()))
	.build ();
}
}

/*
 * A request for a block this node knows nothing about, at a root where it holds nothing, is answered with neither a block nor a vote
 */
TEST (vote_reply_handler, unknown_block)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	nano::voting_policy policy{ ledger };
	nano::vote_reply_handler handler{ ledger, policy };

	// Neither the hash nor the root exists in the ledger
	nano::block_hash const hash{ 1 };
	nano::root const root{ 2 };
	auto const answers = handler.handle (ledger.tx_begin_read (), { { hash, root } });

	// The answer names the requested block and holds nothing else
	ASSERT_EQ (1, answers.size ());
	ASSERT_EQ (hash, answers[0].hash);
	ASSERT_EQ (nullptr, answers[0].block);
	ASSERT_FALSE (answers[0].permit);
}

/*
 * A cemented block is answered with this node's final vote for it
 */
TEST (vote_reply_handler, cemented_block)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	nano::voting_policy policy{ ledger };
	nano::vote_reply_handler handler{ ledger, policy };

	// Genesis is cemented from the start
	auto const answers = handler.handle (ledger.tx_begin_read (), { { nano::dev::genesis->hash (), nano::dev::genesis->root () } });

	// The held block is answered by a final vote for it
	ASSERT_EQ (1, answers.size ());
	ASSERT_EQ (nano::dev::genesis->hash (), answers[0].hash);
	ASSERT_NE (nullptr, answers[0].block);
	ASSERT_EQ (nano::dev::genesis->hash (), answers[0].block->hash ());
	auto const & permit = answers[0].permit.value ();
	ASSERT_EQ (nano::vote_type::final, permit.type ());
	ASSERT_EQ (nano::dev::genesis->hash (), permit.hash ());
	ASSERT_EQ (nano::dev::genesis->qualified_root (), permit.qualified_root ());
}

/*
 * A held block that is neither cemented nor finally voted for gets no vote, though the answer still reports the block as held
 */
TEST (vote_reply_handler, no_final_vote)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	nano::voting_policy policy{ ledger };
	nano::vote_reply_handler handler{ ledger, policy };

	// An unconfirmed send without a final vote record
	auto send = make_genesis_send (ctx.pool (), 100);
	ASSERT_EQ (nano::block_status::progress, ledger.process (ledger.tx_begin_write (), send));

	auto const answers = handler.handle (ledger.tx_begin_read (), { { send->hash (), send->root () } });

	// Held, without a vote
	ASSERT_EQ (1, answers.size ());
	ASSERT_NE (nullptr, answers[0].block);
	ASSERT_EQ (send->hash (), answers[0].block->hash ());
	ASSERT_FALSE (answers[0].permit);
}

/*
 * A request naming a fork this node does not have is answered for the block it holds at the same root, with its final vote for that block
 */
TEST (vote_reply_handler, fork_at_root)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	nano::voting_policy policy{ ledger };
	nano::vote_reply_handler handler{ ledger, policy };

	// Two sends at the same root, only the first one in the ledger and finally voted for
	auto held = make_genesis_send (ctx.pool (), 100);
	auto fork = make_genesis_send (ctx.pool (), 200);
	ASSERT_EQ (held->root (), fork->root ());
	{
		auto transaction = ledger.tx_begin_write ();
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, held));
		ASSERT_TRUE (policy.vote_final (transaction, *held));
	}

	auto const answers = handler.handle (ledger.tx_begin_read (), { { fork->hash (), fork->root () } });

	// The answer names the fork, but the block and the vote are the held send's
	ASSERT_EQ (1, answers.size ());
	ASSERT_EQ (fork->hash (), answers[0].hash);
	ASSERT_NE (nullptr, answers[0].block);
	ASSERT_EQ (held->hash (), answers[0].block->hash ());
	auto const & permit = answers[0].permit.value ();
	ASSERT_EQ (nano::vote_type::final, permit.type ());
	ASSERT_EQ (held->hash (), permit.hash ());
}

/*
 * A request whose hash and root name two different held blocks is answered for the block the hash names, at that block's own root: a known hash takes precedence over the root
 */
TEST (vote_reply_handler, hash_before_root)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	nano::voting_policy policy{ ledger };
	nano::vote_reply_handler handler{ ledger, policy };

	// A send on top of genesis, so the genesis hash is the send's root
	auto send = make_genesis_send (ctx.pool (), 100);
	ASSERT_EQ (nano::block_status::progress, ledger.process (ledger.tx_begin_write (), send));
	ASSERT_EQ (nano::root{ nano::dev::genesis->hash () }, send->root ());

	// The request names genesis by hash but gives the send's root
	auto const answers = handler.handle (ledger.tx_begin_read (), { { nano::dev::genesis->hash (), send->root () } });

	// Genesis answers, with the final vote for its own root rather than the requested one
	ASSERT_EQ (1, answers.size ());
	ASSERT_NE (nullptr, answers[0].block);
	ASSERT_EQ (nano::dev::genesis->hash (), answers[0].block->hash ());
	auto const & permit = answers[0].permit.value ();
	ASSERT_EQ (nano::dev::genesis->hash (), permit.hash ());
	ASSERT_EQ (nano::dev::genesis->qualified_root (), permit.qualified_root ());
}

/*
 * Answers come back one per requested block and in the order of the request, whatever each of them holds
 */
TEST (vote_reply_handler, request_order)
{
	auto ctx = nano::test::ledger_empty ();
	auto & ledger = ctx.ledger ();
	nano::voting_policy policy{ ledger };
	nano::vote_reply_handler handler{ ledger, policy };

	// An unconfirmed send, an unknown block and the cemented genesis
	auto send = make_genesis_send (ctx.pool (), 100);
	ASSERT_EQ (nano::block_status::progress, ledger.process (ledger.tx_begin_write (), send));
	nano::block_hash const unknown{ 1 };

	auto const answers = handler.handle (ledger.tx_begin_read (), { { send->hash (), send->root () }, { unknown, nano::root{ 2 } }, { nano::dev::genesis->hash (), nano::dev::genesis->root () } });

	// Each answer sits where its request entry did
	ASSERT_EQ (3, answers.size ());
	ASSERT_EQ (send->hash (), answers[0].hash);
	ASSERT_NE (nullptr, answers[0].block);
	ASSERT_FALSE (answers[0].permit);
	ASSERT_EQ (unknown, answers[1].hash);
	ASSERT_EQ (nullptr, answers[1].block);
	ASSERT_FALSE (answers[1].permit);
	ASSERT_EQ (nano::dev::genesis->hash (), answers[2].hash);
	ASSERT_EQ (nano::dev::genesis->hash (), answers[2].permit.value ().hash ());
}
