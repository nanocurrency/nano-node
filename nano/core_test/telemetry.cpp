#include <nano/lib/common.hpp>
#include <nano/lib/node_capabilities.hpp>
#include <nano/lib/rocksdbconfig.hpp>
#include <nano/lib/stream.hpp>
#include <nano/messages/telemetry.hpp>
#include <nano/node/network.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/telemetry.hpp>
#include <nano/node/transport/fake.hpp>
#include <nano/node/transport/tcp_config.hpp>
#include <nano/store/ledger_store.hpp>
#include <nano/test_common/network.hpp>
#include <nano/test_common/peer.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/telemetry.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <boost/endian/conversion.hpp>

#include <algorithm>
#include <numeric>

using namespace std::chrono_literals;

TEST (telemetry, signatures)
{
	nano::keypair node_id;
	nano::messages::telemetry_data data;
	data.node_id = node_id.pub;
	data.major_version = 20;
	data.minor_version = 1;
	data.patch_version = 5;
	data.pre_release_version = 2;
	data.maker = nano::messages::telemetry_maker::nf_pruned_node;
	data.database_backend = nano::messages::telemetry_database_backend::lmdb;
	data.confirmation_latency_ms_p50 = 250;
	data.confirmation_latency_ms_p90 = 500;
	data.confirmation_latency_ms_p99 = 750;
	data.bootstrap_status = nano::messages::telemetry_bootstrap_status::synced;
	data.timestamp = std::chrono::system_clock::time_point (100ms);
	data.sign (node_id);
	ASSERT_FALSE (data.validate_signature ());
	auto signature = data.signature;
	// Check that the signature is different if changing a piece of data
	data.maker = nano::messages::telemetry_maker::nf_node;
	data.sign (node_id);
	ASSERT_NE (data.signature, signature);
}

TEST (telemetry, unknown_data)
{
	nano::keypair node_id;
	nano::messages::telemetry_data data;
	data.node_id = node_id.pub;
	data.major_version = 20;
	data.minor_version = 1;
	data.patch_version = 5;
	data.pre_release_version = 2;
	data.maker = nano::messages::telemetry_maker::nf_pruned_node;
	data.timestamp = std::chrono::system_clock::time_point (100ms);
	data.unknown_data.push_back (1);
	data.sign (node_id);
	ASSERT_FALSE (data.validate_signature ());
}

// Old node (size_v1 payload) -> New node: signature must validate, new fields default to 0
TEST (telemetry, backward_compat_v1_to_new)
{
	nano::keypair node_id;
	nano::messages::telemetry_data data;
	data.node_id = node_id.pub;
	data.major_version = 20;
	data.minor_version = 1;
	data.patch_version = 5;
	data.pre_release_version = 2;
	data.maker = nano::messages::telemetry_maker::nf_pruned_node;
	data.timestamp = std::chrono::system_clock::time_point (100ms);
	data.active_difficulty = 0xffffffc000000000;

	// Simulate old node: serialize with size_v1 (no v2 fields)
	std::vector<uint8_t> old_payload;
	{
		nano::vectorstream stream (old_payload);
		nano::write (stream, data.signature);
		nano::write (stream, data.node_id);
		nano::write (stream, boost::endian::native_to_big (data.block_count));
		nano::write (stream, boost::endian::native_to_big (data.cemented_count));
		nano::write (stream, boost::endian::native_to_big (data.unchecked_count));
		nano::write (stream, boost::endian::native_to_big (data.account_count));
		nano::write (stream, boost::endian::native_to_big (data.bandwidth_cap));
		nano::write (stream, boost::endian::native_to_big (data.peer_count));
		nano::write (stream, data.protocol_version);
		nano::write (stream, boost::endian::native_to_big (data.uptime));
		nano::write (stream, data.genesis_block.bytes);
		nano::write (stream, data.major_version);
		nano::write (stream, data.minor_version);
		nano::write (stream, data.patch_version);
		nano::write (stream, data.pre_release_version);
		nano::write (stream, static_cast<uint8_t> (data.maker));
		nano::write (stream, boost::endian::native_to_big (std::chrono::duration_cast<std::chrono::milliseconds> (data.timestamp.time_since_epoch ()).count ()));
		nano::write (stream, boost::endian::native_to_big (data.active_difficulty));
	}

	// Sign using only old-format fields (without signature prefix)
	std::vector<uint8_t> sign_bytes (old_payload.begin () + sizeof (nano::signature), old_payload.end ());
	auto sig = nano::sign_message (node_id.prv, node_id.pub, sign_bytes.data (), sign_bytes.size ());
	std::copy (sig.bytes.begin (), sig.bytes.end (), old_payload.begin ());

	nano::messages::telemetry_data received;
	nano::bufferstream stream (old_payload.data (), old_payload.size ());
	received.deserialize (stream, nano::messages::telemetry_data::size_v1);

	ASSERT_EQ (received.version, nano::messages::telemetry_data_version::v1);
	ASSERT_EQ (received.database_backend, nano::messages::telemetry_database_backend::unknown);
	ASSERT_EQ (received.confirmation_latency_ms_p50, 0);
	ASSERT_EQ (received.confirmation_latency_ms_p90, 0);
	ASSERT_EQ (received.confirmation_latency_ms_p99, 0);
	ASSERT_EQ (received.bootstrap_status, nano::messages::telemetry_bootstrap_status::unknown);
	ASSERT_FALSE (received.validate_signature ());
	ASSERT_EQ (received.node_id, node_id.pub);
}

