#pragma once

#include <nano/lib/asio/accept_loop.hpp>
#include <nano/lib/async.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/work.hpp>
#include <nano/node/endpoint.hpp>
#include <nano/node/wallet/fwd.hpp>
#include <nano/node/websocket_stream.hpp>
#include <nano/node/websocketconfig.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/election_ballot.hpp>

#include <boost/property_tree/json_parser.hpp>

#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace nano
{
class block;
struct block_confirmation_info;
class ledger;
class logger;
class node;
class node_observers;
class vote;
enum class vote_code : uint8_t;
}

namespace nano::messages
{
class telemetry_data;
}

namespace nano
{
namespace websocket
{
	class listener;
	class confirmation_options;
	class session;

	/** Supported topics */
	enum class topic
	{
		invalid = 0,
		/** Acknowledgement of prior incoming message */
		ack,
		/** A confirmation message */
		confirmation,
		/** Started election message*/
		started_election,
		/** Stopped election message (dropped elections due to bounding or block lost the elections) */
		stopped_election,
		/** A vote message **/
		vote,
		/** Work generation message */
		work,
		/** A bootstrap message */
		bootstrap,
		/** A telemetry message */
		telemetry,
		/** New block arrival message*/
		new_unconfirmed_block,
		/** Auxiliary length, not a valid topic, must be the last enum */
		_length
	};
	constexpr std::size_t number_topics{ static_cast<std::size_t> (topic::_length) - static_cast<std::size_t> (topic::invalid) };

	/** A message queued for broadcasting */
	class message final
	{
	public:
		message (nano::websocket::topic topic_a) :
			topic (topic_a)
		{
		}
		message (nano::websocket::topic topic_a, boost::property_tree::ptree & tree_a) :
			topic (topic_a), contents (tree_a)
		{
		}

		std::string to_string () const;
		nano::websocket::topic topic;
		boost::property_tree::ptree contents;
	};

	/** Message builder. This is expanded with new builder functions are necessary. */
	class message_builder final
	{
	public:
		message_builder (nano::ledger & ledger);

		message block_confirmed (nano::block_confirmation_info const & confirmation, std::string subtype, nano::websocket::confirmation_options const & options);
		message started_election (nano::block_hash const & hash);
		message stopped_election (nano::block_hash const & hash);
		message vote_received (std::shared_ptr<nano::vote> const & vote, nano::vote_code code);
		message work_generation (nano::work_version const version, nano::block_hash const & root, uint64_t work, uint64_t difficulty, uint64_t publish_threshold, std::chrono::milliseconds const & duration, std::string const & peer, std::vector<std::string> const & bad_peers, bool completed = true, bool cancelled = false);
		message work_cancelled (nano::work_version const version, nano::block_hash const & root, uint64_t difficulty, uint64_t publish_threshold, std::chrono::milliseconds const & duration, std::vector<std::string> const & bad_peers);
		message work_failed (nano::work_version const version, nano::block_hash const & root, uint64_t difficulty, uint64_t publish_threshold, std::chrono::milliseconds const & duration, std::vector<std::string> const & bad_peers);
		message bootstrap_started (std::string const & id_a, std::string const & mode_a);
		message bootstrap_exited (std::string const & id_a, std::string const & mode_a, std::chrono::steady_clock::time_point const start_time_a, uint64_t const total_blocks_a);
		message telemetry_received (nano::messages::telemetry_data const &, nano::endpoint const &);
		message new_block_arrived (nano::block const & block_a);

	private:
		/** Set the common fields for messages: timestamp and topic. */
		void set_common_fields (message & message_a);

		nano::ledger & ledger;
	};

	/** Options for subscriptions */
	class options
	{
	public:
		virtual ~options () = default;

		/** Number of accounts in the subscription filter */
		virtual std::size_t filter_size () const
		{
			return 0;
		}

	protected:
		/**
		 * Checks if a message should be filtered for default options (no options given).
		 * @param message_a the message to be checked
		 * @return false - the message should always be broadcasted
		 */
		virtual bool should_filter (message const & message_a) const
		{
			return false;
		}
		/**
		 * Update options, if available for a given topic
		 * @return false on success
		 */
		virtual bool update (boost::property_tree::ptree const & options_a)
		{
			return true;
		}

		friend class session;
	};

	/**
	 * Options for block confirmation subscriptions
	 * Non-filtering options:
	 * - "include_block" (bool, default true) - if false, do not include block contents. Only account, amount and hash will be included.
	 * Filtering options:
	 * - "all_local_accounts" (bool) - will only not filter blocks that have local wallet accounts as source/destination
	 * - "accounts" (array of std::strings) - will only not filter blocks that have these accounts as source/destination
	 * @remark Both options can be given, the resulting filter is an intersection of individual filters
	 * @warn Legacy blocks are always filtered (not broadcasted)
	 */
	class confirmation_options final : public options
	{
	public:
		confirmation_options (nano::wallet::wallets & wallets_a, nano::logger &);
		confirmation_options (boost::property_tree::ptree const & options_a, nano::wallet::wallets & wallets_a, nano::logger &);

