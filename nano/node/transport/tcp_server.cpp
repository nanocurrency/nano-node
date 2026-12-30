#include <nano/lib/logging.hpp>
#include <nano/lib/network_formatting.hpp>
#include <nano/lib/stats.hpp>
#include <nano/messages/messages.hpp>
#include <nano/node/message_processor.hpp>
#include <nano/node/network.hpp>
#include <nano/node/node.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/transport/tcp_channels.hpp>
#include <nano/node/transport/tcp_listener.hpp>
#include <nano/node/transport/tcp_server.hpp>

#include <boost/scope/defer.hpp>

#include <limits>
#include <memory>
#include <utility>

namespace
{
// Status a repeat of a deduplicated message is reported with
nano::deserialize_message_status duplicate_status (nano::messages::message_type type)
{
	switch (type)
	{
		case nano::messages::message_type::publish:
			return nano::deserialize_message_status::duplicate_publish_message;
		case nano::messages::message_type::confirm_ack:
			return nano::deserialize_message_status::duplicate_confirm_ack_message;
		case nano::messages::message_type::vote_publish:
			return nano::deserialize_message_status::duplicate_vote_publish_message;
		default:
			break;
	}

	debug_assert (false); // A deduplicated message type has a duplicate status of its own
	return nano::deserialize_message_status::invalid_message_type;
}
}

nano::transport::tcp_server::tcp_server (nano::node & node_a, std::shared_ptr<nano::transport::tcp_socket> socket_a) :
	node{ node_a },
	socket{ socket_a },
	strand{ socket_a->get_strand () },
	task{ strand },
	buffer{ std::make_shared<nano::shared_buffer::element_type> (max_buffer_size) }
{
	static_assert (max_buffer_size >= nano::messages::asc_pull_req::partial_size + std::numeric_limits<uint16_t>::max (), "buffer must hold the largest payload a header length field can request");
}

nano::transport::tcp_server::~tcp_server ()
{
	close ();
}

void nano::transport::tcp_server::close ()
{
	stop ();
	socket->close ();
}

void nano::transport::tcp_server::async_close (std::function<void (boost::system::error_code const &)> callback)
{
	socket->async_close (std::move (callback));
}

// Starting the server must be separate from the constructor to allow the socket to access shared_from_this
void nano::transport::tcp_server::start (nano::transport::connect_callback connect_callback)
{
	task = nano::async::task (strand, serve (std::move (connect_callback)));
}

void nano::transport::tcp_server::stop ()
{
	if (task.running ())
	{
		task.cancel ();
		task.join ();
	}
}

template <typename Value>
auto nano::transport::tcp_server::guarded (asio::awaitable<nano::io_result<Value>> phase) -> asio::awaitable<nano::io_result<Value>>
{
	debug_assert (strand.running_in_this_thread ());

	auto ended = co_await nano::async::settle (std::move (phase));
	debug_assert (strand.running_in_this_thread ());

	if (!ended.result)
	{
		node.stats.inc (nano::stat::type::tcp_server_error, nano::to_stat_detail (ended.result.error ()), nano::stat::dir::in);
		node.logger.debug (nano::log::type::tcp_server, "Server stopped due to error: {} ({})", ended.result.error (), get_remote_endpoint ());
	}

	// A bug in one connection must not take the node down, so it only closes that connection
	if (ended.unexpected)
	{
		node.logger.error (nano::log::type::tcp_server, "Server stopped by an unexpected exception: {} ({})", *ended.unexpected, get_remote_endpoint ());
		debug_assert (false, "unexpected exception");
	}

	co_return std::move (ended.result);
}

auto nano::transport::tcp_server::serve (nano::transport::connect_callback connect_callback) -> asio::awaitable<void>
{
	debug_assert (strand.running_in_this_thread ());

	// However the connection ends, its socket closes
	boost::scope::defer_guard const close_on_exit{ [this] () {
		async_close ();
	} };

	// The handshake comes first, and whoever started the connection hears how it ended before anything else happens on it
	// It gets a limited time, and running out of it is one more error that cuts it short
	auto const handshake = co_await guarded (socket->with_deadline (node.config.tcp->handshake_timeout, perform_handshake ()));
	if (!handshake && handshake.error () == asio::error::timed_out)
	{
		node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::handshake_timeout);
	}
	if (connect_callback)
	{
		connect_callback (get_remote_endpoint (), to_error_code (handshake));
		connect_callback = nullptr; // Lets go of what it captured, the connection may run for long
	}

	// An error cut the handshake short, guarded has logged it
	if (!handshake)
	{
		co_return;
	}

	// It ended for a reason, without a channel
	if (handshake.value () != handshake_status::realtime)
	{
		node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::handshake_abort);
		node.logger.debug (nano::log::type::tcp_server, "Handshake aborted: {} ({})", to_string (handshake.value ()), get_remote_endpoint ());

		co_return;
	}

	// It made a channel, which carries realtime messages until the connection ends
	co_await guarded (run_realtime ());
}