// New node (v2 payload) -> Old v1 node: extra v2 bytes go to unknown_data, signature validates
TEST (telemetry, forward_compat_new_to_old)
{
	nano::keypair node_id;
	nano::messages::telemetry_data data;
	data.node_id = node_id.pub;
	data.major_version = 20;
	data.minor_version = 1;
	data.patch_version = 5;
	data.pre_release_version = 2;
	data.maker = nano::messages::telemetry_maker::nf_pruned_node;
	data.database_backend = nano::messages::telemetry_database_backend::lmdb;
	data.confirmation_latency_ms_p50 = 100;
	data.confirmation_latency_ms_p90 = 250;
	data.confirmation_latency_ms_p99 = 500;
	data.bootstrap_status = nano::messages::telemetry_bootstrap_status::synced;
	data.timestamp = std::chrono::system_clock::time_point (100ms);
	data.active_difficulty = 0xffffffc000000000;
	data.sign (node_id);
	ASSERT_FALSE (data.validate_signature ());

	// Serialize the new-format data (size_v2)
	std::vector<uint8_t> payload;
	{
		nano::vectorstream stream (payload);
		data.serialize (stream);
	}
	ASSERT_EQ (payload.size (), nano::messages::telemetry_data::size);

	// Simulate old v1 node deserializing: it only knows size_v1 as its latest_size
	nano::messages::telemetry_data old_received;
	uint16_t const old_latest_size = nano::messages::telemetry_data::size_v1;
	{
		nano::bufferstream stream (payload.data (), payload.size ());
		nano::read (stream, old_received.signature);
		nano::read (stream, old_received.node_id);
		nano::read (stream, old_received.block_count);
		boost::endian::big_to_native_inplace (old_received.block_count);
		nano::read (stream, old_received.cemented_count);
		boost::endian::big_to_native_inplace (old_received.cemented_count);
		nano::read (stream, old_received.unchecked_count);
		boost::endian::big_to_native_inplace (old_received.unchecked_count);
		nano::read (stream, old_received.account_count);
		boost::endian::big_to_native_inplace (old_received.account_count);
		nano::read (stream, old_received.bandwidth_cap);
		boost::endian::big_to_native_inplace (old_received.bandwidth_cap);
		nano::read (stream, old_received.peer_count);
		boost::endian::big_to_native_inplace (old_received.peer_count);
		nano::read (stream, old_received.protocol_version);
		nano::read (stream, old_received.uptime);
		boost::endian::big_to_native_inplace (old_received.uptime);
		nano::read (stream, old_received.genesis_block.bytes);
		nano::read (stream, old_received.major_version);
		nano::read (stream, old_received.minor_version);
		nano::read (stream, old_received.patch_version);
		nano::read (stream, old_received.pre_release_version);
		uint8_t maker_l;
		nano::read (stream, maker_l);
		old_received.maker = static_cast<nano::messages::telemetry_maker> (maker_l);
		uint64_t timestamp_l;
		nano::read (stream, timestamp_l);
		boost::endian::big_to_native_inplace (timestamp_l);
		old_received.timestamp = std::chrono::system_clock::time_point (std::chrono::milliseconds (timestamp_l));
		nano::read (stream, old_received.active_difficulty);
		boost::endian::big_to_native_inplace (old_received.active_difficulty);
		// Old node doesn't know about database_backend or new fields
		auto remaining = static_cast<uint16_t> (payload.size ()) - old_latest_size;
		ASSERT_EQ (remaining, nano::messages::telemetry_data::size_v2 - nano::messages::telemetry_data::size_v1);
		nano::read (stream, old_received.unknown_data, remaining);
	}

	ASSERT_EQ (old_received.database_backend, nano::messages::telemetry_database_backend::unknown);
	ASSERT_EQ (old_received.unknown_data.size (), nano::messages::telemetry_data::size_v2 - nano::messages::telemetry_data::size_v1);

	// Old node's validate_signature: serialize known fields + unknown_data
	std::vector<uint8_t> verify_bytes;
	{
		nano::vectorstream stream (verify_bytes);
		nano::write (stream, old_received.node_id);
		nano::write (stream, boost::endian::native_to_big (old_received.block_count));
		nano::write (stream, boost::endian::native_to_big (old_received.cemented_count));
		nano::write (stream, boost::endian::native_to_big (old_received.unchecked_count));
		nano::write (stream, boost::endian::native_to_big (old_received.account_count));
		nano::write (stream, boost::endian::native_to_big (old_received.bandwidth_cap));
		nano::write (stream, boost::endian::native_to_big (old_received.peer_count));
		nano::write (stream, old_received.protocol_version);
		nano::write (stream, boost::endian::native_to_big (old_received.uptime));
		nano::write (stream, old_received.genesis_block.bytes);
		nano::write (stream, old_received.major_version);
		nano::write (stream, old_received.minor_version);
		nano::write (stream, old_received.patch_version);
		nano::write (stream, old_received.pre_release_version);
		nano::write (stream, static_cast<uint8_t> (old_received.maker));
		nano::write (stream, boost::endian::native_to_big (std::chrono::duration_cast<std::chrono::milliseconds> (old_received.timestamp.time_since_epoch ()).count ()));
		nano::write (stream, boost::endian::native_to_big (old_received.active_difficulty));
		nano::write (stream, old_received.unknown_data);
	}
	ASSERT_FALSE (nano::validate_message (old_received.node_id, verify_bytes.data (), verify_bytes.size (), old_received.signature));
}

