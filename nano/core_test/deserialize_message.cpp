#include <nano/lib/block_type.hpp>
#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/duplicate_filter.hpp>
#include <nano/lib/enum_util.hpp>
#include <nano/lib/keypair.hpp>
#include <nano/lib/node_capabilities.hpp>
#include <nano/lib/stream.hpp>
#include <nano/lib/work.hpp>
#include <nano/messages/deserialize_message.hpp>
#include <nano/messages/messages.hpp>
#include <nano/messages/uniquers.hpp>
#include <nano/secure/network_params.hpp>
#include <nano/secure/vote.hpp>
#include <nano/test_common/random.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <typeinfo>
#include <utility>
#include <variant>
#include <vector>

namespace
{
std::vector<uint8_t> serialize_header (nano::messages::message_header const & header)
{
	std::vector<uint8_t> bytes;
	{
		nano::vectorstream stream{ bytes };
		header.serialize (stream);
	}
	return bytes;
}

// The part of a serialized message that follows its header
nano::buffer_view payload_of (std::vector<uint8_t> const & bytes)
{
	return nano::buffer_view{ bytes }.subspan (nano::messages::message_header::size);
}

// Name of the status a message type reports for a payload it cannot parse
std::string invalid_status (nano::messages::message_type type)
{
	return "invalid_" + std::string{ nano::messages::to_string (type) } + "_message";
}

// Serialized asc_pull_req of type blocks_random naming the given hashes, header included
std::vector<uint8_t> serialize_blocks_random_request (std::deque<nano::block_hash> const & hashes)
{
	nano::messages::asc_pull_req request{ nano::dev::network_params.network };
	request.id = 7;
	request.type = nano::messages::asc_pull_type::blocks_random;
	request.payload = nano::messages::asc_pull_req::blocks_random_payload{ .hashes = hashes };
	return *request.to_bytes ();
}

// Parses `payload` as the body of an asc_pull_req whose header announces exactly that length
nano::deserialize_message_result parse_asc_pull_req_payload (std::vector<uint8_t> const & payload)
{
	nano::messages::message_header header{ nano::dev::network_params.network, nano::messages::message_type::asc_pull_req };
	header.extensions = std::bitset<16> (payload.size () - nano::messages::asc_pull_req::partial_size);
	return nano::deserialize_message_payload (nano::buffer_view{ payload }, header, nano::dev::network_params.network);
}

// Serialized asc_pull_ack of type blocks carrying the given blocks, header included
std::vector<uint8_t> serialize_blocks_response (std::deque<std::shared_ptr<nano::block>> const & blocks)
{
	nano::messages::asc_pull_ack response{ nano::dev::network_params.network };
	response.id = 7;
	response.type = nano::messages::asc_pull_type::blocks;
	response.payload = nano::messages::asc_pull_ack::blocks_payload{ .blocks = blocks };
	return *response.to_bytes ();
}

// Parses `payload` as the body of an asc_pull_ack whose header announces exactly that length
nano::deserialize_message_result parse_asc_pull_ack_payload (std::vector<uint8_t> const & payload)
{
	nano::messages::message_header header{ nano::dev::network_params.network, nano::messages::message_type::asc_pull_ack };
	header.extensions = std::bitset<16> (payload.size () - nano::messages::asc_pull_ack::partial_size);
	return nano::deserialize_message_payload (nano::buffer_view{ payload }, header, nano::dev::network_params.network);
}

// A block as a block list writes it, its type byte followed by its body
std::vector<uint8_t> block_bytes (nano::block const & block)
{
	std::vector<uint8_t> bytes;
	{
		nano::vectorstream stream{ bytes };
		nano::serialize_block (stream, block);
	}
	return bytes;
}

// State block with enough work to pass the work check
std::shared_ptr<nano::block> make_block (nano::work_pool & pool)
{
	nano::keypair key;
	nano::block_builder builder;
	auto const previous = nano::test::random_hash ();
	return builder
	.state ()
	.account (key.pub)
	.previous (previous)
	.representative (key.pub)
	.balance (1)
	.link (nano::test::random_hash ())
	.sign (key.prv, key.pub)
	.work (*pool.generate (previous))
	.build ();
}

std::vector<nano::block_hash> random_hashes (std::size_t count)
{
	std::vector<nano::block_hash> hashes;
	for (std::size_t n = 0; n < count; ++n)
	{
		hashes.push_back (nano::test::random_hash ());
	}
	return hashes;
}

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

struct sample
{
	std::string name;
	std::unique_ptr<nano::messages::message> message;
};

// A message of every type, plus each variant that changes how the header declares the payload length
std::vector<sample> make_samples ()
{
	auto & network = nano::dev::network_params.network;
	nano::work_pool pool{ network, std::numeric_limits<unsigned>::max () };
	nano::keypair key;
	nano::block_builder builder;
	auto const previous = nano::test::random_hash ();

	std::vector<sample> samples;
	auto add = [&samples] (std::string name, std::unique_ptr<nano::messages::message> message) {
		samples.push_back ({ std::move (name), std::move (message) });
	};

	add ("keepalive", std::make_unique<nano::messages::keepalive> (network));

	// Publish takes its payload length from the block type
	add ("publish send", std::make_unique<nano::messages::publish> (network, builder.send ().previous (previous).destination (key.pub).balance (1).sign (key.prv, key.pub).work (*pool.generate (previous)).build ()));
	add ("publish receive", std::make_unique<nano::messages::publish> (network, builder.receive ().previous (previous).source (nano::test::random_hash ()).sign (key.prv, key.pub).work (*pool.generate (previous)).build ()));
	add ("publish open", std::make_unique<nano::messages::publish> (network, builder.open ().source (nano::test::random_hash ()).representative (key.pub).account (key.pub).sign (key.prv, key.pub).work (*pool.generate (key.pub)).build ()));
	add ("publish change", std::make_unique<nano::messages::publish> (network, builder.change ().previous (previous).representative (key.pub).sign (key.prv, key.pub).work (*pool.generate (previous)).build ()));
	add ("publish state", std::make_unique<nano::messages::publish> (network, make_block (pool)));

	// Confirmations move their entry count to a wider header field from 16 entries on, 255 is the most it holds
	for (std::size_t count : { 1, 16, 255 })
	{
		add ("confirm_req " + std::to_string (count), std::make_unique<nano::messages::confirm_req> (network, random_roots_hashes (count)));
		add ("confirm_ack " + std::to_string (count), std::make_unique<nano::messages::confirm_ack> (network, nano::test::make_vote (key, random_hashes (count))));
	}
	// A vote may carry no hashes at all, a request must name at least one
	add ("confirm_ack 0", std::make_unique<nano::messages::confirm_ack> (network, nano::test::make_vote (key, random_hashes (0))));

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

	// An ack without votes terminates a relay request, each vote carries its own hash count
	{
		auto message = std::make_unique<nano::messages::vote_relay_ack> (network);
		message->id = 11;
		add ("vote_relay_ack empty", std::move (message));
	}
	add ("vote_relay_ack refused", std::make_unique<nano::messages::vote_relay_ack> (nano::messages::vote_relay_ack::refusal (network, 11)));
	add ("vote_relay_ack completed", std::make_unique<nano::messages::vote_relay_ack> (nano::messages::vote_relay_ack::completion (network, 11, std::vector<std::shared_ptr<nano::vote>>{ nano::test::make_final_vote (key, random_hashes (1)) })));
	add ("vote_relay_ack", std::make_unique<nano::messages::vote_relay_ack> (network, 11, std::vector<std::shared_ptr<nano::vote>>{ nano::test::make_final_vote (key, random_hashes (1)) }));
	{
		std::vector<std::shared_ptr<nano::vote>> votes;
		for (std::size_t n = 0; n < nano::messages::vote_relay_ack::max_votes; ++n)
		{
			votes.push_back (nano::test::make_vote (key, random_hashes (n % 3)));
		}
		add ("vote_relay_ack max", std::make_unique<nano::messages::vote_relay_ack> (network, 11, votes));
	}

	// Vote requests declare their payload length in the header
	add ("vote_req", std::make_unique<nano::messages::vote_req> (network, 7, random_qualified_hashes (1)));
	add ("vote_req non_final", std::make_unique<nano::messages::vote_req> (network, 7, random_qualified_hashes (1), nano::vote_finality::any));
	add ("vote_req max", std::make_unique<nano::messages::vote_req> (network, 7, random_qualified_hashes (nano::messages::vote_req::max_hashes)));

	// A vote ack answers every requested block with an entry, with or without votes, a refusal carries neither
	add ("vote_ack refused", std::make_unique<nano::messages::vote_ack> (nano::messages::vote_ack::refusal (network, 11)));
	add ("vote_ack without votes", std::make_unique<nano::messages::vote_ack> (network, 11, std::vector<std::shared_ptr<nano::vote>>{}));
	add ("vote_ack", std::make_unique<nano::messages::vote_ack> (network, 11, std::vector<std::shared_ptr<nano::vote>>{ nano::test::make_vote (key, random_hashes (1)), nano::test::make_final_vote (key, random_hashes (1)) }));
	{
		std::vector<std::shared_ptr<nano::vote>> votes;
		for (std::size_t n = 0; n < nano::messages::vote_ack::max_votes; ++n)
		{
			votes.push_back (nano::test::make_vote (key, random_hashes (n % 3)));
		}
		add ("vote_ack max", std::make_unique<nano::messages::vote_ack> (network, 11, votes));
	}
	add ("vote_publish", std::make_unique<nano::messages::vote_publish> (network, nano::test::make_vote (key, random_hashes (1))));
	add ("vote_publish rebroadcast", std::make_unique<nano::messages::vote_publish> (nano::messages::vote_publish::rebroadcast (network, nano::test::make_final_vote (key, random_hashes (2)))));
	add ("vote_publish max", std::make_unique<nano::messages::vote_publish> (network, nano::test::make_vote (key, random_hashes (nano::vote::max_hashes))));
	{
		// Votes of version 2 in the messages that carry votes, the largest version 2 vote among them
		auto second_version = [&key] (std::size_t count) {
			return std::make_shared<nano::vote> (key.pub, key.prv, nano::vote::timestamp_min, 0, random_qualified_hashes (count), nano::vote_version::v2);
		};
		add ("confirm_ack version 2", std::make_unique<nano::messages::confirm_ack> (network, second_version (3)));
		add ("confirm_ack version 2 max", std::make_unique<nano::messages::confirm_ack> (network, second_version (nano::vote::max_hashes)));
		add ("vote_publish version 2", std::make_unique<nano::messages::vote_publish> (network, second_version (2)));
		add ("vote_relay_ack mixed versions", std::make_unique<nano::messages::vote_relay_ack> (network, 11, std::vector<std::shared_ptr<nano::vote>>{ nano::test::make_vote (key, random_hashes (1)), second_version (1) }));
	}

	return samples;
}
}