bool nano::transport::tcp_server::alive () const
{
	return socket->alive ();
}

auto nano::transport::tcp_server::perform_handshake () -> asio::awaitable<nano::io_result<nano::transport::handshake_status>>
{
	debug_assert (strand.running_in_this_thread ());
	debug_assert (get_type () == nano::transport::socket_type::undefined);

	// Initiate handshake if we are the ones initiating the connection
	if (socket->get_endpoint_type () == nano::transport::socket_endpoint::client)
	{
		auto const sent = co_await send_handshake_query ();
		if (!sent)
		{
			co_return sent.error ();
		}
	}

	struct handshake_message_visitor : public nano::messages::message_visitor
	{
		bool process{ false };
		std::optional<nano::messages::node_id_handshake> handshake;

		void node_id_handshake (nano::messages::node_id_handshake const & msg) override
		{
			process = true;
			handshake = msg;
		}
	};

	// Two-step handshake
	for (int i = 0; i < 2; ++i)
	{
		// Only handshake messages are read before the handshake completes
		auto const received = co_await receive_message (nano::messages::message_type::node_id_handshake);
		if (!received)
		{
			co_return received.error ();
		}

		auto const & message = received.value ();
		if (!message)
		{
			node.logger.debug (nano::log::type::tcp_server, "Error deserializing handshake message: {} ({})",
			to_string (message.error ()),
			get_remote_endpoint ());

			co_return to_handshake_status (message.error ());
		}

		handshake_message_visitor handshake_visitor{};
		message.value ()->visit (handshake_visitor);

		auto status = handshake_status::invalid_message; // Any other message ends the handshake
		if (handshake_visitor.process)
		{
			release_assert (handshake_visitor.handshake.has_value ());

			auto const processed = co_await process_handshake (*handshake_visitor.handshake);
			if (!processed)
			{
				co_return processed.error ();
			}

			status = processed.value ();
		}
		if (status != handshake_status::handshake)
		{
			co_return status; // Switched to realtime mode, or ended
		}
	}

	// Failed to complete handshake, abort
	node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::handshake_failed);
	node.logger.debug (nano::log::type::tcp_server, "Failed to complete handshake ({})", get_remote_endpoint ());

	co_return handshake_status::incomplete;
}

auto nano::transport::tcp_server::run_realtime () -> asio::awaitable<nano::io_result<void>>
{
	debug_assert (strand.running_in_this_thread ());
	debug_assert (get_type () == nano::transport::socket_type::realtime);

	node.logger.debug (nano::log::type::tcp_server, "Running realtime connection: {}", get_remote_endpoint ());

	while (!co_await nano::async::cancelled ())
	{
		debug_assert (strand.running_in_this_thread ());

		auto received = co_await receive_message ();
		if (!received)
		{
			co_return received.error ();
		}

		auto & message = received.value ();
		if (message)
		{
			realtime_message_visitor realtime_visitor{};
			message.value ()->visit (realtime_visitor);

			if (realtime_visitor.process)
			{
				release_assert (channel != nullptr);
				channel->set_last_packet_received (std::chrono::steady_clock::now ());

				// TODO: Throttle if not added
				bool added = node.message_processor.enqueue (std::move (message.value ()), channel);
				if (!added && realtime_visitor.digest != 0)
				{
					// Dropped, so the message leaves the duplicate filter for a copy from another peer to get through
					node.network.filter.erase (realtime_visitor.digest);
				}
				node.stats.inc (nano::stat::type::tcp_server, added ? nano::stat::detail::message_queued : nano::stat::detail::message_dropped);
			}
			else
			{
				node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::message_ignored);
			}
		}
		else // Error while deserializing message
		{
			auto const status = message.error ();
			debug_assert (status != nano::deserialize_message_status::success);

			switch (status)
			{
				// Avoid too much noise about `duplicate_publish_message` errors
				case nano::deserialize_message_status::duplicate_publish_message:
				{
					node.stats.inc (nano::stat::type::filter, nano::stat::detail::duplicate_publish_message);
				}
				break;
				case nano::deserialize_message_status::duplicate_confirm_ack_message:
				{
					node.stats.inc (nano::stat::type::filter, nano::stat::detail::duplicate_confirm_ack_message);
				}
				break;
				case nano::deserialize_message_status::duplicate_vote_publish_message:
				{
					node.stats.inc (nano::stat::type::filter, nano::stat::detail::duplicate_vote_publish_message);
				}
				break;
				// A vote message whose payload version is above the one this node reads is skipped, and the connection carries on
				case nano::deserialize_message_status::newer_message_version:
					break;
				// A message that does not parse ends the connection, so a peer can make the parser throw only once
				default:
				{
					node.logger.debug (nano::log::type::tcp_server, "Error deserializing message: {} ({})",
					to_string (status),
					get_remote_endpoint ());

					co_return nano::io_success (); // Stop receiving further messages
				}
				break;
			}
		}
	}

	co_return nano::io_success ();
}

