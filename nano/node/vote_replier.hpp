#pragma once

#include <nano/lib/interval.hpp>
#include <nano/lib/locks.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/threading.hpp>
#include <nano/node/fair_queue_traits.hpp>
#include <nano/node/fwd.hpp>
#include <nano/node/transport/channel.hpp>
#include <nano/node/transport/transport.hpp>
#include <nano/secure/vote.hpp>
#include <nano/secure/voting_policy.hpp>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

namespace nano
{
class vote_replier_config final
{
public:
	nano::error deserialize (nano::tomlconfig &);
	nano::error serialize (nano::tomlconfig &) const;

public:
	size_t threads{ std::clamp (nano::hardware_concurrency () / 2, 1u, 4u) };
	size_t channel_limit{ 128 };
	size_t batch_size{ 16 };
};

/**
 * Decides how this node answers a vote request: which block it holds at each requested root and which of its votes answers for it.
 * A final vote answers wherever this node may give one, a normal vote only when the request wants any vote and an election runs at the root.
 * Signs and sends nothing, so its decisions can be checked against a ledger alone.
 */
class vote_reply_handler final
{
public:
	using request_type = std::vector<std::pair<nano::block_hash, nano::root>>;

	// The vote of the election running at a root, none when no election runs there or it casts no vote
	using intent_query_t = std::function<std::optional<nano::vote_intent> (nano::qualified_root const &)>;

	// How one requested block is answered
	struct answer final
	{
		nano::block_hash hash; // Block the request named
		std::shared_ptr<nano::block> block; // Block the request named if this node holds it, otherwise the block held at the requested root; null when it holds neither
		std::optional<nano::vote_permit> permit; // Permit for the vote that answers, none when this node gives no vote
	};

	// Without an intent query no election is consulted, so only final votes answer
	vote_reply_handler (nano::ledger &, nano::voting_policy &, intent_query_t intent_query = nullptr);

	// One answer per requested block, in request order; normal votes answer only when the finality asks for any vote
	std::deque<answer> handle (nano::secure::transaction const &, request_type const &, nano::vote_finality = nano::vote_finality::final) const;

private:
	// Permit for the normal vote of the election running at the block's root, none when there is no such election or it votes final
	std::optional<nano::vote_permit> reply_normal (nano::secure::transaction const &, nano::block const &) const;

private: // Dependencies
	nano::ledger & ledger;
	nano::voting_policy & policy;
	intent_query_t intent_query;
};

/**
 * Handles vote reply requests from the network.
 * Receives confirmation requests, looks up blocks, checks vote eligibility,
 * signs votes and sends replies directly back to the requesting channel.
 */
class vote_replier final
{
public:
	vote_replier (vote_replier_config const &, nano::voting_policy &, nano::ledger &, nano::wallet::wallets &, nano::network_constants const &, nano::stats &, nano::logger &, bool enable_voting, nano::vote_reply_handler::intent_query_t intent_query = nullptr);
	~vote_replier ();

	void start ();
	void stop ();

	using request_type = nano::vote_reply_handler::request_type;

	// Queue a request from the channel, answered with normal votes too when the finality asks for any vote; false when it was refused
	bool request (request_type const & request, std::shared_ptr<nano::transport::channel> const &, nano::vote_finality = nano::vote_finality::final);

	std::size_t size () const;
	bool empty () const;

	nano::container_info container_info () const;

private:
	// A request waiting to be served, with the votes it wants and the channel the reply goes to
	struct entry final
	{
		request_type request;
		nano::vote_finality finality;
		std::shared_ptr<nano::transport::channel> channel;
	};
	using queue_type = nano::fair_queue<entry, nano::no_value, std::shared_ptr<nano::transport::channel>>;

	void run ();
	// Pops the requests ready to be served, up to the batch size
	queue_type::batch next_batch ();
	// Serves the batch under one read transaction
	void run_batch (queue_type::batch const &);
	// Answers one request with the votes this node gives
	void process (nano::secure::transaction const &, request_type const &, nano::vote_finality, std::shared_ptr<nano::transport::channel> const &);
	// Signs the permits as votes of one type and sends them to the channel
	void send_votes (nano::vote_type, std::vector<nano::vote_permit> const &, std::shared_ptr<nano::transport::channel> const &);

private: // Dependencies
	vote_replier_config const & config;
	nano::voting_policy & policy;
	nano::ledger & ledger;
	nano::wallet::wallets & wallets;
	nano::network_constants const & network_constants;
	nano::stats & stats;
	nano::logger & logger;

private:
	// Decides which votes answer each request
	nano::vote_reply_handler handler;

	// A dead channel's requests go with it, there is no one left to reply to
	queue_type queue{ nano::dead_origin_policy::discard };

	bool const enabled;
	bool stopped{ false };
	nano::condition_variable condition;
	mutable nano::mutex mutex{ mutex_identifier (mutexes::vote_replier) };
	std::vector<std::thread> threads;

	nano::interval log_interval;
};
}
