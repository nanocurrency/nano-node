#include <nano/boost/asio/bind_executor.hpp>
#include <nano/boost/asio/dispatch.hpp>
#include <nano/boost/asio/strand.hpp>
#include <nano/lib/block_type.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/config.hpp>
#include <nano/lib/jsonconfig.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/work.hpp>
#include <nano/messages/telemetry.hpp>
#include <nano/node/node.hpp>
#include <nano/node/node_observers.hpp>
#include <nano/node/transport/channel.hpp>
#include <nano/node/vote_context.hpp>
#include <nano/node/vote_router.hpp>
#include <nano/node/wallet.hpp>
#include <nano/node/websocket.hpp>
#include <nano/secure/election_status.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/vote.hpp>

#include <boost/algorithm/string.hpp>
#include <boost/property_tree/json_parser.hpp>

#include <algorithm>
#include <chrono>

nano::websocket::confirmation_options::confirmation_options (nano::wallet::wallets & wallets_a, nano::logger & logger_a) :
	wallets (wallets_a),
	logger (logger_a)
{
}

nano::websocket::confirmation_options::confirmation_options (boost::property_tree::ptree const & options_a, nano::wallet::wallets & wallets_a, nano::logger & logger_a) :
	wallets (wallets_a),
	logger (logger_a)
{
	// Non-account filtering options
	include_block = options_a.get<bool> ("include_block", true);
	include_election_info = options_a.get<bool> ("include_election_info", false);
	include_election_info_with_votes = options_a.get<bool> ("include_election_info_with_votes", false);
	include_linked_account = options_a.get<bool> ("include_linked_account", false);
	include_sideband_info = options_a.get<bool> ("include_sideband_info", false);

	confirmation_types = 0;
	auto type_l (options_a.get<std::string> ("confirmation_type", "all"));

	if (boost::iequals (type_l, "active"))
	{
		confirmation_types = type_all_active;
	}
	else if (boost::iequals (type_l, "active_quorum"))
	{
		confirmation_types = type_active_quorum;
	}
	else if (boost::iequals (type_l, "active_confirmation_height"))
	{
		confirmation_types = type_active_confirmation_height;
	}
	else if (boost::iequals (type_l, "inactive"))
	{
		confirmation_types = type_inactive;
	}
	else
	{
		confirmation_types = type_all;
	}

	// Account filtering options
	auto all_local_accounts_l (options_a.get_optional<bool> ("all_local_accounts"));
	if (all_local_accounts_l.has_value ())
	{
		all_local_accounts = all_local_accounts_l.value ();
		has_account_filtering_options = true;

		if (!include_block)
		{
			logger.warn (nano::log::type::websocket, "Filtering option \"all_local_accounts\" requires that \"include_block\" is set to true to be effective");
		}
	}
	auto accounts_l (options_a.get_child_optional ("accounts"));
	if (accounts_l)
	{
		has_account_filtering_options = true;
		for (auto account_l : *accounts_l)
		{
			nano::account result_l{};
			if (!result_l.decode_account (account_l.second.data ()))
			{
				// Do not insert the given raw data to keep old prefix support
				accounts.insert (result_l.to_account ());
			}
			else
			{
				logger.warn (nano::log::type::websocket, "Invalid account provided for filtering blocks: {}", account_l.second.data ());
			}
		}

		if (!include_block)
		{
			logger.warn (nano::log::type::websocket, "Filtering option \"accounts\" requires that \"include_block\" is set to true to be effective");
		}
	}
	check_filter_empty ();

	if (include_linked_account)
	{
		if (!include_block)
		{
			logger.warn (nano::log::type::websocket, "The option \"include_linked_account\" requires \"include_block\" to be set to true, as linked accounts are only retrieved when block content is included");
		}
	}
}

bool nano::websocket::confirmation_options::should_filter (nano::websocket::message const & message_a) const
{
	bool should_filter_conf_type_l (true);

	auto type_text_l (message_a.contents.get<std::string> ("message.confirmation_type"));
	if (type_text_l == "active_quorum" && confirmation_types & type_active_quorum)
	{
		should_filter_conf_type_l = false;
	}
	else if (type_text_l == "active_confirmation_height" && confirmation_types & type_active_confirmation_height)
	{
		should_filter_conf_type_l = false;
	}
	else if (type_text_l == "inactive" && confirmation_types & type_inactive)
	{
		should_filter_conf_type_l = false;
	}

	bool should_filter_account (has_account_filtering_options);
	auto destination_opt_l (message_a.contents.get_optional<std::string> ("message.block.link_as_account"));
	if (destination_opt_l)
	{
		auto source_text_l (message_a.contents.get<std::string> ("message.account"));
		if (all_local_accounts)
		{
			nano::account source_l{};
			nano::account destination_l{};
			auto decode_source_ok_l (!source_l.decode_account (source_text_l));
			auto decode_destination_ok_l (!destination_l.decode_account (destination_opt_l.get ()));
			(void)decode_source_ok_l;
			(void)decode_destination_ok_l;
			debug_assert (decode_source_ok_l && decode_destination_ok_l);
			if (wallets.exists_any (source_l, destination_l))
			{
				should_filter_account = false;
			}
		}
		if (accounts.find (source_text_l) != accounts.end () || accounts.find (destination_opt_l.get ()) != accounts.end ())
		{
			should_filter_account = false;
		}
	}

	return should_filter_conf_type_l || should_filter_account;
}

