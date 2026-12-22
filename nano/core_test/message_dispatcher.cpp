#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/stats.hpp>
#include <nano/messages/asc_pull.hpp>
#include <nano/messages/confirm.hpp>
#include <nano/messages/publish.hpp>
#include <nano/messages/telemetry.hpp>
#include <nano/messages/vote_publish.hpp>
#include <nano/node/block_processor.hpp>
#include <nano/node/network.hpp>
#include <nano/node/node.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/transport/message_filter.hpp>
#include <nano/node/transport/test_channel.hpp>
#include <nano/node/vote_processor.hpp>
#include <nano/node/vote_replier.hpp>
#include <nano/node/wallet.hpp>
#include <nano/secure/network_params.hpp>
#include <nano/secure/vote.hpp>
#include <nano/test_common/chains.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <span>

/*
 * A confirmation request the vote replier refuses is dropped and counted by its message type, next to the replier's own overfill.
 */
TEST (message_dispatcher, confirm_req_refused)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.enable_voting = true;
	config.vote_replier->threads = 0; // Nothing takes requests off the queue
	config.vote_replier->channel_limit = 0; // A channel may queue nothing, so every request is refused
	nano::node_flags flags;
	flags.disable_rep_crawler = true; // The crawler queries the local representative with confirmation requests too
	auto & node = *system.add_node (config, flags);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	node.wallets.refresh_reps ();
	ASSERT_TRUE (node.is_voting ());

	auto channel = nano::test::fake_channel (node);
	nano::messages::confirm_req message{ nano::dev::network_params.network, nano::dev::genesis->hash (), nano::dev::genesis->root () };

	// The replier refuses the request, so it is dropped
	node.inbound (message, channel);
	ASSERT_EQ (0, node.stats.count (nano::stat::type::vote_replier, nano::stat::detail::request));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::vote_replier, nano::stat::detail::overfill));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::confirm_req, nano::stat::dir::in));
}

/*
 * An ascending pull request the bootstrap server rejects is dropped and counted by its message type, next to the server's own reason.
 */
TEST (message_dispatcher, asc_pull_req_refused)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	auto make_request = [&node] (uint8_t count) {
		nano::messages::asc_pull_req request{ node.network_params.network };
		request.type = nano::messages::asc_pull_type::blocks;

		nano::messages::asc_pull_req::blocks_payload payload{};
		payload.start = nano::dev::genesis_key.pub;
		payload.count = count;
		payload.start_type = nano::messages::asc_pull_req::hash_type::account;
		request.payload = payload;
		return request;
	};

	// The server takes a valid request, which is no drop
	node.inbound (make_request (1), nano::test::fake_channel (node));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::bootstrap_server, nano::stat::detail::request));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::asc_pull_req, nano::stat::dir::in));

	// A request for no blocks is rejected as invalid, so it is dropped
	node.inbound (make_request (0), nano::test::fake_channel (node));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::bootstrap_server, nano::stat::detail::invalid));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::asc_pull_req, nano::stat::dir::in));
}

/*
 * A confirmation request reaching a node that does not vote is dropped under a detail of its own, before the vote replier sees it.
 */
TEST (message_dispatcher, confirm_req_not_voting)
{
	nano::test::system system;
	nano::node_flags flags;
	flags.disable_rep_crawler = true; // The crawler queries the local representative with confirmation requests too
	auto & node = *system.add_node (flags);
	ASSERT_FALSE (node.is_voting ());

	nano::messages::confirm_req message{ nano::dev::network_params.network, nano::dev::genesis->hash (), nano::dev::genesis->root () };
	node.inbound (message, nano::test::fake_channel (node));

	ASSERT_EQ (1, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::confirm_req_not_voting, nano::stat::dir::in));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::confirm_req, nano::stat::dir::in));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::vote_replier, nano::stat::detail::request));
}

/*
 * A confirmation request without roots asks for nothing and is dropped under a detail of its own, even on a voting node.
 */
TEST (message_dispatcher, confirm_req_empty)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.enable_voting = true;
	nano::node_flags flags;
	flags.disable_rep_crawler = true; // The crawler queries the local representative with confirmation requests too
	auto & node = *system.add_node (config, flags);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	node.wallets.refresh_reps ();
	ASSERT_TRUE (node.is_voting ());

	// The deserializer rejects a request without roots, so this one is built and then emptied
	nano::messages::confirm_req message{ nano::dev::network_params.network, nano::dev::genesis->hash (), nano::dev::genesis->root () };
	message.roots_hashes.clear ();
	node.inbound (message, nano::test::fake_channel (node));

	ASSERT_EQ (1, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::confirm_req_empty, nano::stat::dir::in));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::confirm_req, nano::stat::dir::in));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::vote_replier, nano::stat::detail::request));
}