auto nano::transport::tcp_server::receive_message (std::optional<nano::messages::message_type> expected_type) -> asio::awaitable<nano::io_result<nano::deserialize_result<std::unique_ptr<nano::messages::message>>>>
{
	auto result = co_await read_message (expected_type);
	if (!result)
	{
		co_return result.error ();
	}

	auto const & message = result.value ();
	if (message)
	{
		node.stats.inc (nano::stat::type::tcp_server_message, to_stat_detail (message.value ()->type ()), nano::stat::dir::in);
	}
	else
	{
		node.stats.inc (nano::stat::type::tcp_server_message_error, to_stat_detail (message.error ()), nano::stat::dir::in);
	}

	co_return result;
}

auto nano::transport::tcp_server::read_message (std::optional<nano::messages::message_type> expected_type) -> asio::awaitable<nano::io_result<nano::deserialize_result<std::unique_ptr<nano::messages::message>>>>
{
	debug_assert (strand.running_in_this_thread ());

	node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::read_header, nano::stat::dir::in);
	node.stats.inc (nano::stat::type::tcp_server_read, nano::stat::detail::header, nano::stat::dir::in);

	auto const header_payload = co_await read_bytes (nano::messages::message_header::size);
	if (!header_payload)
	{
		co_return header_payload.error ();
	}

	auto const parsed_header = nano::try_deserialize_message_header (header_payload.value (), node.config.network_params.network);
	if (!parsed_header)
	{
		co_return parsed_header.error ();
	}
	auto const & header = parsed_header.value ();

	// Refuse a message of a type the caller does not expect before reading its payload
	if (expected_type && header.type != *expected_type)
	{
		co_return nano::deserialize_message_status::invalid_message_type;
	}

	auto const payload_size = header.payload_length_bytes ();

	// Declared length is untrusted; never let it drive a read past the buffer.
	if (payload_size > max_buffer_size)
	{
		co_return nano::deserialize_message_status::invalid_header;
	}

	node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::read_payload, nano::stat::dir::in);
	node.stats.inc (nano::stat::type::tcp_server_read, to_stat_detail (header.type), nano::stat::dir::in);

	nano::buffer_view payload_buffer{ buffer->data (), 0 };
	if (payload_size > 0)
	{
		auto const payload = co_await read_bytes (payload_size);
		if (!payload)
		{
			co_return payload.error ();
		}

		payload_buffer = *payload;
	}

	// A deduplicated message goes through the duplicate filter ahead of parsing, and one that is new carries its digest from here on
	nano::filter_digest digest{ 0 };
	if (node.network.filter.deduplicates (header.type))
	{
		digest = node.network.filter.hash (header, payload_buffer);
		if (!node.network.filter.insert (digest))
		{
			co_return duplicate_status (header.type);
		}
	}

	auto result = nano::try_deserialize_message_payload (payload_buffer, header,
	digest,
	&node.block_uniquer,
	&node.vote_uniquer);

	co_return result;
}

auto nano::transport::tcp_server::read_bytes (size_t size) const -> asio::awaitable<nano::io_result<nano::buffer_view>>
{
	debug_assert (strand.running_in_this_thread ());

	auto const read = co_await socket->co_read (buffer, size);
	debug_assert (strand.running_in_this_thread ());

	if (!read)
	{
		co_return read.error ();
	}

	co_return nano::buffer_view{ buffer->data (), size };
}