bool nano::websocket::confirmation_options::update (boost::property_tree::ptree const & options_a)
{
	auto update_accounts = [this] (boost::property_tree::ptree const & accounts_text_a, bool insert_a) {
		this->has_account_filtering_options = true;
		for (auto const & account_l : accounts_text_a)
		{
			nano::account result_l{};
			if (!result_l.decode_account (account_l.second.data ()))
			{
				// Re-encode to keep old prefix support
				auto encoded_l (result_l.to_account ());
				if (insert_a)
				{
					this->accounts.insert (encoded_l);
				}
				else
				{
					this->accounts.erase (encoded_l);
				}
			}
			else
			{
				logger.warn (nano::log::type::websocket, "Invalid account provided for filtering blocks: {}", account_l.second.data ());
			}
		}
	};

	// Adding accounts as filter exceptions
	auto accounts_add_l (options_a.get_child_optional ("accounts_add"));
	if (accounts_add_l)
	{
		update_accounts (*accounts_add_l, true);
	}

	// Removing accounts as filter exceptions
	auto accounts_del_l (options_a.get_child_optional ("accounts_del"));
	if (accounts_del_l)
	{
		update_accounts (*accounts_del_l, false);
	}

	check_filter_empty ();
	return false;
}

void nano::websocket::confirmation_options::check_filter_empty () const
{
	// Warn the user if the options resulted in an empty filter
	if (has_account_filtering_options && !all_local_accounts && accounts.empty ())
	{
		logger.warn (nano::log::type::websocket, "Provided options resulted in an empty account confirmation filter");
	}
}

nano::websocket::vote_options::vote_options (boost::property_tree::ptree const & options_a, nano::logger & logger)
{
	include_replays = options_a.get<bool> ("include_replays", false);
	include_indeterminate = options_a.get<bool> ("include_indeterminate", false);
	auto representatives_l (options_a.get_child_optional ("representatives"));
	if (representatives_l)
	{
		for (auto representative_l : *representatives_l)
		{
			nano::account result_l{};
			if (!result_l.decode_account (representative_l.second.data ()))
			{
				// Do not insert the given raw data to keep old prefix support
				representatives.insert (result_l.to_account ());
			}
			else
			{
				logger.warn (nano::log::type::websocket, "Invalid account provided for filtering votes: {}", representative_l.second.data ());
			}
		}
		// Warn the user if the option will be ignored
		if (representatives.empty ())
		{
			logger.warn (nano::log::type::websocket, "Account filter for votes is empty, no messages will be filtered");
		}
	}
}

bool nano::websocket::vote_options::should_filter (nano::websocket::message const & message_a) const
{
	auto type (message_a.contents.get<std::string> ("message.type"));
	bool should_filter_l = (!include_replays && type == "replay") || (!include_indeterminate && type == "indeterminate");
	if (!should_filter_l && !representatives.empty ())
	{
		auto representative_text_l (message_a.contents.get<std::string> ("message.account"));
		if (representatives.find (representative_text_l) == representatives.end ())
		{
			should_filter_l = true;
		}
	}
	return should_filter_l;
}

nano::websocket::session::session (std::shared_ptr<nano::websocket::listener> listener_a, socket_type socket_a, nano::logger & logger_a) :
	ws_listener (std::move (listener_a)),
	ws (std::move (socket_a), ws_listener->config.handshake_timeout, ws_listener->config.idle_timeout),
	logger (logger_a)
{
	{
		// Best effort attempt to get endpoint addresses
		boost::system::error_code ec;
		remote = ws.get_socket ().remote_endpoint (ec);
		debug_assert (!ec);
		local = ws.get_socket ().local_endpoint (ec);
		debug_assert (!ec);
	}

	logger.info (nano::log::type::websocket, "Session started ({})", nano::util::to_str (remote));
}

nano::websocket::session::~session ()
{
	unsubscribe_all ();
}

void nano::websocket::session::handshake ()
{
	auto this_l (shared_from_this ());
	boost::asio::dispatch (ws.get_strand (), [this_l] () {
		this_l->ws.handshake ([this_l] (boost::system::error_code const & ec) {
			if (!ec)
			{
				// Start reading incoming messages
				this_l->read ();
			}
			else
			{
				this_l->logger.error (nano::log::type::websocket, "Handshake failed: {} ({})", ec.message (), nano::util::to_str (this_l->remote));
			}
		});
	});
}

void nano::websocket::session::close ()
{
	logger.info (nano::log::type::websocket, "Session closing ({})", nano::util::to_str (remote));

	auto this_l (shared_from_this ());
	boost::asio::dispatch (ws.get_strand (),
	[this_l] () {
		this_l->closing = true;

		if (this_l->ws.is_open ())
		{
			boost::beast::websocket::close_reason reason;
			reason.code = boost::beast::websocket::close_code::normal;
			reason.reason = "Shutting down";

			// The handler holds the session until the close completes
			this_l->ws.async_close (reason, [this_l] (boost::system::error_code const &) {});
		}
		else
		{
			// Without an open stream there is no closing handshake to begin, so the connection is dropped
			boost::system::error_code ec_ignore;
			this_l->ws.get_socket ().close (ec_ignore);
		}
	});
}

void nano::websocket::session::write (nano::websocket::message message_a)
{
	nano::lock_guard<nano::mutex> lk (subscriptions_mutex);
	write_locked (message_a);
}

