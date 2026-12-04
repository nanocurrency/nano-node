#include <nano/lib/blocks.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/tomlconfig.hpp>
#include <nano/messages/confirm.hpp>
#include <nano/node/transport/common.hpp>
#include <nano/node/transport/formatting.hpp>
#include <nano/node/vote_replier.hpp>
#include <nano/node/wallet.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/secure/vote.hpp>
#include <nano/secure/voting_policy.hpp>

/*
 * vote_reply_handler
 */

nano::vote_reply_handler::vote_reply_handler (nano::ledger & ledger_a, nano::voting_policy & policy_a, intent_query_t intent_query_a) :
	ledger{ ledger_a },
	policy{ policy_a },
	intent_query{ std::move (intent_query_a) }
{
}

auto nano::vote_reply_handler::handle (nano::secure::transaction const & transaction, request_type const & request, nano::vote_finality finality) const -> std::deque<answer>
{
	std::deque<answer> result;
	for (auto const & [hash, root] : request)
	{
		// The named block, or the block held at its root when the named one is unknown
		auto block = ledger.block_find (transaction, hash, root);
		if (block)
		{
			// A final vote this node gave or may give at the root answers for it
			auto permit = policy.reply_final (transaction, *block);

			// Without one, a running election's normal vote answers when the request wants any vote
			if (!permit && finality == nano::vote_finality::any)
			{
				permit = reply_normal (transaction, *block);
			}

			result.push_back ({ hash, block, permit });
		}
		else
		{
			// Nothing is held at the root, so there is nothing to vote for
			result.push_back ({ hash, nullptr, std::nullopt });
		}
	}
	return result;
}

std::optional<nano::vote_permit> nano::vote_reply_handler::reply_normal (nano::secure::transaction const & transaction, nano::block const & block) const
{
	// Without a way to ask elections there is no normal vote to give
	if (!intent_query)
	{
		return std::nullopt;
	}

	// Only an election running at the root decides a normal vote
	auto const intent = intent_query (block.qualified_root ());
	if (!intent)
	{
		return std::nullopt;
	}
	debug_assert (intent.value ().root == block.qualified_root ());

	// An election voting final is still recording its final vote, and only that record may back a final reply
	if (intent.value ().type == nano::vote_type::final)
	{
		return std::nullopt;
	}

	// The election's winner is checked like any normal vote this node broadcasts, which needs it in the ledger
	auto winner = ledger.any.block_get (transaction, intent.value ().hash);
	if (!winner)
	{
		return std::nullopt;
	}
	return policy.vote (transaction, *winner);
}

/*
 * vote_replier
 */

nano::vote_replier::vote_replier (vote_replier_config const & config_a, nano::voting_policy & policy_a, nano::ledger & ledger_a, nano::wallet::wallets & wallets_a, nano::network_constants const & network_constants_a, nano::stats & stats_a, nano::logger & logger_a, bool enable_voting, nano::vote_reply_handler::intent_query_t intent_query) :
	config{ config_a },
	policy{ policy_a },
	ledger{ ledger_a },
	wallets{ wallets_a },
	network_constants{ network_constants_a },
	stats{ stats_a },
	logger{ logger_a },
	handler{ ledger_a, policy_a, std::move (intent_query) },
	enabled{ enable_voting }
{
	queue.max_size_query = [this] (auto const & origin) {
		return config.channel_limit;
	};
	queue.priority_query = [] (auto const & origin) {
		return 1;
	};
}

nano::vote_replier::~vote_replier ()
{
	debug_assert (threads.empty ());
}

void nano::vote_replier::start ()
{
	debug_assert (threads.empty ());

	if (!enabled)
	{
		return;
	}

	for (auto i = 0; i < config.threads; ++i)
	{
		threads.emplace_back ([this] () {
			nano::thread_role::set (nano::thread_role::name::vote_replier);
			run ();
		});
	}
}