/*
 * Every message type the protocol defines passes header validation and parses back to the bytes it was serialized from,
 * while the two placeholder values are rejected
 */
TEST (deserialize_message_header, message_types)
{
	auto const & network = nano::dev::network_params.network;
	for (auto type : nano::enum_values<nano::messages::message_type> ())
	{
		SCOPED_TRACE (nano::messages::to_string (type));
		nano::messages::message_header header{ network, type };
		header.block_type_set (nano::block_type::state); // Publish derives its payload length from the block type
		if (type == nano::messages::message_type::confirm_ack)
		{
			header.vote_version_set (nano::vote_version::v1); // A confirm_ack derives it from the vote version, held in the same bits
		}
		auto const bytes = serialize_header (header);

		auto [parsed, status] = nano::deserialize_message_header (bytes, network);
		if (type == nano::messages::message_type::invalid || type == nano::messages::message_type::not_a_type)
		{
			ASSERT_FALSE (parsed);
			ASSERT_EQ (status, nano::deserialize_message_status::invalid_message_type);
		}
		else
		{
			ASSERT_TRUE (parsed);
			ASSERT_EQ (status, nano::deserialize_message_status::success);
			ASSERT_EQ (serialize_header (*parsed), bytes);
		}
	}
}

/*
 * Type values outside the enum, such as a retired type or one from a newer protocol, are rejected
 */
TEST (deserialize_message_header, unknown_message_type)
{
	auto const & network = nano::dev::network_params.network;
	auto const last_type = nano::enum_values<nano::messages::message_type> ().back ();
	std::vector<uint8_t> const unknown_types{ 0x09, static_cast<uint8_t> (static_cast<uint8_t> (last_type) + 1), 0xff };
	for (auto value : unknown_types)
	{
		SCOPED_TRACE (static_cast<int> (value));
		nano::messages::message_header header{ network, static_cast<nano::messages::message_type> (value) };

		auto [parsed, status] = nano::deserialize_message_header (serialize_header (header), network);
		ASSERT_FALSE (parsed);
		ASSERT_EQ (status, nano::deserialize_message_status::invalid_message_type);
	}
}

/*
 * A buffer shorter than a header is rejected at every length
 */
TEST (deserialize_message_header, short_buffer)
{
	auto const & network = nano::dev::network_params.network;
	auto const bytes = serialize_header (nano::messages::message_header{ network, nano::messages::message_type::keepalive });
	ASSERT_EQ (bytes.size (), nano::messages::message_header::size);
	for (std::size_t size = 0; size < bytes.size (); ++size)
	{
		SCOPED_TRACE (size);
		auto [parsed, status] = nano::deserialize_message_header (nano::buffer_view{ bytes.data (), size }, network);
		ASSERT_FALSE (parsed);
		ASSERT_EQ (status, nano::deserialize_message_status::invalid_header);
	}
}

/*
 * A header from another network is rejected
 */
TEST (deserialize_message_header, invalid_network)
{
	auto const & network = nano::dev::network_params.network;
	nano::messages::message_header header{ network, nano::messages::message_type::keepalive };
	header.network = nano::network_type::nano_live_network;
	ASSERT_NE (header.network, network.current_network);

	auto [parsed, status] = nano::deserialize_message_header (serialize_header (header), network);
	ASSERT_FALSE (parsed);
	ASSERT_EQ (status, nano::deserialize_message_status::invalid_network);
}

/*
 * The protocol version in use must be at least the minimum this node supports, newer versions are accepted
 */
