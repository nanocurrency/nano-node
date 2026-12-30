#include <nano/lib/config_template.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/jsonconfig.hpp>
#include <nano/lib/lmdbconfig.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/rocksdbconfig.hpp>
#include <nano/lib/rpcconfig.hpp>
#include <nano/lib/tomlconfig.hpp>
#include <nano/lib/walletconfig.hpp>
#include <nano/node/active_elections.hpp>
#include <nano/node/backlog_scan.hpp>
#include <nano/node/block_processor.hpp>
#include <nano/node/block_rebroadcaster.hpp>
#include <nano/node/bootstrap/bootstrap_config.hpp>
#include <nano/node/bootstrap/bootstrap_server.hpp>
#include <nano/node/bounded_backlog.hpp>
#include <nano/node/cementing_set.hpp>
#include <nano/node/daemonconfig.hpp>
#include <nano/node/fork_cache.hpp>
#include <nano/node/http_callbacks.hpp>
#include <nano/node/ipc/ipc_config.hpp>
#include <nano/node/local_block_broadcaster.hpp>
#include <nano/node/message_processor.hpp>
#include <nano/node/monitor.hpp>
#include <nano/node/network.hpp>
#include <nano/node/peer_history.hpp>
#include <nano/node/repcrawler.hpp>
#include <nano/node/scheduler/hinted.hpp>
#include <nano/node/scheduler/optimistic.hpp>
#include <nano/node/scheduler/priority.hpp>
#include <nano/node/transport/tcp_config.hpp>
#include <nano/node/vote_cache.hpp>
#include <nano/node/vote_generator.hpp>
#include <nano/node/vote_processor.hpp>
#include <nano/node/vote_rebroadcaster.hpp>
#include <nano/node/vote_replier.hpp>
#include <nano/node/wallet.hpp>
#include <nano/node/websocket.hpp>
#include <nano/node/work_generator.hpp>
#include <nano/store/txn_tracking.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <numeric>
#include <sstream>
#include <string>

using namespace std::chrono_literals;

TEST (toml_config, daemon_config_update_array)
{
	nano::tomlconfig t;
	std::filesystem::path data_path (".");
	nano::daemon_config c{ data_path, nano::dev::network_params };
	c.node.preconfigured_peers.push_back ("dev-peer.org");
	c.serialize_toml (t);
	c.deserialize_toml (t);
	ASSERT_EQ (c.node.preconfigured_peers[0], "dev-peer.org");
}

/** Empty rpc config file should match a default config object */
TEST (toml_config, rpc_config_deserialize_defaults)
{
	std::stringstream ss;

	// A config file with values that differs from devnet defaults
	ss << R"toml(
	[process]
	)toml";

	nano::tomlconfig t;
	t.read (ss);
	nano::rpc_config conf{ nano::dev::network_params.network };
	nano::rpc_config defaults{ nano::dev::network_params.network };
	conf.deserialize_toml (t);

	ASSERT_FALSE (t.get_error ()) << t.get_error ().get_message ();

	ASSERT_EQ (conf.address, defaults.address);
	ASSERT_EQ (conf.enable_control, defaults.enable_control);
	ASSERT_EQ (conf.max_json_depth, defaults.max_json_depth);
	ASSERT_EQ (conf.max_request_size, defaults.max_request_size);
	ASSERT_EQ (conf.port, defaults.port);

	ASSERT_EQ (conf.rpc_process.io_threads, defaults.rpc_process.io_threads);
	ASSERT_EQ (conf.rpc_process.ipc_address, defaults.rpc_process.ipc_address);
	ASSERT_EQ (conf.rpc_process.ipc_port, defaults.rpc_process.ipc_port);
	ASSERT_EQ (conf.rpc_process.num_ipc_connections, defaults.rpc_process.num_ipc_connections);

	ASSERT_EQ (conf.rpc_logging.log_rpc, defaults.rpc_logging.log_rpc);
}