void nano::vote_replier::stop ()
{
	{
		nano::lock_guard<nano::mutex> guard{ mutex };
		stopped = true;
	}
	condition.notify_all ();
	for (auto & thread : threads)
	{
		if (thread.joinable ())
		{
			thread.join ();
		}
	}
	threads.clear ();
}

std::size_t nano::vote_replier::size () const
{
	nano::lock_guard<nano::mutex> lock{ mutex };
	return queue.size ();
}

bool nano::vote_replier::empty () const
{
	nano::lock_guard<nano::mutex> lock{ mutex };
	return queue.empty ();
}

bool nano::vote_replier::request (request_type const & request, std::shared_ptr<nano::transport::channel> const & channel, nano::vote_finality finality)
{
	release_assert (channel != nullptr);
	debug_assert (!request.empty ());

	if (!enabled)
	{
		return false;
	}

	if (request.size () > nano::messages::confirm_req::max_hashes)
	{
		stats.inc (nano::stat::type::vote_replier, nano::stat::detail::oversize);
		return false;
	}

	// A full channel makes room by dropping its oldest request, a reply to the newest request is worth more than one to a stale one
	queue_type::push_evicting_result result;
	{
		nano::lock_guard<nano::mutex> guard{ mutex };
		result = queue.push_evicting ({ request, finality, channel }, { nano::no_value{}, channel });
	}
	if (result.added)
	{
		stats.inc (nano::stat::type::vote_replier, nano::stat::detail::request);
		stats.add (nano::stat::type::vote_replier, nano::stat::detail::request_hashes, request.size ());
		if (finality == nano::vote_finality::any)
		{
			stats.inc (nano::stat::type::vote_replier, nano::stat::detail::request_non_final);
		}

		condition.notify_one ();
	}
	else
	{
		stats.inc (nano::stat::type::vote_replier, nano::stat::detail::overfill);
		stats.add (nano::stat::type::vote_replier, nano::stat::detail::overfill_hashes, request.size ());
	}
	if (result.evicted)
	{
		stats.inc (nano::stat::type::vote_replier, nano::stat::detail::overfill);
		stats.add (nano::stat::type::vote_replier, nano::stat::detail::overfill_hashes, result.evicted->request.size ());
	}

	return result.added;
}

void nano::vote_replier::run ()
{
	nano::unique_lock<nano::mutex> lock{ mutex };
	while (!stopped)
	{
		stats.inc (nano::stat::type::vote_replier, nano::stat::detail::loop);

		if (!queue.empty ())
		{
			if (queue.size () > nano::queue_warning_threshold () && log_interval.elapse (15s))
			{
				logger.info (nano::log::type::vote_replier, "{} requests in processing queue", queue.size ());
			}

			auto batch = next_batch ();
			if (!batch.empty ())
			{
				lock.unlock ();
				run_batch (batch);
				lock.lock ();
			}
			else
			{
				// Every queued request waits on a channel with no room for a reply, give the sockets time to drain before trying again
				stats.inc (nano::stat::type::vote_replier, nano::stat::detail::channel_full);
				condition.wait_for (lock, nano::transport::capacity_wait); // A stop or a new request ends the wait early
			}
		}
		else
		{
			condition.wait (lock, [&] { return stopped || !queue.empty (); });
		}
	}
}

auto nano::vote_replier::next_batch () -> queue_type::batch
{
	debug_assert (!mutex.try_lock ());
	debug_assert (config.batch_size > 0);

	// A dead channel counts as ready so its requests come out and get discarded instead of lingering
	return queue.next_ready_batch (config.batch_size, [] (auto const & origin) {
		return !origin.channel->alive () || !origin.channel->max (nano::transport::traffic_type::vote_reply);
	});
}

void nano::vote_replier::run_batch (queue_type::batch const & batch)
{
	debug_assert (!batch.empty ());

	auto transaction = ledger.tx_begin_read ();

	for (auto const & [value, origin] : batch)
	{
		auto const & [request, finality, channel] = value;

		transaction.refresh_if_needed ();

		if (channel->alive ())
		{
			process (transaction, request, finality, channel);
		}
		else
		{
			stats.inc (nano::stat::type::vote_replier, nano::stat::detail::channel_dead);
		}
	}
}

