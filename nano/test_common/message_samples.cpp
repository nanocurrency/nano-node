#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/keypair.hpp>
#include <nano/lib/node_capabilities.hpp>
#include <nano/lib/work.hpp>
#include <nano/messages/messages.hpp>
#include <nano/secure/network_params.hpp>
#include <nano/secure/vote.hpp>
#include <nano/test_common/message_samples.hpp>
#include <nano/test_common/random.hpp>
#include <nano/test_common/testutil.hpp>

#include <limits>
#include <utility>

namespace
{
std::vector<std::pair<nano::block_hash, nano::root>> random_roots_hashes (std::size_t count)
{
	std::vector<std::pair<nano::block_hash, nano::root>> roots_hashes;
	for (std::size_t n = 0; n < count; ++n)
	{
		roots_hashes.emplace_back (nano::test::random_hash (), nano::test::random_hash ());
	}
	return roots_hashes;
}

// Requested blocks for the vote request messages, alternating the two shapes a qualified root takes
std::vector<nano::qualified_hash> random_qualified_hashes (std::size_t count)
{
	std::vector<nano::qualified_hash> result;
	for (std::size_t n = 0; n < count; ++n)
	{
		nano::root const root{ nano::test::random_hash () };
		auto const previous = n % 2 == 0 ? root.as_block_hash () : nano::block_hash{ 0 };
		result.push_back ({ nano::test::random_hash (), nano::qualified_root{ root, previous } });
	}
	return result;
}
}