/** Empty config file should match a default config object */
TEST (toml_config, daemon_config_deserialize_defaults)
{
	std::stringstream ss;
	ss << R"toml(
	[node]
	[node.backlog_scan]
	[node.bounded_backlog]
	[node.bootstrap]
	[node.bootstrap.topo_scan]
	[node.bootstrap_server]
	[node.block_processor]
	[node.diagnostics.txn_tracking]
	[node.httpcallback]
	[node.ipc.local]
	[node.ipc.tcp]
	[node.logging]
	[node.priority_scheduler]
	[node.statistics.log]
	[node.statistics.sampling]
	[node.vote_processor]
	[node.websocket]
	[node.lmdb]
	[node.rocksdb]
	[node.tcp]
	[node.network]
	[node.work_generator]
	[opencl]
	[rpc]
	[rpc.child_process]
	)toml";

	nano::tomlconfig t;
	t.read (ss);
	nano::daemon_config conf;
	nano::daemon_config defaults;
	conf.deserialize_toml (t);

	ASSERT_FALSE (t.get_error ()) << t.get_error ().get_message ();

	ASSERT_EQ (conf.opencl_enable, defaults.opencl_enable);
	ASSERT_EQ (conf.opencl.device, defaults.opencl.device);
	ASSERT_EQ (conf.opencl.platform, defaults.opencl.platform);
	ASSERT_EQ (conf.opencl.threads, defaults.opencl.threads);
	ASSERT_EQ (conf.rpc_enable, defaults.rpc_enable);
	ASSERT_EQ (conf.rpc.enable_sign_hash, defaults.rpc.enable_sign_hash);
	ASSERT_EQ (conf.rpc.child_process.enable, defaults.rpc.child_process.enable);
	ASSERT_EQ (conf.rpc.child_process.rpc_path, defaults.rpc.child_process.rpc_path);

	ASSERT_EQ (conf.node.active_elections->size, defaults.node.active_elections->size);
	ASSERT_EQ (conf.node.allow_local_peers, defaults.node.allow_local_peers);
	ASSERT_EQ (conf.node.backup_before_upgrade, defaults.node.backup_before_upgrade);
	ASSERT_EQ (conf.node.bandwidth_limit, defaults.node.bandwidth_limit);
	ASSERT_EQ (conf.node.bandwidth_limit_burst_ratio, defaults.node.bandwidth_limit_burst_ratio);
	ASSERT_EQ (conf.node.bootstrap_bandwidth_limit, defaults.node.bootstrap_bandwidth_limit);
	ASSERT_EQ (conf.node.bootstrap_bandwidth_burst_ratio, defaults.node.bootstrap_bandwidth_burst_ratio);
	ASSERT_EQ (conf.node.block_processor_batch_max_time, defaults.node.block_processor_batch_max_time);
	ASSERT_EQ (conf.node.bootstrap_serving_threads, defaults.node.bootstrap_serving_threads);
	ASSERT_EQ (conf.node.bootstrap_frontier_request_count, defaults.node.bootstrap_frontier_request_count);
	ASSERT_EQ (conf.node.bootstrap_fraction_numerator, defaults.node.bootstrap_fraction_numerator);
	ASSERT_EQ (conf.node.enable_voting, defaults.node.enable_voting);
	ASSERT_EQ (conf.node.external_address, defaults.node.external_address);
	ASSERT_EQ (conf.node.external_port, defaults.node.external_port);
	ASSERT_EQ (conf.node.io_threads, defaults.node.io_threads);
	ASSERT_EQ (conf.node.max_work_generate_multiplier, defaults.node.max_work_generate_multiplier);
	ASSERT_EQ (conf.node.network_threads, defaults.node.network_threads);
	ASSERT_EQ (conf.node.background_threads, defaults.node.background_threads);
	ASSERT_EQ (conf.node.secondary_work_peers, defaults.node.secondary_work_peers);
	ASSERT_EQ (conf.node.online_weight_minimum, defaults.node.online_weight_minimum);
	ASSERT_EQ (conf.node.representative_vote_weight_minimum, defaults.node.representative_vote_weight_minimum);
	ASSERT_EQ (conf.node.rep_crawler_weight_minimum, defaults.node.rep_crawler_weight_minimum);
	ASSERT_EQ (conf.node.password_fanout, defaults.node.password_fanout);
	ASSERT_EQ (conf.node.peering_port, defaults.node.peering_port);
	ASSERT_EQ (conf.node.pow_sleep_interval, defaults.node.pow_sleep_interval);
	ASSERT_EQ (conf.node.preconfigured_peers, defaults.node.preconfigured_peers);
	ASSERT_EQ (conf.node.preconfigured_representatives, defaults.node.preconfigured_representatives);
	ASSERT_EQ (conf.node.receive_minimum, defaults.node.receive_minimum);
	ASSERT_EQ (conf.node.unchecked_cutoff_time, defaults.node.unchecked_cutoff_time);
	ASSERT_EQ (conf.node.use_memory_pools, defaults.node.use_memory_pools);
	ASSERT_EQ (conf.node.vote_generator->delay, defaults.node.vote_generator->delay);
	ASSERT_EQ (conf.node.vote_minimum, defaults.node.vote_minimum);
	ASSERT_EQ (conf.node.work_peers, defaults.node.work_peers);
	ASSERT_EQ (conf.node.work_threads, defaults.node.work_threads);
	ASSERT_EQ (conf.node.max_queued_requests, defaults.node.max_queued_requests);
	ASSERT_EQ (conf.node.max_unchecked_blocks, defaults.node.max_unchecked_blocks);
	ASSERT_EQ (conf.node.max_backlog, defaults.node.max_backlog);
	ASSERT_EQ (conf.node.enable_upnp, defaults.node.enable_upnp);

	ASSERT_EQ (conf.node.backlog_scan->enable, defaults.node.backlog_scan->enable);
	ASSERT_EQ (conf.node.backlog_scan->batch_size, defaults.node.backlog_scan->batch_size);
	ASSERT_EQ (conf.node.backlog_scan->rate_limit, defaults.node.backlog_scan->rate_limit);
	ASSERT_EQ (conf.node.backlog_scan->duty_limit, defaults.node.backlog_scan->duty_limit);

	ASSERT_EQ (conf.node.bounded_backlog->enable, defaults.node.bounded_backlog->enable);
	ASSERT_EQ (conf.node.bounded_backlog->batch_size, defaults.node.bounded_backlog->batch_size);
	ASSERT_EQ (conf.node.bounded_backlog->scan_rate_limit, defaults.node.bounded_backlog->scan_rate_limit);
	ASSERT_EQ (conf.node.bounded_backlog->scan_duty_limit, defaults.node.bounded_backlog->scan_duty_limit);

	ASSERT_EQ (conf.node.websocket_config->enabled, defaults.node.websocket_config->enabled);
	ASSERT_EQ (conf.node.websocket_config->address, defaults.node.websocket_config->address);
	ASSERT_EQ (conf.node.websocket_config->port, defaults.node.websocket_config->port);
	ASSERT_EQ (conf.node.websocket_config->handshake_timeout, defaults.node.websocket_config->handshake_timeout);
	ASSERT_EQ (conf.node.websocket_config->idle_timeout, defaults.node.websocket_config->idle_timeout);
	ASSERT_EQ (conf.node.websocket_config->accept_retry_delay, defaults.node.websocket_config->accept_retry_delay);

	ASSERT_EQ (conf.node.http_callbacks->address, defaults.node.http_callbacks->address);
	ASSERT_EQ (conf.node.http_callbacks->port, defaults.node.http_callbacks->port);
	ASSERT_EQ (conf.node.http_callbacks->target, defaults.node.http_callbacks->target);
	ASSERT_EQ (conf.node.http_callbacks->timeout, defaults.node.http_callbacks->timeout);
	ASSERT_EQ (conf.node.http_callbacks->max_in_flight, defaults.node.http_callbacks->max_in_flight);

	ASSERT_EQ (conf.node.ipc_config->transport_domain.allow_unsafe, defaults.node.ipc_config->transport_domain.allow_unsafe);
	ASSERT_EQ (conf.node.ipc_config->transport_domain.enabled, defaults.node.ipc_config->transport_domain.enabled);
	ASSERT_EQ (conf.node.ipc_config->transport_domain.io_timeout, defaults.node.ipc_config->transport_domain.io_timeout);
	ASSERT_EQ (conf.node.ipc_config->transport_domain.io_threads, defaults.node.ipc_config->transport_domain.io_threads);
	ASSERT_EQ (conf.node.ipc_config->transport_domain.path, defaults.node.ipc_config->transport_domain.path);
	ASSERT_EQ (conf.node.ipc_config->transport_tcp.enabled, defaults.node.ipc_config->transport_tcp.enabled);
	ASSERT_EQ (conf.node.ipc_config->transport_tcp.io_timeout, defaults.node.ipc_config->transport_tcp.io_timeout);
	ASSERT_EQ (conf.node.ipc_config->transport_tcp.io_threads, defaults.node.ipc_config->transport_tcp.io_threads);
	ASSERT_EQ (conf.node.ipc_config->transport_tcp.port, defaults.node.ipc_config->transport_tcp.port);
	ASSERT_EQ (conf.node.ipc_config->flatbuffers.skip_unexpected_fields_in_json, defaults.node.ipc_config->flatbuffers.skip_unexpected_fields_in_json);
	ASSERT_EQ (conf.node.ipc_config->flatbuffers.verify_buffers, defaults.node.ipc_config->flatbuffers.verify_buffers);

	ASSERT_EQ (conf.node.txn_tracking->enable, defaults.node.txn_tracking->enable);
	ASSERT_EQ (conf.node.txn_tracking->min_read_txn_time, defaults.node.txn_tracking->min_read_txn_time);
	ASSERT_EQ (conf.node.txn_tracking->min_write_txn_time, defaults.node.txn_tracking->min_write_txn_time);

	ASSERT_EQ (conf.node.stats_config->max_samples, defaults.node.stats_config->max_samples);
	ASSERT_EQ (conf.node.stats_config->log_rotation_count, defaults.node.stats_config->log_rotation_count);
	ASSERT_EQ (conf.node.stats_config->log_samples_interval, defaults.node.stats_config->log_samples_interval);
	ASSERT_EQ (conf.node.stats_config->log_counters_interval, defaults.node.stats_config->log_counters_interval);
	ASSERT_EQ (conf.node.stats_config->log_headers, defaults.node.stats_config->log_headers);
	ASSERT_EQ (conf.node.stats_config->log_counters_filename, defaults.node.stats_config->log_counters_filename);
	ASSERT_EQ (conf.node.stats_config->log_samples_filename, defaults.node.stats_config->log_samples_filename);

	ASSERT_EQ (conf.node.lmdb_config->sync, defaults.node.lmdb_config->sync);
	ASSERT_EQ (conf.node.lmdb_config->max_databases, defaults.node.lmdb_config->max_databases);
	ASSERT_EQ (conf.node.lmdb_config->map_size, defaults.node.lmdb_config->map_size);

	ASSERT_EQ (conf.node.rocksdb_config->enable, defaults.node.rocksdb_config->enable);
	ASSERT_EQ (conf.node.rocksdb_config->io_threads, defaults.node.rocksdb_config->io_threads);
	ASSERT_EQ (conf.node.rocksdb_config->read_cache, defaults.node.rocksdb_config->read_cache);
	ASSERT_EQ (conf.node.rocksdb_config->write_cache, defaults.node.rocksdb_config->write_cache);

	ASSERT_EQ (conf.node.optimistic_scheduler->enable, defaults.node.optimistic_scheduler->enable);
	ASSERT_EQ (conf.node.optimistic_scheduler->gap_threshold, defaults.node.optimistic_scheduler->gap_threshold);
	ASSERT_EQ (conf.node.optimistic_scheduler->max_size, defaults.node.optimistic_scheduler->max_size);

	ASSERT_EQ (conf.node.hinted_scheduler->enable, defaults.node.hinted_scheduler->enable);
	ASSERT_EQ (conf.node.hinted_scheduler->hinting_threshold_percent, defaults.node.hinted_scheduler->hinting_threshold_percent);
	ASSERT_EQ (conf.node.hinted_scheduler->check_interval.count (), defaults.node.hinted_scheduler->check_interval.count ());
	ASSERT_EQ (conf.node.hinted_scheduler->block_cooldown.count (), defaults.node.hinted_scheduler->block_cooldown.count ());
	ASSERT_EQ (conf.node.hinted_scheduler->vacancy_threshold_percent, defaults.node.hinted_scheduler->vacancy_threshold_percent);

	ASSERT_EQ (conf.node.priority_scheduler->enable, defaults.node.priority_scheduler->enable);
	ASSERT_EQ (conf.node.priority_scheduler->max_blocks, defaults.node.priority_scheduler->max_blocks);
	ASSERT_EQ (conf.node.priority_scheduler->reserved_blocks, defaults.node.priority_scheduler->reserved_blocks);
	ASSERT_EQ (conf.node.priority_scheduler->reserved_elections, defaults.node.priority_scheduler->reserved_elections);
	ASSERT_EQ (conf.node.priority_scheduler->max_elections, defaults.node.priority_scheduler->max_elections);
	ASSERT_EQ (conf.node.priority_scheduler->cleanup_interval.count (), defaults.node.priority_scheduler->cleanup_interval.count ());
	ASSERT_EQ (conf.node.priority_scheduler->check_interval.count (), defaults.node.priority_scheduler->check_interval.count ());

	ASSERT_EQ (conf.node.vote_cache->enable, defaults.node.vote_cache->enable);
	ASSERT_EQ (conf.node.vote_cache->max_size, defaults.node.vote_cache->max_size);
	ASSERT_EQ (conf.node.vote_cache->max_voters, defaults.node.vote_cache->max_voters);

	ASSERT_EQ (conf.node.block_processor->verification_threads, defaults.node.block_processor->verification_threads);
	ASSERT_EQ (conf.node.block_processor->max_peer_queue, defaults.node.block_processor->max_peer_queue);
	ASSERT_EQ (conf.node.block_processor->max_system_queue, defaults.node.block_processor->max_system_queue);
	ASSERT_EQ (conf.node.block_processor->priority_live, defaults.node.block_processor->priority_live);
	ASSERT_EQ (conf.node.block_processor->priority_bootstrap, defaults.node.block_processor->priority_bootstrap);
	ASSERT_EQ (conf.node.block_processor->priority_local, defaults.node.block_processor->priority_local);

	ASSERT_EQ (conf.node.vote_processor->max_pr_queue, defaults.node.vote_processor->max_pr_queue);
	ASSERT_EQ (conf.node.vote_processor->max_non_pr_queue, defaults.node.vote_processor->max_non_pr_queue);
	ASSERT_EQ (conf.node.vote_processor->pr_priority, defaults.node.vote_processor->pr_priority);
	ASSERT_EQ (conf.node.vote_processor->threads, defaults.node.vote_processor->threads);
	ASSERT_EQ (conf.node.vote_processor->batch_size, defaults.node.vote_processor->batch_size);

	ASSERT_EQ (conf.node.bootstrap->enable, defaults.node.bootstrap->enable);
	ASSERT_EQ (conf.node.bootstrap->enable_database_scan, defaults.node.bootstrap->enable_database_scan);
	ASSERT_EQ (conf.node.bootstrap->enable_dependency_walker, defaults.node.bootstrap->enable_dependency_walker);
	ASSERT_EQ (conf.node.bootstrap->channel_limit, defaults.node.bootstrap->channel_limit);
	ASSERT_EQ (conf.node.bootstrap->database_rate_limit, defaults.node.bootstrap->database_rate_limit);
	ASSERT_EQ (conf.node.bootstrap->database_warmup_ratio, defaults.node.bootstrap->database_warmup_ratio);
	ASSERT_EQ (conf.node.bootstrap->max_pull_count, defaults.node.bootstrap->max_pull_count);
	ASSERT_EQ (conf.node.bootstrap->request_timeout, defaults.node.bootstrap->request_timeout);
	ASSERT_EQ (conf.node.bootstrap->throttle_coefficient, defaults.node.bootstrap->throttle_coefficient);
	ASSERT_EQ (conf.node.bootstrap->throttle_wait, defaults.node.bootstrap->throttle_wait);
	ASSERT_EQ (conf.node.bootstrap->block_processor_threshold, defaults.node.bootstrap->block_processor_threshold);
	ASSERT_EQ (conf.node.bootstrap->max_requests, defaults.node.bootstrap->max_requests);

	ASSERT_EQ (conf.node.bootstrap->topo_scan.repair_rate_limit, defaults.node.bootstrap->topo_scan.repair_rate_limit);
	ASSERT_EQ (conf.node.bootstrap->topo_scan.repair_duty_limit, defaults.node.bootstrap->topo_scan.repair_duty_limit);

	ASSERT_EQ (conf.node.bootstrap_server->channel_limit, defaults.node.bootstrap_server->channel_limit);
	ASSERT_EQ (conf.node.bootstrap_server->threads, defaults.node.bootstrap_server->threads);
	ASSERT_EQ (conf.node.bootstrap_server->batch_size, defaults.node.bootstrap_server->batch_size);
	ASSERT_EQ (conf.node.bootstrap_server->rate_limit, defaults.node.bootstrap_server->rate_limit);
	ASSERT_EQ (conf.node.bootstrap_server->duty_limit, defaults.node.bootstrap_server->duty_limit);

	ASSERT_EQ (conf.node.vote_replier->channel_limit, defaults.node.vote_replier->channel_limit);
	ASSERT_EQ (conf.node.vote_replier->threads, defaults.node.vote_replier->threads);
	ASSERT_EQ (conf.node.vote_replier->batch_size, defaults.node.vote_replier->batch_size);

	ASSERT_EQ (conf.node.message_processor->threads, defaults.node.message_processor->threads);
	ASSERT_EQ (conf.node.message_processor->max_queue, defaults.node.message_processor->max_queue);

	ASSERT_EQ (conf.node.peer_history->erase_cutoff, defaults.node.peer_history->erase_cutoff);
	ASSERT_EQ (conf.node.peer_history->check_interval, defaults.node.peer_history->check_interval);

	ASSERT_EQ (conf.node.tcp->max_inbound_connections, defaults.node.tcp->max_inbound_connections);
	ASSERT_EQ (conf.node.tcp->max_outbound_connections, defaults.node.tcp->max_outbound_connections);
	ASSERT_EQ (conf.node.tcp->max_attempts, defaults.node.tcp->max_attempts);
	ASSERT_EQ (conf.node.tcp->max_attempts_per_ip, defaults.node.tcp->max_attempts_per_ip);
	ASSERT_EQ (conf.node.tcp->bandwidth_allocation, defaults.node.tcp->bandwidth_allocation);
	ASSERT_EQ (conf.node.tcp->connect_timeout, defaults.node.tcp->connect_timeout);
	ASSERT_EQ (conf.node.tcp->handshake_timeout, defaults.node.tcp->handshake_timeout);
	ASSERT_EQ (conf.node.tcp->io_timeout, defaults.node.tcp->io_timeout);
	ASSERT_EQ (conf.node.tcp->reconnect_cooldown, defaults.node.tcp->reconnect_cooldown);

	ASSERT_EQ (conf.node.network->peer_reachout.count (), defaults.node.network->peer_reachout.count ());
	ASSERT_EQ (conf.node.network->cached_peer_reachout.count (), defaults.node.network->cached_peer_reachout.count ());
	ASSERT_EQ (conf.node.network->max_peers_per_ip, defaults.node.network->max_peers_per_ip);
	ASSERT_EQ (conf.node.network->max_peers_per_subnetwork, defaults.node.network->max_peers_per_subnetwork);
	ASSERT_EQ (conf.node.network->duplicate_filter_enable, defaults.node.network->duplicate_filter_enable);
	ASSERT_EQ (conf.node.network->duplicate_filter_size, defaults.node.network->duplicate_filter_size);
	ASSERT_EQ (conf.node.network->duplicate_filter_cutoff, defaults.node.network->duplicate_filter_cutoff);
	ASSERT_EQ (conf.node.network->minimum_fanout, defaults.node.network->minimum_fanout);

	ASSERT_EQ (conf.node.wallets->work_precache, defaults.node.wallets->work_precache);
	ASSERT_EQ (conf.node.wallets->work_precache_delay, defaults.node.wallets->work_precache_delay);

	ASSERT_EQ (conf.node.work_generator->local_generation, defaults.node.work_generator->local_generation);
	ASSERT_EQ (conf.node.work_generator->local_delay, defaults.node.work_generator->local_delay);
	ASSERT_EQ (conf.node.work_generator->peer_selection, defaults.node.work_generator->peer_selection);
	ASSERT_EQ (conf.node.work_generator->peer_delay, defaults.node.work_generator->peer_delay);
	ASSERT_EQ (conf.node.work_generator->peer_timeout, defaults.node.work_generator->peer_timeout);
	ASSERT_EQ (conf.node.work_generator->work_timeout, defaults.node.work_generator->work_timeout);
}