void nano::vote_replier::process (nano::secure::transaction const & transaction, request_type const & request, nano::vote_finality finality, std::shared_ptr<nano::transport::channel> const & channel)
{
	debug_assert (request.size () <= nano::messages::confirm_req::max_hashes);

	std::vector<nano::vote_permit> final_permits;
	std::vector<nano::vote_permit> normal_permits;

	// Count each answer and gather the permits of the votes that answer, apart by vote type
	for (auto const & answer : handler.handle (transaction, request, finality))
	{
		if (!answer.block)
		{
			// Nothing held at the requested root
			stats.inc (nano::stat::type::vote_replier, nano::stat::detail::reply_unknown);
			logger.debug (nano::log::type::vote_replier, "Cannot reply for unknown block: {} to: {}", answer.hash, channel);
		}
		else if (!answer.permit)
		{
			// Held, but this node has no vote it may give for it
			stats.inc (nano::stat::type::vote_replier, nano::stat::detail::reply_skip);
			logger.debug (nano::log::type::vote_replier, "Skipping reply for: {} to: {} due to voting policy", answer.hash, channel);
		}
		else if (answer.permit.value ().type () == nano::vote_type::final)
		{
			// Answered by this node's final vote
			final_permits.push_back (answer.permit.value ());
			stats.inc (nano::stat::type::vote_replier, nano::stat::detail::reply_final);
			logger.debug (nano::log::type::vote_replier, "Replying with final vote for: {} to: {}", answer.block->hash (), channel);
		}
		else
		{
			// Answered by the normal vote of the election running at the root
			normal_permits.push_back (answer.permit.value ());
			stats.inc (nano::stat::type::vote_replier, nano::stat::detail::reply_normal);
			logger.debug (nano::log::type::vote_replier, "Replying with normal vote for: {} to: {}", answer.permit.value ().hash (), channel);
		}
	}

	if (final_permits.empty () && normal_permits.empty ())
	{
		return;
	}

	stats.add (nano::stat::type::vote_replier, nano::stat::detail::reply_hashes, final_permits.size () + normal_permits.size ());

	// A vote carries one timestamp for all its hashes, so final and normal votes are signed apart
	send_votes (nano::vote_type::final, final_permits, channel);
	send_votes (nano::vote_type::normal, normal_permits, channel);
}

void nano::vote_replier::send_votes (nano::vote_type type, std::vector<nano::vote_permit> const & permits, std::shared_ptr<nano::transport::channel> const & channel)
{
	for (auto const & vote : policy.sign (type, permits, wallets.signer ()))
	{
		nano::messages::confirm_ack msg{ network_constants, vote };
		channel->send (msg, nano::transport::traffic_type::vote_reply, [this] (auto & ec) {
			stats.inc (nano::stat::type::vote_replier_ec, to_stat_detail (ec), nano::stat::dir::out);
		});
	}
}

nano::container_info nano::vote_replier::container_info () const
{
	nano::lock_guard<nano::mutex> guard{ mutex };

	nano::container_info info;
	info.add ("queue", queue.container_info ());
	return info;
}

/*
 * vote_replier_config
 */

nano::error nano::vote_replier_config::serialize (nano::tomlconfig & toml) const
{
	toml.put ("channel_limit", channel_limit, "Maximum number of queued requests per channel. \ntype:uint64");
	toml.put ("threads", threads, "Number of threads for request processing. \ntype:uint64");
	toml.put ("batch_size", batch_size, "Number of requests to process in a single batch. \ntype:uint64");

	return toml.get_error ();
}

nano::error nano::vote_replier_config::deserialize (nano::tomlconfig & toml)
{
	toml.get ("channel_limit", channel_limit);
	toml.get ("threads", threads);
	toml.get ("batch_size", batch_size);

	return toml.get_error ();
}