TEST (deserialize_message_header, protocol_version)
{
	auto const & network = nano::dev::network_params.network;
	auto parse_version = [&network] (uint8_t version_using) {
		nano::messages::message_header header{ network, nano::messages::message_type::keepalive };
		header.version_using = version_using;
		return nano::deserialize_message_header (serialize_header (header), network);
	};

	auto [outdated, outdated_status] = parse_version (network.protocol_version_min - 1);
	ASSERT_FALSE (outdated);
	ASSERT_EQ (outdated_status, nano::deserialize_message_status::outdated_version);

	auto [oldest, oldest_status] = parse_version (network.protocol_version_min);
	ASSERT_TRUE (oldest);
	ASSERT_EQ (oldest_status, nano::deserialize_message_status::success);

	auto [newer, newer_status] = parse_version (network.protocol_version + 1);
	ASSERT_TRUE (newer);
	ASSERT_EQ (newer_status, nano::deserialize_message_status::success);
}

/*
 * A publish header must name an actual block type, since the payload length follows from it
 */
TEST (deserialize_message_header, publish_block_type)
{
	auto const & network = nano::dev::network_params.network;
	auto parse_block_type = [&network] (nano::block_type block_type) {
		nano::messages::message_header header{ network, nano::messages::message_type::publish };
		header.block_type_set (block_type);
		return nano::deserialize_message_header (serialize_header (header), network);
	};
	for (auto block_type : nano::enum_values<nano::block_type> ())
	{
		SCOPED_TRACE (nano::to_string (block_type));
		auto [parsed, status] = parse_block_type (block_type);
		if (block_type == nano::block_type::invalid || block_type == nano::block_type::not_a_block)
		{
			ASSERT_FALSE (parsed);
			ASSERT_EQ (status, nano::deserialize_message_status::invalid_header);
		}
		else
		{
			ASSERT_TRUE (parsed);
			ASSERT_EQ (status, nano::deserialize_message_status::success);
		}
	}

	// The header field has room for values the enum does not define
	auto [unknown, unknown_status] = parse_block_type (static_cast<nano::block_type> (0x0f));
	ASSERT_FALSE (unknown);
	ASSERT_EQ (unknown_status, nano::deserialize_message_status::invalid_header);
}

/*
 * A payload cut short of what its header declares is rejected with the status of its own message type
 */
TEST (deserialize_message_payload, truncated)
{
	auto const & network = nano::dev::network_params.network;
	for (auto const & sample : make_samples ())
	{
		auto const bytes = sample.message->to_bytes ();
		auto const payload = payload_of (*bytes);
		if (payload.empty ())
		{
			continue;
		}
		SCOPED_TRACE (sample.name);

		// Losing the last byte leaves every message short of a field or of the terminator that ends its list
		auto [message, status] = nano::deserialize_message_payload (payload.first (payload.size () - 1), sample.message->header, network);
		ASSERT_EQ (message, nullptr);
		ASSERT_EQ (nano::to_string (status), invalid_status (sample.message->type ()));
	}
}

/*
 * A payload with bytes past the end of its message is rejected, except by the types that leave room for fields added by newer protocol versions
 */
TEST (deserialize_message_payload, trailing_byte)
{
	auto const & network = nano::dev::network_params.network;
	std::set<nano::messages::message_type> const extensible{ nano::messages::message_type::telemetry_ack, nano::messages::message_type::asc_pull_req, nano::messages::message_type::asc_pull_ack, nano::messages::message_type::vote_relay_req, nano::messages::message_type::vote_relay_ack, nano::messages::message_type::vote_req, nano::messages::message_type::vote_ack, nano::messages::message_type::vote_publish };
	for (auto const & sample : make_samples ())
	{
		auto bytes = *sample.message->to_bytes ();
		if (bytes.size () == nano::messages::message_header::size)
		{
			continue; // A message without a payload never reads one
		}
		SCOPED_TRACE (sample.name);
		bytes.push_back (0);

		auto [message, status] = nano::deserialize_message_payload (payload_of (bytes), sample.message->header, network);
		if (extensible.contains (sample.message->type ()))
		{
			ASSERT_NE (message, nullptr);
			ASSERT_EQ (status, nano::deserialize_message_status::success);
		}
		else
		{
			ASSERT_EQ (message, nullptr);
			ASSERT_EQ (nano::to_string (status), invalid_status (sample.message->type ()));
		}
	}
}

/*
 * A header that names no message type is rejected even when the caller skipped header validation
 */
TEST (deserialize_message_payload, invalid_message_type)
{
	auto const & network = nano::dev::network_params.network;
	std::vector<nano::messages::message_type> const types{ nano::messages::message_type::invalid, nano::messages::message_type::not_a_type, static_cast<nano::messages::message_type> (0xff) };
	for (auto type : types)
	{
		SCOPED_TRACE (static_cast<int> (type));
		nano::messages::message_header const header{ network, type };

		auto [message, status] = nano::deserialize_message_payload (nano::buffer_view{}, header, network);
		ASSERT_EQ (message, nullptr);
		ASSERT_EQ (status, nano::deserialize_message_status::invalid_message_type);
	}
}

/*
 * A publish or vote carries the digest it is parsed with, the one it entered the duplicate filter under, which lets the receiver clear it from the filter so the same message can arrive again
 */
TEST (deserialize_message_payload, digest)
{
	auto & network = nano::dev::network_params.network;
	nano::work_pool pool{ network, std::numeric_limits<unsigned>::max () };
	nano::filter_digest const digest{ 34 };

	// A publish parsed with a digest carries it
	nano::messages::publish const publish{ network, make_block (pool) };
	auto const publish_bytes = publish.to_bytes ();
	auto [publish_filtered, publish_filtered_status] = nano::deserialize_message_payload (payload_of (*publish_bytes), publish.header, network, digest);
	ASSERT_NE (publish_filtered, nullptr);
	ASSERT_EQ (dynamic_cast<nano::messages::publish &> (*publish_filtered).digest, digest);

	// So does a vote
	nano::messages::confirm_ack const confirm_ack{ network, nano::test::make_vote (nano::keypair{}, random_hashes (1)) };
	auto const confirm_ack_bytes = confirm_ack.to_bytes ();
	auto [confirm_ack_filtered, confirm_ack_filtered_status] = nano::deserialize_message_payload (payload_of (*confirm_ack_bytes), confirm_ack.header, network, digest);
	ASSERT_NE (confirm_ack_filtered, nullptr);
	ASSERT_EQ (dynamic_cast<nano::messages::confirm_ack &> (*confirm_ack_filtered).digest, digest);
	nano::messages::vote_publish const vote_publish{ network, nano::test::make_vote (nano::keypair{}, random_hashes (1)) };
	auto const vote_publish_bytes = vote_publish.to_bytes ();
	auto [vote_publish_filtered, vote_publish_filtered_status] = nano::deserialize_message_payload (payload_of (*vote_publish_bytes), vote_publish.header, network, digest);
	ASSERT_NE (vote_publish_filtered, nullptr);
	ASSERT_EQ (dynamic_cast<nano::messages::vote_publish &> (*vote_publish_filtered).digest, digest);

	// Without a filter there is no digest to clear
	auto [publish_unfiltered, publish_unfiltered_status] = nano::deserialize_message_payload (payload_of (*publish_bytes), publish.header, network);
	ASSERT_NE (publish_unfiltered, nullptr);
	ASSERT_EQ (dynamic_cast<nano::messages::publish &> (*publish_unfiltered).digest, 0);
	auto [confirm_ack_unfiltered, confirm_ack_unfiltered_status] = nano::deserialize_message_payload (payload_of (*confirm_ack_bytes), confirm_ack.header, network);
	ASSERT_NE (confirm_ack_unfiltered, nullptr);
	ASSERT_EQ (dynamic_cast<nano::messages::confirm_ack &> (*confirm_ack_unfiltered).digest, 0);
	auto [vote_publish_unfiltered, vote_publish_unfiltered_status] = nano::deserialize_message_payload (payload_of (*vote_publish_bytes), vote_publish.header, network);
	ASSERT_NE (vote_publish_unfiltered, nullptr);
	ASSERT_EQ (dynamic_cast<nano::messages::vote_publish &> (*vote_publish_unfiltered).digest, 0);
}

