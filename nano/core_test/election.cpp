#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/messages/confirm.hpp>
#include <nano/node/active_elections.hpp>
#include <nano/node/backlog_scan.hpp>
#include <nano/node/election.hpp>
#include <nano/node/network.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/online_reps.hpp>
#include <nano/node/repcrawler.hpp>
#include <nano/node/scheduler/component.hpp>
#include <nano/node/scheduler/priority.hpp>
#include <nano/node/transport/inproc.hpp>
#include <nano/node/vote_cache.hpp>
#include <nano/node/vote_router.hpp>
#include <nano/node/wallet.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/vote.hpp>
#include <nano/test_common/chains.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>

using namespace std::chrono_literals;

TEST (election, construction)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto election = std::make_shared<nano::election> (
	node, nano::dev::genesis, nano::election_behavior::priority, 0, [] (auto const &) {});
}

// Ticking an active election broadcasts a vote for the current winner via the vote generator
TEST (election, tick_broadcast_vote)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv); // Local representative that can vote
	auto election = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 42);
	ASSERT_TRUE (election->transition_active ());
	auto const now = std::chrono::steady_clock::now ();
	election->tick (now);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::election, nano::stat::detail::broadcast_vote_normal));
	// Vote broadcasts are paced, an immediate second tick does not vote again
	election->tick (now);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::election, nano::stat::detail::broadcast_vote_normal));
}

// A confirmed election broadcasts a final vote
TEST (election, broadcast_vote_final)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv); // Local representative that can vote
	auto election = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 42);
	ASSERT_TRUE (election->transition_active ());
	election->force_confirm ();
	election->broadcast_vote ();
	ASSERT_EQ (1, node.stats.count (nano::stat::type::election, nano::stat::detail::broadcast_vote_final));
}

// Confirmation seals the record: a later vote is answered as late and leaves the ballot untouched
TEST (election, sealed_after_confirmation)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto election = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 42);
	election->force_confirm ();
	ASSERT_TRUE (election->confirmed ());
	ASSERT_EQ (nano::vote_code::late, election->vote (nano::dev::genesis_key.pub, nano::vote::timestamp_final, nano::dev::genesis->hash (), nano::vote_source::live));
	ASSERT_EQ (0, election->voter_count ());
	// A repeated confirmation attempt is a no-op
	election->force_confirm ();
	ASSERT_EQ (1, node.stats.count (nano::stat::type::election, nano::stat::detail::confirm_once));
}

// Cancellation seals the record: even a final vote carrying quorum weight is answered as indeterminate and cannot resurrect the election
TEST (election, sealed_after_cancellation)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto election = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 42);
	ASSERT_EQ (nano::election_state::cancelled, election->cancel ().current);
	ASSERT_EQ (nano::vote_code::indeterminate, election->vote (nano::dev::genesis_key.pub, nano::vote::timestamp_final, nano::dev::genesis->hash (), nano::vote_source::live));
	ASSERT_FALSE (election->confirmed ());
	ASSERT_EQ (nano::election_state::cancelled, election->state ());
	ASSERT_EQ (0, election->voter_count ());
	// Even a direct confirmation attempt cannot resurrect the sealed record
	election->force_confirm ();
	ASSERT_FALSE (election->confirmed ());
	ASSERT_EQ (nano::election_state::cancelled, election->state ());
}

// Expiry seals the record like cancellation: late votes are answered as indeterminate and cannot resurrect the election
TEST (election, sealed_after_expiry)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto election = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 42);
	// Tick past the time to live so the election expires
	auto const actions = election->tick (std::chrono::steady_clock::now () + 10min);
	ASSERT_TRUE (actions.cleanup);
	ASSERT_TRUE (election->failed ());
	ASSERT_EQ (nano::vote_code::indeterminate, election->vote (nano::dev::genesis_key.pub, nano::vote::timestamp_final, nano::dev::genesis->hash (), nano::vote_source::live));
	ASSERT_FALSE (election->confirmed ());
	ASSERT_TRUE (election->failed ());
	ASSERT_EQ (0, election->voter_count ());
}

// A sealed election never moves again: cancellation, activation, confirmation and ticks leave every sealed state as it is
TEST (election, sealed_state_transitions)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto make_election = [&node] () {
		return std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 42);
	};

	// Confirmed stays confirmed, a tick only asks for its cleanup
	auto confirmed = make_election ();
	confirmed->force_confirm ();
	ASSERT_EQ (nano::election_state::confirmed, confirmed->state ());
	auto transition = confirmed->cancel ();
	ASSERT_EQ (nano::election_state::confirmed, transition.previous);
	ASSERT_EQ (nano::election_state::confirmed, transition.current);
	ASSERT_FALSE (confirmed->transition_active ());
	ASSERT_TRUE (confirmed->tick (std::chrono::steady_clock::now ()).cleanup);
	ASSERT_EQ (nano::election_state::confirmed, confirmed->state ());
	ASSERT_TRUE (confirmed->confirmed ());

	// Expired unconfirmed stays expired
	auto expired = make_election ();
	ASSERT_TRUE (expired->tick (std::chrono::steady_clock::now () + 10min).cleanup);
	ASSERT_EQ (nano::election_state::expired_unconfirmed, expired->state ());
	transition = expired->cancel ();
	ASSERT_EQ (nano::election_state::expired_unconfirmed, transition.previous);
	ASSERT_EQ (nano::election_state::expired_unconfirmed, transition.current);
	ASSERT_FALSE (expired->transition_active ());
	expired->force_confirm ();
	ASSERT_EQ (nano::election_state::expired_unconfirmed, expired->state ());

	// Cancelled stays cancelled
	auto cancelled = make_election ();
	transition = cancelled->cancel ();
	ASSERT_EQ (nano::election_state::passive, transition.previous);
	ASSERT_EQ (nano::election_state::cancelled, transition.current);
	transition = cancelled->cancel ();
	ASSERT_EQ (nano::election_state::cancelled, transition.previous);
	ASSERT_EQ (nano::election_state::cancelled, transition.current);
	ASSERT_FALSE (cancelled->transition_active ());
	cancelled->force_confirm ();
	ASSERT_EQ (nano::election_state::cancelled, cancelled->state ());
}

// A sealed election admits no further blocks
TEST (election, sealed_no_publish)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto election = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 42);
	ASSERT_EQ (nano::election_state::cancelled, election->cancel ().current);
	nano::keypair key;
	auto fork = nano::send_block_builder{}.make_block ().previous (nano::dev::genesis->hash ()).destination (key.pub).balance (0).sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub).work (0).build ();
	ASSERT_FALSE (election->publish (fork));
	ASSERT_FALSE (election->contains_block (fork->hash ()));
}

