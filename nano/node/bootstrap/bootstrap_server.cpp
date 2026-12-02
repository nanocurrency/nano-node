#include <nano/lib/blocks.hpp>
#include <nano/lib/thread_roles.hpp>
#include <nano/lib/tomlconfig.hpp>
#include <nano/lib/utility.hpp>
#include <nano/messages/asc_pull.hpp>
#include <nano/node/bootstrap/bootstrap_server.hpp>
#include <nano/node/transport/channel.hpp>
#include <nano/node/transport/common.hpp>
#include <nano/node/transport/transport.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/store/ledger/account.hpp>
#include <nano/store/ledger/block.hpp>
#include <nano/store/ledger/confirmation_height.hpp>
#include <nano/store/ledger/successor.hpp>
#include <nano/store/ledger/topology.hpp>
#include <nano/store/ledger_store.hpp>

using namespace std::chrono_literals;

nano::bootstrap_server::bootstrap_server (bootstrap_server_config const & config_a, nano::store::ledger_store & store_a, nano::ledger & ledger_a, nano::network_constants const & network_constants_a, nano::stats & stats_a) :
	config{ config_a },
	store{ store_a },
	ledger{ ledger_a },
	network_constants{ network_constants_a },
	stats{ stats_a }
{
	queue.max_size_query = [this] (auto const & origin) {
		return config.channel_limit;
	};

	queue.priority_query = [this] (auto const & origin) {
		return size_t{ 1 };
	};
}

nano::bootstrap_server::~bootstrap_server ()
{
	debug_assert (threads.empty ());
}

void nano::bootstrap_server::start ()
{
	debug_assert (threads.empty ());
	debug_assert (pacers.empty ());

	if (!config.enable)
	{
		return;
	}

	// The rate limit is shared out between the threads, rounded up so that a small limit does not become no limit
	auto const thread_rate = (config.rate_limit + config.threads - 1) / config.threads;
	{
		nano::lock_guard<nano::mutex> guard{ mutex };
		for (auto i = 0u; i < config.threads; ++i)
		{
			pacers.emplace_back (nano::rate_limit{ .rate = thread_rate, .burst_ratio = 3.0 }, nano::duty_limit{ .percent = config.duty_limit });
		}
	}

	for (auto & pacer : pacers)
	{
		threads.push_back (std::thread ([this, &pacer] () {
			nano::thread_role::set (nano::thread_role::name::bootstrap_server);
			run (pacer);
		}));
	}
}

void nano::bootstrap_server::stop ()
{
	{
		nano::lock_guard<nano::mutex> guard{ mutex };
		stopped = true;
	}
	condition.notify_all ();

	for (auto & thread : threads)
	{
		thread.join ();
	}
	threads.clear ();
}

bool nano::bootstrap_server::verify_request_type (nano::messages::asc_pull_type type) const
{
	switch (type)
	{
		case nano::messages::asc_pull_type::invalid:
			return false;
		case nano::messages::asc_pull_type::blocks:
		case nano::messages::asc_pull_type::account_info:
		case nano::messages::asc_pull_type::frontiers:
		case nano::messages::asc_pull_type::blocks_random:
		case nano::messages::asc_pull_type::topo_index:
			return true;
	}
	return false;
}

bool nano::bootstrap_server::verify (const nano::messages::asc_pull_req & message) const
{
	if (!verify_request_type (message.type))
	{
		return false;
	}

	struct verify_visitor
	{
		// The hash type byte comes straight off the wire, so any value the enum does not name is rejected here
		static bool valid (nano::messages::asc_pull_req::hash_type type)
		{
			switch (type)
			{
				case nano::messages::asc_pull_req::hash_type::account:
				case nano::messages::asc_pull_req::hash_type::block:
					return true;
			}
			return false;
		}

		bool operator() (nano::messages::empty_payload const &) const
		{
			return false;
		}
		bool operator() (nano::messages::asc_pull_req::blocks_payload const & pld) const
		{
			return pld.count > 0 && pld.count <= max_blocks && valid (pld.start_type);
		}
		bool operator() (nano::messages::asc_pull_req::account_info_payload const & pld) const
		{
			return !pld.target.is_zero () && valid (pld.target_type);
		}
		bool operator() (nano::messages::asc_pull_req::frontiers_payload const & pld) const
		{
			return pld.count > 0 && pld.count <= max_frontiers;
		}
		bool operator() (nano::messages::asc_pull_req::blocks_random_payload const & pld) const
		{
			return !pld.hashes.empty () && pld.hashes.size () <= max_random_hashes;
		}
		bool operator() (nano::messages::asc_pull_req::topo_index_payload const & pld) const
		{
			return pld.count > 0 && pld.count <= max_topo_entries;
		}
	};

	return std::visit (verify_visitor{}, message.payload);
}