/*
 * An ascending pull response that answers no request of this node is dropped and counted by its message type, next to bootstrap's missing tag.
 */
TEST (message_dispatcher, asc_pull_ack_unanswered)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	// A well formed blocks response under an id this node never handed out
	nano::messages::asc_pull_ack response{ node.network_params.network };
	response.id = 12345;
	response.type = nano::messages::asc_pull_type::blocks;
	response.payload = nano::messages::asc_pull_ack::blocks_payload{};

	node.inbound (response, nano::test::fake_channel (node));

	ASSERT_EQ (1, node.stats.count (nano::stat::type::bootstrap, nano::stat::detail::missing_tag));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::asc_pull_ack, nano::stat::dir::in));
}

/*
 * A telemetry ack that fails verification is dropped and counted by its message type, next to telemetry's own reason.
 */
TEST (message_dispatcher, telemetry_ack_unverified)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	auto const message = nano::messages::telemetry_ack{ nano::dev::network_params.network, node.local_telemetry () };

	// Telemetry takes the node's own signed data over a channel carrying its node id, which is no drop
	node.inbound (message, nano::test::fake_channel (node));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::telemetry, nano::stat::detail::process));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::telemetry_ack, nano::stat::dir::in));

	// The same data over a channel of another node id fails verification, so it is dropped
	node.inbound (message, nano::test::fake_channel (node, /* node id */ { 123 }));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::telemetry, nano::stat::detail::node_id_mismatch));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::telemetry_ack, nano::stat::dir::in));
}

/*
 * A confirmation request the vote replier takes is no drop, also when it takes the place of an older request of the same channel, which the replier counts as its own overfill.
 */
TEST (message_dispatcher, confirm_req_evicts_oldest)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.enable_voting = true;
	config.vote_replier->threads = 0; // Nothing takes requests off the queue
	config.vote_replier->channel_limit = 1;
	nano::node_flags flags;
	flags.disable_rep_crawler = true; // The crawler queries the local representative with confirmation requests too
	auto & node = *system.add_node (config, flags);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	node.wallets.refresh_reps ();
	ASSERT_TRUE (node.is_voting ());

	auto channel = nano::test::fake_channel (node);
	nano::messages::confirm_req message{ nano::dev::network_params.network, nano::dev::genesis->hash (), nano::dev::genesis->root () };

	// The first request fills the channel's queue and is no drop
	node.inbound (message, channel);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::vote_replier, nano::stat::detail::request));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::confirm_req, nano::stat::dir::in));

	// The second takes the place of the first, which counts as overfill, but nothing inbound was dropped
	node.inbound (message, channel);
	ASSERT_EQ (2, node.stats.count (nano::stat::type::vote_replier, nano::stat::detail::request));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::vote_replier, nano::stat::detail::overfill));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::confirm_req, nano::stat::dir::in));
}

/*
 * Nobody holds a key for the zero account, but its all-zero public key is a point of small order, under which a signature made without any key verifies for about one vote in four.
 * A vote in the zero account's name is therefore dropped ahead of the vote processor even when its signature verifies, and counted under a reason of its own.
 */
TEST (message_dispatcher, confirm_ack_zero_account)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	auto channel = nano::test::fake_channel (node);
	auto const keyless = nano::test::keyless_signature ();
	std::vector<nano::block_hash> const hashes{ nano::dev::genesis->hash () };

	// A vote of an account somebody holds the key for reaches the vote processor
	nano::messages::confirm_ack const held{ nano::dev::network_params.network, nano::test::make_vote (nano::dev::genesis_key, hashes, /* timestamp */ nano::vote::timestamp_min) };
	node.inbound (held, channel);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::vote_processor, nano::stat::detail::process));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::confirm_ack_zero_account, nano::stat::dir::in));

	// Votes in the zero account's name, varied by timestamp until the keyless signature verifies for one
	std::shared_ptr<nano::vote> forged;
	for (uint64_t step = 1; step <= 64 && forged == nullptr; ++step)
	{
		auto candidate = std::make_shared<nano::vote> (nano::account{ 0 }, nano::keypair{}.prv, step * nano::vote::timestamp_min, /* duration */ 0, nano::test::unrooted (hashes));
		candidate->signature = keyless; // In place of the one the constructor made with a throwaway key
		if (!candidate->validate ())
		{
			forged = candidate;
		}
	}
	ASSERT_NE (nullptr, forged);

	// The signature passes, so the dispatcher's drop alone keeps the vote from the vote processor
	nano::messages::confirm_ack const zero{ nano::dev::network_params.network, forged };
	node.inbound (zero, channel);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::confirm_ack_zero_account, nano::stat::dir::in));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::vote_processor, nano::stat::detail::process));
}