/** Deserialize a node config with non-default values */
TEST (toml_config, daemon_config_deserialize_no_defaults)
{
	std::stringstream ss;

	ss << R"toml(
	[node]
	allow_local_peers = false
	backup_before_upgrade = true
	bandwidth_limit = 999
	bandwidth_limit_burst_ratio = 999.9
	bootstrap_bandwidth_limit = 999
	bootstrap_bandwidth_burst_ratio = 999.9
	block_processor_batch_max_time = 999
	bootstrap_serving_threads = 999
	bootstrap_frontier_request_count = 9999
	bootstrap_fraction_numerator = 999
	enable_voting = false
	external_address = "0:0:0:0:0:ffff:7f01:101"
	external_port = 999
	io_threads = 999
	lmdb_max_dbs = 999
	network_threads = 999
	background_threads = 999
	online_weight_minimum = "999"
	representative_vote_weight_minimum = "999"
	rep_crawler_weight_minimum = "999"
	password_fanout = 999
	peering_port = 999
	pow_sleep_interval= 999
	preconfigured_peers = ["dev.org"]
	preconfigured_representatives = ["nano_3arg3asgtigae3xckabaaewkx3bzsh7nwz7jkmjos79ihyaxwphhm6qgjps4"]
	receive_minimum = "999"
	unchecked_cutoff_time = 999
	use_memory_pools = false
	vote_minimum = "999"
	work_peers = ["dev.org:999"]
	work_threads = 999
	max_work_generate_multiplier = 1.0
	max_queued_requests = 999
	max_unchecked_blocks = 999
	max_backlog = 999
	frontiers_confirmation = "always"
	enable_upnp = false

	[node.backlog_scan]
	enable = false
	batch_size = 999
	rate_limit = 999
	duty_limit = 99

	[node.bounded_backlog]
	enable = false
	batch_size = 999
	max_queued_notifications = 999
	scan_rate_limit = 999
	scan_duty_limit = 99

	[node.block_processor]
	verification_threads = 999
	max_peer_queue = 999
	max_system_queue = 999
	priority_live = 999
	priority_bootstrap = 999
	priority_local = 999

	[node.active_elections]
	size = 999
	hinted_limit_percentage = 90
	optimistic_limit_percentage = 90
	confirmation_history_size = 999
	confirmation_cache = 999

	[node.diagnostics.txn_tracking]
	enable = true
	ignore_writes_below_block_processor_max_time = false
	min_read_txn_time = 999
	min_write_txn_time = 999

	[node.httpcallback]
	address = "dev.org"
	port = 999
	target = "/dev"
	timeout = 999
	max_in_flight = 999

	[node.ipc.local]
	allow_unsafe = true
	enable = true
	io_timeout = 999
	io_threads = 999
	path = "/tmp/dev"

	[node.ipc.tcp]
	enable = true
	io_timeout = 999
	io_threads = 999
	port = 999

	[node.ipc.flatbuffers]
	skip_unexpected_fields_in_json = false
	verify_buffers = false

	[node.logging]
	bulk_pull = true
	flush = false
	insufficient_work = false
	ledger = true
	ledger_duplicate = true
	log_ipc = false
	log_to_cerr = true
	max_size = 999
	min_time_between_output = 999
	network = false
	network_keepalive = true
	network_message = true
	network_node_id_handshake = true
	network_telemetry_logging = true
	network_rejected_logging = true
	network_packet = true
	network_publish = true
	network_timeout = true
	node_lifetime_tracing = true
	rotation_size = 999
	single_line_record = true
	stable_log_filename = true
	timing = true
	active_update = true
	upnp_details = true
	vote = true
	rep_crawler = true
	work_generation_time = false

	[node.statistics]
	max_samples = 999

	[node.statistics.log]
	filename_counters = "devcounters.stat"
	filename_samples = "devsamples.stat"
	headers = false
	interval_counters = 999
	interval_samples = 999
	rotation_count = 999

	[node.websocket]
	accept_retry_delay = 999
	address = "0:0:0:0:0:ffff:7f01:101"
	enable = true
	handshake_timeout = 999
	idle_timeout = 999
	port = 999

	[node.lmdb]
	sync = "nosync_safe"
	max_databases = 999
	map_size = 999

	[node.optimistic_scheduler]
	enable = false
	gap_threshold = 999
	max_size = 999

	[node.hinted_scheduler]
	enable = false
	hinting_threshold = 99
	check_interval = 999
	block_cooldown = 999
	vacancy_threshold = 99

	[node.priority_scheduler]
	enable = false
	max_blocks = 999
	reserved_blocks = 999
	reserved_elections = 999
	max_elections = 999
	cleanup_interval = 999
	check_interval = 998

	[node.rocksdb]
	enable = true
	io_threads = 99
	read_cache = 99
	write_cache = 99
	max_log_files = 99
	log_level = "debug"

	[node.experimental]
	secondary_work_peers = ["dev.org:998"]
	max_pruning_age = 999
	max_pruning_depth = 999
	pruning_duty_limit = 99

	[node.vote_cache]
	enable = false
	max_size = 999
	max_voters = 999

	[node.vote_processor]
	max_pr_queue = 999
	max_non_pr_queue = 999
	pr_priority = 999
	threads = 999
	batch_size = 999

	[node.bootstrap]
	enable = false
	enable_frontier_scan = false
	enable_database_scan = true
	enable_dependency_walker = false
	channel_limit = 999
	database_rate_limit = 999
	database_warmup_ratio = 999
	max_pull_count = 999
	request_timeout = 999
	throttle_coefficient = 999
	throttle_wait = 999
	block_processor_threshold = 999
	max_requests = 999

	[node.bootstrap.topo_scan]
	repair_rate_limit = 999
	repair_duty_limit = 99

	[node.bootstrap_server]
	channel_limit = 999
	threads = 999
	batch_size = 999
	rate_limit = 999
	duty_limit = 99

	[node.vote_replier]
	channel_limit = 999
	threads = 999
	batch_size = 999

	[node.message_processor]
	threads = 999
	max_queue = 999

	[node.peer_history]
	erase_cutoff = 999
	check_interval = 999

	[node.tcp]
	max_inbound_connections = 999
	max_outbound_connections = 999
	max_attempts = 999
	max_attempts_per_ip = 999
	bandwidth_allocation = 999
	connect_timeout = 999
	handshake_timeout = 999
	io_timeout = 999
	reconnect_cooldown = 999

	[node.work_generator]
	local_generation = "never"
	local_delay = 999
	peer_selection = "one"
	peer_delay = 999
	peer_timeout = 999
	work_timeout = 999

	[node.network]
	peer_reachout = 999
	cached_peer_reachout = 9999
	max_peers_per_ip = 99
	max_peers_per_subnetwork = 99
	duplicate_filter_enable = false
	duplicate_filter_size = 9999999
	duplicate_filter_cutoff = 999
	minimum_fanout = 99

	[node.wallets]
	work_precache = false
	work_precache_delay = 999

	[node.vote_generator]
	delay = 999

	[opencl]
	device = 999
	enable = true
	platform = 999
	threads = 999

	[rpc]
	enable = true
	enable_sign_hash = true

	[rpc.child_process]
	enable = true
	rpc_path = "/dev/nano_rpc"
	)toml";

	nano::tomlconfig toml;
	toml.read (ss);
	nano::daemon_config conf;
	nano::daemon_config defaults;
	conf.deserialize_toml (toml);

	ASSERT_FALSE (toml.get_error ()) << toml.get_error ().get_message ();

	ASSERT_NE (conf.opencl_enable, defaults.opencl_enable);
	ASSERT_NE (conf.opencl.device, defaults.opencl.device);
	ASSERT_NE (conf.opencl.platform, defaults.opencl.platform);
	ASSERT_NE (conf.opencl.threads, defaults.opencl.threads);
	ASSERT_NE (conf.rpc_enable, defaults.rpc_enable);
	ASSERT_NE (conf.rpc.enable_sign_hash, defaults.rpc.enable_sign_hash);
	ASSERT_NE (conf.rpc.child_process.enable, defaults.rpc.child_process.enable);
	ASSERT_NE (conf.rpc.child_process.rpc_path, defaults.rpc.child_process.rpc_path);

	ASSERT_NE (conf.node.active_elections->size, defaults.node.active_elections->size);
	ASSERT_NE (conf.node.allow_local_peers, defaults.node.allow_local_peers);
	ASSERT_NE (conf.node.backup_before_upgrade, defaults.node.backup_before_upgrade);
	ASSERT_NE (conf.node.bandwidth_limit, defaults.node.bandwidth_limit);
	ASSERT_NE (conf.node.bandwidth_limit_burst_ratio, defaults.node.bandwidth_limit_burst_ratio);
	ASSERT_NE (conf.node.bootstrap_bandwidth_limit, defaults.node.bootstrap_bandwidth_limit);
	ASSERT_NE (conf.node.bootstrap_bandwidth_burst_ratio, defaults.node.bootstrap_bandwidth_burst_ratio);
	ASSERT_NE (conf.node.block_processor_batch_max_time, defaults.node.block_processor_batch_max_time);
	ASSERT_NE (conf.node.bootstrap_serving_threads, defaults.node.bootstrap_serving_threads);
	ASSERT_NE (conf.node.bootstrap_frontier_request_count, defaults.node.bootstrap_frontier_request_count);
	ASSERT_NE (conf.node.bootstrap_fraction_numerator, defaults.node.bootstrap_fraction_numerator);
	ASSERT_NE (conf.node.enable_voting, defaults.node.enable_voting);
	ASSERT_NE (conf.node.external_address, defaults.node.external_address);
	ASSERT_NE (conf.node.external_port, defaults.node.external_port);
	ASSERT_NE (conf.node.io_threads, defaults.node.io_threads);
	ASSERT_NE (conf.node.max_work_generate_multiplier, defaults.node.max_work_generate_multiplier);
	ASSERT_NE (conf.node.max_unchecked_blocks, defaults.node.max_unchecked_blocks);
	ASSERT_NE (conf.node.max_backlog, defaults.node.max_backlog);
	ASSERT_NE (conf.node.network_threads, defaults.node.network_threads);
	ASSERT_NE (conf.node.background_threads, defaults.node.background_threads);
	ASSERT_NE (conf.node.secondary_work_peers, defaults.node.secondary_work_peers);
	ASSERT_NE (conf.node.max_pruning_age, defaults.node.max_pruning_age);
	ASSERT_NE (conf.node.max_pruning_depth, defaults.node.max_pruning_depth);
	ASSERT_NE (conf.node.pruning_duty_limit, defaults.node.pruning_duty_limit);
	ASSERT_NE (conf.node.online_weight_minimum, defaults.node.online_weight_minimum);
	ASSERT_NE (conf.node.representative_vote_weight_minimum, defaults.node.representative_vote_weight_minimum);
	ASSERT_NE (conf.node.rep_crawler_weight_minimum, defaults.node.rep_crawler_weight_minimum);
	ASSERT_NE (conf.node.password_fanout, defaults.node.password_fanout);
	ASSERT_NE (conf.node.peering_port, defaults.node.peering_port);
	ASSERT_NE (conf.node.pow_sleep_interval, defaults.node.pow_sleep_interval);
	ASSERT_NE (conf.node.preconfigured_peers, defaults.node.preconfigured_peers);
	ASSERT_NE (conf.node.preconfigured_representatives, defaults.node.preconfigured_representatives);
	ASSERT_NE (conf.node.receive_minimum, defaults.node.receive_minimum);
	ASSERT_NE (conf.node.unchecked_cutoff_time, defaults.node.unchecked_cutoff_time);
	ASSERT_NE (conf.node.use_memory_pools, defaults.node.use_memory_pools);
	ASSERT_NE (conf.node.vote_generator->delay, defaults.node.vote_generator->delay);
	ASSERT_NE (conf.node.vote_minimum, defaults.node.vote_minimum);
	ASSERT_NE (conf.node.work_peers, defaults.node.work_peers);
	ASSERT_NE (conf.node.work_threads, defaults.node.work_threads);
	ASSERT_NE (conf.node.max_queued_requests, defaults.node.max_queued_requests);
	ASSERT_NE (conf.node.enable_upnp, defaults.node.enable_upnp);

	ASSERT_NE (conf.node.backlog_scan->enable, defaults.node.backlog_scan->enable);
	ASSERT_NE (conf.node.backlog_scan->batch_size, defaults.node.backlog_scan->batch_size);
	ASSERT_NE (conf.node.backlog_scan->rate_limit, defaults.node.backlog_scan->rate_limit);
	ASSERT_NE (conf.node.backlog_scan->duty_limit, defaults.node.backlog_scan->duty_limit);

	ASSERT_NE (conf.node.bounded_backlog->enable, defaults.node.bounded_backlog->enable);
	ASSERT_NE (conf.node.bounded_backlog->batch_size, defaults.node.bounded_backlog->batch_size);
	ASSERT_NE (conf.node.bounded_backlog->scan_rate_limit, defaults.node.bounded_backlog->scan_rate_limit);
	ASSERT_NE (conf.node.bounded_backlog->scan_duty_limit, defaults.node.bounded_backlog->scan_duty_limit);

	ASSERT_NE (conf.node.websocket_config->enabled, defaults.node.websocket_config->enabled);
	ASSERT_NE (conf.node.websocket_config->address, defaults.node.websocket_config->address);
	ASSERT_NE (conf.node.websocket_config->port, defaults.node.websocket_config->port);
	ASSERT_NE (conf.node.websocket_config->handshake_timeout, defaults.node.websocket_config->handshake_timeout);
	ASSERT_NE (conf.node.websocket_config->idle_timeout, defaults.node.websocket_config->idle_timeout);
	ASSERT_NE (conf.node.websocket_config->accept_retry_delay, defaults.node.websocket_config->accept_retry_delay);

	ASSERT_NE (conf.node.http_callbacks->address, defaults.node.http_callbacks->address);
	ASSERT_NE (conf.node.http_callbacks->port, defaults.node.http_callbacks->port);
	ASSERT_NE (conf.node.http_callbacks->target, defaults.node.http_callbacks->target);
	ASSERT_NE (conf.node.http_callbacks->timeout, defaults.node.http_callbacks->timeout);
	ASSERT_NE (conf.node.http_callbacks->max_in_flight, defaults.node.http_callbacks->max_in_flight);

	ASSERT_NE (conf.node.ipc_config->transport_domain.allow_unsafe, defaults.node.ipc_config->transport_domain.allow_unsafe);
	ASSERT_NE (conf.node.ipc_config->transport_domain.enabled, defaults.node.ipc_config->transport_domain.enabled);
	ASSERT_NE (conf.node.ipc_config->transport_domain.io_timeout, defaults.node.ipc_config->transport_domain.io_timeout);
	ASSERT_NE (conf.node.ipc_config->transport_domain.io_threads, defaults.node.ipc_config->transport_domain.io_threads);
	ASSERT_NE (conf.node.ipc_config->transport_domain.path, defaults.node.ipc_config->transport_domain.path);
	ASSERT_NE (conf.node.ipc_config->transport_tcp.enabled, defaults.node.ipc_config->transport_tcp.enabled);
	ASSERT_NE (conf.node.ipc_config->transport_tcp.io_timeout, defaults.node.ipc_config->transport_tcp.io_timeout);
	ASSERT_NE (conf.node.ipc_config->transport_tcp.io_threads, defaults.node.ipc_config->transport_tcp.io_threads);
	ASSERT_NE (conf.node.ipc_config->transport_tcp.port, defaults.node.ipc_config->transport_tcp.port);
	ASSERT_NE (conf.node.ipc_config->flatbuffers.skip_unexpected_fields_in_json, defaults.node.ipc_config->flatbuffers.skip_unexpected_fields_in_json);
	ASSERT_NE (conf.node.ipc_config->flatbuffers.verify_buffers, defaults.node.ipc_config->flatbuffers.verify_buffers);

	ASSERT_NE (conf.node.txn_tracking->enable, defaults.node.txn_tracking->enable);
	ASSERT_NE (conf.node.txn_tracking->min_read_txn_time, defaults.node.txn_tracking->min_read_txn_time);
	ASSERT_NE (conf.node.txn_tracking->min_write_txn_time, defaults.node.txn_tracking->min_write_txn_time);

	ASSERT_NE (conf.node.stats_config->max_samples, defaults.node.stats_config->max_samples);
	ASSERT_NE (conf.node.stats_config->log_rotation_count, defaults.node.stats_config->log_rotation_count);
	ASSERT_NE (conf.node.stats_config->log_samples_interval, defaults.node.stats_config->log_samples_interval);
	ASSERT_NE (conf.node.stats_config->log_counters_interval, defaults.node.stats_config->log_counters_interval);
	ASSERT_NE (conf.node.stats_config->log_headers, defaults.node.stats_config->log_headers);
	ASSERT_NE (conf.node.stats_config->log_counters_filename, defaults.node.stats_config->log_counters_filename);
	ASSERT_NE (conf.node.stats_config->log_samples_filename, defaults.node.stats_config->log_samples_filename);

	ASSERT_NE (conf.node.lmdb_config->sync, defaults.node.lmdb_config->sync);
	ASSERT_NE (conf.node.lmdb_config->max_databases, defaults.node.lmdb_config->max_databases);
	ASSERT_NE (conf.node.lmdb_config->map_size, defaults.node.lmdb_config->map_size);

	ASSERT_TRUE (conf.node.rocksdb_config->enable);
	ASSERT_NE (conf.node.rocksdb_config->io_threads, defaults.node.rocksdb_config->io_threads);
	ASSERT_NE (conf.node.rocksdb_config->read_cache, defaults.node.rocksdb_config->read_cache);
	ASSERT_NE (conf.node.rocksdb_config->write_cache, defaults.node.rocksdb_config->write_cache);
	ASSERT_NE (conf.node.rocksdb_config->max_log_files, defaults.node.rocksdb_config->max_log_files);
	ASSERT_NE (conf.node.rocksdb_config->log_level, defaults.node.rocksdb_config->log_level);

	ASSERT_NE (conf.node.optimistic_scheduler->enable, defaults.node.optimistic_scheduler->enable);
	ASSERT_NE (conf.node.optimistic_scheduler->gap_threshold, defaults.node.optimistic_scheduler->gap_threshold);
	ASSERT_NE (conf.node.optimistic_scheduler->max_size, defaults.node.optimistic_scheduler->max_size);

	ASSERT_NE (conf.node.hinted_scheduler->enable, defaults.node.hinted_scheduler->enable);
	ASSERT_NE (conf.node.hinted_scheduler->hinting_threshold_percent, defaults.node.hinted_scheduler->hinting_threshold_percent);
	ASSERT_NE (conf.node.hinted_scheduler->check_interval.count (), defaults.node.hinted_scheduler->check_interval.count ());
	ASSERT_NE (conf.node.hinted_scheduler->block_cooldown.count (), defaults.node.hinted_scheduler->block_cooldown.count ());
	ASSERT_NE (conf.node.hinted_scheduler->vacancy_threshold_percent, defaults.node.hinted_scheduler->vacancy_threshold_percent);

	ASSERT_NE (conf.node.priority_scheduler->enable, defaults.node.priority_scheduler->enable);
	ASSERT_NE (conf.node.priority_scheduler->max_blocks, defaults.node.priority_scheduler->max_blocks);
	ASSERT_NE (conf.node.priority_scheduler->reserved_blocks, defaults.node.priority_scheduler->reserved_blocks);
	ASSERT_NE (conf.node.priority_scheduler->reserved_elections, defaults.node.priority_scheduler->reserved_elections);
	ASSERT_NE (conf.node.priority_scheduler->max_elections, defaults.node.priority_scheduler->max_elections);
	ASSERT_NE (conf.node.priority_scheduler->cleanup_interval.count (), defaults.node.priority_scheduler->cleanup_interval.count ());
	ASSERT_NE (conf.node.priority_scheduler->check_interval.count (), defaults.node.priority_scheduler->check_interval.count ());
	// Each interval is read from its own key
	ASSERT_EQ (conf.node.priority_scheduler->cleanup_interval.count (), 999);
	ASSERT_EQ (conf.node.priority_scheduler->check_interval.count (), 998);

	ASSERT_NE (conf.node.vote_cache->enable, defaults.node.vote_cache->enable);
	ASSERT_NE (conf.node.vote_cache->max_size, defaults.node.vote_cache->max_size);
	ASSERT_NE (conf.node.vote_cache->max_voters, defaults.node.vote_cache->max_voters);

	ASSERT_NE (conf.node.block_processor->verification_threads, defaults.node.block_processor->verification_threads);
	ASSERT_NE (conf.node.block_processor->max_peer_queue, defaults.node.block_processor->max_peer_queue);
	ASSERT_NE (conf.node.block_processor->max_system_queue, defaults.node.block_processor->max_system_queue);
	ASSERT_NE (conf.node.block_processor->priority_live, defaults.node.block_processor->priority_live);
	ASSERT_NE (conf.node.block_processor->priority_bootstrap, defaults.node.block_processor->priority_bootstrap);
	ASSERT_NE (conf.node.block_processor->priority_local, defaults.node.block_processor->priority_local);

	ASSERT_NE (conf.node.vote_processor->max_pr_queue, defaults.node.vote_processor->max_pr_queue);
	ASSERT_NE (conf.node.vote_processor->max_non_pr_queue, defaults.node.vote_processor->max_non_pr_queue);
	ASSERT_NE (conf.node.vote_processor->pr_priority, defaults.node.vote_processor->pr_priority);
	ASSERT_NE (conf.node.vote_processor->threads, defaults.node.vote_processor->threads);
	ASSERT_NE (conf.node.vote_processor->batch_size, defaults.node.vote_processor->batch_size);

	ASSERT_NE (conf.node.bootstrap->enable, defaults.node.bootstrap->enable);
	ASSERT_NE (conf.node.bootstrap->enable_database_scan, defaults.node.bootstrap->enable_database_scan);
	ASSERT_NE (conf.node.bootstrap->enable_frontier_scan, defaults.node.bootstrap->enable_frontier_scan);
	ASSERT_NE (conf.node.bootstrap->enable_dependency_walker, defaults.node.bootstrap->enable_dependency_walker);
	ASSERT_NE (conf.node.bootstrap->channel_limit, defaults.node.bootstrap->channel_limit);
	ASSERT_NE (conf.node.bootstrap->database_rate_limit, defaults.node.bootstrap->database_rate_limit);
	ASSERT_NE (conf.node.bootstrap->database_warmup_ratio, defaults.node.bootstrap->database_warmup_ratio);
	ASSERT_NE (conf.node.bootstrap->max_pull_count, defaults.node.bootstrap->max_pull_count);
	ASSERT_NE (conf.node.bootstrap->request_timeout, defaults.node.bootstrap->request_timeout);
	ASSERT_NE (conf.node.bootstrap->throttle_coefficient, defaults.node.bootstrap->throttle_coefficient);
	ASSERT_NE (conf.node.bootstrap->throttle_wait, defaults.node.bootstrap->throttle_wait);
	ASSERT_NE (conf.node.bootstrap->block_processor_threshold, defaults.node.bootstrap->block_processor_threshold);
	ASSERT_NE (conf.node.bootstrap->max_requests, defaults.node.bootstrap->max_requests);

	ASSERT_NE (conf.node.bootstrap->topo_scan.repair_rate_limit, defaults.node.bootstrap->topo_scan.repair_rate_limit);
	ASSERT_NE (conf.node.bootstrap->topo_scan.repair_duty_limit, defaults.node.bootstrap->topo_scan.repair_duty_limit);

	ASSERT_NE (conf.node.bootstrap_server->channel_limit, defaults.node.bootstrap_server->channel_limit);
	ASSERT_NE (conf.node.bootstrap_server->threads, defaults.node.bootstrap_server->threads);
	ASSERT_NE (conf.node.bootstrap_server->batch_size, defaults.node.bootstrap_server->batch_size);
	ASSERT_NE (conf.node.bootstrap_server->rate_limit, defaults.node.bootstrap_server->rate_limit);
	ASSERT_NE (conf.node.bootstrap_server->duty_limit, defaults.node.bootstrap_server->duty_limit);

	ASSERT_NE (conf.node.vote_replier->channel_limit, defaults.node.vote_replier->channel_limit);
	ASSERT_NE (conf.node.vote_replier->threads, defaults.node.vote_replier->threads);
	ASSERT_NE (conf.node.vote_replier->batch_size, defaults.node.vote_replier->batch_size);

	ASSERT_NE (conf.node.message_processor->threads, defaults.node.message_processor->threads);
	ASSERT_NE (conf.node.message_processor->max_queue, defaults.node.message_processor->max_queue);

	ASSERT_NE (conf.node.peer_history->erase_cutoff, defaults.node.peer_history->erase_cutoff);
	ASSERT_NE (conf.node.peer_history->check_interval, defaults.node.peer_history->check_interval);

	ASSERT_NE (conf.node.tcp->max_inbound_connections, defaults.node.tcp->max_inbound_connections);
	ASSERT_NE (conf.node.tcp->max_outbound_connections, defaults.node.tcp->max_outbound_connections);
	ASSERT_NE (conf.node.tcp->max_attempts, defaults.node.tcp->max_attempts);
	ASSERT_NE (conf.node.tcp->max_attempts_per_ip, defaults.node.tcp->max_attempts_per_ip);
	ASSERT_NE (conf.node.tcp->bandwidth_allocation, defaults.node.tcp->bandwidth_allocation);
	ASSERT_NE (conf.node.tcp->connect_timeout, defaults.node.tcp->connect_timeout);
	ASSERT_NE (conf.node.tcp->handshake_timeout, defaults.node.tcp->handshake_timeout);
	ASSERT_NE (conf.node.tcp->io_timeout, defaults.node.tcp->io_timeout);
	ASSERT_NE (conf.node.tcp->reconnect_cooldown, defaults.node.tcp->reconnect_cooldown);

	ASSERT_NE (conf.node.network->peer_reachout.count (), defaults.node.network->peer_reachout.count ());
	ASSERT_NE (conf.node.network->cached_peer_reachout.count (), defaults.node.network->cached_peer_reachout.count ());
	ASSERT_NE (conf.node.network->max_peers_per_ip, defaults.node.network->max_peers_per_ip);
	ASSERT_NE (conf.node.network->max_peers_per_subnetwork, defaults.node.network->max_peers_per_subnetwork);
	ASSERT_NE (conf.node.network->duplicate_filter_enable, defaults.node.network->duplicate_filter_enable);
	ASSERT_NE (conf.node.network->duplicate_filter_size, defaults.node.network->duplicate_filter_size);
	ASSERT_NE (conf.node.network->duplicate_filter_cutoff, defaults.node.network->duplicate_filter_cutoff);
	ASSERT_NE (conf.node.network->minimum_fanout, defaults.node.network->minimum_fanout);

	ASSERT_NE (conf.node.wallets->work_precache, defaults.node.wallets->work_precache);
	ASSERT_NE (conf.node.wallets->work_precache_delay, defaults.node.wallets->work_precache_delay);

	ASSERT_NE (conf.node.work_generator->local_generation, defaults.node.work_generator->local_generation);
	ASSERT_NE (conf.node.work_generator->local_delay, defaults.node.work_generator->local_delay);
	ASSERT_NE (conf.node.work_generator->peer_selection, defaults.node.work_generator->peer_selection);
	ASSERT_NE (conf.node.work_generator->peer_delay, defaults.node.work_generator->peer_delay);
	ASSERT_NE (conf.node.work_generator->peer_timeout, defaults.node.work_generator->peer_timeout);
	ASSERT_NE (conf.node.work_generator->work_timeout, defaults.node.work_generator->work_timeout);
}