/*
 * Uniquers make a repeated block or vote share one instance, as they do for the same block or vote arriving from many peers
 */
TEST (deserialize_message_payload, uniquers)
{
	auto & network = nano::dev::network_params.network;
	nano::work_pool pool{ network, std::numeric_limits<unsigned>::max () };

	nano::messages::publish const publish{ network, make_block (pool) };
	auto const publish_bytes = publish.to_bytes ();
	auto parse_block = [&] (nano::block_uniquer * uniquer) -> std::shared_ptr<nano::block> {
		auto [message, status] = nano::deserialize_message_payload (payload_of (*publish_bytes), publish.header, network, /* digest */ 0, uniquer);
		return message ? dynamic_cast<nano::messages::publish &> (*message).block : nullptr;
	};
	nano::block_uniquer block_uniquer;
	auto const block = parse_block (&block_uniquer);
	ASSERT_NE (block, nullptr);
	ASSERT_EQ (parse_block (&block_uniquer), block);
	auto const block_unshared = parse_block (nullptr);
	ASSERT_NE (block_unshared, nullptr);
	ASSERT_NE (block_unshared, block);

	nano::messages::confirm_ack const confirm_ack{ network, nano::test::make_vote (nano::keypair{}, random_hashes (1)) };
	auto const confirm_ack_bytes = confirm_ack.to_bytes ();
	auto parse_vote = [&] (nano::vote_uniquer * uniquer) -> std::shared_ptr<nano::vote> {
		auto [message, status] = nano::deserialize_message_payload (payload_of (*confirm_ack_bytes), confirm_ack.header, network, /* digest */ 0, nullptr, uniquer);
		return message ? dynamic_cast<nano::messages::confirm_ack &> (*message).vote : nullptr;
	};
	nano::vote_uniquer vote_uniquer;
	auto const vote = parse_vote (&vote_uniquer);
	ASSERT_NE (vote, nullptr);
	ASSERT_EQ (parse_vote (&vote_uniquer), vote);
	auto const vote_unshared = parse_vote (nullptr);
	ASSERT_NE (vote_unshared, nullptr);
	ASSERT_NE (vote_unshared, vote);

	// A relayed vote shares the instance of the same vote that arrived in a confirm_ack
	nano::messages::vote_relay_ack const relay_ack{ network, 1, { confirm_ack.vote } };
	auto const relay_ack_bytes = relay_ack.to_bytes ();
	auto parse_relayed = [&] (nano::vote_uniquer * uniquer) -> std::shared_ptr<nano::vote> {
		auto [message, status] = nano::deserialize_message_payload (payload_of (*relay_ack_bytes), relay_ack.header, network, /* digest */ 0, nullptr, uniquer);
		return message ? dynamic_cast<nano::messages::vote_relay_ack &> (*message).votes.at (0) : nullptr;
	};
	ASSERT_EQ (parse_relayed (&vote_uniquer), vote);
	auto const relayed_unshared = parse_relayed (nullptr);
	ASSERT_NE (relayed_unshared, nullptr);
	ASSERT_NE (relayed_unshared, vote);

	// So does the same vote answering a vote request
	nano::messages::vote_ack const vote_ack{ network, 1, { confirm_ack.vote } };
	auto const vote_ack_bytes = vote_ack.to_bytes ();
	auto parse_answer = [&] (nano::vote_uniquer * uniquer) -> std::shared_ptr<nano::vote> {
		auto [message, status] = nano::deserialize_message_payload (payload_of (*vote_ack_bytes), vote_ack.header, network, /* digest */ 0, nullptr, uniquer);
		return message ? dynamic_cast<nano::messages::vote_ack &> (*message).votes.at (0) : nullptr;
	};
	ASSERT_EQ (parse_answer (&vote_uniquer), vote);
	auto const answer_unshared = parse_answer (nullptr);
	ASSERT_NE (answer_unshared, nullptr);
	ASSERT_NE (answer_unshared, vote);

	// And the same vote flooded in a vote_publish
	nano::messages::vote_publish const vote_publish{ network, confirm_ack.vote };
	auto const vote_publish_bytes = vote_publish.to_bytes ();
	auto parse_published = [&] (nano::vote_uniquer * uniquer) -> std::shared_ptr<nano::vote> {
		auto [message, status] = nano::deserialize_message_payload (payload_of (*vote_publish_bytes), vote_publish.header, network, /* digest */ 0, nullptr, uniquer);
		return message ? dynamic_cast<nano::messages::vote_publish &> (*message).vote : nullptr;
	};
	ASSERT_EQ (parse_published (&vote_uniquer), vote);
	auto const published_unshared = parse_published (nullptr);
	ASSERT_NE (published_unshared, nullptr);
	ASSERT_NE (published_unshared, vote);
}

/*
 * A published block without enough work is rejected
 */
TEST (deserialize_message_payload, insufficient_work)
{
	auto const & network = nano::dev::network_params.network;
	nano::block_builder builder;
	auto block = builder
				 .send ()
				 .previous (0)
				 .destination (1)
				 .balance (20)
				 .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				 .work (0)
				 .build ();
	ASSERT_TRUE (network.work.validate_entry (*block)); // Work zero is not enough for this block
	nano::messages::publish const publish{ network, block };
	auto const bytes = publish.to_bytes ();

	auto [message, status] = nano::deserialize_message_payload (payload_of (*bytes), publish.header, network);
	ASSERT_EQ (message, nullptr);
	ASSERT_EQ (status, nano::deserialize_message_status::insufficient_work);
}

/*
 * Regression test for a remotely-triggerable null-pointer dereference (DoS)
 */
TEST (deserialize_message_payload, publish_not_a_block_does_not_crash)
{
	nano::block_uniquer block_uniquer;
	nano::vote_uniquer vote_uniquer;

	// Craft the malicious header: type = publish, block-type nibble = not_a_block
	nano::messages::message_header header{ nano::dev::network_params.network, nano::messages::message_type::publish };
	header.block_type_set (nano::block_type::not_a_block);

	std::vector<uint8_t> empty_payload;
	nano::buffer_view payload{ empty_payload.data (), empty_payload.size () };

	auto [message, status] = nano::deserialize_message_payload (payload, header, nano::dev::network_params.network, /* digest */ 0, &block_uniquer, &vote_uniquer);

	ASSERT_EQ (message, nullptr);
	ASSERT_EQ (status, nano::deserialize_message_status::invalid_publish_message);
}