		/**
		 * Checks if a message should be filtered for given block confirmation options.
		 * @param message_a the message to be checked
		 * @return false if the message should be broadcasted, true if it should be filtered
		 */
		bool should_filter (message const & message_a) const override;

		/**
		 * Update some existing options
		 * Filtering options:
		 * - "accounts_add" (array of std::strings) - additional accounts for which blocks should not be filtered
		 * - "accounts_del" (array of std::strings) - accounts for which blocks should be filtered
		 * @return false
		 */
		bool update (boost::property_tree::ptree const & options_a) override;

		/** Number of accounts in the filter */
		std::size_t filter_size () const override
		{
			return accounts.size ();
		}

		/** Returns whether or not block contents should be included */
		bool get_include_block () const
		{
			return include_block;
		}

		/** Returns whether or not to include election info, such as tally and duration */
		bool get_include_election_info () const
		{
			return include_election_info;
		}

		/** Returns whether or not to include election info with votes */
		bool get_include_election_info_with_votes () const
		{
			return include_election_info_with_votes;
		}

		/** Returns whether or not to include linked accounts */
		bool get_include_linked_account () const
		{
			return include_linked_account;
		}

		/** Returns whether or not to include sideband info */
		bool get_include_sideband_info () const
		{
			return include_sideband_info;
		}

		static constexpr uint8_t const type_active_quorum = 1;
		static constexpr uint8_t const type_active_confirmation_height = 2;
		static constexpr uint8_t const type_inactive = 4;
		static constexpr uint8_t const type_all_active = type_active_quorum | type_active_confirmation_height;
		static constexpr uint8_t const type_all = type_all_active | type_inactive;

	private:
		void check_filter_empty () const;

		nano::wallet::wallets & wallets;
		nano::logger & logger;

		bool include_election_info{ false };
		bool include_election_info_with_votes{ false };
		bool include_linked_account{ false };
		bool include_sideband_info{ false };
		bool include_block{ true };
		bool has_account_filtering_options{ false };
		bool all_local_accounts{ false };
		uint8_t confirmation_types{ type_all };
		std::unordered_set<std::string> accounts;
	};

	/**
	 * Filtering options for vote subscriptions
	 * Possible filtering options:
	 * * "representatives" (array of std::strings) - will only broadcast votes from these representatives
	 */
	class vote_options final : public options
	{
	public:
		vote_options (boost::property_tree::ptree const & options_a, nano::logger &);

		/**
		 * Checks if a message should be filtered for given vote received options.
		 * @param message_a the message to be checked
		 * @return false if the message should be broadcasted, true if it should be filtered
		 */
		bool should_filter (message const & message_a) const override;

		/** Number of representatives in the filter */
		std::size_t filter_size () const override
		{
			return representatives.size ();
		}

	private:
		std::unordered_set<std::string> representatives;
		bool include_replays{ false };
		bool include_indeterminate{ false };
	};

	/** A websocket session managing its own lifetime */
	class session final : public std::enable_shared_from_this<session>
	{
		friend class listener;

	public:
		/** Constructor that takes ownership over \p socket_a */
		explicit session (std::shared_ptr<nano::websocket::listener> listener_a, socket_type socket_a, nano::logger &);

		~session ();

		/** Perform Websocket handshake and start reading messages */
		void handshake ();

		/** Close the websocket and end the session */
		void close ();

		/** Enqueue \p message_a for writing to the websockets */
		void write (nano::websocket::message message_a);

	private:
		/** The owning listener, shared since the io_context can destroy the session after the node has released it */
		std::shared_ptr<nano::websocket::listener> ws_listener;
		/** Websocket stream */
		nano::websocket::stream ws;
		nano::logger & logger;

		/** Buffer for received messages */
		boost::beast::multi_buffer read_buffer;
		/** Outgoing messages. The send queue is protected by accessing it only through the strand */
		std::deque<message> send_queue;
		/** Size of the send queue, readable outside the strand */
		std::atomic<std::size_t> send_queue_size{ 0 };
		/** Set on the strand once the session closes or is dropped, after which nothing more is written */
		bool closing{ false };

		/** Cache remote & local endpoints to make them available after the socket is closed */
		socket_type::endpoint_type remote;
		socket_type::endpoint_type local;

		/** Hash functor for topic enums */
		struct topic_hash
		{
			template <typename T>
			std::size_t operator() (T t) const
			{
				return static_cast<std::size_t> (t);
			}
		};
		/** Map of subscriptions -> options registered by this session. */
		std::unordered_map<topic, std::unique_ptr<options>, topic_hash> subscriptions;
		nano::mutex subscriptions_mutex;

		/** Read the next message. This implicitly handles incoming websocket pings. */
		void read ();
		/** Handle incoming message */
		void handle_message (boost::property_tree::ptree const & message_a);
		/** Acknowledge incoming message. The caller holds subscriptions_mutex */
		void send_ack (std::string action_a, std::string id_a);
		/** Enqueue \p message_a if its topic is subscribed. The caller holds subscriptions_mutex */
		void write_locked (nano::websocket::message const & message_a);
		/** Send all queued messages. This must be called from the write strand. */
		void write_queued_messages ();