std::vector<nano::test::message_sample> nano::test::message_samples ()
{
	auto & network = nano::dev::network_params.network;
	nano::work_pool pool{ network, std::numeric_limits<unsigned>::max () };
	nano::keypair key;
	nano::block_builder builder;
	auto const previous = nano::test::random_hash ();

	std::vector<nano::test::message_sample> samples;
	auto add = [&samples] (std::string name, std::unique_ptr<nano::messages::message> message) {
		samples.push_back ({ std::move (name), std::move (message) });
	};

	add ("keepalive", std::make_unique<nano::messages::keepalive> (network));

	// Publish takes its payload length from the block type
	add ("publish send", std::make_unique<nano::messages::publish> (network, builder.send ().previous (previous).destination (key.pub).balance (1).sign (key.prv, key.pub).work (*pool.generate (previous)).build ()));
	add ("publish receive", std::make_unique<nano::messages::publish> (network, builder.receive ().previous (previous).source (nano::test::random_hash ()).sign (key.prv, key.pub).work (*pool.generate (previous)).build ()));
	add ("publish open", std::make_unique<nano::messages::publish> (network, builder.open ().source (nano::test::random_hash ()).representative (key.pub).account (key.pub).sign (key.prv, key.pub).work (*pool.generate (key.pub)).build ()));
	add ("publish change", std::make_unique<nano::messages::publish> (network, builder.change ().previous (previous).representative (key.pub).sign (key.prv, key.pub).work (*pool.generate (previous)).build ()));
	add ("publish state", std::make_unique<nano::messages::publish> (network, nano::test::random_block (pool)));

	// Confirmations move their entry count to a wider header field from 16 entries on, 255 is the most it holds
	for (std::size_t count : { 1, 16, 255 })
	{
		add ("confirm_req " + std::to_string (count), std::make_unique<nano::messages::confirm_req> (network, random_roots_hashes (count)));
		add ("confirm_ack " + std::to_string (count), std::make_unique<nano::messages::confirm_ack> (network, nano::test::make_vote (key, nano::test::random_hashes (count))));
	}
	// A vote may carry no hashes at all, a request must name at least one
	add ("confirm_ack 0", std::make_unique<nano::messages::confirm_ack> (network, nano::test::make_vote (key, nano::test::random_hashes (0))));

	// A confirm_req names the highest vote version it reads in the header, up to the 15 that four bits hold
	for (auto const version : { nano::vote_version::v2, static_cast<nano::vote_version> (15) })
	{
		auto message = std::make_unique<nano::messages::confirm_req> (network, random_roots_hashes (2));
		message->header.vote_version_set (version);
		add ("confirm_req vote version " + std::to_string (static_cast<unsigned> (version)), std::move (message));
	}

	add ("bulk_pull", std::make_unique<nano::messages::bulk_pull> (network));
	{
		// A header flag announces the optional count
		auto message = std::make_unique<nano::messages::bulk_pull> (network);
		message->count = 7;
		message->set_count_present (true);
		add ("bulk_pull count", std::move (message));
	}
	{
		auto message = std::make_unique<nano::messages::bulk_pull_account> (network);
		message->account = key.pub;
		message->minimum_amount = 1;
		message->flags = nano::messages::bulk_pull_account_flags::pending_address_only;
		add ("bulk_pull_account", std::move (message));
	}
	add ("bulk_push", std::make_unique<nano::messages::bulk_push> (network));
	{
		auto message = std::make_unique<nano::messages::frontier_req> (network);
		message->start = key.pub;
		message->age = 1;
		message->count = 2;
		add ("frontier_req", std::move (message));
	}

	// A handshake payload depends on the query and response flags and on the response version
	nano::messages::node_id_handshake::query_payload query;
	query.cookie = nano::test::random_hash ();
	auto make_response = [&key, &query] (auto const & ext) {
		nano::messages::node_id_handshake::response_payload response;
		response.node_id = key.pub;
		response.ext = ext;
		response.sign (query.cookie, key);
		return response;
	};
	nano::messages::node_id_handshake::response_payload::v2_payload const v2{ nano::test::random_hash (), nano::test::random_hash () };
	nano::messages::node_id_handshake::response_payload::v3_payload const v3{ nano::test::random_hash (), nano::test::random_hash (), nano::node_capabilities::topo_index };
	add ("node_id_handshake query", std::make_unique<nano::messages::node_id_handshake> (network, query));
	add ("node_id_handshake response v1", std::make_unique<nano::messages::node_id_handshake> (network, std::nullopt, make_response (std::monostate{})));
	add ("node_id_handshake response v2", std::make_unique<nano::messages::node_id_handshake> (network, std::nullopt, make_response (v2)));
	add ("node_id_handshake response v3", std::make_unique<nano::messages::node_id_handshake> (network, std::nullopt, make_response (v3)));
	add ("node_id_handshake query response", std::make_unique<nano::messages::node_id_handshake> (network, query, make_response (v3)));

	add ("telemetry_req", std::make_unique<nano::messages::telemetry_req> (network));

	// Telemetry declares its payload length in the header, which leaves room for fields added by newer versions
	add ("telemetry_ack empty", std::make_unique<nano::messages::telemetry_ack> (network));
	{
		nano::messages::telemetry_data data;
		data.node_id = key.pub;
		data.version = nano::messages::telemetry_data_version::v1;
		add ("telemetry_ack v1", std::make_unique<nano::messages::telemetry_ack> (network, data));
		data.version = nano::messages::telemetry_data_version::v2;
		add ("telemetry_ack v2", std::make_unique<nano::messages::telemetry_ack> (network, data));
		data.unknown_data = { 0xaa, 0xbb, 0xcc };
		add ("telemetry_ack unknown data", std::make_unique<nano::messages::telemetry_ack> (network, data));
	}

	// Ascending bootstrap messages declare their payload length in the header
	auto add_asc_pull_req = [&add, &network] (std::string name, nano::messages::asc_pull_type type, nano::messages::asc_pull_req::payload_variant payload) {
		auto message = std::make_unique<nano::messages::asc_pull_req> (network);
		message->id = 7;
		message->type = type;
		message->payload = std::move (payload);
		add (std::move (name), std::move (message));
	};
	add_asc_pull_req ("asc_pull_req blocks", nano::messages::asc_pull_type::blocks, nano::messages::asc_pull_req::blocks_payload{ .start = nano::test::random_hash_or_account (), .count = 128, .start_type = nano::messages::asc_pull_req::hash_type::block });
	add_asc_pull_req ("asc_pull_req account_info", nano::messages::asc_pull_type::account_info, nano::messages::asc_pull_req::account_info_payload{ .target = nano::test::random_hash_or_account (), .target_type = nano::messages::asc_pull_req::hash_type::account });
	add_asc_pull_req ("asc_pull_req frontiers", nano::messages::asc_pull_type::frontiers, nano::messages::asc_pull_req::frontiers_payload{ .start = nano::test::random_account (), .count = 1000 });
	add_asc_pull_req ("asc_pull_req blocks_random", nano::messages::asc_pull_type::blocks_random, nano::messages::asc_pull_req::blocks_random_payload{ .hashes = { nano::test::random_hash (), nano::test::random_hash () } });
	add_asc_pull_req ("asc_pull_req topo_index", nano::messages::asc_pull_type::topo_index, nano::messages::asc_pull_req::topo_index_payload{ .start = nano::topo_key{ 42, nano::test::random_hash () }, .count = 777 });

	auto add_asc_pull_ack = [&add, &network] (std::string name, nano::messages::asc_pull_type type, nano::messages::asc_pull_ack::payload_variant payload) {
		auto message = std::make_unique<nano::messages::asc_pull_ack> (network);
		message->id = 11;
		message->type = type;
		message->payload = std::move (payload);
		add (std::move (name), std::move (message));
	};
	add_asc_pull_ack ("asc_pull_ack blocks", nano::messages::asc_pull_type::blocks, nano::messages::asc_pull_ack::blocks_payload{ .blocks = { nano::test::random_block (), nano::test::random_block () } });
	add_asc_pull_ack ("asc_pull_ack blocks empty", nano::messages::asc_pull_type::blocks, nano::messages::asc_pull_ack::blocks_payload{});
	add_asc_pull_ack ("asc_pull_ack account_info", nano::messages::asc_pull_type::account_info, nano::messages::asc_pull_ack::account_info_payload{ .account = nano::test::random_account (), .account_open = nano::test::random_hash (), .account_head = nano::test::random_hash (), .account_block_count = 932932132, .account_conf_frontier = nano::test::random_hash (), .account_conf_height = 847312 });
	add_asc_pull_ack ("asc_pull_ack frontiers", nano::messages::asc_pull_type::frontiers, nano::messages::asc_pull_ack::frontiers_payload{ .frontiers = { { nano::test::random_account (), nano::test::random_hash () } } });
	add_asc_pull_ack ("asc_pull_ack topo_index", nano::messages::asc_pull_type::topo_index, nano::messages::asc_pull_ack::topo_index_payload{ .entries = { nano::topo_key{ 1, nano::test::random_hash () }, nano::topo_key{ 2, nano::test::random_hash () } } });
	add_asc_pull_ack ("asc_pull_ack topo_index empty", nano::messages::asc_pull_type::topo_index, nano::messages::asc_pull_ack::topo_index_payload{});

	// Vote relay messages declare their payload length in the header, an empty representative list asks for votes from any representative
	add ("vote_relay_req", std::make_unique<nano::messages::vote_relay_req> (network, 7, random_qualified_hashes (1)));
	add ("vote_relay_req non_final", std::make_unique<nano::messages::vote_relay_req> (network, 7, random_qualified_hashes (1), std::vector<nano::account>{ key.pub }, nano::vote_finality::any));
	{
		std::vector<nano::account> reps;
		for (std::size_t n = 0; n < nano::messages::vote_relay_req::max_reps; ++n)
		{
			reps.push_back (nano::test::random_account ());
		}
		add ("vote_relay_req max", std::make_unique<nano::messages::vote_relay_req> (network, 7, random_qualified_hashes (nano::messages::vote_relay_req::max_hashes), reps));
	}
	// The highest vote version a relay request reads takes a byte, so it may name any version up to 255
	for (auto const version : { nano::vote_version::v2, static_cast<nano::vote_version> (255) })
	{
		auto message = std::make_unique<nano::messages::vote_relay_req> (network, /* id */ 7, random_qualified_hashes (2));
		message->vote_version = version;
		add ("vote_relay_req vote version " + std::to_string (static_cast<unsigned> (version)), std::move (message));
	}

	// An ack without votes terminates a relay request, each vote carries its own hash count
	{
		auto message = std::make_unique<nano::messages::vote_relay_ack> (network);
		message->id = 11;
		add ("vote_relay_ack empty", std::move (message));
	}
	add ("vote_relay_ack refused", std::make_unique<nano::messages::vote_relay_ack> (nano::messages::vote_relay_ack::refusal (network, 11)));
	add ("vote_relay_ack completed", std::make_unique<nano::messages::vote_relay_ack> (nano::messages::vote_relay_ack::completion (network, 11, std::vector<std::shared_ptr<nano::vote>>{ nano::test::make_final_vote (key, nano::test::random_hashes (1)) })));
	add ("vote_relay_ack", std::make_unique<nano::messages::vote_relay_ack> (network, 11, std::vector<std::shared_ptr<nano::vote>>{ nano::test::make_final_vote (key, nano::test::random_hashes (1)) }));
	{
		std::vector<std::shared_ptr<nano::vote>> votes;
		for (std::size_t n = 0; n < nano::messages::vote_relay_ack::max_votes; ++n)
		{
			votes.push_back (nano::test::make_vote (key, nano::test::random_hashes (n % 3)));
		}
		add ("vote_relay_ack max", std::make_unique<nano::messages::vote_relay_ack> (network, 11, votes));
	}

	// Vote requests declare their payload length in the header
	add ("vote_req", std::make_unique<nano::messages::vote_req> (network, 7, random_qualified_hashes (1)));
	add ("vote_req non_final", std::make_unique<nano::messages::vote_req> (network, 7, random_qualified_hashes (1), nano::vote_finality::any));
	add ("vote_req max", std::make_unique<nano::messages::vote_req> (network, 7, random_qualified_hashes (nano::messages::vote_req::max_hashes)));
	// The highest vote version a request reads takes a byte, so it may name any version up to 255
	for (auto const version : { nano::vote_version::v2, static_cast<nano::vote_version> (255) })
	{
		auto message = std::make_unique<nano::messages::vote_req> (network, /* id */ 7, random_qualified_hashes (2));
		message->vote_version = version;
		add ("vote_req vote version " + std::to_string (static_cast<unsigned> (version)), std::move (message));
	}

	// A vote ack carries the votes that answer a request, possibly none, and a refusal carries none
	add ("vote_ack refused", std::make_unique<nano::messages::vote_ack> (nano::messages::vote_ack::refusal (network, 11)));
	add ("vote_ack without votes", std::make_unique<nano::messages::vote_ack> (network, 11, std::vector<std::shared_ptr<nano::vote>>{}));
	add ("vote_ack", std::make_unique<nano::messages::vote_ack> (network, 11, std::vector<std::shared_ptr<nano::vote>>{ nano::test::make_vote (key, nano::test::random_hashes (1)), nano::test::make_final_vote (key, nano::test::random_hashes (1)) }));
	{
		std::vector<std::shared_ptr<nano::vote>> votes;
		for (std::size_t n = 0; n < nano::messages::vote_ack::max_votes; ++n)
		{
			votes.push_back (nano::test::make_vote (key, nano::test::random_hashes (n % 3)));
		}
		add ("vote_ack max", std::make_unique<nano::messages::vote_ack> (network, 11, votes));
	}
	add ("vote_publish", std::make_unique<nano::messages::vote_publish> (network, nano::test::make_vote (key, nano::test::random_hashes (1))));
	add ("vote_publish rebroadcast", std::make_unique<nano::messages::vote_publish> (nano::messages::vote_publish::rebroadcast (network, nano::test::make_final_vote (key, nano::test::random_hashes (2)))));
	add ("vote_publish max", std::make_unique<nano::messages::vote_publish> (network, nano::test::make_vote (key, nano::test::random_hashes (nano::vote::max_hashes))));
	{
		// Votes of version 2 in every message that carries votes, final ones and the largest version 2 vote among them
		auto second_version = [&key] (std::size_t count) {
			return std::make_shared<nano::vote> (key.pub, key.prv, nano::vote::timestamp_min, 0, random_qualified_hashes (count), nano::vote_version::v2);
		};
		auto final_second_version = [&key] (std::size_t count) {
			return std::make_shared<nano::vote> (key.pub, key.prv, nano::vote::timestamp_max, nano::vote::duration_max, random_qualified_hashes (count), nano::vote_version::v2);
		};
		add ("confirm_ack version 2", std::make_unique<nano::messages::confirm_ack> (network, second_version (3)));
		add ("confirm_ack version 2 final", std::make_unique<nano::messages::confirm_ack> (network, final_second_version (2)));
		add ("confirm_ack version 2 max", std::make_unique<nano::messages::confirm_ack> (network, second_version (nano::vote::max_hashes)));
		add ("vote_publish version 2", std::make_unique<nano::messages::vote_publish> (network, second_version (2)));
		add ("vote_publish version 2 rebroadcast", std::make_unique<nano::messages::vote_publish> (nano::messages::vote_publish::rebroadcast (network, final_second_version (2))));
		add ("vote_ack version 2", std::make_unique<nano::messages::vote_ack> (network, /* id */ 11, std::vector<std::shared_ptr<nano::vote>>{ second_version (1), final_second_version (2) }));
		add ("vote_relay_ack mixed versions", std::make_unique<nano::messages::vote_relay_ack> (network, 11, std::vector<std::shared_ptr<nano::vote>>{ nano::test::make_vote (key, nano::test::random_hashes (1)), second_version (1) }));

		// The zero qualified root, which no block sits at, has the one encoding compact () writes
		std::vector<nano::qualified_hash> const zero_root{ { nano::test::random_hash (), nano::qualified_root{} } };
		add ("vote_publish version 2 zero root", std::make_unique<nano::messages::vote_publish> (network, std::make_shared<nano::vote> (key.pub, key.prv, nano::vote::timestamp_min, /* duration */ 0, zero_root, nano::vote_version::v2)));
	}

	return samples;
}