/** There should be no required values **/
TEST (toml_config, daemon_config_no_required)
{
	std::stringstream ss;

	// A config with no values, only categories
	ss << R"toml(
	[node]
	[node.diagnostics.txn_tracking]
	[node.httpcallback]
	[node.ipc.local]
	[node.ipc.tcp]
	[node.logging]
	[node.statistics.log]
	[node.statistics.sampling]
	[node.websocket]
	[node.rocksdb]
	[opencl]
	[rpc]
	[rpc.child_process]
	)toml";

	nano::tomlconfig toml;
	toml.read (ss);
	nano::daemon_config conf;
	nano::daemon_config defaults;
	conf.deserialize_toml (toml);

	ASSERT_FALSE (toml.get_error ()) << toml.get_error ().get_message ();
}

/** Deserialize an rpc config with non-default values */
TEST (toml_config, rpc_config_deserialize_no_defaults)
{
	std::stringstream ss;

	// A config file with values that differs from devnet defaults
	ss << R"toml(
	address = "0:0:0:0:0:ffff:7f01:101"
	enable_control = true
	max_json_depth = 9
	max_request_size = 999
	port = 999
	[process]
	io_threads = 999
	ipc_address = "0:0:0:0:0:ffff:7f01:0102"
	ipc_port = 999
	num_ipc_connections = 999
	[logging]
	log_rpc = true
	)toml";

	nano::tomlconfig toml;
	toml.read (ss);
	nano::rpc_config conf{ nano::dev::network_params.network };
	nano::rpc_config defaults{ nano::dev::network_params.network };
	conf.deserialize_toml (toml);

	ASSERT_FALSE (toml.get_error ()) << toml.get_error ().get_message ();

	ASSERT_NE (conf.address, defaults.address);
	ASSERT_NE (conf.enable_control, defaults.enable_control);
	ASSERT_NE (conf.max_json_depth, defaults.max_json_depth);
	ASSERT_NE (conf.max_request_size, defaults.max_request_size);
	ASSERT_NE (conf.port, defaults.port);

	ASSERT_NE (conf.rpc_process.io_threads, defaults.rpc_process.io_threads);
	ASSERT_NE (conf.rpc_process.ipc_address, defaults.rpc_process.ipc_address);
	ASSERT_EQ (conf.rpc_process.ipc_address, "::ffff:127.1.1.2");
	ASSERT_NE (conf.rpc_process.ipc_port, defaults.rpc_process.ipc_port);
	ASSERT_NE (conf.rpc_process.num_ipc_connections, defaults.rpc_process.num_ipc_connections);

	ASSERT_NE (conf.rpc_logging.log_rpc, defaults.rpc_logging.log_rpc);
}

