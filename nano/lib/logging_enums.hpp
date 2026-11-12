#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include <magic_enum.hpp>

namespace nano::log
{
enum class level
{
	trace,
	debug,
	info,
	warn,
	error,
	critical,
	off,
};

enum class type
{
	all = 0, // reserved

	generic,
	assert,
	test,
	system,
	init,
	cli,
	config,
	stats,
	logging,
	node,
	node_wrapper,
	daemon,
	daemon_rpc,
	daemon_wallet,
	wallet,
	qt,
	rpc,
	rpc_connection,
	http_callbacks,
	rpc_request,
	rpc_process,
	ipc,
	ipc_server,
	websocket,
	tls,
	active_elections,
	election,
	block_processor,
	network,
	message,
	channel,
	channel_sent,
	socket,
	socket_server,
	tcp,
	tcp_socket,
	tcp_server,
	tcp_listener,
	tcp_channels,
	pruning,
	conf_processor_bounded,
	conf_processor_unbounded,
	distributed_work,
	work_generator,
	work_peer_client,
	epoch_upgrader,
	opencl_work,
	upnp,
	rep_crawler,
	ledger,
	ledger_store,
	ledger_upgrade,
	lmdb,
	rocksdb,
	txn_tracker,
	gap_cache,
	vote_processor,
	vote_cache_processor,
	election_scheduler,
	vote_generator,
	vote_generator_final,
	rep_tiers,
	thread_runner,
	signal_manager,
	peer_history,
	message_processor,
	online_reps,
	local_block_broadcaster,
	monitor,
	cementing_set,
	bounded_backlog,
	vote_replier,
	vote_solicitor,
	vote_rebroadcaster,
	block_rebroadcaster,
	migration,

	// bootstrap
	bulk_pull_client,
	bulk_pull_server,
	bulk_pull_account_client,
	bulk_pull_account_server,
	bulk_push_client,
	bulk_push_server,
	frontier_req_client,
	frontier_req_server,
	bootstrap,
	bootstrap_lazy,
	bootstrap_legacy,

	_last // Must be the last enum
};

enum class detail
{
	all = 0, // reserved

	test,

	// active_elections
	active_started,
	active_stopped,
	active_cemented,

	// election
	election_confirmed,
	election_expired,
	broadcast_vote,

	// block_processor
	block_processed,

	// vote_processor
	vote_processed,

	// network
	message_processed,
	message_sent,
	message_dropped,

	// election_scheduler
	block_activated,

	// vote_generator
	candidate_processed,
	should_vote,

	// bulk pull/push
	pulled_block,
	sending_block,
	sending_pending,
	sending_frontier,
	requesting_account_or_head,
	requesting_pending,

	// message types
	not_a_type,
	invalid,
	keepalive,
	publish,
	republish_vote,
	confirm_req,
	confirm_ack,
	node_id_handshake,
	telemetry_req,
	telemetry_ack,
	asc_pull_req,
	asc_pull_ack,
	vote_relay_req,
	vote_relay_ack,
	vote_req,
	vote_ack,
	vote_publish,
	bulk_pull,
	bulk_push,
	frontier_req,
	bulk_pull_account,

	_last // Must be the last enum
};

// TODO: Additionally categorize logs by categories which can be enabled/disabled independently
enum class category
{
	all = 0, // reserved

	work_generation,
	// ...

	_last // Must be the last enum
};

enum class tracing_format
{
	standard,
	json,
};

// Levels at which a paced message is held back
enum class pace_mode
{
	own_level, // While the logger runs at the message's level, info and above counting as one; a more verbose logger logs every line
	all_levels, // At every level the logger logs
};
}

namespace nano::log
{
std::string_view to_string (nano::log::type);
std::string_view to_string (nano::log::detail);
std::string_view to_string (nano::log::level);

/// @throw std::invalid_argument if the input string does not match a log::level
nano::log::level parse_level (std::string_view);

/// @throw std::invalid_argument if the input string does not match a log::type
nano::log::type parse_type (std::string_view);

/// @throw std::invalid_argument if the input string does not match a log::detail
nano::log::detail parse_detail (std::string_view);

std::vector<nano::log::level> const & all_levels ();
std::vector<nano::log::type> const & all_types ();

std::string_view to_string (nano::log::tracing_format);
nano::log::tracing_format parse_tracing_format (std::string_view);
std::vector<nano::log::tracing_format> const & all_tracing_formats ();
}

// Ensure that the enum_range is large enough to hold all values (including future ones)
template <>
struct magic_enum::customize::enum_range<nano::log::type>
{
	static constexpr int min = 0;
	static constexpr int max = 128;
};

// Ensure that the enum_range is large enough to hold all values (including future ones)
template <>
struct magic_enum::customize::enum_range<nano::log::detail>
{
	static constexpr int min = 0;
	static constexpr int max = 512;
};