bool nano::bootstrap_server::request (nano::messages::asc_pull_req const & message, std::shared_ptr<nano::transport::channel> const & channel)
{
	if (!config.enable)
	{
		return false;
	}

	if (!verify (message))
	{
		stats.inc (nano::stat::type::bootstrap_server, nano::stat::detail::invalid);
		return false;
	}

	// A full channel makes room by dropping its oldest request, the client has most likely given up on it already
	queue_type::push_evicting_result result;
	{
		std::lock_guard guard{ mutex };
		result = queue.push_evicting ({ message, channel }, { nano::no_value{}, channel });
	}
	if (result.added)
	{
		stats.inc (nano::stat::type::bootstrap_server, nano::stat::detail::request);
		stats.inc (nano::stat::type::bootstrap_server_request, to_stat_detail (message.type));

		// Every thread has a budget of its own, so all are woken and one that can serve the request takes it
		condition.notify_all ();
	}
	else
	{
		stats.inc (nano::stat::type::bootstrap_server, nano::stat::detail::overfill);
		stats.inc (nano::stat::type::bootstrap_server_overfill, to_stat_detail (message.type));
	}
	if (result.evicted)
	{
		stats.inc (nano::stat::type::bootstrap_server, nano::stat::detail::overfill);
		stats.inc (nano::stat::type::bootstrap_server_overfill, to_stat_detail (result.evicted->first.type));
	}
	return result.added;
}

void nano::bootstrap_server::respond (nano::messages::asc_pull_ack & response, std::shared_ptr<nano::transport::channel> const & channel)
{
	stats.inc (nano::stat::type::bootstrap_server, nano::stat::detail::response, nano::stat::dir::out);
	stats.inc (nano::stat::type::bootstrap_server_response, to_stat_detail (response.type));

	// Increase relevant stats depending on payload type
	struct stat_visitor
	{
		nano::stats & stats;

		void operator() (nano::messages::empty_payload const &)
		{
			debug_assert (false, "missing payload");
		}
		void operator() (nano::messages::asc_pull_ack::blocks_payload const & pld)
		{
			stats.add (nano::stat::type::bootstrap_server, nano::stat::detail::blocks, nano::stat::dir::out, pld.blocks.size ());
		}
		void operator() (nano::messages::asc_pull_ack::account_info_payload const & pld)
		{
			stats.inc (nano::stat::type::bootstrap_server, nano::stat::detail::account_info, nano::stat::dir::out);
		}
		void operator() (nano::messages::asc_pull_ack::frontiers_payload const & pld)
		{
			stats.add (nano::stat::type::bootstrap_server, nano::stat::detail::frontiers, nano::stat::dir::out, pld.frontiers.size ());
		}
		void operator() (nano::messages::asc_pull_ack::topo_index_payload const & pld)
		{
			stats.add (nano::stat::type::bootstrap_server, nano::stat::detail::topo_indexes, nano::stat::dir::out, pld.entries.size ());
		}
	};
	std::visit (stat_visitor{ stats }, response.payload);

	on_response.notify (response, channel);

	channel->send (
	response, nano::transport::traffic_type::bootstrap_server, [this] (auto & ec) {
		stats.inc (nano::stat::type::bootstrap_server_ec, to_stat_detail (ec), nano::stat::dir::out);
	});
}