// Extension bits above the telemetry size mask must not inflate the parsed payload length
TEST (telemetry, deserialize_ignores_extension_bits_above_size_mask)
{
	nano::keypair node_id;
	nano::messages::telemetry_data data;
	data.node_id = node_id.pub;
	data.major_version = 20;
	data.minor_version = 1;
	data.patch_version = 5;
	data.pre_release_version = 2;
	data.maker = nano::messages::telemetry_maker::nf_pruned_node;
	data.database_backend = nano::messages::telemetry_database_backend::lmdb;
	data.confirmation_latency_ms_p50 = 250;
	data.confirmation_latency_ms_p90 = 500;
	data.confirmation_latency_ms_p99 = 750;
	data.timestamp = std::chrono::system_clock::time_point (100ms);
	data.sign (node_id);

	nano::messages::telemetry_ack ack{ nano::dev::network_params.network, data };
	std::vector<uint8_t> bytes;
	{
		nano::vectorstream stream (bytes);
		ack.serialize (stream);
	}
	ASSERT_GT (bytes.size (), nano::messages::message_header::size);

	// Set every extension bit above the size mask; the masked payload length must stay unchanged
	bool error = false;
	nano::bufferstream header_stream{ bytes.data (), nano::messages::message_header::size };
	nano::messages::message_header header{ error, header_stream };
	ASSERT_FALSE (error);
	auto const masked_size = nano::messages::telemetry_ack::size (header);
	header.extensions |= ~nano::messages::message_header::telemetry_size_mask;
	ASSERT_EQ (nano::messages::telemetry_ack::size (header), masked_size);

	nano::bufferstream payload_stream{ bytes.data () + nano::messages::message_header::size, bytes.size () - nano::messages::message_header::size };
	nano::messages::telemetry_ack received{ error, payload_stream, header };
	ASSERT_FALSE (error);
	ASSERT_EQ (received.data, data);
	ASSERT_TRUE (received.data.unknown_data.empty ());
	ASSERT_FALSE (received.data.validate_signature ());
}