/*
 * A vote_publish hands its vote to the vote processor: one sent by the representative's node as a live vote, a rebroadcast one as a rebroadcast, which keeps the rep crawler from taking the peer for the representative
 */
TEST (message_dispatcher, vote_publish_source)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	auto channel = nano::test::fake_channel (node);

	// A vote from the representative's node
	nano::messages::vote_publish const live{ nano::dev::network_params.network, nano::test::make_vote (nano::dev::genesis_key, { nano::dev::genesis->hash () }, /* timestamp */ nano::vote::timestamp_min) };
	node.inbound (live, channel);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::vote_processor_source, nano::stat::detail::live));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::vote_processor_source, nano::stat::detail::rebroadcast));

	// Another vote a peer passes on
	auto const rebroadcast = nano::messages::vote_publish::rebroadcast (nano::dev::network_params.network, nano::test::make_vote (nano::dev::genesis_key, { nano::dev::genesis->hash () }, /* timestamp */ 2 * nano::vote::timestamp_min));
	node.inbound (rebroadcast, channel);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::vote_processor_source, nano::stat::detail::live));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::vote_processor_source, nano::stat::detail::rebroadcast));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::vote_publish, nano::stat::dir::in));
}

/*
 * A vote in the zero account's name is dropped from a vote_publish as from a confirm_ack, even when its keyless signature verifies, under a reason of its own
 */
TEST (message_dispatcher, vote_publish_zero_account)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	auto channel = nano::test::fake_channel (node);
	auto const keyless = nano::test::keyless_signature ();
	std::vector<nano::block_hash> const hashes{ nano::dev::genesis->hash () };

	// Votes in the zero account's name, varied by timestamp until the keyless signature verifies for one
	std::shared_ptr<nano::vote> forged;
	for (uint64_t step = 1; step <= 64 && forged == nullptr; ++step)
	{
		auto candidate = std::make_shared<nano::vote> (nano::account{ 0 }, nano::keypair{}.prv, step * nano::vote::timestamp_min, /* duration */ 0, nano::test::unrooted (hashes));
		candidate->signature = keyless; // In place of the one the constructor made with a throwaway key
		if (!candidate->validate ())
		{
			forged = candidate;
		}
	}
	ASSERT_NE (nullptr, forged);

	// The signature passes, so the dispatcher's drop alone keeps the vote from the vote processor
	nano::messages::vote_publish const zero{ nano::dev::network_params.network, forged };
	node.inbound (zero, channel);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::vote_publish_zero_account, nano::stat::dir::in));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::vote_processor, nano::stat::detail::process));
}

/*
 * A peering-only node does no vote processing, so it drops a vote_publish under its message type
 */
TEST (message_dispatcher, vote_publish_peering_only)
{
	nano::test::system system;
	nano::node_flags flags;
	flags.peering_only = true;
	auto & node = *system.add_node (flags);
	auto channel = nano::test::fake_channel (node);

	nano::messages::vote_publish const message{ nano::dev::network_params.network, nano::test::make_vote (nano::dev::genesis_key, { nano::dev::genesis->hash () }) };
	node.inbound (message, channel);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::vote_publish, nano::stat::dir::in));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::vote_processor, nano::stat::detail::process));
}

/*
 * A vote the full vote processor refuses is dropped under its message type and leaves the duplicate filter under the digest its vote_publish carries, so a resend gets another chance
 */
TEST (message_dispatcher, vote_publish_refused)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.vote_processor->enable = false; // Do not drain queued votes
	config.vote_processor->max_non_pr_queue = 1;
	config.vote_processor->max_pr_queue = 1;
	auto & node = *system.add_node (config);
	auto channel = nano::test::fake_channel (node);

	// Delivers the vote as if it had come through the filter, returning the digest it went in under
	auto deliver = [&] (uint64_t timestamp) {
		nano::messages::vote_publish message{ nano::dev::network_params.network, nano::test::make_vote (nano::dev::genesis_key, { nano::dev::genesis->hash () }, timestamp) };
		auto const bytes = message.to_bytes ();
		message.digest = node.network.filter.hash (message.header, std::span<uint8_t const> (*bytes).subspan (nano::messages::message_header::size));
		EXPECT_TRUE (node.network.filter.insert (message.digest));
		node.inbound (message, channel);
		return message.digest;
	};

	// The first vote fills the queue of one and stays in the filter
	auto const first = deliver (/* timestamp */ 1);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::vote_processor, nano::stat::detail::process));
	ASSERT_TRUE (node.network.filter.contains (first));

	// The second is refused, counted as dropped and cleared from the filter
	auto const second = deliver (/* timestamp */ 2);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::vote_publish, nano::stat::dir::in));
	ASSERT_FALSE (node.network.filter.contains (second));
	ASSERT_TRUE (node.network.filter.contains (first));
}