auto nano::transport::tcp_server::process_handshake (nano::messages::node_id_handshake const & message) -> asio::awaitable<nano::io_result<nano::transport::handshake_status>>
{
	if (node.flags.disable_tcp_realtime)
	{
		node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::handshake_error);
		node.logger.debug (nano::log::type::tcp_server, "Handshake attempted with disabled realtime mode ({})", get_remote_endpoint ());

		co_return handshake_status::realtime_disabled;
	}
	if (!message.query && !message.response)
	{
		node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::handshake_error);
		node.logger.debug (nano::log::type::tcp_server, "Invalid handshake message received ({})", get_remote_endpoint ());

		co_return handshake_status::invalid_message;
	}
	if (message.query && handshake_received) // Second handshake message should be a response only
	{
		node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::handshake_error);
		node.logger.debug (nano::log::type::tcp_server, "Detected multiple handshake queries ({})", get_remote_endpoint ());

		co_return handshake_status::invalid_message;
	}

	handshake_received = true;

	node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::node_id_handshake, nano::stat::dir::in);
	node.logger.debug (nano::log::type::tcp_server, "Handshake message received: {} ({})",
	message.query ? (message.response ? "query + response" : "query") : (message.response ? "response" : "none"),
	get_remote_endpoint ());

	if (message.query)
	{
		// The network decides whether the query gets an answer in the version it asks for
		auto const response = node.network.prepare_handshake_response (*message.query, message.version ());
		if (!response)
		{
			node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::handshake_query_refused);
			node.logger.debug (nano::log::type::tcp_server, "Handshake query refused ({})", get_remote_endpoint ());

			co_return handshake_status::unsupported_version;
		}

		// Sends response + our own query
		auto const sent = co_await send_handshake_response (response.value ());
		if (!sent)
		{
			co_return sent.error ();
		}
		// Fall through and continue handshake
	}
	if (message.response)
	{
		// A cookie is good for one response, whatever the verdict
		auto const cookie = std::exchange (handshake_cookie, std::nullopt);

		auto const verdict = node.network.check_handshake_response (*message.response, cookie);
		if (verdict == nano::network::handshake_verdict::accepted)
		{
			nano::transport::peer_info const peer{
				.node_id = message.response->node_id,
				.protocol_version = message.header.version_using,
				.capabilities = message.response->flags (),
			};
			auto const admission = switch_to_realtime (peer);
			if (admission == nano::transport::admission_result::accepted)
			{
				co_return handshake_status::realtime; // Switched to realtime
			}
			else
			{
				auto const status = to_handshake_status (admission);
				node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::handshake_error);
				node.logger.debug (nano::log::type::tcp_server, "Error switching to realtime mode: {} ({})", to_string (status), get_remote_endpoint ());

				co_return status;
			}
		}
		else
		{
			auto const status = nano::to_handshake_status (verdict);
			node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::handshake_response_invalid);
			node.logger.debug (nano::log::type::tcp_server, "Invalid handshake response received: {} ({})", to_string (status), get_remote_endpoint ());

			co_return status;
		}
	}

	co_return handshake_status::handshake; // Handshake is in progress
}

auto nano::transport::tcp_server::send_handshake_query () -> asio::awaitable<nano::io_result<void>>
{
	debug_assert (!handshake_cookie);

	auto const query = node.network.prepare_handshake_query ();
	handshake_cookie = query.cookie;
	nano::messages::node_id_handshake message{ node.network_params.network, query };

	node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::handshake_initiate, nano::stat::dir::out);
	node.logger.debug (nano::log::type::tcp_server, "Initiating handshake query ({})", get_remote_endpoint ());

	auto shared_const_buffer = message.to_shared_const_buffer ();

	auto const sent = co_await socket->co_write (shared_const_buffer, shared_const_buffer.size ());
	if (!sent)
	{
		node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::handshake_network_error);
		node.logger.debug (nano::log::type::tcp_server, "Error sending handshake query: {} ({})", sent.error ().message (), get_remote_endpoint ());

		co_return sent.error (); // Abort further processing
	}
	else
	{
		node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::handshake, nano::stat::dir::out);
	}

	co_return nano::io_success ();
}

