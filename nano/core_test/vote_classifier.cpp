#include <nano/lib/files.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/vote_classifier.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/vote.hpp>
#include <nano/test_common/chains.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

/*
 * The context carries the vote together with the source and channel it arrived with
 */
TEST (vote_classifier, carries_origin)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// Any vote and any peer channel will do, the classifier only passes them through
	auto const vote = nano::test::make_vote (nano::dev::genesis_key, { nano::dev::genesis });
	auto const channel = nano::test::fake_channel (node);

	// A rebroadcast vote keeps its channel and its source
	auto const context = node.vote_classifier.classify (vote, nano::vote_source::rebroadcast, channel);
	ASSERT_EQ (vote, context.vote);
	ASSERT_EQ (channel, context.channel);
	ASSERT_EQ (nano::vote_source::rebroadcast, context.source);

	// A vote replayed from the vote cache comes without a channel
	auto const cached = node.vote_classifier.classify (vote, nano::vote_source::cache);
	ASSERT_EQ (vote, cached.vote);
	ASSERT_EQ (nullptr, cached.channel);
	ASSERT_EQ (nano::vote_source::cache, cached.source);
}

/*
 * The context holds the representative's ledger weight and the tier that weight earns against the trended online stake
 */
TEST (vote_classifier, weight_and_tier)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// Twice the principal minimum puts a representative in the lowest tier, genesis keeps the rest of the supply
	auto const amount = node.minimum_principal_weight () * 2;
	auto const rep = nano::test::setup_rep (system, node, amount);

	// The funded representative gets exactly the amount delegated to it, and its tier right away without waiting for the background tier refresh
	auto const funded = node.vote_classifier.classify (nano::test::make_vote (rep, { nano::dev::genesis }), nano::vote_source::live);
	ASSERT_EQ (amount, funded.weight);
	ASSERT_EQ (nano::rep_tier::tier_1, funded.tier);

	// Genesis lost that amount to the funded representative
	auto const genesis = node.vote_classifier.classify (nano::test::make_vote (nano::dev::genesis_key, { nano::dev::genesis }), nano::vote_source::live);
	ASSERT_EQ (nano::dev::constants.genesis_amount - amount, genesis.weight);
	ASSERT_EQ (nano::rep_tier::tier_3, genesis.tier);

	// An account nobody delegated to has neither weight nor tier
	nano::keypair unfunded;
	auto const nobody = node.vote_classifier.classify (nano::test::make_vote (unfunded, { nano::dev::genesis }), nano::vote_source::live);
	ASSERT_EQ (0, nobody.weight);
	ASSERT_EQ (nano::rep_tier::none, nobody.tier);
}

/*
 * A representative is principal only with weight strictly above the principal minimum, which is exactly where it gains a tier
 */
TEST (vote_classifier, principal_minimum)
{
	nano::test::system system;

	// Apply the real principal rule instead of the dev default that counts every representative
	nano::node_flags flags;
	flags.all_reps_principal = false;
	auto & node = *system.add_node (flags);

	// One representative sits exactly at the minimum, another one raw above it
	auto const minimum = node.minimum_principal_weight ();
	auto const at_minimum = nano::test::setup_rep (system, node, minimum);
	auto const above_minimum = nano::test::setup_rep (system, node, minimum + 1);
	nano::keypair unfunded;

	// Nothing votes, so the online stake the minimum derives from stays put
	ASSERT_EQ (minimum, node.minimum_principal_weight ());

	// Classifies a live vote of the representative
	auto const classify = [&node] (nano::keypair const & rep) {
		return node.vote_classifier.classify (nano::test::make_vote (rep, { nano::dev::genesis }), nano::vote_source::live);
	};

	// Exactly the minimum is not enough, for principal status or for a tier
	ASSERT_EQ (minimum, classify (at_minimum).weight);
	ASSERT_FALSE (classify (at_minimum).principal);
	ASSERT_EQ (nano::rep_tier::none, classify (at_minimum).tier);

	// One raw above the minimum earns both
	ASSERT_EQ (minimum + 1, classify (above_minimum).weight);
	ASSERT_TRUE (classify (above_minimum).principal);
	ASSERT_EQ (nano::rep_tier::tier_1, classify (above_minimum).tier);

	// No weight is never principal, the whole remaining supply always is
	ASSERT_FALSE (classify (unfunded).principal);
	ASSERT_TRUE (classify (nano::dev::genesis_key).principal);
}

/*
 * With every representative counted as principal, a representative without weight is principal too, its weight and tier untouched
 */
TEST (vote_classifier, all_reps_principal)
{
	nano::test::system system;

	// Set the flag explicitly rather than relying on the dev default
	nano::node_flags flags;
	flags.all_reps_principal = true;
	auto & node = *system.add_node (flags);

	// An account nobody delegated to
	nano::keypair unfunded;
	auto const context = node.vote_classifier.classify (nano::test::make_vote (unfunded, { nano::dev::genesis }), nano::vote_source::live);

	// The flag makes it principal
	ASSERT_TRUE (context.principal);

	// But it still reports the real weight and tier
	ASSERT_EQ (0, context.weight);
	ASSERT_EQ (nano::rep_tier::none, context.tier);
}

/*
 * Below the bootstrap height the classifier takes a representative's preconfigured bootstrap weight, and judges its principal status and tier by that weight
 */
TEST (vote_classifier, bootstrap_weight)
{
	nano::test::system system;

	// Apply the real principal rule, so the bootstrap weight has to earn the principal status
	nano::node_flags flags;
	flags.all_reps_principal = false;

	// Never started, so no background thread reads the bootstrap table while the test fills it
	auto node = std::make_shared<nano::node> (system.get_available_port (), nano::unique_path (), system.work, flags);
	system.register_node (node);

	// Keep the ledger below the bootstrap height and preconfigure a representative just above the principal minimum
	nano::keypair rep;
	auto const weight = node->minimum_principal_weight () + 1;
	node->ledger.bootstrap_weights.max_blocks = node->ledger.block_count () + 1;
	node->ledger.bootstrap_weights.representatives[rep.pub] = weight;

	// The preconfigured representative gets its bootstrap weight, which makes it principal with the lowest tier
	auto const bootstrapped = node->vote_classifier.classify (nano::test::make_vote (rep, { nano::dev::genesis }), nano::vote_source::live);
	ASSERT_EQ (weight, bootstrapped.weight);
	ASSERT_TRUE (bootstrapped.principal);
	ASSERT_EQ (nano::rep_tier::tier_1, bootstrapped.tier);

	// The ledger's own weight does not count until the bootstrap height is reached, not even for genesis
	auto const genesis = node->vote_classifier.classify (nano::test::make_vote (nano::dev::genesis_key, { nano::dev::genesis }), nano::vote_source::live);
	ASSERT_EQ (0, genesis.weight);
	ASSERT_FALSE (genesis.principal);
	ASSERT_EQ (nano::rep_tier::none, genesis.tier);
}