// Confirmation freezes the reported round: the status keeps the confirming tally while later votes bounce off the sealed record
TEST (election, sealed_round_frozen)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto election = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 42);
	// The vote router marks a voter online before its vote reaches an election, voting on the election directly skips it
	node.online_reps.observe (nano::dev::genesis_key.pub);
	// A final vote carrying the full genesis weight reaches final quorum and confirms on the spot
	ASSERT_EQ (nano::vote_code::vote, election->vote (nano::dev::genesis_key.pub, nano::vote::timestamp_final, nano::dev::genesis->hash (), nano::vote_source::live));
	ASSERT_TRUE (election->confirmed ());
	auto const status = election->get_status ();
	ASSERT_EQ (nano::dev::genesis->hash (), status.winner->hash ());
	ASSERT_EQ (nano::dev::constants.genesis_amount, status.tally.number ());
	ASSERT_EQ (nano::dev::constants.genesis_amount, status.final_tally.number ());
	ASSERT_EQ (1, election->voter_count ());
	// A later vote bounces off and the frozen record does not change
	nano::keypair other;
	ASSERT_EQ (nano::vote_code::late, election->vote (other.pub, nano::vote::timestamp_final, nano::dev::genesis->hash (), nano::vote_source::live));
	ASSERT_EQ (1, election->voter_count ());
	ASSERT_EQ (nano::dev::constants.genesis_amount, election->get_status ().tally.number ());
}

// The reported final tally follows the winner across a fork switch: final votes behind the displaced block are neither carried over to the new winner nor pooled into its final tally once it confirms
TEST (election, final_tally_follows_winner_switch)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.online_weight_minimum = nano::dev::constants.genesis_amount;
	node_config.backlog_scan->enable = false;
	auto & node = *system.add_node (node_config);

	// Split the weight so that only genesis can reach the quorum of two thirds: a minor rep holds a tenth of the supply and genesis keeps the rest
	auto const minor = nano::test::setup_rep (system, node, nano::dev::constants.genesis_amount / 10);
	auto const genesis_weight = node.ledger.weight (nano::dev::genesis_key.pub);
	ASSERT_LT (node.ledger.weight (minor.pub), node.online_reps.delta ());
	ASSERT_GE (genesis_weight, node.online_reps.delta ());

	// Fork the minor rep's chain so that reprocessing the winning fork never moves genesis weight; send1 enters the ledger, send2 only the election
	auto const latest = node.latest (minor.pub);
	auto const balance = node.balance (minor.pub);
	nano::state_block_builder builder;
	auto send1 = builder.make_block ()
				 .account (minor.pub)
				 .previous (latest)
				 .representative (minor.pub)
				 .balance (balance - 1)
				 .link (nano::keypair{}.pub)
				 .sign (minor.prv, minor.pub)
				 .work (*system.work.generate (latest))
				 .build ();
	auto send2 = builder.make_block ()
				 .account (minor.pub)
				 .previous (latest)
				 .representative (minor.pub)
				 .balance (balance - 1)
				 .link (nano::keypair{}.pub)
				 .sign (minor.prv, minor.pub)
				 .work (*system.work.generate (latest))
				 .build ();
	ASSERT_NE (send1->hash (), send2->hash ());
	ASSERT_TRUE (nano::test::process (node, { send1 }));
	auto const minor_weight = node.ledger.weight (minor.pub);

	auto election = std::make_shared<nano::election> (node, send1, nano::election_behavior::priority, 42);
	ASSERT_TRUE (election->publish (send2));
	ASSERT_EQ (2, election->blocks ().size ());

	// The vote router marks a voter online before its vote reaches an election, voting on the election directly skips it
	node.online_reps.observe (minor.pub);
	node.online_reps.observe (nano::dev::genesis_key.pub);

	// The minor rep commits to send1 with a final vote: send1 stays the winner with that final weight behind it, short of final quorum
	ASSERT_EQ (nano::vote_code::vote, election->vote (minor.pub, nano::vote::timestamp_final, send1->hash (), nano::vote_source::live));
	auto status = election->get_status ();
	ASSERT_EQ (send1->hash (), status.winner->hash ());
	ASSERT_EQ (minor_weight, status.tally.number ());
	ASSERT_EQ (minor_weight, status.final_tally.number ());
	ASSERT_FALSE (election->confirmed ());

	// A normal vote from genesis moves the winner to send2, which has no final votes: the final tally must not keep the minor rep's weight
	ASSERT_EQ (nano::vote_code::vote, election->vote (nano::dev::genesis_key.pub, nano::vote::timestamp_min, send2->hash (), nano::vote_source::live));
	status = election->get_status ();
	ASSERT_EQ (send2->hash (), status.winner->hash ());
	ASSERT_EQ (genesis_weight, status.tally.number ());
	ASSERT_EQ (0, status.final_tally.number ());
	ASSERT_FALSE (election->confirmed ());

	// Genesis finalizes send2: the election confirms on genesis weight alone and the frozen record reports only that, not the minor rep's final vote for send1
	ASSERT_EQ (nano::vote_code::vote, election->vote (nano::dev::genesis_key.pub, nano::vote::timestamp_final, send2->hash (), nano::vote_source::live));
	ASSERT_TRUE (election->confirmed ());
	status = election->get_status ();
	ASSERT_EQ (send2->hash (), status.winner->hash ());
	ASSERT_EQ (genesis_weight, status.tally.number ());
	ASSERT_EQ (genesis_weight, status.final_tally.number ());
}

// Only a confirmed election keeps voting after sealing, a cancelled one must not vote
TEST (election, sealed_no_broadcast_vote)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv); // Local representative that can vote
	auto election = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, 42);
	ASSERT_TRUE (election->transition_active ());
	ASSERT_EQ (nano::election_state::cancelled, election->cancel ().current);
	election->broadcast_vote ();
	ASSERT_EQ (0, node.stats.count (nano::stat::type::election, nano::stat::detail::broadcast_vote));
}

TEST (election, behavior)
{
	nano::test::system system (1);
	auto chain = nano::test::setup_chain (system, *system.nodes[0], 1, nano::dev::genesis_key, false);
	auto election = nano::test::start_election (system, *system.nodes[0], chain[0]->hash ());
	ASSERT_NE (nullptr, election);
	ASSERT_EQ (nano::election_behavior::manual, election->behavior ());
	ASSERT_EQ (nano::election_behavior::manual, election->get_extended_status ().behavior);
}