/** There should be no required values **/
TEST (toml_config, rpc_config_no_required)
{
	std::stringstream ss;

	// A config with no values, only categories
	ss << R"toml(
	[version]
	[process]
	[logging]
	[secure]
	)toml";

	nano::tomlconfig toml;
	toml.read (ss);
	nano::rpc_config conf{ nano::dev::network_params.network };
	nano::rpc_config defaults{ nano::dev::network_params.network };
	conf.deserialize_toml (toml);

	ASSERT_FALSE (toml.get_error ()) << toml.get_error ().get_message ();
}

/** Deserialize a node config with incorrect values */
TEST (toml_config, daemon_config_deserialize_errors)
{
	{
		std::stringstream ss;
		ss << R"toml(
		[node]
		max_work_generate_multiplier = 0.9
		)toml";

		nano::tomlconfig toml;
		toml.read (ss);
		nano::daemon_config conf;
		conf.deserialize_toml (toml);

		ASSERT_EQ (toml.get_error ().get_message (), "max_work_generate_multiplier must be greater than or equal to 1");
	}
	{
		std::stringstream ss;
		ss << R"toml(
		[node]
		bootstrap_frontier_request_count = 1000
		)toml";

		nano::tomlconfig toml;
		toml.read (ss);
		nano::daemon_config conf;
		conf.deserialize_toml (toml);

		ASSERT_EQ (toml.get_error ().get_message (), "bootstrap_frontier_request_count must be greater than or equal to 1024");
	}
	{
		std::stringstream ss;
		ss << R"toml(
		[node.network]
		duplicate_filter_cutoff = 65536
		)toml";

		nano::tomlconfig toml;
		toml.read (ss);
		nano::daemon_config conf;
		conf.deserialize_toml (toml);

		ASSERT_EQ (toml.get_error ().get_message (), "duplicate_filter_cutoff must be less than or equal to 65535");
	}
	{
		std::stringstream ss;
		ss << R"toml(
		[node.work_generator]
		local_generation = "sometimes"
		)toml";

		nano::tomlconfig toml;
		toml.read (ss);
		nano::daemon_config conf;
		conf.deserialize_toml (toml);

		ASSERT_EQ (toml.get_error ().get_message (), "Unknown work_generator.local_generation: \"sometimes\", expected `fallback`, `delayed`, `always` or `never`");
	}
	{
		std::stringstream ss;
		ss << R"toml(
		[node.work_generator]
		peer_selection = "some"
		)toml";

		nano::tomlconfig toml;
		toml.read (ss);
		nano::daemon_config conf;
		conf.deserialize_toml (toml);

		ASSERT_EQ (toml.get_error ().get_message (), "Unknown work_generator.peer_selection: \"some\", expected `all` or `one`");
	}
}