void nano::bootstrap_server::run (nano::background_pacer & pacer)
{
	nano::unique_lock<nano::mutex> lock{ mutex };
	while (!stopped)
	{
		condition.wait (lock, [this] () {
			return stopped || !queue.empty ();
		});

		if (stopped)
		{
			return;
		}

		if (!queue.empty ())
		{
			stats.inc (nano::stat::type::bootstrap_server, nano::stat::detail::loop);

			// Budget is secured before the pop, so no thread holds requests it cannot serve yet while later batches pass it
			auto const wanted = std::min (config.batch_size, queue.size ());
			auto ticket = pacer.enter (wanted, lock, condition, [this] { return stopped.load (); });
			if (!ticket)
			{
				return;
			}

			// Count the limits that held this batch back
			if (ticket.rate_limited ())
			{
				stats.inc (nano::stat::type::bootstrap_server, nano::stat::detail::cooldown);
			}
			if (ticket.duty_limited ())
			{
				stats.inc (nano::stat::type::bootstrap_server, nano::stat::detail::duty_limited);
			}

			// No more than the pacer let in, however many arrived while this thread waited for it
			auto batch = next_batch (wanted);
			if (!batch.empty ())
			{
				lock.unlock ();
				run_batch (batch);
				lock.lock ();

				ticket.leave (batch.size ());
			}
			else
			{
				ticket.leave (0);

				// Another thread may have served the queue while this one waited for its pacer
				if (!queue.empty ())
				{
					// Every queued request waits on a channel with no room for a response, give the sockets time to drain before trying again
					stats.inc (nano::stat::type::bootstrap_server, nano::stat::detail::channel_full);
					condition.wait_for (lock, nano::transport::capacity_wait); // A stop or a new request ends the wait early
				}
			}
		}
	}
}

auto nano::bootstrap_server::next_batch (std::size_t max_count) -> queue_type::batch
{
	debug_assert (!mutex.try_lock ());
	debug_assert (max_count > 0);

	// A dead channel counts as ready so its requests come out and get discarded instead of lingering
	return queue.next_ready_batch (max_count, [] (auto const & origin) {
		return !origin.channel->alive () || !origin.channel->max (nano::transport::traffic_type::bootstrap_server);
	});
}

void nano::bootstrap_server::run_batch (queue_type::batch const & batch)
{
	debug_assert (!batch.empty ());

	auto transaction = ledger.tx_begin_read ();

	for (auto const & [value, origin] : batch)
	{
		auto const & [request, channel] = value;

		transaction.refresh_if_needed ();

		if (channel->alive ())
		{
			auto response = process (transaction, request);
			respond (response, channel);
		}
		else
		{
			stats.inc (nano::stat::type::bootstrap_server, nano::stat::detail::channel_dead);
		}
	}
}

nano::messages::asc_pull_ack nano::bootstrap_server::process (secure::transaction const & transaction, nano::messages::asc_pull_req const & message)
{
	return std::visit ([this, &transaction, &message] (auto && request) { return process (transaction, message.id, request); }, message.payload);
}

nano::messages::asc_pull_ack nano::bootstrap_server::process (secure::transaction const &, nano::messages::asc_pull_req::id_t id, nano::messages::empty_payload const & request)
{
	// Empty payload should never be possible, but return empty response anyway
	debug_assert (false, "missing payload");
	nano::messages::asc_pull_ack response{ network_constants };
	response.id = id;
	response.type = nano::messages::asc_pull_type::invalid;
	return response;
}

/*
 * Blocks request
 */

nano::messages::asc_pull_ack nano::bootstrap_server::process (secure::transaction const & transaction, nano::messages::asc_pull_req::id_t id, nano::messages::asc_pull_req::blocks_payload const & request) const
{
	const std::size_t count = std::min (static_cast<std::size_t> (request.count), max_blocks);

	switch (request.start_type)
	{
		case messages::asc_pull_req::hash_type::block:
		{
			if (ledger.any.block_exists (transaction, request.start.as_block_hash ()))
			{
				return prepare_response (transaction, id, request.start.as_block_hash (), count);
			}
		}
		break;
		case messages::asc_pull_req::hash_type::account:
		{
			auto info = ledger.any.account_get (transaction, request.start.as_account ());
			if (info)
			{
				// Start from open block if pulling by account
				return prepare_response (transaction, id, info->open_block, count);
			}
		}
		break;
	}

	// Neither block nor account found, send empty response to indicate that
	return prepare_empty_blocks_response (id);
}