TEST (election, quorum_minimum_flip_success)
{
	nano::test::system system{};

	nano::node_config node_config = system.default_config ();
	node_config.online_weight_minimum = nano::dev::constants.genesis_amount;
	node_config.backlog_scan->enable = false;

	auto & node1 = *system.add_node (node_config);
	auto const latest_hash = nano::dev::genesis->hash ();
	nano::state_block_builder builder{};

	nano::keypair key1{};
	auto send1 = builder.make_block ()
				 .previous (latest_hash)
				 .account (nano::dev::genesis_key.pub)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (node1.online_reps.delta ())
				 .link (key1.pub)
				 .work (*system.work.generate (latest_hash))
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .build ();

	nano::keypair key2{};
	auto send2 = builder.make_block ()
				 .previous (latest_hash)
				 .account (nano::dev::genesis_key.pub)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (node1.online_reps.delta ())
				 .link (key2.pub)
				 .work (*system.work.generate (latest_hash))
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .build ();

	node1.process_active (send1);
	ASSERT_TIMELY (5s, node1.active.election (send1->qualified_root ()) != nullptr)

	node1.process_active (send2);
	std::shared_ptr<nano::election> election{};
	ASSERT_TIMELY (5s, (election = node1.active.election (send2->qualified_root ())) != nullptr)
	ASSERT_TIMELY_EQ (5s, election->blocks ().size (), 2);

	auto vote = nano::test::make_final_vote (nano::dev::genesis_key, { send2->hash () });
	ASSERT_EQ (nano::vote_code::vote, node1.vote_router.vote (vote).at (send2->hash ()));

	ASSERT_TIMELY (5s, election->confirmed ());
	auto const winner = election->winner ();
	ASSERT_NE (nullptr, winner);
	ASSERT_EQ (*winner, *send2);
}

TEST (election, quorum_minimum_flip_fail)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.online_weight_minimum = nano::dev::constants.genesis_amount;
	node_config.backlog_scan->enable = false;
	auto & node = *system.add_node (node_config);
	nano::state_block_builder builder;

	auto send1 = builder.make_block ()
				 .previous (nano::dev::genesis->hash ())
				 .account (nano::dev::genesis_key.pub)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (node.online_reps.delta () - 1)
				 .link (nano::keypair{}.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .build ();

	auto send2 = builder.make_block ()
				 .previous (nano::dev::genesis->hash ())
				 .account (nano::dev::genesis_key.pub)
				 .representative (nano::dev::genesis_key.pub)
				 .balance (node.online_reps.delta () - 1)
				 .link (nano::keypair{}.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .build ();

	// process send1 and wait until its election appears
	node.process_active (send1);
	ASSERT_TIMELY (5s, node.active.election (send1->qualified_root ()))

	// process send2 and wait until it is added to the existing election
	node.process_active (send2);
	std::shared_ptr<nano::election> election;
	ASSERT_TIMELY (5s, election = node.active.election (send2->qualified_root ()))
	ASSERT_TIMELY_EQ (5s, election->blocks ().size (), 2);

	// genesis generates a final vote for send2 but it should not be enough to reach quorum due to the online_weight_minimum being so high
	auto vote = nano::test::make_final_vote (nano::dev::genesis_key, { send2->hash () });
	ASSERT_EQ (nano::vote_code::vote, node.vote_router.vote (vote).at (send2->hash ()));

	// give the election some time before asserting it is not confirmed so that in case
	// it would be wrongfully confirmed, have that immediately fail instead of race
	WAIT (1s);
	ASSERT_FALSE (election->confirmed ());
	ASSERT_FALSE (node.block_confirmed (send2->hash ()));
}

// This test ensures blocks can be confirmed precisely at the quorum minimum
TEST (election, quorum_minimum_confirm_success)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.online_weight_minimum = nano::dev::constants.genesis_amount;
	node_config.backlog_scan->enable = false;
	auto & node1 = *system.add_node (node_config);
	nano::keypair key1;
	nano::block_builder builder;
	auto send1 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (node1.online_reps.delta ()) // Only minimum quorum remains
				 .link (key1.pub)
				 .work (0)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .build ();
	node1.work_generate_blocking (*send1);

	nano::test::process (node1, { send1 });
	auto election = nano::test::start_election (system, node1, send1->hash ());
	ASSERT_NE (nullptr, election);
	ASSERT_EQ (1, election->blocks ().size ());

	auto vote = nano::test::make_final_vote (nano::dev::genesis_key, { send1->hash () });
	ASSERT_EQ (nano::vote_code::vote, node1.vote_router.vote (vote).at (send1->hash ()));
	ASSERT_NE (nullptr, node1.block (send1->hash ()));
	ASSERT_TIMELY (5s, election->confirmed ());
}

// checks that block cannot be confirmed if there is no enough votes to reach quorum
TEST (election, quorum_minimum_confirm_fail)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.online_weight_minimum = nano::dev::constants.genesis_amount;
	node_config.backlog_scan->enable = false;
	auto & node1 = *system.add_node (node_config);

	nano::block_builder builder;
	auto send1 = builder.state ()
				 .account (nano::dev::genesis_key.pub)
				 .previous (nano::dev::genesis->hash ())
				 .representative (nano::dev::genesis_key.pub)
				 .balance (node1.online_reps.delta () - 1)
				 .link (nano::keypair{}.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .build ();

	nano::test::process (node1, { send1 });
	auto election = nano::test::start_election (system, node1, send1->hash ());
	ASSERT_NE (nullptr, election);
	ASSERT_EQ (1, election->blocks ().size ());

	auto vote = nano::test::make_final_vote (nano::dev::genesis_key, { send1->hash () });
	ASSERT_EQ (nano::vote_code::vote, node1.vote_router.vote (vote).at (send1->hash ()));

	// give the election a chance to confirm
	WAIT (1s);

	// it should not confirm because there should not be enough quorum
	ASSERT_TRUE (node1.block (send1->hash ()));
	ASSERT_FALSE (election->confirmed ());
}

// FIXME: this test fails on rare occasions. It needs a review.
TEST (election, quorum_minimum_update_weight_before_quorum_checks)
{
	nano::test::system system;

	nano::node_config node_config = system.default_config ();
	node_config.backlog_scan->enable = false;

	auto & node1 = *system.add_node (node_config);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);

	nano::keypair key1;
	nano::send_block_builder builder;
	auto const amount = ((nano::uint256_t (node_config.online_weight_minimum.number ()) * node_config.network_params.election.quorum_percent) / 100).convert_to<nano::uint128_t> () - 1;

	auto const latest = node1.latest (nano::dev::genesis_key.pub);
	auto const send1 = builder.make_block ()
					   .previous (latest)
					   .destination (key1.pub)
					   .balance (amount)
					   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					   .work (*system.work.generate (latest))
					   .build ();
	node1.process_active (send1);
	ASSERT_TIMELY (5s, node1.block (send1->hash ()) != nullptr);

	auto const open1 = nano::open_block_builder{}.make_block ().account (key1.pub).source (send1->hash ()).representative (key1.pub).sign (key1.prv, key1.pub).work (*system.work.generate (key1.pub)).build ();
	ASSERT_EQ (nano::block_status::progress, node1.process (open1));

	nano::keypair key2;
	auto const send2 = builder.make_block ()
					   .previous (open1->hash ())
					   .destination (key2.pub)
					   .balance (3)
					   .sign (key1.prv, key1.pub)
					   .work (*system.work.generate (open1->hash ()))
					   .build ();
	ASSERT_EQ (nano::block_status::progress, node1.process (send2));
	ASSERT_TIMELY_EQ (5s, node1.ledger.block_count (), 4);

	node_config.peering_port = system.get_available_port ();
	auto & node2 = *system.add_node (node_config);

	system.wallet (1)->insert_adhoc (key1.prv);
	ASSERT_TIMELY_EQ (10s, node2.ledger.block_count (), 4);

	std::shared_ptr<nano::election> election;
	ASSERT_TIMELY (5s, (election = node1.active.election (send1->qualified_root ())) != nullptr);
	ASSERT_EQ (1, election->blocks ().size ());

	auto vote1 = nano::test::make_final_vote (nano::dev::genesis_key, { send1->hash () });
	ASSERT_EQ (nano::vote_code::vote, node1.vote_router.vote (vote1).at (send1->hash ()));

	auto channel = node1.network.find_node_id (node2.get_node_id ());
	ASSERT_NE (channel, nullptr);

	auto vote2 = nano::test::make_final_vote (key1, { send1->hash () });
	node1.rep_crawler.force_process (vote2, channel);

	ASSERT_FALSE (election->confirmed ());

	// Modify online_m for online_reps to more than is available, this checks that voting below updates it to current online reps.
	node1.online_reps.force_online_weight (node_config.online_weight_minimum.number () + 20);
	ASSERT_EQ (nano::vote_code::vote, node1.vote_router.vote (vote2).at (send1->hash ()));
	ASSERT_TIMELY (5s, election->confirmed ());
	ASSERT_NE (nullptr, node1.block (send1->hash ()));
}