/*
 * A confirmation request must name at least one root and hash, so a count of zero is rejected
 */
TEST (deserialize_message_payload, confirm_req_empty)
{
	auto const & network = nano::dev::network_params.network;
	nano::messages::message_header header{ network, nano::messages::message_type::confirm_req };
	header.block_type_set (nano::block_type::not_a_block);
	header.count_set (0);
	ASSERT_EQ (header.payload_length_bytes (), 0);
	auto const bytes = serialize_header (header);

	auto [message, status] = nano::deserialize_message_payload (payload_of (bytes), header, network);
	ASSERT_EQ (message, nullptr);
	ASSERT_EQ (status, nano::deserialize_message_status::invalid_confirm_req_message);
}

/*
 * A zero root and hash pair is skipped, which leaves fewer pairs than the header counts, so the request is rejected
 */
TEST (deserialize_message_payload, confirm_req_zero_pair)
{
	auto const & network = nano::dev::network_params.network;
	std::vector<std::pair<nano::block_hash, nano::root>> const roots_hashes{ { nano::test::random_hash (), nano::test::random_hash () }, { nano::block_hash (0), nano::root (0) } };
	nano::messages::confirm_req const confirm_req{ network, roots_hashes };
	auto const bytes = confirm_req.to_bytes ();

	auto [message, status] = nano::deserialize_message_payload (payload_of (*bytes), confirm_req.header, network);
	ASSERT_EQ (message, nullptr);
	ASSERT_EQ (status, nano::deserialize_message_status::invalid_confirm_req_message);
}

/*
 * An ascending bootstrap request or response naming a payload type the node does not know is rejected
 */
TEST (deserialize_message_payload, asc_pull_unknown_type)
{
	auto const & network = nano::dev::network_params.network;
	nano::messages::asc_pull_req request{ network };
	request.id = 7;
	request.type = nano::messages::asc_pull_type::account_info;
	request.payload = nano::messages::asc_pull_req::account_info_payload{ .target = nano::test::random_hash_or_account (), .target_type = nano::messages::asc_pull_req::hash_type::account };
	nano::messages::asc_pull_ack response{ network };
	response.id = 7;
	response.type = nano::messages::asc_pull_type::account_info;
	response.payload = nano::messages::asc_pull_ack::account_info_payload{ .account = nano::test::random_account () };

	// The payload type is the first byte after the header
	auto parse_as_type = [&network] (nano::messages::message const & message, uint8_t type) {
		auto bytes = *message.to_bytes ();
		bytes[nano::messages::message_header::size] = type;
		return nano::deserialize_message_payload (payload_of (bytes), message.header, network);
	};
	for (uint8_t type : { static_cast<uint8_t> (nano::messages::asc_pull_type::invalid), uint8_t{ 0xff } })
	{
		SCOPED_TRACE (static_cast<int> (type));
		auto [request_message, request_status] = parse_as_type (request, type);
		ASSERT_EQ (request_message, nullptr);
		ASSERT_EQ (request_status, nano::deserialize_message_status::invalid_asc_pull_req_message);

		auto [response_message, response_status] = parse_as_type (response, type);
		ASSERT_EQ (response_message, nullptr);
		ASSERT_EQ (response_status, nano::deserialize_message_status::invalid_asc_pull_ack_message);
	}
}

/*
 * A telemetry payload shorter than the oldest layout is rejected, one between two layouts parses as the older one and keeps the rest as unknown data
 */
TEST (deserialize_message_payload, telemetry_ack_sizes)
{
	auto const & network = nano::dev::network_params.network;
	auto parse_size = [&network] (std::size_t size) {
		nano::messages::message_header header{ network, nano::messages::message_type::telemetry_ack };
		header.extensions = size;
		std::vector<uint8_t> const payload (size, 0);
		return nano::deserialize_message_payload (payload, header, network);
	};
	auto const size_v1 = nano::messages::telemetry_data::size_v1;
	auto const size_v2 = nano::messages::telemetry_data::size_v2;

	auto [short_message, short_status] = parse_size (size_v1 - 1);
	ASSERT_EQ (short_message, nullptr);
	ASSERT_EQ (short_status, nano::deserialize_message_status::invalid_telemetry_ack_message);

	auto [between_message, between_status] = parse_size (size_v2 - 1);
	ASSERT_EQ (between_status, nano::deserialize_message_status::success);
	ASSERT_NE (between_message, nullptr);
	auto const & data = dynamic_cast<nano::messages::telemetry_ack const &> (*between_message).data;
	ASSERT_EQ (data.version, nano::messages::telemetry_data_version::v1);
	ASSERT_EQ (data.unknown_data.size (), size_v2 - 1 - size_v1);
}

/*
 * A timestamp beyond what the clock can hold is rejected instead of overflowing on conversion, the latest one it holds parses
 */
TEST (deserialize_message_payload, telemetry_ack_timestamp_range)
{
	auto const & network = nano::dev::network_params.network;
	nano::messages::telemetry_data data;
	data.timestamp = std::chrono::system_clock::time_point::max ();
	nano::messages::telemetry_ack const latest{ network, data };
	auto const latest_bytes = latest.to_bytes ();

	auto [latest_message, latest_status] = nano::deserialize_message_payload (payload_of (*latest_bytes), latest.header, network);
	ASSERT_EQ (latest_status, nano::deserialize_message_status::success);
	ASSERT_NE (latest_message, nullptr);

	// The timestamp precedes the active difficulty that ends the v1 fields, with every bit set it lies past any clock
	auto beyond_bytes = *latest_bytes;
	auto const timestamp_offset = nano::messages::message_header::size + nano::messages::telemetry_data::size_v1 - 2 * sizeof (uint64_t);
	std::fill_n (beyond_bytes.begin () + timestamp_offset, sizeof (uint64_t), 0xff);
	auto [beyond_message, beyond_status] = nano::deserialize_message_payload (payload_of (beyond_bytes), latest.header, network);
	ASSERT_EQ (beyond_message, nullptr);
	ASSERT_EQ (beyond_status, nano::deserialize_message_status::invalid_telemetry_ack_message);
}

/*
 * A handshake that neither queries nor responds has no payload and parses as such, rejecting it is left to the server
 */
TEST (deserialize_message_payload, node_id_handshake_empty)
{
	auto const & network = nano::dev::network_params.network;
	nano::messages::message_header const header{ network, nano::messages::message_type::node_id_handshake };
	ASSERT_EQ (header.payload_length_bytes (), 0);
	auto const bytes = serialize_header (header);

	auto [message, status] = nano::deserialize_message_payload (payload_of (bytes), header, network);
	ASSERT_EQ (status, nano::deserialize_message_status::success);
	ASSERT_NE (message, nullptr);
	auto const & handshake = dynamic_cast<nano::messages::node_id_handshake const &> (*message);
	ASSERT_FALSE (handshake.query.has_value ());
	ASSERT_FALSE (handshake.response.has_value ());
}