nano::messages::asc_pull_ack nano::bootstrap_server::prepare_response (secure::transaction const & transaction, nano::messages::asc_pull_req::id_t id, nano::block_hash start_block, std::size_t count) const
{
	debug_assert (count <= max_blocks); // Should be filtered out earlier

	auto blocks = prepare_blocks (transaction, start_block, count);
	debug_assert (blocks.size () <= count);

	nano::messages::asc_pull_ack response{ network_constants };
	response.id = id;
	response.type = nano::messages::asc_pull_type::blocks;

	nano::messages::asc_pull_ack::blocks_payload response_payload{};
	response_payload.blocks = blocks;
	response.payload = response_payload;

	return response;
}

nano::messages::asc_pull_ack nano::bootstrap_server::prepare_empty_blocks_response (nano::messages::asc_pull_req::id_t id) const
{
	nano::messages::asc_pull_ack response{ network_constants };
	response.id = id;
	response.type = nano::messages::asc_pull_type::blocks;

	nano::messages::asc_pull_ack::blocks_payload empty_payload{};
	response.payload = empty_payload;

	return response;
}

std::deque<std::shared_ptr<nano::block>> nano::bootstrap_server::prepare_blocks (secure::transaction const & transaction, nano::block_hash start_block, std::size_t count) const
{
	debug_assert (count <= max_blocks); // Should be filtered out earlier

	std::deque<std::shared_ptr<nano::block>> result;
	if (!start_block.is_zero ())
	{
		std::shared_ptr<nano::block> current = ledger.any.block_get (transaction, start_block);
		while (current && result.size () < count)
		{
			result.push_back (current);

			auto successor_hash = ledger.store.successor.get (transaction, current->hash ());
			current = successor_hash ? ledger.any.block_get (transaction, *successor_hash) : nullptr;
		}
	}
	return result;
}

/*
 * Account info request
 */

nano::messages::asc_pull_ack nano::bootstrap_server::process (secure::transaction const & transaction, nano::messages::asc_pull_req::id_t id, nano::messages::asc_pull_req::account_info_payload const & request) const
{
	nano::messages::asc_pull_ack response{ network_constants };
	response.id = id;
	response.type = nano::messages::asc_pull_type::account_info;

	nano::account target{ 0 };
	switch (request.target_type)
	{
		case messages::asc_pull_req::hash_type::account:
		{
			target = request.target.as_account ();
		}
		break;
		case messages::asc_pull_req::hash_type::block:
		{
			// Try to lookup account assuming target is block hash
			target = ledger.any.block_account (transaction, request.target.as_block_hash ()).value_or (0);
		}
		break;
	}

	nano::messages::asc_pull_ack::account_info_payload response_payload{};
	response_payload.account = target;

	auto account_info = ledger.any.account_get (transaction, target);
	if (account_info)
	{
		response_payload.account_open = account_info->open_block;
		response_payload.account_head = account_info->head;
		response_payload.account_block_count = account_info->block_count;

		auto conf_info = store.confirmation_height.get (transaction, target);
		if (conf_info)
		{
			response_payload.account_conf_frontier = conf_info->frontier;
			response_payload.account_conf_height = conf_info->height;
		}
	}
	// If account is missing the response payload will contain all 0 fields, except for the target

	response.payload = response_payload;
	return response;
}

/*
 * Frontiers request
 */

nano::messages::asc_pull_ack nano::bootstrap_server::process (secure::transaction const & transaction, nano::messages::asc_pull_req::id_t id, nano::messages::asc_pull_req::frontiers_payload const & request) const
{
	debug_assert (request.count <= max_frontiers); // Should be filtered out earlier

	nano::messages::asc_pull_ack response{ network_constants };
	response.id = id;
	response.type = nano::messages::asc_pull_type::frontiers;

	nano::messages::asc_pull_ack::frontiers_payload response_payload{};
	for (auto it = store.account.begin (transaction, request.start), end = store.account.end (transaction); it != end && response_payload.frontiers.size () < request.count; ++it)
	{
		response_payload.frontiers.emplace_back (it->first, it->second.head);
	}

	response.payload = response_payload;
	return response;
}