TEST (election, continuous_voting)
{
	nano::test::system system{};
	auto & node1 = *system.add_node ();
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);

	// We want genesis to have just enough voting weight to be a principal rep, but not enough to confirm blocks on their own
	nano::keypair key1{};
	nano::send_block_builder builder{};
	auto send1 = builder.make_block ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (key1.pub)
				 .balance (node1.balance (nano::dev::genesis_key.pub) / 10 * 1)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();

	ASSERT_TRUE (nano::test::process (node1, { send1 }));
	nano::test::confirm (node1.ledger, send1);

	node1.stats.clear ();

	// Create a block that should be staying in AEC but not get confirmed
	auto send2 = builder.make_block ()
				 .previous (send1->hash ())
				 .destination (key1.pub)
				 .balance (node1.balance (nano::dev::genesis_key.pub) - 1)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (send1->hash ()))
				 .build ();

	ASSERT_TRUE (nano::test::process (node1, { send2 }));
	ASSERT_TIMELY (5s, node1.active.active (*send2));

	// Ensure votes are broadcasted in continuous manner
	ASSERT_TIMELY (5s, node1.stats.count (nano::stat::type::election, nano::stat::detail::broadcast_vote) >= 5);
}

namespace
{
// Election filled to capacity with forks, one of them evicted by an incoming fork backed by cached rep weight
struct eviction_fixture
{
	std::shared_ptr<nano::election> election;
	std::vector<std::shared_ptr<nano::block>> forks; // The ten original forks, election started on forks[0]
	std::shared_ptr<nano::block> fork_new; // The incoming fork whose admission caused the eviction
	std::shared_ptr<nano::block> evicted; // The fork evicted to make room
	nano::account evicted_voter; // Zero-weight representative retaining the evicted fork's route
};

// Hands a fork to the node under test
using fork_publisher = std::function<void (std::shared_ptr<nano::block> const &)>;

// Fill a fresh election with ten genesis-chain forks handed over by `publish`, then evict one by admitting an eleventh fork carrying cached vote weight from `rep_key`
eviction_fixture setup_evicted_fork (nano::test::system & system, nano::node & node, nano::keypair const & rep_key, fork_publisher const & publish)
{
	nano::state_block_builder builder;

	// A second representative just above the principal minimum, the lowest weight that still has a tier, to drive evictions with cached weight
	auto const rep_weight = node.minimum_principal_weight () + 1;
	auto send_rep = builder.make_block ()
					.account (nano::dev::genesis_key.pub)
					.previous (nano::dev::genesis->hash ())
					.representative (nano::dev::genesis_key.pub)
					.balance (nano::dev::constants.genesis_amount - rep_weight)
					.link (rep_key.pub)
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (*system.work.generate (nano::dev::genesis->hash ()))
					.build ();
	auto open_rep = builder.make_block ()
					.account (rep_key.pub)
					.previous (0)
					.representative (rep_key.pub)
					.balance (rep_weight)
					.link (send_rep->hash ())
					.sign (rep_key.prv, rep_key.pub)
					.work (*system.work.generate (rep_key.pub))
					.build ();
	EXPECT_EQ (nano::block_status::progress, node.process (send_rep));
	EXPECT_EQ (nano::block_status::progress, node.process (open_rep));
	// Cement the setup chain so the fork elections are next in line for activation
	nano::test::confirm (node.ledger, send_rep);
	nano::test::confirm (node.ledger, open_rep);

	eviction_fixture fixture;

	// Ten forks of the same root fill the election to its block limit
	nano::keypair destination;
	auto const balance = nano::dev::constants.genesis_amount - rep_weight;
	auto make_fork = [&] (nano::uint128_t amount) {
		return builder.make_block ()
		.account (nano::dev::genesis_key.pub)
		.previous (send_rep->hash ())
		.representative (nano::dev::genesis_key.pub)
		.balance (balance - amount)
		.link (destination.pub)
		.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
		.work (*system.work.generate (send_rep->hash ()))
		.build ();
	};
	for (auto i = 0; i < 10; ++i)
	{
		fixture.forks.push_back (make_fork (1 + i));
	}

	publish (fixture.forks[0]);
	EXPECT_TIMELY (5s, (fixture.election = node.active.election (fixture.forks[0]->qualified_root ())) != nullptr);
	for (auto i = 1; i < 10; ++i)
	{
		publish (fixture.forks[i]);
	}
	EXPECT_TIMELY (5s, fixture.election->blocks ().size () == 10);

	// Give the lowest-hash non-winner a vote without changing its zero tally
	auto expected_evicted = *std::min_element (fixture.forks.begin () + 1, fixture.forks.end (), [] (auto const & lhs, auto const & rhs) {
		return lhs->hash () < rhs->hash ();
	});
	nano::keypair evicted_voter;
	fixture.evicted_voter = evicted_voter.pub;
	// The vote router marks a voter online before its vote reaches an election, voting on the election directly skips it
	node.online_reps.observe (evicted_voter.pub);
	EXPECT_EQ (nano::vote_code::vote, fixture.election->vote (evicted_voter.pub, nano::vote::timestamp_min, expected_evicted->hash (), nano::vote_source::live));

	// An eleventh fork backed by cached rep weight evicts the lowest-hash zero-weight fork
	fixture.fork_new = make_fork (100);
	auto cached_vote = nano::test::make_vote (rep_key, { fixture.fork_new }, 0, 0);
	node.vote_router.vote (cached_vote); // No election holds the hash yet, the vote parks in the vote cache
	publish (fixture.fork_new);
	EXPECT_TIMELY (5s, fixture.election->contains_block (fixture.fork_new->hash ()));

	// Exactly one of the original forks was evicted to make room, never the winner
	auto const held = fixture.election->blocks ();
	for (auto const & fork : fixture.forks)
	{
		if (!held.contains (fork->hash ()))
		{
			EXPECT_EQ (nullptr, fixture.evicted);
			fixture.evicted = fork;
		}
	}
	EXPECT_NE (nullptr, fixture.evicted);
	EXPECT_NE (fixture.forks[0], fixture.evicted);
	EXPECT_EQ (expected_evicted, fixture.evicted);
	return fixture;
}

// Fill a fresh election with forks submitted as live blocks, then evict one as above
eviction_fixture setup_evicted_fork (nano::test::system & system, nano::node & node, nano::keypair const & rep_key)
{
	return setup_evicted_fork (system, node, rep_key, [&node] (std::shared_ptr<nano::block> const & fork) {
		node.process_active (fork);
	});
}
}