/*
 * A block list cut inside a block is rejected, since only the terminator ends the list.
 * The second of two blocks keeps its type byte and half of its body; the whole response fails rather than keeping the first block.
 */
TEST (deserialize_message_payload, asc_pull_ack_blocks_cut)
{
	auto const & network = nano::dev::network_params.network;
	auto const first = nano::test::random_block ();
	nano::messages::asc_pull_ack response{ network };
	response.id = 11;
	response.type = nano::messages::asc_pull_type::blocks;
	response.payload = nano::messages::asc_pull_ack::blocks_payload{ .blocks = { first, nano::test::random_block () } };
	auto const bytes = response.to_bytes ();

	// Each block is written as its type byte and its body, the cut leaves the second block its type byte and half of its body
	auto const block_size = 1 + nano::block::size (first->type ());
	auto const cut = nano::messages::asc_pull_ack::partial_size + block_size + block_size / 2;

	// The half block fails to parse, which fails the response instead of ending its list
	auto [message, status] = nano::deserialize_message_payload (payload_of (*bytes).first (cut), response.header, network);
	ASSERT_EQ (message, nullptr);
	ASSERT_EQ (status, nano::deserialize_message_status::invalid_asc_pull_ack_message);
}

/*
 * Every sample parses from its serialized bytes into the same message class and serializes back to the same bytes.
 * The samples cover every message type a header may carry, so a new type cannot be added without parsing support.
 */
TEST (deserialize_message, round_trip)
{
	auto const & network = nano::dev::network_params.network;
	std::set<nano::messages::message_type> sampled_types;
	for (auto const & sample : make_samples ())
	{
		SCOPED_TRACE (sample.name);
		auto const bytes = sample.message->to_bytes ();

		auto [message, status] = nano::deserialize_message (*bytes, network);
		ASSERT_EQ (status, nano::deserialize_message_status::success);
		ASSERT_NE (message, nullptr);
		auto const & parsed = *message;
		auto const & original = *sample.message;
		ASSERT_TRUE (typeid (parsed) == typeid (original));
		ASSERT_EQ (*message->to_bytes (), *bytes);

		sampled_types.insert (sample.message->type ());
	}
	for (auto type : nano::enum_values<nano::messages::message_type> ())
	{
		nano::messages::message_header const header{ network, type };
		EXPECT_EQ (sampled_types.contains (type), header.is_valid_message_type ()) << nano::messages::to_string (type);
	}
}

/*
 * A buffer holding more or less than the payload length its header declares is rejected
 */
TEST (deserialize_message, payload_length_mismatch)
{
	auto const & network = nano::dev::network_params.network;
	for (auto const & sample : make_samples ())
	{
		SCOPED_TRACE (sample.name);
		auto bytes = *sample.message->to_bytes ();

		bytes.push_back (0);
		auto [longer, longer_status] = nano::deserialize_message (bytes, network);
		ASSERT_EQ (longer, nullptr);
		ASSERT_EQ (longer_status, nano::deserialize_message_status::payload_length_mismatch);

		bytes.resize (bytes.size () - 2);
		if (bytes.size () < nano::messages::message_header::size)
		{
			continue; // Without a payload, the missing byte is part of the header
		}
		auto [shorter, shorter_status] = nano::deserialize_message (bytes, network);
		ASSERT_EQ (shorter, nullptr);
		ASSERT_EQ (shorter_status, nano::deserialize_message_status::payload_length_mismatch);
	}
}

/*
 * A message whose header fails validation is rejected with the header's status
 */
TEST (deserialize_message, invalid_header)
{
	auto const & network = nano::dev::network_params.network;
	nano::messages::keepalive const keepalive{ network };
	auto bytes = *keepalive.to_bytes ();

	auto [short_message, short_status] = nano::deserialize_message (nano::buffer_view{ bytes }.first (nano::messages::message_header::size - 1), network);
	ASSERT_EQ (short_message, nullptr);
	ASSERT_EQ (short_status, nano::deserialize_message_status::invalid_header);

	nano::messages::message_header header{ network, nano::messages::message_type::keepalive };
	header.network = nano::network_type::nano_live_network;
	auto const header_bytes = serialize_header (header);
	std::copy (header_bytes.begin (), header_bytes.end (), bytes.begin ());
	auto [foreign_message, foreign_status] = nano::deserialize_message (bytes, network);
	ASSERT_EQ (foreign_message, nullptr);
	ASSERT_EQ (foreign_status, nano::deserialize_message_status::invalid_network);
}

/*
 * A publish whose header names no block is rejected before its payload length, which comes from the block type, is computed
 */
TEST (deserialize_message, publish_not_a_block)
{
	auto const & network = nano::dev::network_params.network;
	nano::messages::message_header header{ network, nano::messages::message_type::publish };
	header.block_type_set (nano::block_type::not_a_block);

	auto [message, status] = nano::deserialize_message (serialize_header (header), network);
	ASSERT_EQ (message, nullptr);
	ASSERT_EQ (status, nano::deserialize_message_status::invalid_header);
}

/*
 * A blocks random request carrying more hashes than the limit parses with the first max_hashes of them and the rest left unread.
 * A full request gets two more hashes spliced in before its zero terminator; the parsed request holds exactly max_hashes hashes, the first ones in wire order.
 */
TEST (deserialize_message_payload, asc_pull_blocks_random_over_limit)
{
	auto const limit = nano::messages::asc_pull_req::blocks_random_payload::max_hashes;
	std::deque<nano::block_hash> hashes;
	while (hashes.size () < limit)
	{
		hashes.push_back (nano::test::random_hash ());
	}
	auto const bytes = serialize_blocks_random_request (hashes);
	std::vector<uint8_t> payload (bytes.begin () + nano::messages::message_header::size, bytes.end ());

	// Two more hashes go in front of the zero terminator, which is the last hash on the wire
	for (int n = 0; n < 2; ++n)
	{
		auto const extra = nano::test::random_hash ();
		payload.insert (payload.end () - sizeof (nano::block_hash), extra.bytes.begin (), extra.bytes.end ());
	}

	auto [message, status] = parse_asc_pull_req_payload (payload);
	ASSERT_EQ (status, nano::deserialize_message_status::success);
	ASSERT_NE (message, nullptr);

	// Exactly the limit is kept, and it is the hashes that came first
	auto const & request = dynamic_cast<nano::messages::asc_pull_req const &> (*message);
	auto const & parsed = std::get<nano::messages::asc_pull_req::blocks_random_payload> (request.payload);
	ASSERT_EQ (parsed.hashes.size (), limit);
	ASSERT_EQ (parsed.hashes, hashes);
}

/*
 * A blocks random request with exactly max_hashes hashes and no terminator is rejected.
 * The parser reads one hash past the last accepted one to find the terminator, so a request cut right after the limit ends in a short read.
 */
TEST (deserialize_message_payload, asc_pull_blocks_random_missing_terminator)
{
	auto const limit = nano::messages::asc_pull_req::blocks_random_payload::max_hashes;
	std::deque<nano::block_hash> hashes;
	while (hashes.size () < limit)
	{
		hashes.push_back (nano::test::random_hash ());
	}
	auto const bytes = serialize_blocks_random_request (hashes);

	// Drop the zero terminator, the last hash on the wire
	std::vector<uint8_t> payload (bytes.begin () + nano::messages::message_header::size, bytes.end () - sizeof (nano::block_hash));

	auto [message, status] = parse_asc_pull_req_payload (payload);
	ASSERT_EQ (message, nullptr);
	ASSERT_EQ (status, nano::deserialize_message_status::invalid_asc_pull_req_message);
}