/** Reading the node config succeeds with valid overrides and reports invalid ones, with and without a config file */
TEST (toml_config, daemon_read_config)
{
	auto path (nano::unique_path ());
	std::filesystem::create_directories (path);
	nano::daemon_config config;
	std::vector<std::string> invalid_overrides1{ "node.max_work_generate_multiplier=0" };
	// Environment overrides such as NANO_BACKEND, if set, are named after the message
	std::string expected_message1{ "config-node.toml: max_work_generate_multiplier must be greater than or equal to 1" };

	std::vector<std::string> invalid_overrides2{ "node.websocket.enable=true", "node.foo" };
	std::string expected_message2{ "config-node.toml: Invalid config override \"node.foo\": Value must follow after a '=' at line 1" };

	// Reading when there is no config file
	ASSERT_FALSE (std::filesystem::exists (nano::get_node_toml_config_path (path)));
	ASSERT_FALSE (nano::read_node_config_toml (path, config));
	{
		auto error = nano::read_node_config_toml (path, config, invalid_overrides1);
		ASSERT_TRUE (error);
		ASSERT_EQ (error.get_message ().find (expected_message1), 0) << error.get_message ();
	}
	{
		auto error = nano::read_node_config_toml (path, config, invalid_overrides2);
		ASSERT_TRUE (error);
		ASSERT_EQ (error.get_message (), expected_message2);
	}

	// Create an empty config
	nano::tomlconfig toml;
	toml.write (nano::get_node_toml_config_path (path));

	// Reading when there is a config file, into a fresh config since a failed read keeps the values it got to
	ASSERT_TRUE (std::filesystem::exists (nano::get_node_toml_config_path (path)));
	nano::daemon_config config_from_file;
	ASSERT_FALSE (nano::read_node_config_toml (path, config_from_file));
	{
		auto error = nano::read_node_config_toml (path, config_from_file, invalid_overrides1);
		ASSERT_TRUE (error);
		ASSERT_EQ (error.get_message ().find (expected_message1), 0) << error.get_message ();
	}
	{
		auto error = nano::read_node_config_toml (path, config_from_file, invalid_overrides2);
		ASSERT_TRUE (error);
		ASSERT_EQ (error.get_message (), expected_message2);
	}
}