// Eviction drops only the block: the vote route survives, so a representative voting for the evicted fork keeps updating this election instead of falling back to the vote cache
TEST (election, evicted_fork_keeps_receiving_votes)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.backlog_scan->enable = false;
	auto & node = *system.add_node (node_config);
	nano::keypair rep_key;
	auto fixture = setup_evicted_fork (system, node, rep_key);

	// The route for the evicted fork survives the eviction
	ASSERT_TRUE (node.vote_router.contains (fixture.evicted->hash ()));

	// A vote for the evicted fork still reaches the election and is recorded against the rep
	auto vote = nano::test::make_vote (nano::dev::genesis_key, { fixture.evicted }, 0, 0);
	ASSERT_EQ (nano::vote_code::vote, node.vote_router.vote (vote).at (fixture.evicted->hash ()));
	ASSERT_EQ (fixture.evicted->hash (), fixture.election->votes ().at (nano::dev::genesis_key.pub).hash);
}

/*
 * An evicted hash keeps its route only while at least one representative's current vote names it.
 * Moving the last such vote removes the route; a held block keeps its route without current vote support.
 */
TEST (election, evicted_route_released_after_last_vote_moves)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.backlog_scan->enable = false;
	auto & node = *system.add_node (node_config);
	nano::keypair rep_key;
	auto fixture = setup_evicted_fork (system, node, rep_key);

	ASSERT_TRUE (node.vote_router.contains (fixture.evicted->hash ()));

	// The vote router marks a voter online before its vote reaches an election, voting on the election directly skips it
	node.online_reps.observe (nano::dev::genesis_key.pub);

	// Add a second current vote for the evicted hash
	ASSERT_EQ (nano::vote_code::vote, fixture.election->vote (nano::dev::genesis_key.pub, nano::vote::timestamp_min, fixture.evicted->hash (), nano::vote_source::cache));

	// Moving one representative away leaves the route supported by the other
	ASSERT_EQ (nano::vote_code::vote, fixture.election->vote (fixture.evicted_voter, nano::vote::timestamp_min + 1, fixture.fork_new->hash (), nano::vote_source::cache));
	ASSERT_TRUE (node.vote_router.contains (fixture.evicted->hash ()));

	// Moving the last representative away releases the route
	ASSERT_EQ (nano::vote_code::vote, fixture.election->vote (nano::dev::genesis_key.pub, nano::vote::timestamp_min + 1, fixture.fork_new->hash (), nano::vote_source::cache));
	ASSERT_FALSE (node.vote_router.contains (fixture.evicted->hash ()));

	// Moving the sole vote away from a held block leaves its route intact
	ASSERT_EQ (nano::vote_code::vote, fixture.election->vote (nano::dev::genesis_key.pub, nano::vote::timestamp_min + 2, fixture.forks[0]->hash (), nano::vote_source::cache));
	ASSERT_EQ (nano::vote_code::vote, fixture.election->vote (nano::dev::genesis_key.pub, nano::vote::timestamp_min + 3, fixture.fork_new->hash (), nano::vote_source::cache));
	ASSERT_TRUE (node.vote_router.contains (fixture.forks[0]->hash ()));
}

/*
 * Eviction erases the evicted fork from the duplicate filter, so a later copy of it can be received again, while the forks the election still holds stay filtered
 */
TEST (election, evicted_fork_leaves_duplicate_filter)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.backlog_scan->enable = false;
	auto & node = *system.add_node (node_config);
	nano::keypair rep_key;

	// Each fork arrives as a peer's publish would, through the duplicate filter and on to the block processor
	auto const publish = [&node] (std::shared_ptr<nano::block> const & fork) {
		node.network.filter.insert (node.network.filter.hash (*fork));
		node.process_active (fork);
	};
	auto fixture = setup_evicted_fork (system, node, rep_key, publish);

	// The evicted fork went through the filter on arrival and is erased from it once evicted
	ASSERT_TIMELY (5s, !node.network.filter.contains (node.network.filter.hash (*fixture.evicted)));

	// The forks the election holds, the one admitted in its place included, are still filtered
	ASSERT_TRUE (node.network.filter.contains (node.network.filter.hash (*fixture.fork_new)));
	for (auto const & fork : fixture.forks)
	{
		if (fork != fixture.evicted)
		{
			ASSERT_TRUE (node.network.filter.contains (node.network.filter.hash (*fork)));
		}
	}
}

/*
 * The router looks a route up under its own lock and releases it before delivering the vote, so a vote for an evicted fork can be dispatched while the route exists and arrive after the last supporting vote moved away and released it.
 * The delivered vote makes the evicted hash current again and the election must route it again, otherwise later votes for it no longer reach this election.
 * The late delivery is modelled by calling the election directly once the route is gone.
 */
TEST (election, in_flight_vote_restores_released_route)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.backlog_scan->enable = false;
	auto & node = *system.add_node (node_config);
	nano::keypair rep_key;
	auto fixture = setup_evicted_fork (system, node, rep_key);

	// The sole supporting vote moves away and releases the route
	ASSERT_TRUE (node.vote_router.contains (fixture.evicted->hash ()));
	ASSERT_EQ (nano::vote_code::vote, fixture.election->vote (fixture.evicted_voter, nano::vote::timestamp_min + 1, fixture.fork_new->hash (), nano::vote_source::cache));
	ASSERT_FALSE (node.vote_router.contains (fixture.evicted->hash ()));

	// A vote dispatched before the release arrives and is recorded for the evicted hash
	nano::keypair late_voter;
	node.online_reps.observe (late_voter.pub); // The vote router marks a voter online before its vote reaches an election, voting on the election directly skips it
	ASSERT_EQ (nano::vote_code::vote, fixture.election->vote (late_voter.pub, nano::vote::timestamp_min, fixture.evicted->hash (), nano::vote_source::live));
	ASSERT_EQ (fixture.evicted->hash (), fixture.election->votes ().at (late_voter.pub).hash);

	// A current vote names the evicted hash again, so it is routed and later votes for it reach the election
	ASSERT_TRUE (node.vote_router.contains (fixture.evicted->hash ()));
	nano::keypair next_voter;
	auto vote = nano::test::make_vote (next_voter, { fixture.evicted }, 0, 0);
	ASSERT_EQ (nano::vote_code::vote, node.vote_router.vote (vote).at (fixture.evicted->hash ()));
	ASSERT_EQ (fixture.evicted->hash (), fixture.election->votes ().at (next_voter.pub).hash);
}