auto nano::transport::tcp_server::send_handshake_response (nano::messages::node_id_handshake::response_payload const & response) -> asio::awaitable<nano::io_result<void>>
{
	// A connection sends one query: the side that opened it already has, the side that accepted it asks here
	std::optional<nano::messages::node_id_handshake::query_payload> own_query;
	if (!handshake_cookie)
	{
		own_query = node.network.prepare_handshake_query ();
		handshake_cookie = own_query->cookie;
	}

	nano::messages::node_id_handshake handshake_response{ node.network_params.network, own_query, response };

	node.logger.debug (nano::log::type::tcp_server, "Responding to handshake ({})", get_remote_endpoint ());

	auto shared_const_buffer = handshake_response.to_shared_const_buffer ();

	auto const sent = co_await socket->co_write (shared_const_buffer, shared_const_buffer.size ());
	if (!sent)
	{
		node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::handshake_network_error);
		node.logger.debug (nano::log::type::tcp_server, "Error sending handshake response: {} ({})", sent.error ().message (), get_remote_endpoint ());

		co_return sent.error (); // Abort further processing
	}
	else
	{
		node.stats.inc (nano::stat::type::tcp_server, nano::stat::detail::handshake_response, nano::stat::dir::out);
	}

	co_return nano::io_success ();
}

/*
 * realtime_message_visitor
 */

void nano::transport::tcp_server::realtime_message_visitor::keepalive (const nano::messages::keepalive & message)
{
	process = true;
}

void nano::transport::tcp_server::realtime_message_visitor::publish (const nano::messages::publish & message)
{
	process = true;
	digest = message.digest;
}

void nano::transport::tcp_server::realtime_message_visitor::confirm_req (const nano::messages::confirm_req & message)
{
	process = true;
}

void nano::transport::tcp_server::realtime_message_visitor::confirm_ack (const nano::messages::confirm_ack & message)
{
	process = true;
	digest = message.digest;
}

void nano::transport::tcp_server::realtime_message_visitor::telemetry_req (const nano::messages::telemetry_req & message)
{
	process = true;
}

void nano::transport::tcp_server::realtime_message_visitor::telemetry_ack (const nano::messages::telemetry_ack & message)
{
	process = true;
}

void nano::transport::tcp_server::realtime_message_visitor::asc_pull_req (const nano::messages::asc_pull_req & message)
{
	process = true;
}

void nano::transport::tcp_server::realtime_message_visitor::asc_pull_ack (const nano::messages::asc_pull_ack & message)
{
	process = true;
}

void nano::transport::tcp_server::realtime_message_visitor::vote_relay_req (const nano::messages::vote_relay_req & message)
{
	process = true;
}

void nano::transport::tcp_server::realtime_message_visitor::vote_relay_ack (const nano::messages::vote_relay_ack & message)
{
	process = true;
}

void nano::transport::tcp_server::realtime_message_visitor::vote_req (const nano::messages::vote_req & message)
{
	process = true;
}

void nano::transport::tcp_server::realtime_message_visitor::vote_ack (const nano::messages::vote_ack & message)
{
	process = true;
}

void nano::transport::tcp_server::realtime_message_visitor::vote_publish (const nano::messages::vote_publish & message)
{
	process = true;
	digest = message.digest;
}

/*
 *
 */

auto nano::transport::tcp_server::switch_to_realtime (nano::transport::peer_info const & peer) -> nano::transport::admission_result
{
	if (node.flags.disable_tcp_realtime)
	{
		return nano::transport::admission_result::rejected;
	}
	if (socket->type () != nano::transport::socket_type::undefined)
	{
		return nano::transport::admission_result::rejected;
	}

	auto create_result = node.network.tcp_channels.create (socket, shared_from_this (), peer);
	if (create_result.result != nano::transport::admission_result::accepted)
	{
		return create_result.result;
	}

	debug_assert (create_result.channel);
	channel = create_result.channel;

	socket->type_set (nano::transport::socket_type::realtime);

	node.logger.debug (nano::log::type::tcp_server, "Switched to realtime mode ({})", get_remote_endpoint ());

	return nano::transport::admission_result::accepted;
}

/*
 *
 */

auto nano::transport::to_handshake_status (nano::deserialize_message_status status) -> handshake_status
{
	switch (status)
	{
		case nano::deserialize_message_status::success:
			return handshake_status::handshake;
		case nano::deserialize_message_status::invalid_network:
			return handshake_status::wrong_network;
		case nano::deserialize_message_status::outdated_version:
			return handshake_status::outdated_version;
		default:
			break;
	}

	return handshake_status::invalid_message;
}

std::error_code nano::transport::to_error_code (nano::io_result<nano::transport::handshake_status> const & handshake)
{
	if (handshake.has_value ())
	{
		// It ended with a status, which names the outcome
		return to_error_code (handshake.value ());
	}
	else
	{
		// An error cut it short
		return handshake.error ();
	}
}