/*
 * A zero hash inside a blocks random request ends the list, as it is the terminator wherever it appears.
 * Three hashes are sent with the second one zero; the parsed request holds only the first, and what follows counts as trailing data.
 */
TEST (deserialize_message_payload, asc_pull_blocks_random_embedded_terminator)
{
	std::deque<nano::block_hash> const hashes{ nano::test::random_hash (), nano::block_hash{ 0 }, nano::test::random_hash () };
	auto const bytes = serialize_blocks_random_request (hashes);
	std::vector<uint8_t> const payload (bytes.begin () + nano::messages::message_header::size, bytes.end ());

	auto [message, status] = parse_asc_pull_req_payload (payload);
	ASSERT_EQ (status, nano::deserialize_message_status::success);
	ASSERT_NE (message, nullptr);

	// Only the hash before the zero survives
	auto const & request = dynamic_cast<nano::messages::asc_pull_req const &> (*message);
	auto const & parsed = std::get<nano::messages::asc_pull_req::blocks_random_payload> (request.payload);
	ASSERT_EQ (parsed.hashes.size (), 1);
	ASSERT_EQ (parsed.hashes.front (), hashes.front ());
}

/*
 * A confirm_ack whose header names a vote version this node cannot read is refused with its header, since the length of its payload follows from the version
 * Zero in a confirm_ack, as RsNano sends it, reads as version 1
 * A confirm_req names the highest version its sender reads, which leaves its length alone, so its header passes whatever version it names
 */
TEST (deserialize_message_header, confirm_vote_version)
{
	auto const & network = nano::dev::network_params.network;
	auto parse = [&network] (nano::messages::message_type type, unsigned version) {
		nano::messages::message_header header{ network, type };
		header.vote_version_set (static_cast<nano::vote_version> (version));
		auto [parsed, status] = nano::deserialize_message_header (serialize_header (header), network);
		return status;
	};

	// The versions this node reads pass in both
	for (auto const version : { nano::vote_version::v1, nano::vote_version::v2 })
	{
		ASSERT_EQ (nano::deserialize_message_status::success, parse (nano::messages::message_type::confirm_ack, static_cast<unsigned> (version)));
		ASSERT_EQ (nano::deserialize_message_status::success, parse (nano::messages::message_type::confirm_req, static_cast<unsigned> (version)));
	}

	// Zero passes in both
	ASSERT_EQ (nano::deserialize_message_status::success, parse (nano::messages::message_type::confirm_ack, 0));
	ASSERT_EQ (nano::deserialize_message_status::success, parse (nano::messages::message_type::confirm_req, 0));

	// Every other value of the four bits is refused in a confirm_ack and passes in a confirm_req
	for (unsigned version = static_cast<unsigned> (nano::vote::version_max) + 1; version <= 0xf; ++version)
	{
		ASSERT_EQ (nano::deserialize_message_status::invalid_header, parse (nano::messages::message_type::confirm_ack, version)) << version;
		ASSERT_EQ (nano::deserialize_message_status::success, parse (nano::messages::message_type::confirm_req, version)) << version;
	}
}

/*
 * RsNano sends a confirm_ack with only the hash count and the rebroadcast flag in its header, leaving zero where this node reads the vote version
 * Such a confirm_ack parses with its header and payload and carries the vote as sent, of version 1, for every hash count layout
 */
TEST (deserialize_message, confirm_ack_without_vote_version)
{
	auto const & network = nano::dev::network_params.network;
	nano::keypair key;
	for (std::size_t count : { 1, 15, 16, 255 })
	{
		SCOPED_TRACE (count);
		std::vector<nano::block_hash> hashes;
		for (std::size_t i = 0; i < count; ++i)
		{
			hashes.push_back (nano::test::random_hash ());
		}
		auto const vote = nano::test::make_vote (key, hashes);
		nano::messages::confirm_ack const ack{ network, vote, /* rebroadcasted */ true };

		// The same message with the vote version bits cleared, as RsNano writes it
		auto bytes = *ack.to_bytes ();
		auto header = ack.header;
		header.extensions &= ~nano::messages::message_header::vote_version_mask;
		auto const header_bytes = serialize_header (header);
		std::copy (header_bytes.begin (), header_bytes.end (), bytes.begin ());
		ASSERT_NE (bytes, *ack.to_bytes ());

		auto [parsed_header, header_status] = nano::deserialize_message_header (header_bytes, network);
		ASSERT_EQ (header_status, nano::deserialize_message_status::success);
		ASSERT_TRUE (parsed_header);
		ASSERT_EQ (parsed_header->vote_version (), nano::vote_version::v1);
		ASSERT_EQ (parsed_header->payload_length_bytes (), bytes.size () - nano::messages::message_header::size);

		auto [message, status] = nano::deserialize_message_payload (payload_of (bytes), *parsed_header, network);
		ASSERT_EQ (status, nano::deserialize_message_status::success);
		ASSERT_NE (message, nullptr);
		auto const & parsed = dynamic_cast<nano::messages::confirm_ack const &> (*message);
		ASSERT_EQ (*parsed.vote, *vote);
		ASSERT_TRUE (parsed.is_rebroadcasted ());
		ASSERT_FALSE (parsed.vote->validate ());
	}
}

/*
 * A confirm_req naming vote version 0 is malformed, since no version precedes the first, while one naming a version past those this node reads is a valid request
 */
TEST (deserialize_message_payload, confirm_req_vote_version)
{
	auto const & network = nano::dev::network_params.network;
	nano::messages::confirm_req const confirm_req{ network, nano::test::random_hash (), nano::test::random_hash () };
	auto const bytes = confirm_req.to_bytes ();

	// Parses the payload under a header naming the given version
	auto parse = [&] (unsigned version) {
		auto header = confirm_req.header;
		header.vote_version_set (static_cast<nano::vote_version> (version));
		auto [message, status] = nano::deserialize_message_payload (payload_of (*bytes), header, network);
		return status;
	};

	ASSERT_EQ (nano::deserialize_message_status::success, parse (1));
	ASSERT_EQ (nano::deserialize_message_status::success, parse (0xf));
	ASSERT_EQ (nano::deserialize_message_status::invalid_confirm_req_message, parse (0));
}

/*
 * A vote message naming a version newer than this node reads is reported as such, to be skipped, rather than refused as malformed
 * Version 0, which no node sends, is malformed
 */