/*
 * A vote for a held block can be dispatched by the router while its route exists and arrive after a publish evicted the block and released its unsupported route.
 * The delivered vote names an unheld hash, so the election must route it again for later votes to reach this election.
 * The late delivery is modelled by calling the election directly once the block is evicted.
 */
TEST (election, in_flight_vote_restores_evicted_route)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.backlog_scan->enable = false;
	auto & node = *system.add_node (node_config);
	nano::keypair rep_key;
	auto fixture = setup_evicted_fork (system, node, rep_key);
	auto reference = std::dynamic_pointer_cast<nano::state_block> (fixture.fork_new);
	ASSERT_NE (nullptr, reference);

	// Wait for the rep's replayed vote to back the admitted fork, so the next eviction picks a fork nobody voted for
	ASSERT_TIMELY (5s, fixture.election->votes ().contains (rep_key.pub));

	// Another fork backed by cached rep weight evicts a held block without votes, releasing its route with it
	auto const held_before = fixture.election->blocks ();
	nano::state_block_builder builder;
	auto fork = builder.make_block ()
				.account (reference->account_field ().value ())
				.previous (reference->previous ())
				.representative (reference->representative_field ().value ())
				.balance (reference->balance_field ().value ().number () - 1)
				.link (reference->link_field ().value ())
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (0)
				.build ();
	node.vote_cache.insert (nano::test::make_vote (rep_key, { fork }, 1, 0), 0 /* any weight */);
	ASSERT_TRUE (fixture.election->publish (fork));
	std::shared_ptr<nano::block> evicted;
	for (auto const & [hash, block] : held_before)
	{
		if (!fixture.election->contains_block (hash))
		{
			ASSERT_EQ (nullptr, evicted);
			evicted = block;
		}
	}
	ASSERT_NE (nullptr, evicted);
	ASSERT_FALSE (node.vote_router.contains (evicted->hash ()));

	// A vote dispatched before the eviction arrives and is recorded for the now unheld hash
	nano::keypair late_voter;
	node.online_reps.observe (late_voter.pub); // The vote router marks a voter online before its vote reaches an election, voting on the election directly skips it
	ASSERT_EQ (nano::vote_code::vote, fixture.election->vote (late_voter.pub, nano::vote::timestamp_min, evicted->hash (), nano::vote_source::live));
	ASSERT_EQ (evicted->hash (), fixture.election->votes ().at (late_voter.pub).hash);

	// A current vote names the evicted hash, so it is routed and later votes for it reach the election
	ASSERT_TRUE (node.vote_router.contains (evicted->hash ()));
	nano::keypair next_voter;
	auto vote = nano::test::make_vote (next_voter, { evicted }, 0, 0);
	ASSERT_EQ (nano::vote_code::vote, node.vote_router.vote (vote).at (evicted->hash ()));
	ASSERT_EQ (evicted->hash (), fixture.election->votes ().at (next_voter.pub).hash);
}

/*
 * Repeated replacement must not retain every route an election has created.
 * Route count stays bounded by held blocks plus evicted hashes still named by current votes.
 */
TEST (election, evicted_routes_do_not_accumulate)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.backlog_scan->enable = false;
	auto & node = *system.add_node (node_config);
	nano::keypair rep_key;
	auto fixture = setup_evicted_fork (system, node, rep_key);
	auto reference = std::dynamic_pointer_cast<nano::state_block> (fixture.fork_new);
	ASSERT_NE (nullptr, reference);

	// Track every block seen while repeatedly replacing a full ballot
	std::vector<std::shared_ptr<nano::block>> observed = fixture.forks;
	observed.push_back (fixture.fork_new);
	nano::state_block_builder builder;
	// Each fork carries enough cached weight to enter and force another replacement
	for (uint64_t i = 0; i < 20; ++i)
	{
		auto fork = builder.make_block ()
					.account (reference->account_field ().value ())
					.previous (reference->previous ())
					.representative (reference->representative_field ().value ())
					.balance (reference->balance_field ().value ().number () - 1 - i)
					.link (reference->link_field ().value ())
					.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					.work (0)
					.build ();
		node.vote_cache.insert (nano::test::make_vote (rep_key, { fork }, i + 1, 0), 0 /* any weight */);
		ASSERT_TRUE (fixture.election->publish (fork));
		observed.push_back (fork);
	}

	// Only held blocks and the one vote-backed evicted fork retain routes
	auto const route_count = std::count_if (observed.begin (), observed.end (), [&node] (auto const & block) {
		return node.vote_router.contains (block->hash ());
	});
	ASSERT_EQ (fixture.election->block_count () + 1, route_count);
}

// Erasing an election removes the vote routes of its evicted forks along with those of the held blocks, so no route outlives the election it points to
TEST (election, erase_disconnects_evicted_forks)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.backlog_scan->enable = false;
	auto & node = *system.add_node (node_config);
	nano::keypair rep_key;
	auto fixture = setup_evicted_fork (system, node, rep_key);

	// Held and evicted hashes are all routed while the election lives
	ASSERT_TRUE (node.vote_router.contains (fixture.evicted->hash ()));
	ASSERT_TRUE (node.vote_router.contains (fixture.fork_new->hash ()));

	ASSERT_TRUE (node.active.erase (fixture.forks[0]->qualified_root ()));
	for (auto const & fork : fixture.forks)
	{
		ASSERT_FALSE (node.vote_router.contains (fork->hash ()));
	}
	ASSERT_FALSE (node.vote_router.contains (fixture.fork_new->hash ()));
}

/*
 * A representative can finalize a fork while it is evicted: the retained route delivers the final vote to the election, where it accumulates behind the unheld hash without confirming anything, since only a held block can win.
 * When the finalized block then returns, its retained weight readmits it and the election re-evaluates immediately, reaching final quorum on the returned winner.
 * This is the votes-before-block principle inside a live election: consensus completes the moment the missing block arrives.
 */
TEST (election, evicted_fork_readmission_confirms)
{
	nano::test::system system;
	nano::node_config node_config = system.default_config ();
	node_config.backlog_scan->enable = false;
	auto & node = *system.add_node (node_config);
	nano::keypair rep_key;
	auto fixture = setup_evicted_fork (system, node, rep_key);

	// The rep finalizes the evicted fork; the vote is recorded, but nothing confirms while the block is unheld
	auto final_vote = nano::test::make_final_vote (nano::dev::genesis_key, { fixture.evicted });
	ASSERT_EQ (nano::vote_code::vote, node.vote_router.vote (final_vote).at (fixture.evicted->hash ()));
	ASSERT_EQ (fixture.evicted->hash (), fixture.election->votes ().at (nano::dev::genesis_key.pub).hash);
	WAIT (500ms);
	ASSERT_FALSE (fixture.election->confirmed ());

	// The finalized block returns: its retained weight readmits it and the election confirms it on the spot
	node.process_active (fixture.evicted);
	ASSERT_TIMELY (5s, fixture.election->confirmed ());
	ASSERT_EQ (fixture.evicted->hash (), fixture.election->winner ()->hash ());
}