void nano::websocket::session::write_locked (nano::websocket::message const & message_a)
{
	debug_assert (!subscriptions_mutex.try_lock ());

	auto subscription (subscriptions.find (message_a.topic));
	if (message_a.topic == nano::websocket::topic::ack || (subscription != subscriptions.end () && !subscription->second->should_filter (message_a)))
	{
		// Posting under the lock keeps the message ahead of the ack of any later subscription change
		auto this_l (shared_from_this ());
		boost::asio::post (ws.get_strand (),
		[message_a, this_l] () {
			// Nothing more is written once the session is closing
			if (this_l->closing)
			{
				return;
			}

			bool write_in_progress = !this_l->send_queue.empty ();
			this_l->send_queue.emplace_back (message_a);
			this_l->send_queue_size = this_l->send_queue.size ();
			if (!write_in_progress)
			{
				this_l->write_queued_messages ();
			}
		});
	}
}

void nano::websocket::session::write_queued_messages ()
{
	debug_assert (ws.get_strand ().running_in_this_thread ());

	auto msg (send_queue.front ().to_string ());
	auto this_l (shared_from_this ());

	ws.async_write (nano::shared_const_buffer (msg),
	[this_l] (boost::system::error_code ec, std::size_t bytes_transferred) {
		this_l->send_queue.pop_front ();

		if (ec)
		{
			// A write failing once the session is closing comes from that close
			if (!this_l->closing)
			{
				this_l->logger.error (nano::log::type::websocket, "Write failed: {} ({})", ec.message (), nano::util::to_str (this_l->remote));
			}
			this_l->drop ();
		}

		if (this_l->closing)
		{
			// Nothing more is written once the session is closing, so whatever is still queued goes
			this_l->send_queue.clear ();
		}
		else if (!this_l->send_queue.empty ())
		{
			this_l->write_queued_messages ();
		}
		this_l->send_queue_size = this_l->send_queue.size ();
	});
}

void nano::websocket::session::read ()
{
	auto this_l (shared_from_this ());

	boost::asio::post (ws.get_strand (), [this_l] () {
		this_l->ws.async_read (this_l->read_buffer,
		[this_l] (boost::system::error_code ec, std::size_t bytes_transferred) {
			if (!ec)
			{
				std::stringstream os;
				os << beast_buffers (this_l->read_buffer.data ());
				std::string incoming_message = os.str ();

				// Prepare next read by clearing the multibuffer
				this_l->read_buffer.consume (this_l->read_buffer.size ());

				boost::property_tree::ptree tree_msg;
				try
				{
					boost::property_tree::read_json (os, tree_msg);

					// A message read once the session is closing is not acted on, while reading goes on until the connection ends
					if (!this_l->closing)
					{
						this_l->handle_message (tree_msg);
					}
					this_l->read ();
				}
				catch (boost::property_tree::json_parser::json_parser_error const & ex)
				{
					this_l->logger.error (nano::log::type::websocket, "JSON parsing failed: {} ({})", ex.what (), nano::util::to_str (this_l->remote));

					// A client that sends something other than JSON is dropped rather than left connected and unread
					this_l->drop ();
				}
			}
			else
			{
				// The connection ending, or failing once the session is closing, is no read failure
				auto const ended = ec == boost::asio::error::eof || ec == boost::beast::websocket::error::closed;
				if (!ended && !this_l->closing)
				{
					this_l->logger.error (nano::log::type::websocket, "Read failed: {} ({})", ec.message (), nano::util::to_str (this_l->remote));
				}
				this_l->drop ();
			}
		});
	});
}

namespace
{
nano::websocket::topic to_topic (std::string const & topic_a)
{
	nano::websocket::topic topic = nano::websocket::topic::invalid;
	if (topic_a == "confirmation")
	{
		topic = nano::websocket::topic::confirmation;
	}
	else if (topic_a == "started_election")
	{
		topic = nano::websocket::topic::started_election;
	}
	else if (topic_a == "stopped_election")
	{
		topic = nano::websocket::topic::stopped_election;
	}
	else if (topic_a == "vote")
	{
		topic = nano::websocket::topic::vote;
	}
	else if (topic_a == "ack")
	{
		topic = nano::websocket::topic::ack;
	}
	else if (topic_a == "work")
	{
		topic = nano::websocket::topic::work;
	}
	else if (topic_a == "bootstrap")
	{
		topic = nano::websocket::topic::bootstrap;
	}
	else if (topic_a == "telemetry")
	{
		topic = nano::websocket::topic::telemetry;
	}
	else if (topic_a == "new_unconfirmed_block")
	{
		topic = nano::websocket::topic::new_unconfirmed_block;
	}

	return topic;
}

std::string from_topic (nano::websocket::topic topic_a)
{
	std::string topic = "invalid";
	if (topic_a == nano::websocket::topic::confirmation)
	{
		topic = "confirmation";
	}
	else if (topic_a == nano::websocket::topic::started_election)
	{
		topic = "started_election";
	}
	else if (topic_a == nano::websocket::topic::stopped_election)
	{
		topic = "stopped_election";
	}
	else if (topic_a == nano::websocket::topic::vote)
	{
		topic = "vote";
	}
	else if (topic_a == nano::websocket::topic::ack)
	{
		topic = "ack";
	}
	else if (topic_a == nano::websocket::topic::work)
	{
		topic = "work";
	}
	else if (topic_a == nano::websocket::topic::bootstrap)
	{
		topic = "bootstrap";
	}
	else if (topic_a == nano::websocket::topic::telemetry)
	{
		topic = "telemetry";
	}
	else if (topic_a == nano::websocket::topic::new_unconfirmed_block)
	{
		topic = "new_unconfirmed_block";
	}

	return topic;
}
}

