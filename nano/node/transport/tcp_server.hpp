#pragma once

#include <nano/lib/stream.hpp>
#include <nano/messages/messages.hpp>
#include <nano/node/endpoint.hpp>
#include <nano/node/fwd.hpp>
#include <nano/node/transport/fwd.hpp>
#include <nano/node/transport/tcp_socket.hpp>

#include <atomic>
#include <optional>

namespace nano::transport
{
class tcp_server final : public std::enable_shared_from_this<tcp_server>
{
public:
	tcp_server (nano::node &, std::shared_ptr<nano::transport::tcp_socket>);
	~tcp_server ();

	// Runs the handshake, then the connection; `connect_callback` gets the handshake's outcome
	void start (nano::transport::connect_callback connect_callback = nullptr);

	void close ();
	// Closes the connection without waiting, the callback runs once its socket is closed; safe to call from io context
	void async_close (std::function<void (boost::system::error_code const &)> callback = nullptr);

	bool alive () const;

public:
	nano::endpoint get_remote_endpoint () const
	{
		return socket->get_remote_endpoint ();
	}
	nano::endpoint get_local_endpoint () const
	{
		return socket->get_local_endpoint ();
	}
	nano::transport::socket_type get_type () const
	{
		return socket->type ();
	}

private:
	void stop ();

	// Serves the connection: the handshake, then realtime messages once it made a channel, closing the socket however it ends
	asio::awaitable<void> serve (nano::transport::connect_callback connect_callback);
	// Runs one phase of the connection to its end, logging an error or exception that ended it, and hands back what it returned
	template <typename Value>
	asio::awaitable<nano::io_result<Value>> guarded (asio::awaitable<nano::io_result<Value>> phase);
	// Exchanges handshake messages until the connection switches to realtime mode or the handshake is aborted
	asio::awaitable<nano::io_result<nano::transport::handshake_status>> perform_handshake ();
	// Receives realtime messages until one is invalid
	asio::awaitable<nano::io_result<void>> run_realtime ();

	// Reads the next message, refusing one of any other type than `expected_type` as an invalid type before its payload is read
	auto receive_message (std::optional<nano::messages::message_type> expected_type = std::nullopt) -> asio::awaitable<nano::io_result<nano::deserialize_result<std::unique_ptr<nano::messages::message>>>>;
	// Reads and deserializes the next message for `receive_message`, which counts it
	auto read_message (std::optional<nano::messages::message_type> expected_type) -> asio::awaitable<nano::io_result<nano::deserialize_result<std::unique_ptr<nano::messages::message>>>>;
	// Reads `size` bytes into the buffer and returns a view of them
	asio::awaitable<nano::io_result<nano::buffer_view>> read_bytes (size_t size) const;

	// Handles a handshake message from the peer, answering the query it carries
	asio::awaitable<nano::io_result<nano::transport::handshake_status>> process_handshake (nano::messages::node_id_handshake const & message);
	// Sends a handshake response together with this node's own query
	asio::awaitable<nano::io_result<void>> send_handshake_response (nano::messages::node_id_handshake::response_payload const & response);
	// Sends the query that opens a handshake
	asio::awaitable<nano::io_result<void>> send_handshake_query ();

private:
	nano::node & node;

	std::shared_ptr<nano::transport::tcp_socket> socket;
	std::shared_ptr<nano::transport::tcp_channel> channel; // Every realtime connection must have an associated channel

	nano::async::strand & strand; // The socket's, whose operations run only on it
	nano::async::task task;

	nano::shared_buffer buffer;
	// Larger than any payload a header length field can request, so a read can never exceed it.
	static size_t constexpr max_buffer_size = 65 * 1024;

	std::atomic<bool> handshake_received{ false };

	// Cookie of the handshake query sent on this connection, which the peer's response has to sign, empty before the query and once a response used it
	std::optional<nano::uint256_union> handshake_cookie;

private:
	// Registers a channel for the peer and switches the connection to realtime when the channels admit it
	nano::transport::admission_result switch_to_realtime (nano::transport::peer_info const &);

private: // Visitors
	class realtime_message_visitor : public nano::messages::message_visitor
	{
	public:
		bool process{ false }; // Whether the message should be passed on for processing
		nano::filter_digest digest{ 0 }; // Digest under which the message entered the duplicate filter, zero if it did not

		void keepalive (nano::messages::keepalive const &) override;
		void publish (nano::messages::publish const &) override;
		void confirm_req (nano::messages::confirm_req const &) override;
		void confirm_ack (nano::messages::confirm_ack const &) override;
		void telemetry_req (nano::messages::telemetry_req const &) override;
		void telemetry_ack (nano::messages::telemetry_ack const &) override;
		void asc_pull_req (nano::messages::asc_pull_req const &) override;
		void asc_pull_ack (nano::messages::asc_pull_ack const &) override;
		void vote_relay_req (nano::messages::vote_relay_req const &) override;
		void vote_relay_ack (nano::messages::vote_relay_ack const &) override;
		void vote_req (nano::messages::vote_req const &) override;
		void vote_ack (nano::messages::vote_ack const &) override;
		void vote_publish (nano::messages::vote_publish const &) override;
	};
};

// Maps the status of reading a handshake message to how the handshake goes, still going when it was read
nano::transport::handshake_status to_handshake_status (nano::deserialize_message_status);
// Maps how a handshake ended to what the connect callback hears: nothing for a channel, the reason it ended for, or the error that cut it short
std::error_code to_error_code (nano::io_result<nano::transport::handshake_status> const &);
}