/*
 * With deduplication turned off and a duplicate filter of no slots, a refused block or vote is dropped under its message type as on any other node, and its digest of zero leaves a filter that holds nothing
 */
TEST (message_dispatcher, refused_without_filter_slots)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.network->duplicate_filter_enable = false;
	config.network->duplicate_filter_size = 0;
	config.block_processor->max_peer_queue = 0; // The block processor takes no blocks from peers
	config.vote_processor->max_pr_queue = 0; // Nor the vote processor any votes
	config.vote_processor->max_non_pr_queue = 0;
	auto & node = *system.add_node (config);
	auto channel = nano::test::fake_channel (node);

	// Nothing went through the filter, so every message carries the zero digest
	nano::messages::publish const publish{ nano::dev::network_params.network, nano::dev::genesis };
	nano::messages::confirm_ack const confirm_ack{ nano::dev::network_params.network, nano::test::make_vote (nano::dev::genesis_key, { nano::dev::genesis->hash () }) };
	nano::messages::vote_publish const vote_publish{ nano::dev::network_params.network, nano::test::make_vote (nano::dev::genesis_key, { nano::dev::genesis->hash () }) };

	// Each is refused and counted as dropped
	node.inbound (publish, channel);
	node.inbound (confirm_ack, channel);
	node.inbound (vote_publish, channel);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::publish, nano::stat::dir::in));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::confirm_ack, nano::stat::dir::in));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::vote_publish, nano::stat::dir::in));
}

/*
 * The vote version a confirm_req names in its header reaches the vote replier, so a request naming version 2 is answered in version 2
 */
TEST (message_dispatcher, confirm_req_vote_version)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.enable_voting = true;
	auto & node = *system.add_node (config);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	node.wallets.refresh_reps ();
	auto const block = nano::test::setup_chain (system, node, 1).front ();

	auto channel = nano::test::test_channel (node);
	auto future = channel->observe<nano::messages::confirm_ack> ();
	nano::messages::confirm_req request{ nano::dev::network_params.network, block->hash (), block->root () };
	request.header.vote_version_set (nano::vote_version::v2);
	node.inbound (request, channel);

	ASSERT_EQ (future.wait_for (5s), std::future_status::ready);
	auto const ack = future.get ();
	ASSERT_EQ (nano::vote_version::v2, ack.vote->version);
	ASSERT_EQ (nano::vote_version::v2, ack.header.vote_version ());
}

/*
 * A block refused for lack of room leaves the duplicate filter, so a resend gets another chance, while one without enough work stays in it, since the same bytes would be refused again
 */
TEST (message_dispatcher, publish_refused)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.block_processor->max_peer_queue = 0; // The block processor takes no blocks from peers
	auto & node = *system.add_node (config);
	auto channel = nano::test::fake_channel (node);

	// Delivers the block as if its publish had come through the filter, returning the digest it went in under
	auto deliver = [&] (std::shared_ptr<nano::block> const & block) {
		nano::messages::publish message{ nano::dev::network_params.network, block };
		message.digest = node.network.filter.hash (*block);
		EXPECT_TRUE (node.network.filter.insert (message.digest));
		node.inbound (message, channel);
		return message.digest;
	};

	// A block with enough work finds no room, and is cleared from the filter
	auto const no_room = deliver (nano::dev::genesis);
	ASSERT_EQ (1, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::publish, nano::stat::dir::in));
	ASSERT_EQ (0, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::insufficient_work));
	ASSERT_FALSE (node.network.filter.contains (no_room));

	// Work zero is not enough for any block, so this one stays in the filter
	nano::block_builder builder;
	auto const workless = builder
						  .send ()
						  .previous (0)
						  .destination (1)
						  .balance (20)
						  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
						  .work (0)
						  .build ();
	auto const low_work = deliver (workless);
	ASSERT_EQ (2, node.stats.count (nano::stat::type::message_drop, nano::stat::detail::publish, nano::stat::dir::in));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::block_processor, nano::stat::detail::insufficient_work));
	ASSERT_TRUE (node.network.filter.contains (low_work));
}