/*
 * A final vote from a representative with no weight is recorded on the election but confirms nothing
 */
TEST (election, confirm_insufficient_pos)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	// A send from genesis with an election started for it
	nano::block_builder builder;
	auto block = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (0)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, node.process (block));
	auto election = nano::test::start_election (system, node, block->hash ());
	ASSERT_NE (nullptr, election);
	ASSERT_EQ (0, election->votes ().size ());

	// The vote arrives as a message over a loopback channel, from a key that holds nothing
	nano::keypair weightless;
	nano::messages::confirm_ack const message{ nano::dev::network_params.network, nano::test::make_final_vote (weightless, { block }) };
	node.inbound (message, std::make_shared<nano::transport::inproc::channel> (node, node));

	// Counted among the votes without confirming the election
	ASSERT_TIMELY_EQ (5s, 1, election->votes ().size ());
	ASSERT_FALSE (election->confirmed ());
}

/*
 * A final vote from the representative holding the whole supply confirms the election by itself
 */
TEST (election, confirm_sufficient_pos)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	// A send from genesis with an election started for it
	nano::block_builder builder;
	auto block = builder
				 .send ()
				 .previous (nano::dev::genesis->hash ())
				 .destination (0)
				 .balance (nano::dev::constants.genesis_amount - 1)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (*system.work.generate (nano::dev::genesis->hash ()))
				 .build ();
	ASSERT_EQ (nano::block_status::progress, node.process (block));
	auto election = nano::test::start_election (system, node, block->hash ());
	ASSERT_NE (nullptr, election);
	ASSERT_EQ (0, election->votes ().size ());

	// The genesis key holds all the weight there is, so its final vote is quorum on its own
	nano::messages::confirm_ack const message{ nano::dev::network_params.network, nano::test::make_final_vote (nano::dev::genesis_key, { block }) };
	node.inbound (message, std::make_shared<nano::transport::inproc::channel> (node, node));

	// Counted and enough to confirm
	ASSERT_TIMELY_EQ (5s, 1, election->votes ().size ());
	ASSERT_TRUE (election->confirmed ());
}

/*
 * An election that starts passive, as one whose block arrived after its votes does, only listens for the passive duration before it turns active and requests votes
 */
TEST (election, passive_duration)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto const passive_duration = node.network_params.election.passive_duration;

	// The election's passive phase starts between the two readings
	auto const before = std::chrono::steady_clock::now ();
	auto election = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, /* bucket */ 0);
	auto const after = std::chrono::steady_clock::now ();
	ASSERT_EQ (nano::election_state::passive, election->state ());

	// No time has passed yet, so it keeps listening without requesting votes
	ASSERT_FALSE (election->tick (before).request_votes);
	ASSERT_EQ (nano::election_state::passive, election->state ());

	// Past the passive duration it turns active
	auto const later = after + passive_duration * 2;
	ASSERT_FALSE (election->tick (later).request_votes);
	ASSERT_EQ (nano::election_state::active, election->state ());

	// The first tick as an active election requests votes
	ASSERT_TRUE (election->tick (later).request_votes);
}

/*
 * A voting node votes normal for the winner of an open election that has not reached quorum
 */
TEST (election, voting_for_normal)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv); // Local representative that can vote
	auto election = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, /* bucket */ 0);
	ASSERT_TRUE (election->transition_active ());

	// Without votes the initial block is the winner and nowhere near quorum
	nano::vote_intent const expected{ nano::dev::genesis->qualified_root (), nano::dev::genesis->hash (), nano::vote_type::normal };
	ASSERT_EQ (expected, election->voting_for ().value ());
}

/*
 * The vote turns final once the winner reaches quorum, before final votes confirm the election, and stays final after confirmation.
 * Reaching quorum also queues that final vote at once, through the same intent.
 */
TEST (election, voting_for_final)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv); // Local representative that can vote
	auto election = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, /* bucket */ 0);
	ASSERT_TRUE (election->transition_active ());

	// Genesis holds enough weight to reach quorum on its own
	ASSERT_GE (node.ledger.weight (nano::dev::genesis_key.pub), node.online_reps.delta ());

	// The vote router marks a voter online before its vote reaches an election, voting on the election directly skips it
	node.online_reps.observe (nano::dev::genesis_key.pub);

	// A normal vote from genesis puts the winner past quorum without confirming the election
	ASSERT_EQ (nano::vote_code::vote, election->vote (nano::dev::genesis_key.pub, nano::vote::timestamp_min, nano::dev::genesis->hash (), nano::vote_source::live));
	ASSERT_FALSE (election->confirmed ());
	nano::vote_intent const expected{ nano::dev::genesis->qualified_root (), nano::dev::genesis->hash (), nano::vote_type::final };
	ASSERT_EQ (expected, election->voting_for ().value ());

	// The first quorum handed the final vote to the generator right away, counted like every vote the election broadcasts
	ASSERT_EQ (1, node.stats.count (nano::stat::type::vote_generator_final, nano::stat::detail::queue));
	ASSERT_EQ (1, election->get_status ().vote_broadcast_count);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::election, nano::stat::detail::broadcast_vote));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::election, nano::stat::detail::broadcast_vote_final));

	// A confirmed election keeps voting final
	election->force_confirm ();
	ASSERT_TRUE (election->confirmed ());
	ASSERT_EQ (expected, election->voting_for ().value ());
}

/*
 * A node without a voting representative casts no vote in an open election, and reaching quorum queues none
 */
TEST (election, voting_for_not_voting)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	ASSERT_FALSE (node.is_voting ());
	auto election = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, /* bucket */ 0);
	ASSERT_TRUE (election->transition_active ());

	// No vote before quorum
	ASSERT_FALSE (election->voting_for ());

	// The vote router marks a voter online before its vote reaches an election, voting on the election directly skips it
	node.online_reps.observe (nano::dev::genesis_key.pub);

	// Nor after it, and no final vote went to the generator
	ASSERT_EQ (nano::vote_code::vote, election->vote (nano::dev::genesis_key.pub, nano::vote::timestamp_min, nano::dev::genesis->hash (), nano::vote_source::live));
	ASSERT_FALSE (election->voting_for ());
	ASSERT_EQ (0, node.stats.count (nano::stat::type::vote_generator_final, nano::stat::detail::queue));
	ASSERT_EQ (0, election->get_status ().vote_broadcast_count);
}

/*
 * An election that ended without a decision, cancelled or expired, casts no vote even on a voting node
 */