TEST (deserialize_message, vote_message_version)
{
	auto const & network = nano::dev::network_params.network;
	nano::keypair key;
	auto const vote = nano::test::make_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 1 } });
	std::vector<nano::qualified_hash> const blocks{ { nano::block_hash{ 42 }, nano::qualified_root{ nano::root{ 42 }, nano::block_hash{ 42 } } } };

	// One message of each kind, with the status that refuses it as malformed
	std::vector<std::pair<std::unique_ptr<nano::messages::message>, nano::deserialize_message_status>> messages;
	messages.emplace_back (std::make_unique<nano::messages::vote_req> (network, 1, blocks), nano::deserialize_message_status::invalid_vote_req_message);
	messages.emplace_back (std::make_unique<nano::messages::vote_ack> (network, 1, std::vector<std::shared_ptr<nano::vote>>{ vote }), nano::deserialize_message_status::invalid_vote_ack_message);
	messages.emplace_back (std::make_unique<nano::messages::vote_publish> (network, vote), nano::deserialize_message_status::invalid_vote_publish_message);
	messages.emplace_back (std::make_unique<nano::messages::vote_relay_req> (network, 1, blocks), nano::deserialize_message_status::invalid_vote_relay_req_message);
	messages.emplace_back (std::make_unique<nano::messages::vote_relay_ack> (network, 1, std::vector<std::shared_ptr<nano::vote>>{ vote }), nano::deserialize_message_status::invalid_vote_relay_ack_message);

	for (auto const & [message, invalid] : messages)
	{
		SCOPED_TRACE (nano::messages::to_string (message->type ()));
		auto const bytes = *message->to_bytes ();

		// Parses the message with its version byte set to the given value
		auto status = [&bytes, &network] (uint8_t version) {
			auto copy = bytes;
			copy[nano::messages::message_header::size] = version;
			return std::get<1> (nano::deserialize_message (copy, network));
		};

		// Version 1 reads, 0 is malformed, and every later version is newer than this node reads
		ASSERT_EQ (nano::deserialize_message_status::success, status (1));
		ASSERT_EQ (invalid, status (0));
		ASSERT_EQ (nano::deserialize_message_status::newer_message_version, status (2));
		ASSERT_EQ (nano::deserialize_message_status::newer_message_version, status (0xff));
	}
}

/*
 * A block response carrying more blocks than the limit parses with the first max_blocks of them and the rest left unread.
 * A full response gets two more blocks spliced in before its terminator; the parsed response holds exactly max_blocks blocks, the first ones in wire order.
 */
TEST (deserialize_message_payload, asc_pull_ack_blocks_over_limit)
{
	auto const limit = nano::messages::asc_pull_ack::blocks_payload::max_blocks;
	std::deque<std::shared_ptr<nano::block>> blocks;
	while (blocks.size () < limit)
	{
		blocks.push_back (nano::test::random_block ());
	}
	auto const bytes = serialize_blocks_response (blocks);
	std::vector<uint8_t> payload (bytes.begin () + nano::messages::message_header::size, bytes.end ());

	// Two more blocks go in front of the terminator, which is the last byte on the wire
	for (int n = 0; n < 2; ++n)
	{
		auto const extra = block_bytes (*nano::test::random_block ());
		payload.insert (payload.end () - 1, extra.begin (), extra.end ());
	}

	auto [message, status] = parse_asc_pull_ack_payload (payload);
	ASSERT_EQ (status, nano::deserialize_message_status::success);
	ASSERT_NE (message, nullptr);

	// Exactly the limit is kept, and it is the blocks that came first
	auto const & response = dynamic_cast<nano::messages::asc_pull_ack const &> (*message);
	auto const & parsed = std::get<nano::messages::asc_pull_ack::blocks_payload> (response.payload).blocks;
	ASSERT_EQ (parsed.size (), limit);
	for (std::size_t n = 0; n < limit; ++n)
	{
		ASSERT_EQ (parsed[n]->hash (), blocks[n]->hash ());
	}
}

/*
 * A block response with exactly max_blocks blocks parses whole with its terminator and is rejected without it.
 * The parser reads one type byte past the last accepted block to find the terminator, so a response cut right after the limit ends in a short read.
 */
TEST (deserialize_message_payload, asc_pull_ack_blocks_missing_terminator)
{
	auto const limit = nano::messages::asc_pull_ack::blocks_payload::max_blocks;
	std::deque<std::shared_ptr<nano::block>> blocks;
	while (blocks.size () < limit)
	{
		blocks.push_back (nano::test::random_block ());
	}
	auto const bytes = serialize_blocks_response (blocks);

	// With its terminator the full response keeps every block
	std::vector<uint8_t> const full (bytes.begin () + nano::messages::message_header::size, bytes.end ());
	auto [full_message, full_status] = parse_asc_pull_ack_payload (full);
	ASSERT_EQ (full_status, nano::deserialize_message_status::success);
	ASSERT_NE (full_message, nullptr);
	ASSERT_EQ (std::get<nano::messages::asc_pull_ack::blocks_payload> (dynamic_cast<nano::messages::asc_pull_ack const &> (*full_message).payload).blocks.size (), limit);

	// Drop the terminator, the last byte on the wire
	std::vector<uint8_t> const payload (full.begin (), full.end () - 1);

	auto [message, status] = parse_asc_pull_ack_payload (payload);
	ASSERT_EQ (message, nullptr);
	ASSERT_EQ (status, nano::deserialize_message_status::invalid_asc_pull_ack_message);
}

/*
 * A terminator inside a block response ends the list, as it does wherever it appears.
 * One is spliced in between two blocks; the parsed response holds only the first block, and what follows counts as trailing data.
 */
TEST (deserialize_message_payload, asc_pull_ack_blocks_embedded_terminator)
{
	auto const first = nano::test::random_block ();
	auto const bytes = serialize_blocks_response ({ first, nano::test::random_block () });
	std::vector<uint8_t> payload (bytes.begin () + nano::messages::message_header::size, bytes.end ());

	// The terminator goes right after the first block, which follows the response type and id
	auto const first_end = nano::messages::asc_pull_ack::partial_size + block_bytes (*first).size ();
	payload.insert (payload.begin () + first_end, static_cast<uint8_t> (nano::block_type::not_a_block));

	auto [message, status] = parse_asc_pull_ack_payload (payload);
	ASSERT_EQ (status, nano::deserialize_message_status::success);
	ASSERT_NE (message, nullptr);

	// Only the block before the terminator survives
	auto const & response = dynamic_cast<nano::messages::asc_pull_ack const &> (*message);
	auto const & parsed = std::get<nano::messages::asc_pull_ack::blocks_payload> (response.payload).blocks;
	ASSERT_EQ (parsed.size (), 1);
	ASSERT_EQ (parsed.front ()->hash (), first->hash ());
}

/*
 * A type byte that names neither a block nor the terminator rejects a block list instead of ending it.
 * The terminator after two blocks is replaced by the enum's invalid placeholder and by a value outside the enum; both responses fail.
 */
TEST (deserialize_message_payload, asc_pull_ack_blocks_unknown_type)
{
	auto const bytes = serialize_blocks_response ({ nano::test::random_block (), nano::test::random_block () });
	for (auto const type : { static_cast<uint8_t> (nano::block_type::invalid), uint8_t{ 0x0f } })
	{
		SCOPED_TRACE (static_cast<int> (type));

		// The terminator is the last byte on the wire
		std::vector<uint8_t> payload (bytes.begin () + nano::messages::message_header::size, bytes.end ());
		payload.back () = type;

		auto [message, status] = parse_asc_pull_ack_payload (payload);
		ASSERT_EQ (message, nullptr);
		ASSERT_EQ (status, nano::deserialize_message_status::invalid_asc_pull_ack_message);
	}
}