void nano::websocket::session::send_ack (std::string action_a, std::string id_a)
{
	debug_assert (!subscriptions_mutex.try_lock ());

	nano::websocket::message msg (nano::websocket::topic::ack);
	boost::property_tree::ptree & message_l = msg.contents;
	message_l.add ("ack", action_a);
	message_l.add ("time", std::to_string (nano::milliseconds_since_epoch ()));
	if (!id_a.empty ())
	{
		message_l.add ("id", id_a);
	}
	write_locked (msg);
}

void nano::websocket::session::handle_message (boost::property_tree::ptree const & message_a)
{
	std::string action (message_a.get<std::string> ("action", ""));
	auto topic_l (to_topic (message_a.get<std::string> ("topic", "")));
	auto ack_l (message_a.get<bool> ("ack", false));
	auto id_l (message_a.get<std::string> ("id", ""));
	auto action_succeeded (false);

	// Holding the lock until the ack is queued keeps it ahead of every message the change lets through
	nano::lock_guard<nano::mutex> lk (subscriptions_mutex);
	if (action == "subscribe" && topic_l != nano::websocket::topic::invalid)
	{
		auto options_text_l (message_a.get_child_optional ("options"));
		std::unique_ptr<nano::websocket::options> options_l{ nullptr };
		if (options_text_l && topic_l == nano::websocket::topic::confirmation)
		{
			options_l = std::make_unique<nano::websocket::confirmation_options> (options_text_l.value (), ws_listener->get_wallets (), logger);
		}
		else if (options_text_l && topic_l == nano::websocket::topic::vote)
		{
			options_l = std::make_unique<nano::websocket::vote_options> (options_text_l.value (), logger);
		}
		else
		{
			options_l = std::make_unique<nano::websocket::options> ();
		}
		auto existing (subscriptions.find (topic_l));
		if (existing != subscriptions.end ())
		{
			logger.info (nano::log::type::websocket, "Updated subscription to topic: {} ({})", from_topic (topic_l), nano::util::to_str (remote));

			existing->second = std::move (options_l);
		}
		else
		{
			logger.info (nano::log::type::websocket, "New subscription to topic: {} ({})", from_topic (topic_l), nano::util::to_str (remote));

			subscriptions.emplace (topic_l, std::move (options_l));
			ws_listener->increase_subscriber_count (topic_l);
		}
		action_succeeded = true;
	}
	else if (action == "update")
	{
		auto existing (subscriptions.find (topic_l));
		if (existing != subscriptions.end ())
		{
			auto options_text_l (message_a.get_child_optional ("options"));
			if (options_text_l.has_value () && !existing->second->update (*options_text_l))
			{
				action_succeeded = true;
			}
		}
	}
	else if (action == "unsubscribe" && topic_l != nano::websocket::topic::invalid)
	{
		if (subscriptions.erase (topic_l))
		{
			logger.info (nano::log::type::websocket, "Removed subscription to topic: {} ({})", from_topic (topic_l), nano::util::to_str (remote));

			ws_listener->decrease_subscriber_count (topic_l);
		}
		action_succeeded = true;
	}
	else if (action == "ping")
	{
		action_succeeded = true;
		ack_l = "true";
		action = "pong";
	}
	if (ack_l && action_succeeded)
	{
		send_ack (action, id_l);
	}
}

void nano::websocket::session::drop ()
{
	debug_assert (ws.get_strand ().running_in_this_thread ());

	// Broadcasts stop reaching the session now, rather than once every handler still holding it has run
	unsubscribe_all ();

	closing = true;
	boost::system::error_code ec_ignore;
	ws.get_socket ().close (ec_ignore);
}

void nano::websocket::session::unsubscribe_all ()
{
	nano::lock_guard<nano::mutex> lk (subscriptions_mutex);
	for (auto const & subscription : subscriptions)
	{
		ws_listener->decrease_subscriber_count (subscription.first);
	}
	subscriptions.clear ();
}

void nano::websocket::listener::stop ()
{
	nano::lock_guard<nano::mutex> lock (mutex);
	stopped = true;

	// End the accept loop, so that nothing uses the acceptor or adds a session from here on
	if (task.joinable ())
	{
		task.cancel ();
		task.join ();
	}

	nano::lock_guard<nano::mutex> lk (sessions_mutex);

	// Stop listening
	port.reset ();
	acceptor.close ();

	// Close the sessions
	for (auto & weak_session : sessions)
	{
		auto session_ptr (weak_session.lock ());
		if (session_ptr)
		{
			session_ptr->close ();
		}
	}
	sessions.clear ();
}

nano::websocket::listener::listener (nano::websocket::config const & config_a, nano::logger & logger_a, nano::node & node_a, nano::wallet::wallets & wallets_a, boost::asio::io_context & io_ctx_a, boost::asio::ip::tcp::endpoint endpoint_a) :
	config (config_a),
	logger (logger_a),
	node (node_a),
	wallets (wallets_a),
	endpoint (endpoint_a),
	strand (io_ctx_a.get_executor ()),
	acceptor (strand),
	task (strand)
{
	for (std::atomic<std::size_t> & item : topic_subscriber_count)
	{
		item = std::size_t (0);
	}
}