/** A missing wallet config keeps the generated wallet id and an empty account and is not created, so a fresh data directory can start */
TEST (toml_config, wallet_config_missing_file)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	nano::wallet_config config;
	auto const generated = config.wallet;

	auto error = nano::read_wallet_config (config, path);
	ASSERT_FALSE (error) << error.get_message ();
	ASSERT_EQ (config.wallet, generated);
	ASSERT_TRUE (config.account.is_zero ());
	ASSERT_FALSE (std::filesystem::exists (nano::get_qtwallet_toml_config_path (path)));
}

/** An existing but empty wallet config, as an interrupted write leaves behind, keeps the generated wallet id and an empty account */
TEST (toml_config, wallet_config_empty_file)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	{
		std::ofstream create{ nano::get_qtwallet_toml_config_path (path) };
	}
	nano::wallet_config config;
	auto const generated = config.wallet;

	auto error = nano::read_wallet_config (config, path);
	ASSERT_FALSE (error) << error.get_message ();
	ASSERT_EQ (config.wallet, generated);
	ASSERT_TRUE (config.account.is_zero ());
}

/** A written wallet config reads back into a fresh instance with the same wallet and account */
TEST (toml_config, wallet_config_round_trip)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	nano::wallet_config written;
	written.account = nano::dev::genesis_key.pub;
	ASSERT_FALSE (nano::write_wallet_config (written, path));

	nano::wallet_config read;
	ASSERT_NE (read.wallet, written.wallet);
	auto error = nano::read_wallet_config (read, path);
	ASSERT_FALSE (error) << error.get_message ();
	ASSERT_EQ (read.wallet, written.wallet);
	ASSERT_EQ (read.account, written.account);
}