TEST (telemetry, no_peers)
{
	nano::test::system system (1);

	auto responses = system.nodes[0]->telemetry.get_all_telemetries ();
	ASSERT_TRUE (responses.empty ());
}

TEST (telemetry, basic)
{
	nano::test::system system;
	nano::node_flags node_flags;
	auto node_client = system.add_node (node_flags);
	auto node_server = system.add_node (node_flags);

	// Request telemetry metrics
	auto channel = node_client->network.find_node_id (node_server->get_node_id ());
	ASSERT_NE (nullptr, channel);

	std::optional<nano::messages::telemetry_data> telemetry_data;
	ASSERT_TIMELY (5s, telemetry_data = node_client->telemetry.get_telemetry (channel->get_remote_endpoint ()));
	ASSERT_EQ (node_server->get_node_id (), telemetry_data->node_id);

	// Check the metrics are correct
	ASSERT_TRUE (nano::test::compare_telemetry (*telemetry_data, *node_server));

	// Call again straight away
	auto telemetry_data_2 = node_client->telemetry.get_telemetry (channel->get_remote_endpoint ());
	ASSERT_TRUE (telemetry_data_2);

	// Call again straight away
	auto telemetry_data_3 = node_client->telemetry.get_telemetry (channel->get_remote_endpoint ());
	ASSERT_TRUE (telemetry_data_3);

	// we expect at least one consecutive repeat of telemetry
	ASSERT_TRUE (*telemetry_data == telemetry_data_2 || telemetry_data_2 == telemetry_data_3);

	// Wait the cache period and check cache is not used
	WAIT (3s);

	std::optional<nano::messages::telemetry_data> telemetry_data_4;
	ASSERT_TIMELY (5s, telemetry_data_4 = node_client->telemetry.get_telemetry (channel->get_remote_endpoint ()));
	ASSERT_NE (*telemetry_data, *telemetry_data_4);
}

TEST (telemetry, invalid_endpoint)
{
	nano::test::system system (2);

	auto node_client = system.nodes.front ();
	auto node_server = system.nodes.back ();

	node_client->telemetry.trigger ();

	// Give some time for nodes to exchange telemetry
	WAIT (1s);

	nano::endpoint endpoint = *nano::parse_endpoint ("::ffff:240.0.0.0:12345");
	ASSERT_FALSE (node_client->telemetry.get_telemetry (endpoint));
}

TEST (telemetry, disconnected)
{
	nano::test::system system;
	nano::node_flags node_flags;
	auto node_client = system.add_node (node_flags);
	auto node_server = system.add_node (node_flags);

	auto channel = node_client->network.find_node_id (node_server->get_node_id ());
	ASSERT_NE (nullptr, channel);

	// Ensure telemetry is available before disconnecting
	ASSERT_TIMELY (5s, node_client->telemetry.get_telemetry (channel->get_remote_endpoint ()));

	system.stop_node (*node_server);
	ASSERT_TRUE (channel);

	// Ensure telemetry from disconnected peer is removed
	ASSERT_TIMELY (5s, !node_client->telemetry.get_telemetry (channel->get_remote_endpoint ()));
}

/*
 * A peer that floods telemetry requests has every one of them received, and the node keeps to its broadcast interval instead of answering each
 */
TEST (telemetry, dos_tcp)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	nano::test::peer peer{ node };
	ASSERT_TRUE (peer.handshake ());

	// Ten requests in a row
	nano::messages::telemetry_req const request{ nano::dev::network_params.network };
	for (int i = 0; i < 10; ++i)
	{
		ASSERT_TRUE (peer.send (request));
	}

	// The node receives all of them
	ASSERT_TIMELY_EQ (5s, 10, node.stats.count (nano::stat::type::message, nano::stat::detail::telemetry_req, nano::stat::dir::in));

	// The peer gets the two broadcasts a second a dev node sends, far fewer than it asked for
	ASSERT_ALWAYS (1s, peer.received<nano::messages::telemetry_ack> ().size () < 7);
}