void nano::websocket::listener::run ()
{
	nano::lock_guard<nano::mutex> lock (mutex);

	// A listener stopped before it runs stays closed
	if (stopped)
	{
		return;
	}

	debug_assert (!task.joinable ());

	try
	{
		acceptor.open (endpoint.protocol ());

		// SO_REUSEADDR rebinds a configured port in TIME_WAIT (Windows treats it as port stealing); port 0 skips it, as on BSD it can then be handed a port another socket holds
		bool const reuse_address = !nano::is_windows_build () && endpoint.port () != 0;
		if (reuse_address)
		{
			acceptor.set_option (boost::asio::socket_base::reuse_address (true));
		}

		acceptor.bind (endpoint);
		acceptor.listen (boost::asio::socket_base::max_listen_connections);
		{
			nano::lock_guard<nano::mutex> lk (sessions_mutex);
			port = acceptor.local_endpoint ().port ();
		}

		logger.info (nano::log::type::websocket, "Listening for incoming websocket connections on: {}", nano::util::to_str (acceptor.local_endpoint ()));
	}
	catch (boost::system::system_error const & ex)
	{
		// A configured server that cannot listen fails node startup, as the peering listener does
		logger.critical (nano::log::type::websocket, "Failed to listen for incoming websocket connections on: {} ({})", nano::util::to_str (endpoint), ex.code ().message ());
		throw;
	}

	task = nano::async::task (strand, run_impl ());
}

boost::asio::awaitable<void> nano::websocket::listener::run_impl ()
{
	debug_assert (strand.running_in_this_thread ());

	// The loop reaches the listener's private methods through the adapter
	accept_handler handler{ *this };
	nano::async::tcp_accept_loop accept_loop{ strand, acceptor, { .retry_delay = config.accept_retry_delay } };
	auto const ended = co_await nano::async::settle (accept_loop.run (handler));
	debug_assert (strand.running_in_this_thread ());

	// Nothing accepts connections once the loop has ended, so an exception that ended it is reported
	if (ended.unexpected)
	{
		logger.critical (nano::log::type::websocket, "Accept loop stopped by an unexpected exception: {}", *ended.unexpected);
		debug_assert (false, "unexpected exception");
	}
}

void nano::websocket::listener::on_accept (nano::async::tcp_accept_loop::socket_type socket)
{
	debug_assert (strand.running_in_this_thread ());

	// A connection accepted as the listener stopped is dropped rather than served
	if (stopped)
	{
		return;
	}

	// Create the session and initiate websocket handshake
	auto session = std::make_shared<nano::websocket::session> (shared_from_this (), std::move (socket), logger);
	{
		nano::lock_guard<nano::mutex> lk (sessions_mutex);
		sessions.push_back (session);
		// Clean up expired sessions
		sessions.erase (std::remove_if (sessions.begin (), sessions.end (), [] (auto & elem) { return elem.expired (); }), sessions.end ());
	}

	session->handshake ();
}

void nano::websocket::listener::on_accept_error (boost::system::error_code const & ec)
{
	debug_assert (strand.running_in_this_thread ());

	node.stats.inc (nano::stat::type::websocket, nano::stat::detail::accept_error);
	logger.error (nano::log::type::websocket, "Accept failed: {}", ec.message ());
}

void nano::websocket::listener::accept_handler::on_accept (nano::async::tcp_accept_loop::socket_type socket)
{
	owner.on_accept (std::move (socket));
}

void nano::websocket::listener::accept_handler::on_accept_error (boost::system::error_code const & ec)
{
	owner.on_accept_error (ec);
}

std::optional<std::uint16_t> nano::websocket::listener::listening_port () const
{
	nano::lock_guard<nano::mutex> lk (sessions_mutex);
	return port;
}

void nano::websocket::listener::broadcast_confirmation (nano::block_confirmation_info const & confirmation, std::string const & subtype)
{
	nano::websocket::message_builder builder{ node.ledger };

	nano::lock_guard<nano::mutex> lk (sessions_mutex);
	for (auto & weak_session : sessions)
	{
		auto session_ptr (weak_session.lock ());
		if (session_ptr)
		{
			nano::lock_guard<nano::mutex> subscriptions_lock (session_ptr->subscriptions_mutex);
			auto subscription (session_ptr->subscriptions.find (nano::websocket::topic::confirmation));
			if (subscription != session_ptr->subscriptions.end ())
			{
				nano::websocket::confirmation_options default_options (wallets, logger);
				auto conf_options (dynamic_cast<nano::websocket::confirmation_options *> (subscription->second.get ()));
				if (conf_options == nullptr)
				{
					conf_options = &default_options;
				}

				auto message = builder.block_confirmed (confirmation, subtype, *conf_options);
				session_ptr->write_locked (message);
			}
		}
	}
}

void nano::websocket::listener::broadcast (nano::websocket::message message_a)
{
	nano::lock_guard<nano::mutex> lk (sessions_mutex);
	for (auto & weak_session : sessions)
	{
		auto session_ptr (weak_session.lock ());
		if (session_ptr)
		{
			session_ptr->write (message_a);
		}
	}
}

