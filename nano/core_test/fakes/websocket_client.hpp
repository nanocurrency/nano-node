#pragma once

#include <nano/boost/asio/connect.hpp>
#include <nano/boost/asio/ip/tcp.hpp>
#include <nano/boost/beast/core.hpp>
#include <nano/boost/beast/websocket.hpp>
#include <nano/node/websocket.hpp>

#include <boost/property_tree/json_parser.hpp>

#include <chrono>
#include <optional>
#include <sstream>
#include <string>

using namespace std::chrono_literals;

namespace
{
// Creates its own io context
class fake_websocket_client
{
public:
	fake_websocket_client (unsigned port) :
		socket (std::make_shared<boost::beast::websocket::stream<boost::asio::ip::tcp::socket>> (ioc))
	{
		std::string const host = "::1";
		boost::asio::ip::tcp::resolver resolver{ ioc };
		auto const results = resolver.resolve (host, std::to_string (port));
		boost::asio::connect (socket->next_layer (), results.begin (), results.end ());
		socket->handshake (host, "/");
		socket->text (true);
	}

	~fake_websocket_client ()
	{
		if (socket->is_open ())
		{
			socket->async_close (boost::beast::websocket::close_code::normal, [socket = this->socket] (boost::beast::error_code const & ec) {
				// A synchronous close usually hangs in tests when the server's io_context stops looping
				// An async_close solves this problem
			});
		}
	}

	// Sends a text message to the server
	void send_message (std::string const & message_a)
	{
		socket->write (boost::asio::buffer (message_a));
	}

	// Ends the connection at once, without a closing handshake
	void disconnect ()
	{
		boost::system::error_code ec_ignore;
		socket->next_layer ().close (ec_ignore);
	}

	// Reads the next message and tells whether it is an ack, false when something else or nothing arrives within the deadline
	[[nodiscard]] bool await_ack (std::chrono::seconds const deadline = 5s)
	{
		auto response = get_response (deadline);
		if (response.has_value ())
		{
			try
			{
				// An ack carries the action it acknowledges, other messages carry a topic
				boost::property_tree::ptree message;
				std::stringstream stream{ response.value () };
				boost::property_tree::read_json (stream, message);
				return message.count ("ack") > 0;
			}
			catch (boost::property_tree::json_parser_error const &)
			{
				// A message that is not JSON is not an ack either
			}
		}

		// No ack arrived within the deadline
		return false;
	}

	// Reads the next message, or nothing if none arrives within the deadline, in which case the connection is closed
	std::optional<std::string> get_response (std::chrono::seconds const deadline = 5s)
	{
		return read_next (deadline).message;
	}

	// Number of received bytes not read yet
	std::size_t available ()
	{
		return socket->next_layer ().available ();
	}

	// Reads for the given time, answering the server's pings as they come, and returns how many arrived, or nothing if the read ended sooner
	std::optional<std::size_t> answer_pings (std::chrono::seconds const duration)
	{
		auto pings (std::make_shared<std::size_t> (0));
		socket->control_callback ([pings] (boost::beast::websocket::frame_type kind, boost::beast::string_view) {
			if (kind == boost::beast::websocket::frame_type::ping)
			{
				++*pings;
			}
		});
		auto ended (std::make_shared<bool> (false));
		auto buffer (std::make_shared<boost::beast::flat_buffer> ());
		socket->async_read (*buffer, [ended, buffer] (boost::beast::error_code const &, std::size_t const /*n*/) {
			*ended = true;
		});
		ioc.restart ();
		ioc.run_for (duration);
		if (*ended)
		{
			// The connection did not stay open for the whole time
			return std::nullopt;
		}
		else
		{
			return *pings;
		}
	}

	// Tells whether the server ends the connection within the deadline, before sending anything more
	[[nodiscard]] bool await_disconnect (std::chrono::seconds const deadline = 5s)
	{
		return read_next (deadline).ended;
	}

	// Waits for the server to close the websocket and returns the reason it sent, if the closing handshake completed
	std::optional<boost::beast::websocket::close_reason> await_close (std::chrono::seconds const deadline = 5s)
	{
		debug_assert (deadline > 0s);
		auto result (std::make_shared<std::optional<boost::beast::websocket::close_reason>> ());
		auto buffer (std::make_shared<boost::beast::flat_buffer> ());
		socket->async_read (*buffer, [result, buffer, socket = this->socket] (boost::beast::error_code const & ec, std::size_t const /*n*/) {
			if (ec == boost::beast::websocket::error::closed)
			{
				*result = socket->reason ();
			}
		});

		// Answering the close and tearing the connection down take several handlers, the read is the only work left after them
		ioc.restart ();
		ioc.run_for (deadline);
		return *result;
	}

private:
	// What one read brought: a message, the end of the connection, or neither when the deadline passed first
	struct read_result
	{
		std::optional<std::string> message;
		bool ended{ false };
	};

	// Reads the next message within the deadline, closing the connection if the read is still pending then
	read_result read_next (std::chrono::seconds const deadline)
	{
		debug_assert (deadline > 0s);
		auto result (std::make_shared<std::optional<read_result>> ());
		auto buffer (std::make_shared<boost::beast::flat_buffer> ());
		socket->async_read (*buffer, [result, buffer, socket = this->socket] (boost::beast::error_code const & ec, std::size_t const /*n*/) {
			if (!ec)
			{
				std::ostringstream res;
				res << beast_buffers (buffer->data ());
				*result = read_result{ .message = res.str () };
			}
			else
			{
				*result = read_result{ .ended = true };
			}
		});

		// Reading a message can take several handlers, and the read is the only work, so the context runs until it completes or the deadline passes
		ioc.restart ();
		ioc.run_for (deadline);

		if (result->has_value ())
		{
			// The read completed within the deadline
			return result->value ();
		}
		else
		{
			// Closing the connection lets the pending read finish without waiting for more data, so no later read overlaps it
			boost::system::error_code ec_ignore;
			socket->next_layer ().close (ec_ignore);
			ioc.restart ();
			ioc.run ();
			return {};
		}
	}

	boost::asio::io_context ioc;
	std::shared_ptr<boost::beast::websocket::stream<boost::asio::ip::tcp::socket>> socket;
};
}