TEST (telemetry, disable_metrics)
{
	nano::test::system system;
	nano::node_flags node_flags;
	auto node_client = system.add_node (node_flags);
	node_flags.disable_providing_telemetry_metrics = true;
	auto node_server = system.add_node (node_flags);

	// Try and request metrics from a node which is turned off but a channel is not closed yet
	auto channel = node_client->network.find_node_id (node_server->get_node_id ());
	ASSERT_NE (nullptr, channel);

	node_client->telemetry.trigger ();

	ASSERT_NEVER (1s, node_client->telemetry.get_telemetry (channel->get_remote_endpoint ()));

	// It should still be able to receive metrics though
	auto channel1 = node_server->network.find_node_id (node_client->get_node_id ());
	ASSERT_NE (nullptr, channel1);

	std::optional<nano::messages::telemetry_data> telemetry_data;
	ASSERT_TIMELY (5s, telemetry_data = node_server->telemetry.get_telemetry (channel1->get_remote_endpoint ()));

	ASSERT_TRUE (nano::test::compare_telemetry (*telemetry_data, *node_client));
}

/*
 * A telemetry ack filled up to the largest size its header can declare is read and passed on by the receiving node
 */
TEST (telemetry, max_possible_size)
{
	nano::test::system system;
	auto & node = *system.add_node ();
	nano::test::peer peer{ node };
	ASSERT_TRUE (peer.handshake ());

	// Unknown trailing data pads the ack to the size limit
	nano::messages::telemetry_data data;
	data.unknown_data.resize (nano::messages::message_header::telemetry_size_mask.to_ulong () - nano::messages::telemetry_data::latest_size);
	nano::messages::telemetry_ack const message{ nano::dev::network_params.network, data };

	ASSERT_TRUE (peer.send (message));
	ASSERT_TIMELY_EQ (5s, 1, node.stats.count (nano::stat::type::message, nano::stat::detail::telemetry_ack, nano::stat::dir::in));
	ASSERT_TRUE (peer.alive ());
}

TEST (telemetry, maker_pruning)
{
	nano::test::system system;
	nano::node_flags node_flags;
	auto node_client = system.add_node (node_flags);
	node_flags.enable_pruning = true;
	node_flags.disable_topo_index = true; // Topo index is incompatible with pruning
	nano::node_config config;
	config.enable_voting = false;
	auto node_server = system.add_node (config, node_flags);

	// Request telemetry metrics
	auto channel = node_client->network.find_node_id (node_server->get_node_id ());
	ASSERT_NE (nullptr, channel);

	std::optional<nano::messages::telemetry_data> telemetry_data;
	ASSERT_TIMELY (5s, telemetry_data = node_client->telemetry.get_telemetry (channel->get_remote_endpoint ()));
	ASSERT_EQ (node_server->get_node_id (), telemetry_data->node_id);

	// Ensure telemetry response indicates pruned node
	ASSERT_EQ (nano::messages::telemetry_maker::nf_pruned_node, telemetry_data->maker);
}

TEST (telemetry, maker_peering)
{
	nano::test::system system;
	nano::node_flags node_flags;
	node_flags.peering_only = true;
	auto & node = *system.add_node (node_flags);

	// A peering-only node advertises the peering maker and the no_ledger capability
	ASSERT_EQ (nano::messages::telemetry_maker::nf_peering_node, node.local_telemetry ().maker);
	ASSERT_TRUE (node.get_capabilities ().test (nano::node_capabilities::no_ledger));
}

TEST (telemetry, invalid_signature)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	auto telemetry = node.local_telemetry ();
	telemetry.block_count = 9999; // Change data so signature is no longer valid

	auto message = nano::messages::telemetry_ack{ nano::dev::network_params.network, telemetry };
	node.inbound (message, nano::test::fake_channel (node));

	ASSERT_TIMELY (5s, node.stats.count (nano::stat::type::telemetry, nano::stat::detail::invalid_signature) > 0);
	ASSERT_ALWAYS (1s, node.stats.count (nano::stat::type::telemetry, nano::stat::detail::process) == 0)
}