void nano::websocket::listener::increase_subscriber_count (nano::websocket::topic const & topic_a)
{
	topic_subscriber_count[static_cast<std::size_t> (topic_a)] += 1;
}

void nano::websocket::listener::decrease_subscriber_count (nano::websocket::topic const & topic_a)
{
	auto & count (topic_subscriber_count[static_cast<std::size_t> (topic_a)]);
	release_assert (count > 0);
	count -= 1;
}

nano::container_info nano::websocket::listener::container_info () const
{
	nano::lock_guard<nano::mutex> lk (sessions_mutex);

	std::size_t send_queue = 0;
	std::size_t subscriptions = 0;
	std::size_t filter_accounts = 0;
	for (auto const & weak_session : sessions)
	{
		if (auto session_ptr = weak_session.lock ())
		{
			send_queue += session_ptr->send_queue_size;

			nano::lock_guard<nano::mutex> subscriptions_lk (session_ptr->subscriptions_mutex);
			subscriptions += session_ptr->subscriptions.size ();
			for (auto const & subscription : session_ptr->subscriptions)
			{
				filter_accounts += subscription.second->filter_size ();
			}
		}
	}

	nano::container_info info;
	info.put ("sessions", sessions.size ());
	info.put ("send_queue", send_queue);
	info.put ("subscriptions", subscriptions);
	info.put ("filter_accounts", filter_accounts);
	return info;
}

nano::websocket::message_builder::message_builder (nano::ledger & ledger) :
	ledger{ ledger }
{
}

nano::websocket::message nano::websocket::message_builder::started_election (nano::block_hash const & hash_a)
{
	nano::websocket::message message_l (nano::websocket::topic::started_election);
	set_common_fields (message_l);

	boost::property_tree::ptree message_node_l;
	message_node_l.add ("hash", hash_a.to_string ());
	message_l.contents.add_child ("message", message_node_l);

	return message_l;
}

nano::websocket::message nano::websocket::message_builder::stopped_election (nano::block_hash const & hash_a)
{
	nano::websocket::message message_l (nano::websocket::topic::stopped_election);
	set_common_fields (message_l);

	boost::property_tree::ptree message_node_l;
	message_node_l.add ("hash", hash_a.to_string ());
	message_l.contents.add_child ("message", message_node_l);

	return message_l;
}

nano::websocket::message nano::websocket::message_builder::block_confirmed (nano::block_confirmation_info const & confirmation, std::string subtype, nano::websocket::confirmation_options const & options)
{
	auto const & block = confirmation.status.winner;

	nano::websocket::message message_l (nano::websocket::topic::confirmation);
	set_common_fields (message_l);

	// Block confirmation properties
	boost::property_tree::ptree message_node_l;
	message_node_l.add ("account", confirmation.account.to_account ());
	message_node_l.add ("amount", confirmation.amount.to_string_dec ());
	message_node_l.add ("hash", block->hash ().to_string ());

	std::string confirmation_text = "unknown";
	switch (confirmation.type)
	{
		case nano::confirmation_type::active_confirmed_quorum:
			confirmation_text = "active_quorum";
			break;
		case nano::confirmation_type::active_confirmation_height:
			confirmation_text = "active_confirmation_height";
			break;
		case nano::confirmation_type::inactive_confirmation_height:
			confirmation_text = "inactive";
			break;
	}
	message_node_l.add ("confirmation_type", confirmation_text);

	if (options.get_include_election_info () || options.get_include_election_info_with_votes ())
	{
		auto const & status = confirmation.status;

		boost::property_tree::ptree election_node_l;
		election_node_l.add ("duration", status.election_duration.count ());
		election_node_l.add ("time", milliseconds_since_epoch (status.election_end));
		election_node_l.add ("tally", status.tally.to_string_dec ());
		election_node_l.add ("final", status.final_tally.to_string_dec ());
		election_node_l.add ("blocks", std::to_string (status.block_count));
		election_node_l.add ("voters", std::to_string (status.voter_count));
		election_node_l.add ("request_count", std::to_string (status.confirmation_request_count));
		if (options.get_include_election_info_with_votes ())
		{
			boost::property_tree::ptree election_votes_l;
			for (auto const & vote_l : confirmation.votes)
			{
				boost::property_tree::ptree entry;
				entry.put ("representative", vote_l.representative.to_account ());
				entry.put ("timestamp", vote_l.timestamp);
				entry.put ("hash", vote_l.hash.to_string ());
				entry.put ("weight", vote_l.weight.convert_to<std::string> ());
				election_votes_l.push_back (std::make_pair ("", entry));
			}
			election_node_l.add_child ("votes", election_votes_l);
		}
		message_node_l.add_child ("election_info", election_node_l);
	}

	if (options.get_include_block ())
	{
		boost::property_tree::ptree block_node_l;
		block->serialize_json (block_node_l);
		if (options.get_include_linked_account ())
		{
			auto linked_account = ledger.linked_account (ledger.tx_begin_read (), *block);
			if (linked_account.has_value ())
			{
				block_node_l.add ("linked_account", linked_account.value ().to_account ());
			}
			else
			{
				block_node_l.add ("linked_account", "0");
			}
		}
		if (!subtype.empty ())
		{
			block_node_l.add ("subtype", subtype);
		}
		message_node_l.add_child ("block", block_node_l);
	}

	if (options.get_include_sideband_info ())
	{
		boost::property_tree::ptree sideband_node_l;
		sideband_node_l.add ("height", std::to_string (block->sideband ().height));
		sideband_node_l.add ("local_timestamp", std::to_string (block->sideband ().timestamp));
		message_node_l.add_child ("sideband", sideband_node_l);
	}

	message_l.contents.add_child ("message", message_node_l);

	return message_l;
}