/** A wallet config that exists but lacks or garbles a key is reported with the file name instead of being replaced by defaults */
TEST (toml_config, wallet_config_damaged_file)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	auto const file = nano::get_qtwallet_toml_config_path (path);
	{
		std::ofstream stream{ file };
		stream << "account = \"" << nano::dev::genesis_key.pub.to_account () << "\"\n";
	}
	nano::wallet_config missing_wallet;
	auto error = nano::read_wallet_config (missing_wallet, path);
	ASSERT_NE (error.get_message ().find ("config-qtwallet.toml: Invalid wallet id"), std::string::npos) << error.get_message ();

	{
		std::ofstream stream{ file };
		stream << "wallet = \"" << nano::wallet_config{}.wallet.to_string () << "\"\naccount = \"not an account\"\n";
	}
	nano::wallet_config invalid_account;
	error = nano::read_wallet_config (invalid_account, path);
	ASSERT_NE (error.get_message ().find ("config-qtwallet.toml: Invalid account"), std::string::npos) << error.get_message ();
}

/** Writing the wallet config replaces the whole file, so a shorter document leaves nothing of the previous one behind */
TEST (toml_config, wallet_config_write_replaces)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	auto const file = nano::get_qtwallet_toml_config_path (path);
	{
		std::ofstream stream{ file };
		stream << "# " << std::string (1000, 'x') << "\nstale = 1\n";
	}
	nano::wallet_config config;
	config.account = nano::dev::genesis_key.pub;
	ASSERT_FALSE (nano::write_wallet_config (config, path));

	std::ifstream stream{ file };
	std::string const content{ std::istreambuf_iterator<char>{ stream }, std::istreambuf_iterator<char>{} };
	ASSERT_EQ (content.find ("stale"), std::string::npos) << content;
	ASSERT_EQ (content.find ("xxxx"), std::string::npos) << content;

	nano::wallet_config read;
	ASSERT_FALSE (nano::read_wallet_config (read, path));
	ASSERT_EQ (read.wallet, config.wallet);
	ASSERT_EQ (read.account, config.account);
}

TEST (toml_config, log_config_defaults)
{
	std::stringstream ss;

	// A config with no values
	ss << R"toml()toml";

	nano::tomlconfig toml;
	toml.read (ss);
	nano::log_config config{};
	nano::log_config defaults{};
	config.deserialize_toml (toml);

	ASSERT_FALSE (toml.get_error ()) << toml.get_error ().get_message ();

	ASSERT_EQ (config.default_level, defaults.default_level);
	ASSERT_EQ (config.flush_level, defaults.flush_level);
	ASSERT_EQ (config.levels, defaults.levels);
	ASSERT_EQ (config.console.enable, defaults.console.enable);
	ASSERT_EQ (config.console.colors, defaults.console.colors);
	ASSERT_EQ (config.console.to_cerr, defaults.console.to_cerr);
	ASSERT_EQ (config.file.enable, defaults.file.enable);
	ASSERT_EQ (config.file.max_size, defaults.file.max_size);
	ASSERT_EQ (config.file.rotation_count, defaults.file.rotation_count);
}

TEST (toml_config, log_config_no_defaults)
{
	std::stringstream ss;

	// A config file with values that differs from defaults
	ss << R"toml(
	[log]
	default_level = "trace"
	flush_level = "info"

	[log.console]
	colors = false
	enable = false
	to_cerr = true

	[log.file]
	enable = false
	max_size = 999
	rotation_count = 999

	[log.levels]
	active_elections = "trace"
	block_processor = "trace"
	)toml";

	nano::tomlconfig toml;
	toml.read (ss);
	nano::log_config config{};
	nano::log_config defaults{};
	config.deserialize_toml (toml);

	ASSERT_FALSE (toml.get_error ()) << toml.get_error ().get_message ();

	ASSERT_NE (config.default_level, defaults.default_level);
	ASSERT_NE (config.flush_level, defaults.flush_level);
	ASSERT_NE (config.levels, defaults.levels);
	ASSERT_NE (config.console.enable, defaults.console.enable);
	ASSERT_NE (config.console.colors, defaults.console.colors);
	ASSERT_NE (config.console.to_cerr, defaults.console.to_cerr);
	ASSERT_NE (config.file.enable, defaults.file.enable);
	ASSERT_NE (config.file.max_size, defaults.file.max_size);
	ASSERT_NE (config.file.rotation_count, defaults.file.rotation_count);
}

TEST (toml_config, log_config_no_required)
{
	std::stringstream ss;

	// A config with no values, only categories
	ss << R"toml(
	[log]
	[log.console]
	[log.file]
	[log.levels]
	)toml";

	nano::tomlconfig toml;
	toml.read (ss);
	nano::log_config config{};
	nano::log_config defaults{};
	config.deserialize_toml (toml);

	ASSERT_FALSE (toml.get_error ()) << toml.get_error ().get_message ();
}

/** The annotated template with active values parses back into the very same document */
TEST (toml_config, daemon_config_template_round_trip)
{
	nano::network_params network_params{ nano::get_active_network () };
	nano::daemon_config defaults{ ".", network_params };
	defaults.node.peering_port = network_params.network.default_node_port;
	nano::tomlconfig written;
	defaults.serialize_toml (written);

	auto rendered = nano::render_config_template (written, /* comment_values */ false);
	ASSERT_NE (rendered.find ("\n[node]\n"), std::string::npos);
	ASSERT_NE (rendered.find ("\n[node.active_elections]\n"), std::string::npos);
	ASSERT_NE (rendered.find ("\t# Node peering port.\n\t# type:uint16\n\tpeering_port = "), std::string::npos);

	std::stringstream ss{ rendered };
	nano::tomlconfig parsed;
	ASSERT_FALSE (parsed.read (ss)) << parsed.get_error ().get_message ();
	nano::daemon_config config{ ".", network_params };
	ASSERT_FALSE (config.deserialize_toml (parsed)) << parsed.get_error ().get_message ();

	nano::tomlconfig rewritten;
	config.serialize_toml (rewritten);
	ASSERT_EQ (nano::render_config_template (rewritten, false), rendered);
}

/** Updating an operator's file keeps their changes, restores the defaults and drops keys nothing reads */
TEST (toml_config, daemon_config_template_update)
{
	nano::network_params network_params{ nano::get_active_network () };
	nano::daemon_config default_config{ ".", network_params };
	nano::daemon_config current_config{ ".", network_params };

	std::stringstream ss;
	// The defaults write no peering port at all, so setting one makes the two documents differ in shape
	ss << R"toml(
	[node]
	 peering_port = 54000
	 active_elections.size = 999
	 # background_threads = 7777
	[node.bootstrap]
	 block_processor_threshold = 33333
	 old_entry = 34
	)toml";

	nano::tomlconfig file_toml;
	file_toml.read (ss);
	ASSERT_FALSE (current_config.deserialize_toml (file_toml));

	nano::tomlconfig current_toml;
	nano::tomlconfig default_toml;
	current_config.serialize_toml (current_toml);
	default_config.serialize_toml (default_toml);
	auto updated = nano::render_config_update (current_toml, default_toml);
	ASSERT_EQ (updated.find ("old_entry"), std::string::npos);

	std::stringstream ss2{ updated };
	nano::tomlconfig merged_toml;
	ASSERT_FALSE (merged_toml.read (ss2)) << merged_toml.get_error ().get_message ();
	nano::daemon_config merged_config{ ".", network_params };
	ASSERT_FALSE (merged_config.deserialize_toml (merged_toml));
	ASSERT_EQ (merged_config.node.peering_port, 54000);
	ASSERT_EQ (merged_config.node.active_elections->size, 999);
	ASSERT_EQ (merged_config.node.background_threads, default_config.node.background_threads);
	ASSERT_EQ (merged_config.node.bootstrap->block_processor_threshold, 33333);
}