TEST (telemetry, mismatched_node_id)
{
	nano::test::system system;
	auto & node = *system.add_node ();

	auto telemetry = node.local_telemetry ();

	auto message = nano::messages::telemetry_ack{ nano::dev::network_params.network, telemetry };
	node.inbound (message, nano::test::fake_channel (node, /* node id */ { 123 }));

	ASSERT_TIMELY (5s, node.stats.count (nano::stat::type::telemetry, nano::stat::detail::node_id_mismatch) > 0);
	ASSERT_ALWAYS (1s, node.stats.count (nano::stat::type::telemetry, nano::stat::detail::process) == 0)
}

TEST (telemetry, ongoing_broadcasts)
{
	nano::test::system system;
	nano::node_flags node_flags;
	auto & node1 = *system.add_node (node_flags);
	auto & node2 = *system.add_node (node_flags);

	ASSERT_TIMELY (5s, node1.stats.count (nano::stat::type::telemetry, nano::stat::detail::process) >= 3);
	ASSERT_TIMELY (5s, node2.stats.count (nano::stat::type::telemetry, nano::stat::detail::process) >= 3)
}

// A well signed telemetry ack for another genesis strikes the peer off and disconnects it, on the thread that processes messages
TEST (telemetry, genesis_mismatch_excludes_peer)
{
	nano::test::system system (2);
	auto & node0 = *system.nodes[0];
	auto & node1 = *system.nodes[1];
	auto const channel0 = node0.network.find_node_id (node1.get_node_id ());
	auto const channel1 = node1.network.find_node_id (node0.get_node_id ());
	ASSERT_NE (nullptr, channel0);
	ASSERT_NE (nullptr, channel1);
	auto const endpoint = nano::transport::map_endpoint_to_tcp (channel0->get_remote_endpoint ());

	// Signed by node1's node id, reporting another genesis
	nano::messages::telemetry_data data;
	data.node_id = node1.node_id.pub;
	data.genesis_block = nano::block_hash{ 1 };
	data.sign (node1.node_id);
	nano::messages::telemetry_ack const ack{ nano::dev::network_params.network, data };
	channel1->send (ack, nano::transport::traffic_type::telemetry);

	// The exclusion runs before the mismatch is counted, so once it is counted the rest holds
	ASSERT_TIMELY_EQ (5s, 1, node0.stats.count (nano::stat::type::telemetry, nano::stat::detail::genesis_mismatch));
	ASSERT_EQ (1, node0.network.excluded_peers.score (endpoint));
	ASSERT_FALSE (channel0->alive ());
	auto const channels = node0.network.list ();
	ASSERT_EQ (channels.end (), std::find (channels.begin (), channels.end (), channel0));
}

/*
 * The node keeps telemetry for twice as many channels as its connection limits allow, and makes room once that is reached
 */
TEST (telemetry, max_size_from_connection_limits)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.tcp->max_inbound_connections = 1;
	config.tcp->max_outbound_connections = 1;
	auto & node = *system.add_node (config);

	// Valid telemetry from five channels, one more than twice the two connection slots
	for (int i = 0; i < 5; ++i)
	{
		nano::keypair key;
		auto data = node.local_telemetry ();
		data.node_id = key.pub;
		data.sign (key);
		ASSERT_TRUE (node.telemetry.process (nano::messages::telemetry_ack{ nano::dev::network_params.network, data }, nano::test::fake_channel (node, key.pub)));
	}

	// Every channel counts as inserted, and the fifth took the place of a live one, since none was closed
	ASSERT_EQ (4, node.telemetry.size ());
	ASSERT_EQ (5, node.stats.count (nano::stat::type::telemetry, nano::stat::detail::insert));
	ASSERT_EQ (1, node.stats.count (nano::stat::type::telemetry, nano::stat::detail::overfill));
}

/*
 * Telemetry reports the database backend the ledger store opened, not the configured one.
 * The two differ when LMDB is configured together with the deprecated `[node.rocksdb] enable`, which opens RocksDB.
 */