nano::websocket::message nano::websocket::message_builder::vote_received (std::shared_ptr<nano::vote> const & vote_a, nano::vote_code code_a)
{
	nano::websocket::message message_l (nano::websocket::topic::vote);
	set_common_fields (message_l);

	// Vote information
	boost::property_tree::ptree vote_node_l;
	vote_a->serialize_json (vote_node_l);

	// Vote processing information
	std::string vote_type = "invalid";
	switch (code_a)
	{
		case nano::vote_code::vote:
			vote_type = "vote";
			break;
		case nano::vote_code::replay:
			vote_type = "replay";
			break;
		case nano::vote_code::indeterminate:
			vote_type = "indeterminate";
			break;
		case nano::vote_code::ignored:
			vote_type = "ignored";
			break;
		case nano::vote_code::late:
			vote_type = "late";
			break;
		case nano::vote_code::invalid:
			debug_assert (false);
			break;
	}
	vote_node_l.put ("type", vote_type);
	message_l.contents.add_child ("message", vote_node_l);
	return message_l;
}

nano::websocket::message nano::websocket::message_builder::work_generation (nano::work_version const version_a, nano::block_hash const & root_a, uint64_t work_a, uint64_t difficulty_a, uint64_t publish_threshold_a, std::chrono::milliseconds const & duration_a, std::string const & peer_a, std::vector<std::string> const & bad_peers_a, bool completed_a, bool cancelled_a)
{
	nano::websocket::message message_l (nano::websocket::topic::work);
	set_common_fields (message_l);

	// Active difficulty information
	boost::property_tree::ptree work_l;
	work_l.put ("success", completed_a ? "true" : "false");
	work_l.put ("reason", completed_a ? "" : cancelled_a ? "cancelled"
														 : "failure");
	work_l.put ("duration", duration_a.count ());

	boost::property_tree::ptree request_l;
	request_l.put ("version", nano::to_string (version_a));
	request_l.put ("hash", root_a.to_string ());
	request_l.put ("difficulty", nano::to_string_hex (difficulty_a));
	auto request_multiplier_l (nano::difficulty::to_multiplier (difficulty_a, publish_threshold_a));
	request_l.put ("multiplier", nano::to_string (request_multiplier_l));
	work_l.add_child ("request", request_l);

	if (completed_a)
	{
		boost::property_tree::ptree result_l;
		result_l.put ("source", peer_a);
		result_l.put ("work", nano::to_string_hex (work_a));
		auto result_difficulty_l (nano::dev::network_params.work.difficulty (version_a, root_a, work_a));
		result_l.put ("difficulty", nano::to_string_hex (result_difficulty_l));
		auto result_multiplier_l (nano::difficulty::to_multiplier (result_difficulty_l, publish_threshold_a));
		result_l.put ("multiplier", nano::to_string (result_multiplier_l));
		work_l.add_child ("result", result_l);
	}

	boost::property_tree::ptree bad_peers_l;
	for (auto & peer_text : bad_peers_a)
	{
		boost::property_tree::ptree entry;
		entry.put ("", peer_text);
		bad_peers_l.push_back (std::make_pair ("", entry));
	}
	work_l.add_child ("bad_peers", bad_peers_l);

	message_l.contents.add_child ("message", work_l);
	return message_l;
}

nano::websocket::message nano::websocket::message_builder::work_cancelled (nano::work_version const version_a, nano::block_hash const & root_a, uint64_t const difficulty_a, uint64_t const publish_threshold_a, std::chrono::milliseconds const & duration_a, std::vector<std::string> const & bad_peers_a)
{
	return work_generation (version_a, root_a, 0, difficulty_a, publish_threshold_a, duration_a, "", bad_peers_a, false, true);
}

nano::websocket::message nano::websocket::message_builder::work_failed (nano::work_version const version_a, nano::block_hash const & root_a, uint64_t const difficulty_a, uint64_t const publish_threshold_a, std::chrono::milliseconds const & duration_a, std::vector<std::string> const & bad_peers_a)
{
	return work_generation (version_a, root_a, 0, difficulty_a, publish_threshold_a, duration_a, "", bad_peers_a, false, false);
}

nano::websocket::message nano::websocket::message_builder::bootstrap_started (std::string const & id_a, std::string const & mode_a)
{
	nano::websocket::message message_l (nano::websocket::topic::bootstrap);
	set_common_fields (message_l);

	// Bootstrap information
	boost::property_tree::ptree bootstrap_l;
	bootstrap_l.put ("reason", "started");
	bootstrap_l.put ("id", id_a);
	bootstrap_l.put ("mode", mode_a);

	message_l.contents.add_child ("message", bootstrap_l);
	return message_l;
}