TEST (election, voting_for_sealed_without_decision)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv); // Local representative that can vote

	// A cancelled election
	auto cancelled = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, /* bucket */ 0);
	ASSERT_EQ (nano::election_state::cancelled, cancelled->cancel ().current);
	ASSERT_FALSE (cancelled->voting_for ());

	// An election ticked past its time to live expires
	auto expired = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, /* bucket */ 0);
	ASSERT_TRUE (expired->tick (std::chrono::steady_clock::now () + 10min).cleanup);
	ASSERT_TRUE (expired->failed ());
	ASSERT_FALSE (expired->voting_for ());
}

/*
 * An election that outlived its time to live expires as soon as a vote reaches it, without waiting for a tick, so the vote never counts towards quorum.
 * An election within its time to live takes the same vote and confirms.
 */
TEST (election, overdue_expires_on_vote)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.network_params.election.time_to_live = 1s;
	auto & node = *system.add_node (config);

	// Nothing ticks these elections: one outlives its time to live, the other starts afterwards
	auto overdue = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, /* bucket */ 0);
	ASSERT_TIMELY (5s, overdue->duration () > config.network_params.election.time_to_live);
	auto current = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, /* bucket */ 0);

	// The vote router marks a voter online before its vote reaches an election, voting on the election directly skips it
	node.online_reps.observe (nano::dev::genesis_key.pub);

	// A final vote carrying the full genesis weight would confirm either, the overdue one expires instead of tallying it
	ASSERT_EQ (nano::vote_code::indeterminate, overdue->vote (nano::dev::genesis_key.pub, nano::vote::timestamp_final, nano::dev::genesis->hash (), nano::vote_source::live));
	ASSERT_TRUE (overdue->failed ());
	ASSERT_EQ (0, overdue->voter_count ());

	// The election within its time to live confirms on the same vote
	ASSERT_EQ (nano::vote_code::vote, current->vote (nano::dev::genesis_key.pub, nano::vote::timestamp_final, nano::dev::genesis->hash (), nano::vote_source::live));
	ASSERT_TRUE (current->confirmed ());

	// A tick finds the overdue election already expired and only cleans it up
	ASSERT_TRUE (overdue->tick (std::chrono::steady_clock::now ()).cleanup);
	ASSERT_TRUE (overdue->failed ());
}

/*
 * An election that outlived its time to live expires as soon as a block reaches it, without waiting for a tick, so the block never enters its ballot.
 * An election within its time to live admits the same block.
 */
TEST (election, overdue_expires_on_publish)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.network_params.election.time_to_live = 1s;
	auto & node = *system.add_node (config);

	// Two blocks competing for the same root, the first one enters the ledger and the fork only the elections
	auto make_send = [&] () {
		return nano::state_block_builder ()
		.account (nano::dev::genesis_key.pub)
		.previous (nano::dev::genesis->hash ())
		.representative (nano::dev::genesis_key.pub)
		.balance (nano::dev::constants.genesis_amount - 1)
		.link (nano::keypair{}.pub)
		.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
		.work (*system.work.generate (nano::dev::genesis->hash ()))
		.build ();
	};
	auto const send = make_send ();
	auto const fork = make_send ();
	ASSERT_NE (send->hash (), fork->hash ());
	ASSERT_TRUE (nano::test::process (node, { send }));

	// Nothing ticks these elections: one outlives its time to live, the other starts afterwards
	auto overdue = std::make_shared<nano::election> (node, send, nano::election_behavior::priority, /* bucket */ 0);
	ASSERT_TIMELY (5s, overdue->duration () > config.network_params.election.time_to_live);
	auto current = std::make_shared<nano::election> (node, send, nano::election_behavior::priority, /* bucket */ 0);

	// The overdue election expires instead of admitting the fork
	ASSERT_FALSE (overdue->publish (fork));
	ASSERT_TRUE (overdue->failed ());
	ASSERT_FALSE (overdue->contains_block (fork->hash ()));

	// The election within its time to live admits the same fork
	ASSERT_TRUE (current->publish (fork));
	ASSERT_FALSE (current->failed ());
	ASSERT_TRUE (current->contains_block (fork->hash ()));
}

/*
 * The final vote cast at first quorum is counted and leaves the pace of the votes as it was.
 * The next paced vote repeats it, since the vote generator drops a vote whose block is not in the ledger yet.
 */
TEST (election, first_quorum_vote_keeps_pace)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv); // Local representative that can vote
	auto election = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, /* bucket */ 0);
	ASSERT_TRUE (election->transition_active ());

	// The vote router marks a voter online before its vote reaches an election, voting on the election directly skips it
	node.online_reps.observe (nano::dev::genesis_key.pub);

	// The first tick sends the normal vote that sets the pace
	auto const paced = std::chrono::steady_clock::now ();
	election->tick (paced);
	ASSERT_EQ (1, election->get_status ().vote_broadcast_count);

	// The vote of genesis brings the first quorum, which casts the final vote ahead of its turn
	ASSERT_EQ (nano::vote_code::vote, election->vote (nano::dev::genesis_key.pub, nano::vote::timestamp_min, nano::dev::genesis->hash (), nano::vote_source::live));
	ASSERT_EQ (2, election->get_status ().vote_broadcast_count);

	// The next paced vote is still due one interval after the normal vote, not after the final one
	auto const interval = node.network_params.election.vote_broadcast_interval;
	election->tick (paced + interval - 1ms);
	ASSERT_EQ (2, election->get_status ().vote_broadcast_count);
	election->tick (paced + interval);
	ASSERT_EQ (3, election->get_status ().vote_broadcast_count);
}

/*
 * An election that outlived its time to live expires as soon as its paced vote is asked for, on a node that casts votes and on one that does not.
 * No vote is cast for it, while an election within its time to live casts its vote.
 */
TEST (election, overdue_expires_on_broadcast_vote)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.network_params.election.time_to_live = 1s;
	auto & node = *system.add_node (config);

	// Nothing ticks these elections, both outlive their time to live
	auto silent = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, /* bucket */ 0);
	auto overdue = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, /* bucket */ 0);
	ASSERT_TIMELY (5s, overdue->duration () > config.network_params.election.time_to_live);

	// Without a representative the node casts no vote, the election expires all the same
	ASSERT_FALSE (node.is_voting ());
	silent->broadcast_vote ();
	ASSERT_TRUE (silent->failed ());

	// With a representative the election expires instead of casting the vote that is due
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	ASSERT_TIMELY (5s, node.is_voting ());
	overdue->broadcast_vote ();
	ASSERT_TRUE (overdue->failed ());
	ASSERT_EQ (0, overdue->get_status ().vote_broadcast_count);

	// An election that just started stays open and casts its vote
	auto current = std::make_shared<nano::election> (node, nano::dev::genesis, nano::election_behavior::priority, /* bucket */ 0);
	current->broadcast_vote ();
	ASSERT_FALSE (current->failed ());
	ASSERT_EQ (1, current->get_status ().vote_broadcast_count);
}