TEST (telemetry, database_backend)
{
	nano::test::system system;

	// A configured backend without the deprecated flag is reported as configured
	auto lmdb_node_config = system.default_config ();
	lmdb_node_config.database_backend = nano::database_backend::lmdb;
	auto & lmdb_node = *system.add_node (lmdb_node_config);
	ASSERT_EQ (nano::messages::telemetry_database_backend::lmdb, lmdb_node.local_telemetry ().database_backend);

	auto rocksdb_node_config = system.default_config ();
	rocksdb_node_config.database_backend = nano::database_backend::rocksdb;
	auto & rocksdb_node = *system.add_node (rocksdb_node_config);
	ASSERT_EQ (nano::messages::telemetry_database_backend::rocksdb, rocksdb_node.local_telemetry ().database_backend);

	// LMDB with the deprecated flag opens RocksDB, and telemetry follows the store
	auto flagged_node_config = system.default_config ();
	flagged_node_config.database_backend = nano::database_backend::lmdb;
	flagged_node_config.rocksdb_config->enable = true;
	auto & flagged_node = *system.add_node (flagged_node_config);
	ASSERT_EQ (nano::database_backend::rocksdb, flagged_node.store.backend.get_type ());
	ASSERT_EQ (nano::messages::telemetry_database_backend::rocksdb, flagged_node.local_telemetry ().database_backend);
}

/*
 * telemetry_index tests
 */

namespace
{
struct telemetry_index_context
{
	nano::test::system system;
	nano::node & node;
	nano::telemetry_config config;
	nano::telemetry_index index;

	explicit telemetry_index_context (std::size_t max_size) :
		node{ *system.add_node () },
		config{ nano::node_flags{}, nano::dev::network_params.network, nano::transport::tcp_config{ nano::dev::network_params.network } },
		index{ config }
	{
		config.max_size = max_size;
	}

	// A new live channel at a loopback endpoint with the given port
	std::shared_ptr<nano::transport::fake::channel> channel (uint16_t port = 1)
	{
		auto result = std::make_shared<nano::transport::fake::channel> (node);
		result->set_endpoint (nano::endpoint{ boost::asio::ip::address_v6::loopback (), port });
		return result;
	}
};

nano::messages::telemetry_data telemetry (uint64_t block_count)
{
	nano::messages::telemetry_data result;
	result.block_count = block_count;
	return result;
}
}

/*
 * Repeated telemetry from a channel refreshes its single entry, and readers see the latest data
 */
TEST (telemetry_index, update)
{
	telemetry_index_context ctx{ 4 };
	auto const now = std::chrono::steady_clock::now ();
	auto const channel = ctx.channel ();

	// The first report adds the entry, the second refreshes it
	ASSERT_EQ (nano::telemetry_index::result::insert, ctx.index.put (channel, telemetry (1), now));
	ASSERT_EQ (nano::telemetry_index::result::update, ctx.index.put (channel, telemetry (2), now + 1s));
	ASSERT_EQ (1, ctx.index.size ());

	// Readers get the refreshed data
	auto const data = ctx.index.get (channel->get_remote_endpoint (), now + 1s);
	ASSERT_TRUE (data);
	ASSERT_EQ (2, data->block_count);
}

/*
 * Cleanup erases entries not refreshed within the cache cutoff and entries of closed channels, counting each kind
 */
TEST (telemetry_index, cleanup)
{
	telemetry_index_context ctx{ 4 };
	auto const now = std::chrono::steady_clock::now ();
	auto const cutoff = ctx.config.cache_cutoff;
	auto const stale = ctx.channel ();
	auto const closed = ctx.channel ();
	auto const fresh = ctx.channel ();

	// One entry from before the cutoff, two from after it, one of which belongs to a closed channel
	ctx.index.put (stale, telemetry (1), now);
	ctx.index.put (closed, telemetry (1), now + cutoff);
	ctx.index.put (fresh, telemetry (1), now + cutoff);
	closed->close ();

	// Just past the first entry's cutoff, the stale and the closed entries go
	auto const result = ctx.index.cleanup (now + cutoff + 1ms);
	ASSERT_EQ (1, result.stale);
	ASSERT_EQ (1, result.dead);
	ASSERT_EQ (1, ctx.index.size ());
	ASSERT_TRUE (ctx.index.contains (fresh));
}

/*
 * Readers see only telemetry within the cache cutoff, even while a stale entry is still stored
 */