nano::websocket::message nano::websocket::message_builder::bootstrap_exited (std::string const & id_a, std::string const & mode_a, std::chrono::steady_clock::time_point const start_time_a, uint64_t const total_blocks_a)
{
	nano::websocket::message message_l (nano::websocket::topic::bootstrap);
	set_common_fields (message_l);

	// Bootstrap information
	boost::property_tree::ptree bootstrap_l;
	bootstrap_l.put ("reason", "exited");
	bootstrap_l.put ("id", id_a);
	bootstrap_l.put ("mode", mode_a);
	bootstrap_l.put ("total_blocks", total_blocks_a);
	bootstrap_l.put ("duration", std::chrono::duration_cast<std::chrono::seconds> (std::chrono::steady_clock::now () - start_time_a).count ());

	message_l.contents.add_child ("message", bootstrap_l);
	return message_l;
}

nano::websocket::message nano::websocket::message_builder::telemetry_received (nano::messages::telemetry_data const & telemetry_data_a, nano::endpoint const & endpoint_a)
{
	nano::websocket::message message_l (nano::websocket::topic::telemetry);
	set_common_fields (message_l);

	// Telemetry information
	nano::jsonconfig telemetry_l;
	telemetry_data_a.serialize_json (telemetry_l, false);
	telemetry_l.put ("address", endpoint_a.address ());
	telemetry_l.put ("port", endpoint_a.port ());

	message_l.contents.add_child ("message", telemetry_l.get_tree ());
	return message_l;
}

nano::websocket::message nano::websocket::message_builder::new_block_arrived (nano::block const & block_a)
{
	nano::websocket::message message_l (nano::websocket::topic::new_unconfirmed_block);
	set_common_fields (message_l);

	boost::property_tree::ptree block_l;
	block_a.serialize_json (block_l);
	auto subtype (nano::state_subtype (block_a.sideband ().details));
	block_l.put ("subtype", subtype);

	message_l.contents.put ("hash", block_a.hash ().to_string ());
	message_l.contents.add_child ("message", block_l);

	return message_l;
}

void nano::websocket::message_builder::set_common_fields (nano::websocket::message & message_a)
{
	// Common message information
	message_a.contents.add ("topic", from_topic (message_a.topic));
	message_a.contents.add ("time", std::to_string (nano::milliseconds_since_epoch ()));
}

std::string nano::websocket::message::to_string () const
{
	std::ostringstream ostream;
	boost::property_tree::write_json (ostream, contents);
	ostream.flush ();
	return ostream.str ();
}

/*
 * websocket_server
 */

nano::websocket_server::websocket_server (nano::websocket::config & config_a, nano::node & node_a, nano::node_observers & observers_a, nano::wallet::wallets & wallets_a, nano::ledger & ledger_a, boost::asio::io_context & io_ctx_a, nano::logger & logger_a) :
	config{ config_a },
	observers{ observers_a },
	wallets{ wallets_a },
	ledger{ ledger_a },
	io_ctx{ io_ctx_a },
	logger{ logger_a }
{
	if (!config.enabled)
	{
		return;
	}

	auto endpoint = nano::tcp_endpoint{ boost::asio::ip::make_address_v6 (config.address), config.port };
	server = std::make_shared<nano::websocket::listener> (config, logger, node_a, wallets, io_ctx, endpoint);

	observers.block_confirmed.add ([this] (nano::block_confirmation_info const & confirmation) {
		if (server->any_subscriber (nano::websocket::topic::confirmation))
		{
			auto const & block = confirmation.status.winner;
			std::string subtype;
			if (confirmation.is_state_send)
			{
				subtype = "send";
			}
			else if (block->type () == nano::block_type::state)
			{
				if (block->is_change ())
				{
					subtype = "change";
				}
				else if (confirmation.is_state_epoch)
				{
					debug_assert (confirmation.amount == 0 && ledger.is_epoch_link (block->link_field ().value ()));
					subtype = "epoch";
				}
				else
				{
					subtype = "receive";
				}
			}

			server->broadcast_confirmation (confirmation, subtype);
		}
	});

	observers.active_started.add ([this] (nano::block_hash const & hash_a) {
		if (server->any_subscriber (nano::websocket::topic::started_election))
		{
			nano::websocket::message_builder builder{ ledger };
			server->broadcast (builder.started_election (hash_a));
		}
	});

	observers.active_stopped.add ([this] (nano::block_hash const & hash_a) {
		if (server->any_subscriber (nano::websocket::topic::stopped_election))
		{
			nano::websocket::message_builder builder{ ledger };
			server->broadcast (builder.stopped_election (hash_a));
		}
	});

	observers.telemetry.add ([this] (nano::messages::telemetry_data const & telemetry_data, std::shared_ptr<nano::transport::channel> const & channel) {
		if (server->any_subscriber (nano::websocket::topic::telemetry))
		{
			nano::websocket::message_builder builder{ ledger };
			server->broadcast (builder.telemetry_received (telemetry_data, channel->get_remote_endpoint ()));
		}
	});

	observers.vote.add ([this] (nano::vote_context const & context, nano::vote_code code_a) {
		debug_assert (context.vote != nullptr);
		if (server->any_subscriber (nano::websocket::topic::vote))
		{
			nano::websocket::message_builder builder{ ledger };
			auto msg{ builder.vote_received (context.vote, code_a) };
			server->broadcast (msg);
		}
	});
}

void nano::websocket_server::start ()
{
	if (server)
	{
		server->run ();
	}
}

void nano::websocket_server::stop ()
{
	if (server)
	{
		server->stop ();
	}
}

nano::container_info nano::websocket_server::container_info () const
{
	if (server)
	{
		return server->container_info ();
	}
	return {};
}
