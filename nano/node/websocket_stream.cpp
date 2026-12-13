#include <nano/node/websocket_stream.hpp>

#include <boost/asio/bind_executor.hpp>

namespace
{
/** Type-erasing wrapper for websocket streams */
template <typename stream_type>
class stream_wrapper : public nano::websocket::websocket_stream_concept
{
public:
	stream_wrapper (socket_type socket_a, std::chrono::seconds handshake_timeout, std::chrono::seconds idle_timeout) :
		ws (std::move (socket_a)), strand (ws.get_executor ())
	{
		ws.text (true);

		auto limit = [] (std::chrono::seconds timeout) -> boost::beast::websocket::stream_base::duration {
			if (timeout.count () == 0)
			{
				// Zero disables the limit
				return boost::beast::websocket::stream_base::none ();
			}
			else
			{
				return timeout;
			}
		};

		// Once the idle limit is half over, the client is pinged, and any reply resets it
		ws.set_option (boost::beast::websocket::stream_base::timeout{
		.handshake_timeout = limit (handshake_timeout),
		.idle_timeout = limit (idle_timeout),
		.keep_alive_pings = true });
	}

	void handshake (std::function<void (boost::system::error_code const & ec)> callback_a) override
	{
		// Websocket handshake
		ws.async_accept (boost::asio::bind_executor (strand, [callback_a] (boost::system::error_code const & ec) {
			callback_a (ec);
		}));
	}

	boost::asio::strand<boost::asio::io_context::executor_type> & get_strand () override
	{
		return strand;
	}

	socket_type & get_socket () override
	{
		return ws.next_layer ();
	}

	bool is_open () const override
	{
		return ws.is_open ();
	}

	void async_close (boost::beast::websocket::close_reason const & reason, std::function<void (boost::system::error_code const &)> callback) override
	{
		// Without a limit on the close, the idle timer armed for the next ping must not end it either
		boost::beast::websocket::stream_base::timeout timeout;
		ws.get_option (timeout);
		if (timeout.handshake_timeout == boost::beast::websocket::stream_base::none ())
		{
			ws.set_option (boost::beast::websocket::stream_base::timeout{
			.handshake_timeout = boost::beast::websocket::stream_base::none (),
			.idle_timeout = boost::beast::websocket::stream_base::none (),
			.keep_alive_pings = false });
		}

		ws.async_close (reason, boost::asio::bind_executor (strand, callback));
	}

	void async_write (nano::shared_const_buffer const & buffer_a, std::function<void (boost::system::error_code, std::size_t)> callback_a) override
	{
		ws.async_write (buffer_a, boost::asio::bind_executor (strand, callback_a));
	}

	void async_read (boost::beast::multi_buffer & buffer_a, std::function<void (boost::system::error_code, std::size_t)> callback_a) override
	{
		ws.async_read (buffer_a, boost::asio::bind_executor (strand, callback_a));
	}

private:
	stream_type ws;
	boost::asio::strand<boost::asio::io_context::executor_type> strand;
};
}

nano::websocket::stream::stream (socket_type socket_a, std::chrono::seconds handshake_timeout, std::chrono::seconds idle_timeout)
{
	impl = std::make_unique<stream_wrapper<ws_type>> (std::move (socket_a), handshake_timeout, idle_timeout);
}

[[nodiscard]] boost::asio::strand<boost::asio::io_context::executor_type> & nano::websocket::stream::get_strand ()
{
	return impl->get_strand ();
}

[[nodiscard]] socket_type & nano::websocket::stream::get_socket ()
{
	return impl->get_socket ();
}

void nano::websocket::stream::handshake (std::function<void (boost::system::error_code const & ec)> callback_a)
{
	impl->handshake (callback_a);
}

bool nano::websocket::stream::is_open () const
{
	return impl->is_open ();
}

void nano::websocket::stream::async_close (boost::beast::websocket::close_reason const & reason, std::function<void (boost::system::error_code const &)> callback)
{
	impl->async_close (reason, callback);
}

void nano::websocket::stream::async_write (nano::shared_const_buffer const & buffer_a, std::function<void (boost::system::error_code, std::size_t)> callback_a)
{
	impl->async_write (buffer_a, callback_a);
}

void nano::websocket::stream::async_read (boost::beast::multi_buffer & buffer_a, std::function<void (boost::system::error_code, std::size_t)> callback_a)
{
	impl->async_read (buffer_a, callback_a);
}