TEST (telemetry_index, get_skips_stale)
{
	telemetry_index_context ctx{ 4 };
	auto const now = std::chrono::steady_clock::now ();
	auto const cutoff = ctx.config.cache_cutoff;
	auto const older = ctx.channel (1);
	auto const newer = ctx.channel (2);

	// Two channels at distinct endpoints, reporting one cutoff apart
	ctx.index.put (older, telemetry (1), now);
	ctx.index.put (newer, telemetry (2), now + cutoff);

	// At the cutoff both are visible
	ASSERT_TRUE (ctx.index.get (older->get_remote_endpoint (), now + cutoff));
	ASSERT_EQ (2, ctx.index.get_all (now + cutoff).size ());

	// Past it the older one is hidden from readers, though still stored
	ASSERT_FALSE (ctx.index.get (older->get_remote_endpoint (), now + cutoff + 1ms));
	ASSERT_TRUE (ctx.index.get (newer->get_remote_endpoint (), now + cutoff + 1ms));
	auto const all = ctx.index.get_all (now + cutoff + 1ms);
	ASSERT_EQ (1, all.size ());
	ASSERT_EQ (2, all.at (newer->get_remote_endpoint ()).block_count);
	ASSERT_EQ (2, ctx.index.size ());
}

/*
 * A full index evicts the entry updated least recently, not the one inserted first.
 * A long-lived peer keeps refreshing its telemetry, so it outlasts peers that went quiet.
 */
TEST (telemetry_index, overfill_evicts_least_recently_updated)
{
	telemetry_index_context ctx{ 3 };
	auto const now = std::chrono::steady_clock::now ();
	auto const long_lived = ctx.channel ();
	auto const quiet = ctx.channel ();
	auto const recent = ctx.channel ();

	// Fill the index, then refresh the first entry so the second one becomes the least recently updated
	ASSERT_EQ (nano::telemetry_index::result::insert, ctx.index.put (long_lived, telemetry (1), now));
	ASSERT_EQ (nano::telemetry_index::result::insert, ctx.index.put (quiet, telemetry (1), now + 1s));
	ASSERT_EQ (nano::telemetry_index::result::insert, ctx.index.put (recent, telemetry (1), now + 2s));
	ASSERT_EQ (nano::telemetry_index::result::update, ctx.index.put (long_lived, telemetry (2), now + 3s));

	// A new channel takes the place of the quiet one, while the first one inserted stays
	auto const newcomer = ctx.channel ();
	ASSERT_EQ (nano::telemetry_index::result::overfill, ctx.index.put (newcomer, telemetry (1), now + 4s));
	ASSERT_EQ (3, ctx.index.size ());
	ASSERT_FALSE (ctx.index.contains (quiet));
	ASSERT_TRUE (ctx.index.contains (long_lived));
	ASSERT_TRUE (ctx.index.contains (recent));
	ASSERT_TRUE (ctx.index.contains (newcomer));
}

/*
 * A full index drops a closed channel's entry before any live one, even one updated less recently.
 * This keeps churned connections from pushing long-lived peers out.
 */
TEST (telemetry_index, overfill_prefers_closed_channel)
{
	telemetry_index_context ctx{ 3 };
	auto const now = std::chrono::steady_clock::now ();
	auto const long_lived = ctx.channel ();
	auto const other = ctx.channel ();
	auto const churned = ctx.channel ();

	// Fill the index, with the most recently updated channel closed afterwards
	ASSERT_EQ (nano::telemetry_index::result::insert, ctx.index.put (long_lived, telemetry (1), now));
	ASSERT_EQ (nano::telemetry_index::result::insert, ctx.index.put (other, telemetry (1), now + 1s));
	ASSERT_EQ (nano::telemetry_index::result::insert, ctx.index.put (churned, telemetry (1), now + 2s));
	churned->close ();

	// A new channel takes the closed channel's place, so both live entries stay
	auto const newcomer = ctx.channel ();
	ASSERT_EQ (nano::telemetry_index::result::erase_dead, ctx.index.put (newcomer, telemetry (1), now + 3s));
	ASSERT_EQ (3, ctx.index.size ());
	ASSERT_FALSE (ctx.index.contains (churned));
	ASSERT_TRUE (ctx.index.contains (long_lived));
	ASSERT_TRUE (ctx.index.contains (other));
	ASSERT_TRUE (ctx.index.contains (newcomer));
}