		/** End the session at once, without a closing handshake, once its connection is of no further use. This must be called from the strand */
		void drop ();
		/** Remove every subscription, so that broadcasts stop reaching the session */
		void unsubscribe_all ();
	};

	// Creates a new session for each incoming connection
	class listener final : public std::enable_shared_from_this<listener>
	{
	public:
		listener (nano::websocket::config const &, nano::logger &, nano::node &, nano::wallet::wallets & wallets_a, boost::asio::io_context & io_ctx_a, boost::asio::ip::tcp::endpoint endpoint_a);

		// Listen on the endpoint and start accepting connections, throws if the endpoint cannot be listened on
		void run ();

		/*
		 * Close all websocket sessions and stop listening for new connections
		 * Waits for the accept loop to end, so the io_context must be running and the caller must not be one of its threads
		 * A listener that ran must be stopped before it is released
		 */
		void stop ();

		// Broadcast a block confirmation, whose content depends on each session's subscription options (such as "include_block")
		void broadcast_confirmation (nano::block_confirmation_info const & confirmation, std::string const & subtype);

		// Broadcast the message to every session subscribing to its topic
		void broadcast (nano::websocket::message message_a);

		// Port the listener accepts connections on, none while it is not listening
		std::optional<std::uint16_t> listening_port () const;

		nano::wallet::wallets & get_wallets () const
		{
			return wallets;
		}

		// Per-topic subscribers check, which relies on all sessions correctly increasing and decreasing the subscriber counts themselves
		bool any_subscriber (nano::websocket::topic const & topic_a) const
		{
			return subscriber_count (topic_a) > 0;
		}
		// Getter for subscriber count of a specific topic
		std::size_t subscriber_count (nano::websocket::topic const & topic_a) const
		{
			return topic_subscriber_count[static_cast<std::size_t> (topic_a)];
		}

		nano::container_info container_info () const;

	private:
		// A websocket session can increase and decrease subscription counts
		friend nano::websocket::session;

		// Hands the accept loop's connections and failed accepts to the listener, whose methods for them stay private
		struct accept_handler final
		{
			nano::websocket::listener & owner;

			void on_accept (nano::async::tcp_accept_loop::socket_type);
			void on_accept_error (boost::system::error_code const &);
		};

		// Starts a session for each accepted connection until the listener stops, and reports an exception that ends the accept loop
		boost::asio::awaitable<void> run_impl ();

		// Starts a session on an accepted connection, unless the listener is stopping
		void on_accept (nano::async::tcp_accept_loop::socket_type);
		// Counts and logs a failed accept
		void on_accept_error (boost::system::error_code const &);

		// Adds to subscription count of a specific topic
		void increase_subscriber_count (nano::websocket::topic const & topic_a);
		// Removes from subscription count of a specific topic
		void decrease_subscriber_count (nano::websocket::topic const & topic_a);

		nano::websocket::config const & config;
		nano::logger & logger;
		nano::node & node;
		nano::wallet::wallets & wallets;

		// Bound when the listener runs, so a node that is built but never started does not hold it
		boost::asio::ip::tcp::endpoint const endpoint;

		// The accept loop runs on this strand, and nothing else uses the acceptor while the loop runs
		nano::async::strand strand;
		// Listens on the endpoint while the listener runs
		boost::asio::ip::tcp::acceptor acceptor;
		// The accept loop, started by run and ended by stop
		nano::async::task task;
		// Keeps run and stop apart, so that a stop never misses the accept loop of a concurrent run
		nano::mutex mutex;

		// Port the acceptor listens on, none while it is not listening
		std::optional<std::uint16_t> port;

		// Guards the sessions and the port, which other threads read while run, stop and the accept loop change them
		mutable nano::mutex sessions_mutex;
		// Sessions the listener accepted, held weakly so that each ends on its own
		std::vector<std::weak_ptr<session>> sessions;
		// Number of sessions subscribed to each topic
		std::array<std::atomic<std::size_t>, number_topics> topic_subscriber_count;
		// Set once stop begins, after which the listener neither runs again nor serves new connections
		std::atomic<bool> stopped{ false };
	};
}

/**
 * Wrapper of websocket related functionality that node interacts with
 */
class websocket_server
{
public:
	websocket_server (nano::websocket::config &, nano::node &, nano::node_observers &, nano::wallet::wallets &, nano::ledger &, boost::asio::io_context &, nano::logger &);

	void start ();
	void stop ();

	nano::container_info container_info () const;

private: // Dependencies
	nano::websocket::config const & config;
	nano::node_observers & observers;
	nano::wallet::wallets & wallets;
	nano::ledger & ledger;
	boost::asio::io_context & io_ctx;
	nano::logger & logger;

public:
	// TODO: Encapsulate, this is public just because existing code needs it
	std::shared_ptr<nano::websocket::listener> server;
};
} // namespace nano