/*
 * Blocks random request
 */

nano::messages::asc_pull_ack nano::bootstrap_server::process (secure::transaction const & transaction, nano::messages::asc_pull_req::id_t id, nano::messages::asc_pull_req::blocks_random_payload const & request) const
{
	static_assert (max_random_blocks <= max_blocks);

	nano::messages::asc_pull_ack response{ network_constants };
	response.id = id;
	response.type = nano::messages::asc_pull_type::blocks_random;

	nano::messages::asc_pull_ack::blocks_payload response_payload{};
	for (auto const & hash : request.hashes)
	{
		if (response_payload.blocks.size () >= max_random_blocks)
		{
			break;
		}
		auto block = ledger.any.block_get (transaction, hash);
		if (block)
		{
			response_payload.blocks.push_back (block);
		}
	}

	response.payload = response_payload;
	return response;
}

/*
 * Topo index request
 */

nano::messages::asc_pull_ack nano::bootstrap_server::process (secure::transaction const & transaction, nano::messages::asc_pull_req::id_t id, nano::messages::asc_pull_req::topo_index_payload const & request) const
{
	debug_assert (request.count <= max_topo_entries); // Should be filtered out earlier

	nano::messages::asc_pull_ack response{ network_constants };
	response.id = id;
	response.type = nano::messages::asc_pull_type::topo_index;

	nano::messages::asc_pull_ack::topo_index_payload response_payload{};

	auto begin = (request.start == nano::topo_key{})
	? store.topology.begin (transaction)
	: store.topology.begin (transaction, request.start);

	auto end = store.topology.end (transaction);

	for (auto it = std::move (begin); it != end && response_payload.entries.size () < request.count; ++it)
	{
		response_payload.entries.push_back (it->first);
	}

	response.payload = response_payload;
	return response;
}

/*
 *
 */

nano::container_info nano::bootstrap_server::container_info () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };

	nano::container_info pacers_info;
	for (auto i = 0u; i < pacers.size (); ++i)
	{
		pacers_info.add (std::to_string (i), pacers[i].container_info ());
	}

	nano::container_info info;
	info.add ("queue", queue.container_info ());
	info.add ("pacers", pacers_info);
	return info;
}

nano::stat::detail nano::to_stat_detail (nano::messages::asc_pull_type type)
{
	switch (type)
	{
		case messages::asc_pull_type::blocks:
			return nano::stat::detail::blocks;
		case messages::asc_pull_type::account_info:
			return nano::stat::detail::account_info;
		case messages::asc_pull_type::frontiers:
			return nano::stat::detail::frontiers;
		case messages::asc_pull_type::blocks_random:
			return nano::stat::detail::blocks_random;
		case messages::asc_pull_type::topo_index:
			return nano::stat::detail::topo_index;
		default:
			return nano::stat::detail::invalid;
	}
}

/*
 * bootstrap_server_config
 */

nano::error nano::bootstrap_server_config::serialize (nano::tomlconfig & toml) const
{
	toml.put ("enable", enable, "Enable bootstrap server. \ntype:bool");
	toml.put ("channel_limit", channel_limit, "Maximum number of queued requests per channel. \ntype:uint64");
	toml.put ("threads", threads, "Number of threads to process requests. \ntype:uint64");
	toml.put ("batch_size", batch_size, "Maximum number of requests to process in a single batch. \ntype:uint64");
	toml.put ("rate_limit", rate_limit, "Rate limit for processing requests, shared out between the threads. Use 0 for unlimited. \ntype:uint64");
	toml.put ("duty_limit", duty_limit, "Share of each thread's time in percent that serving requests may take. A batch that takes longer is followed by a rest in proportion. Use 0 for no limit. \ntype:uint64");

	return toml.get_error ();
}

nano::error nano::bootstrap_server_config::deserialize (nano::tomlconfig & toml)
{
	toml.get ("enable", enable);
	toml.get ("channel_limit", channel_limit);
	toml.get ("threads", threads);
	toml.get ("batch_size", batch_size);
	toml.get ("rate_limit", rate_limit);
	toml.get ("duty_limit", duty_limit);

	return toml.get_error ();
}
