#include <nano/boost/asio/bind_executor.hpp>
#include <nano/boost/asio/local/stream_protocol.hpp>
#include <nano/boost/asio/read.hpp>
#include <nano/boost/asio/strand.hpp>
#include <nano/lib/asio.hpp>
#include <nano/lib/config.hpp>
#include <nano/lib/ipc.hpp>
#include <nano/lib/locks.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/thread_runner.hpp>
#include <nano/lib/threading.hpp>
#include <nano/lib/timer.hpp>
#include <nano/node/ipc/action_handler.hpp>
#include <nano/node/ipc/flatbuffers_handler.hpp>
#include <nano/node/ipc/ipc_config.hpp>
#include <nano/node/ipc/ipc_server.hpp>
#include <nano/node/json_handler.hpp>
#include <nano/node/node.hpp>
#include <nano/node/nodeconfig.hpp>

#include <boost/array.hpp>
#include <boost/endian/conversion.hpp>
#include <boost/property_tree/json_parser.hpp>

#include <atomic>
#include <chrono>
#include <list>
#include <mutex>

#include <flatbuffers/flatbuffers.h>

namespace
{
/**
 * A session manages an inbound connection over which messages are exchanged.
 */
template <typename SOCKET_TYPE>
class session final : public nano::ipc::socket_base, public std::enable_shared_from_this<session<SOCKET_TYPE>>
{
public:
	session (nano::ipc::ipc_server & server_a, std::shared_ptr<boost::asio::io_context> io_ctx_a, nano::ipc::ipc_config_transport & config_transport_a) :
		socket_base{ io_ctx_a },
		server{ server_a },
		node{ server_a.node },
		session_id{ server_a.id_dispenser.fetch_add (1) },
		strand{ io_ctx.get_executor () },
		socket{ io_ctx },
		config_transport{ config_transport_a }
	{
		node.logger.debug (nano::log::type::ipc, "Creating session with id: {}", session_id.load ());
	}

	~session () override
	{
		close ();
	}

	SOCKET_TYPE & get_socket ()
	{
		return socket;
	}

	std::shared_ptr<nano::ipc::subscriber> get_subscriber ()
	{
		class subscriber_impl final : public nano::ipc::subscriber, public std::enable_shared_from_this<subscriber_impl>
		{
		public:
			subscriber_impl (std::shared_ptr<session> const & session_a) :
				session_m (session_a)
			{
			}
			virtual void async_send_message (uint8_t const * data_a, std::size_t length_a, std::function<void (nano::error const &)> broadcast_completion_handler_a) override
			{
				if (auto session_l = session_m.lock ())
				{
					auto big_endian_length = std::make_shared<uint32_t> (boost::endian::native_to_big (static_cast<uint32_t> (length_a)));
					boost::array<boost::asio::const_buffer, 2> buffers = {
						boost::asio::buffer (big_endian_length.get (), sizeof (std::uint32_t)),
						boost::asio::buffer (data_a, length_a)
					};

					session_l->queued_write (buffers, [broadcast_completion_handler_a, big_endian_length] (boost::system::error_code const & ec_a, std::size_t size_a) {
						if (broadcast_completion_handler_a)
						{
							nano::error error_l (ec_a);
							broadcast_completion_handler_a (error_l);
						}
					});
				}
			}

			uint64_t get_id () const override
			{
				uint64_t id{ 0 };
				if (auto session_l = session_m.lock ())
				{
					id = session_l->session_id;
				}
				return id;
			}

			std::string get_service_name () const override
			{
				std::string name{ 0 };
				if (auto session_l = session_m.lock ())
				{
					name = session_l->service_name;
				}
				return name;
			}

			void set_service_name (std::string const & service_name_a) override
			{
				if (auto session_l = session_m.lock ())
				{
					session_l->service_name = service_name_a;
				}
			}

			nano::ipc::payload_encoding get_active_encoding () const override
			{
				nano::ipc::payload_encoding encoding{ nano::ipc::payload_encoding::flatbuffers };
				if (auto session_l = session_m.lock ())
				{
					encoding = session_l->active_encoding;
				}
				return encoding;
			}

		private:
			std::weak_ptr<session> session_m;
		};

		static nano::mutex subscriber_mutex;
		nano::unique_lock<nano::mutex> lock{ subscriber_mutex };

		if (!subscriber)
		{
			subscriber = std::make_shared<subscriber_impl> (this->shared_from_this ());
		}
		return subscriber;
	}

	/** Write a fixed array of buffers through the queue. Once the last item is completed, the callback is invoked */
	template <std::size_t N>
	void queued_write (boost::array<boost::asio::const_buffer, N> & buffers, std::function<void (boost::system::error_code const &, std::size_t)> callback_a)
	{
		auto this_l (this->shared_from_this ());
		boost::asio::post (strand, boost::asio::bind_executor (strand, [buffers, callback_a, this_l] () {
			bool write_in_progress = !this_l->send_queue.empty ();
			auto queue_size = this_l->send_queue.size ();
			if (queue_size < this_l->queue_size_max)
			{
				for (std::size_t i = 0; i < N - 1; i++)
				{
					this_l->send_queue.emplace_back (queue_item{ buffers[i], nullptr });
				}
				this_l->send_queue.emplace_back (queue_item{ buffers[N - 1], callback_a });
			}
			if (!write_in_progress)
			{
				this_l->write_queued_messages ();
			}
		}));
	}

	/**
	 * Write to underlying socket. Writes goes through a queue protected by the strand. Thus, this function
	 * can be called concurrently with other writes.
	 * @note This function explicitly doesn't use nano::shared_const_buffer, as buffers usually originate from Flatbuffers
	 * and copying into the shared_const_buffer vector would impose a significant overhead for large requests and responses.
	 */
	void queued_write (boost::asio::const_buffer const & buffer_a, std::function<void (boost::system::error_code const &, std::size_t)> callback_a)
	{
		auto this_l (this->shared_from_this ());
		boost::asio::post (strand, boost::asio::bind_executor (strand, [buffer_a, callback_a, this_l] () {
			bool write_in_progress = !this_l->send_queue.empty ();
			auto queue_size = this_l->send_queue.size ();
			if (queue_size < this_l->queue_size_max)
			{
				this_l->send_queue.emplace_back (queue_item{ buffer_a, callback_a });
			}
			if (!write_in_progress)
			{
				this_l->write_queued_messages ();
			}
		}));
	}

	void write_queued_messages ()
	{
		std::weak_ptr<session> this_w (this->shared_from_this ());
		auto msg (send_queue.front ());
		timer_start (std::chrono::seconds (config_transport.io_timeout));
		nano::unsafe_async_write (socket, msg.buffer,
		boost::asio::bind_executor (strand,
		[msg, this_w] (boost::system::error_code ec, std::size_t size_a) {
			if (auto this_l = this_w.lock ())
			{
				this_l->timer_cancel ();

				if (msg.callback)
				{
					msg.callback (ec, size_a);
				}

				this_l->send_queue.pop_front ();
				if (!ec && !this_l->send_queue.empty ())
				{
					this_l->write_queued_messages ();
				}
			}
		}));
	}

	/**
	 * Async read of exactly \p size_a bytes. The callback is invoked only when all the data is available and
	 * no error has occurred. On error, the error is logged, the read cycle stops and the session ends. Clients
	 * are expected to implement reconnect logic.
	 */
	void async_read_exactly (void * buff_a, std::size_t size_a, std::function<void ()> const & callback_a)
	{
		async_read_exactly (buff_a, size_a, std::chrono::seconds (config_transport.io_timeout), callback_a);
	}

	/**
	 * Async read of exactly \p size_a bytes and a specific \p timeout_a.
	 * @see async_read_exactly (void *, std::size_t, std::function<void()>)
	 */
	void async_read_exactly (void * buff_a, std::size_t size_a, std::chrono::seconds timeout_a, std::function<void ()> const & callback_a)
	{
		timer_start (timeout_a);
		auto this_l (this->shared_from_this ());
		boost::asio::async_read (socket,
		boost::asio::buffer (buff_a, size_a),
		boost::asio::transfer_exactly (size_a),
		boost::asio::bind_executor (strand,
		[this_l, callback_a] (boost::system::error_code const & ec, std::size_t bytes_transferred_a) {
			this_l->timer_cancel ();
			if (ec == boost::asio::error::broken_pipe || ec == boost::asio::error::connection_aborted || ec == boost::asio::error::connection_reset || ec == boost::asio::error::connection_refused)
			{
				this_l->node.logger.error (nano::log::type::ipc, "Error reading: {}", ec.message ());
			}
			else if (bytes_transferred_a > 0)
			{
				callback_a ();
			}
		}));
	}

	/** Handler for payload_encoding::json_legacy */
	void handle_json_query (bool allow_unsafe)
	{
		session_timer.restart ();
		auto request_id_l (std::to_string (server.id_dispenser.fetch_add (1)));

		// This is called when nano::json_handler::process_request is done. We convert to
		// json and write the response to the ipc socket with a length prefix.
		auto this_l (this->shared_from_this ());
		auto response_handler_l ([this_l, request_id_l] (std::string const & body) {
			auto big = boost::endian::native_to_big (static_cast<uint32_t> (body.size ()));
			auto buffer (std::make_shared<std::vector<uint8_t>> ());
			buffer->insert (buffer->end (), reinterpret_cast<std::uint8_t *> (&big), reinterpret_cast<std::uint8_t *> (&big) + sizeof (std::uint32_t));
			buffer->insert (buffer->end (), body.begin (), body.end ());

			this_l->node.logger.debug (nano::log::type::ipc, "IPC/RPC request {} completed in: {} {}",
			request_id_l,
			this_l->session_timer.stop ().count (),
			this_l->session_timer.unit ());

			this_l->timer_start (std::chrono::seconds (this_l->config_transport.io_timeout));
			this_l->queued_write (boost::asio::buffer (buffer->data (), buffer->size ()), [this_l, buffer] (boost::system::error_code const & error_a, std::size_t size_a) {
				this_l->timer_cancel ();
				if (!error_a)
				{
					this_l->read_next_request ();
				}
				else
				{
					this_l->node.logger.error (nano::log::type::ipc, "Write failed: {}", error_a.message ());
				}
			});

			// Do not call any member variables here (like session_timer) as it's possible that the next request may already be underway.
		});

		node.stats.inc (nano::stat::type::ipc, nano::stat::detail::invocations);
		auto body (std::string (reinterpret_cast<char *> (buffer.data ()), buffer.size ()));

		// Note that if the rpc action is async, the shared_ptr<json_handler> lifetime will be extended by the action handler
		auto handler (std::make_shared<nano::json_handler> (node, server.node_rpc_config, body, response_handler_l, [server_w = server.weak_from_this ()] () {
			// TODO: Previously this was stopping node.io_ctx, which was wrong. Investigate what's going on here. Why isn't it using stop_callback passed externally?
			// This is running on the IO thread, so attempting to directly stop the server will cause it to try joining itself.
			// This RPC/IPC system is really badly designed...
			std::thread ([server_w] () {
				std::this_thread::sleep_for (std::chrono::seconds (1));
				if (auto server = server_w.lock ())
				{
					server->stop ();
				}
			})
			.detach ();
		}));
		// For unsafe actions to be allowed, the unsafe encoding must be used AND the transport config must allow it
		handler->process_request (allow_unsafe && config_transport.allow_unsafe);
	}

	/** Async request reader */
	void read_next_request ()
	{
		auto this_l = this->shared_from_this ();

		// Await next request indefinitely
		buffer.resize (sizeof (buffer_size));
		async_read_exactly (buffer.data (), buffer.size (), std::chrono::seconds::max (), [this_l] () {
			auto encoding (this_l->buffer[nano::ipc::preamble_offset::encoding]);
			this_l->active_encoding = static_cast<nano::ipc::payload_encoding> (encoding);
			if (this_l->buffer[nano::ipc::preamble_offset::lead] != 'N' || this_l->buffer[nano::ipc::preamble_offset::reserved_1] != 0 || this_l->buffer[nano::ipc::preamble_offset::reserved_2] != 0)
			{
				this_l->node.logger.error (nano::log::type::ipc, "Invalid preamble");
			}
			else if (encoding == static_cast<uint8_t> (nano::ipc::payload_encoding::json_v1) || encoding == static_cast<uint8_t> (nano::ipc::payload_encoding::json_v1_unsafe))
			{
				auto allow_unsafe (encoding == static_cast<uint8_t> (nano::ipc::payload_encoding::json_v1_unsafe));
				// Length of payload
				this_l->async_read_exactly (&this_l->buffer_size, sizeof (this_l->buffer_size), [this_l, allow_unsafe] () {
					boost::endian::big_to_native_inplace (this_l->buffer_size);
					this_l->buffer.resize (this_l->buffer_size);
					// Payload (ptree compliant JSON string)
					this_l->async_read_exactly (this_l->buffer.data (), this_l->buffer_size, [this_l, allow_unsafe] () {
						this_l->handle_json_query (allow_unsafe);
					});
				});
			}
			else if (encoding == static_cast<uint8_t> (nano::ipc::payload_encoding::flatbuffers) || encoding == static_cast<uint8_t> (nano::ipc::payload_encoding::flatbuffers_json))
			{
				// Length of payload
				this_l->async_read_exactly (&this_l->buffer_size, sizeof (this_l->buffer_size), [this_l, encoding] () {
					boost::endian::big_to_native_inplace (this_l->buffer_size);
					this_l->buffer.resize (this_l->buffer_size);
					// Payload (flatbuffers or flatbuffers mappable json)
					this_l->async_read_exactly (this_l->buffer.data (), this_l->buffer_size, [this_l, encoding] () {
						this_l->session_timer.restart ();

						// Lazily create one Flatbuffers handler instance per session
						if (!this_l->flatbuffers_handler)
						{
							this_l->flatbuffers_handler = std::make_shared<nano::ipc::flatbuffers_handler> (this_l->node, this_l->server, this_l->get_subscriber (), *this_l->node.config.ipc_config);
						}

						if (encoding == static_cast<uint8_t> (nano::ipc::payload_encoding::flatbuffers_json))
						{
							this_l->flatbuffers_handler->process_json (this_l->buffer.data (), this_l->buffer_size, [this_l] (std::shared_ptr<std::string> const & body) {
								this_l->node.logger.debug (nano::log::type::ipc, "IPC/Flatbuffer request completed in: {} {}",
								this_l->session_timer.stop ().count (),
								this_l->session_timer.unit ());

								auto big_endian_length = std::make_shared<uint32_t> (boost::endian::native_to_big (static_cast<uint32_t> (body->size ())));
								boost::array<boost::asio::const_buffer, 2> buffers = {
									boost::asio::buffer (big_endian_length.get (), sizeof (std::uint32_t)),
									boost::asio::buffer (body->data (), body->size ())
								};

								this_l->queued_write (buffers, [this_l, body, big_endian_length] (boost::system::error_code const & error_a, std::size_t size_a) {
									if (!error_a)
									{
										this_l->read_next_request ();
									}
									else
									{
										this_l->node.logger.error (nano::log::type::ipc, "Write failed: {}", error_a.message ());
									}
								});
							});
						}
						else
						{
							this_l->flatbuffers_handler->process (this_l->buffer.data (), this_l->buffer_size, [this_l] (std::shared_ptr<flatbuffers::FlatBufferBuilder> const & fbb) {
								this_l->node.logger.debug (nano::log::type::ipc, "IPC/Flatbuffer request completed in: {} {}",
								this_l->session_timer.stop ().count (),
								this_l->session_timer.unit ());

								auto big_endian_length = std::make_shared<uint32_t> (boost::endian::native_to_big (static_cast<uint32_t> (fbb->GetSize ())));
								boost::array<boost::asio::const_buffer, 2> buffers = {
									boost::asio::buffer (big_endian_length.get (), sizeof (std::uint32_t)),
									boost::asio::buffer (fbb->GetBufferPointer (), fbb->GetSize ())
								};

								this_l->queued_write (buffers, [this_l, fbb, big_endian_length] (boost::system::error_code const & error_a, std::size_t size_a) {
									if (!error_a)
									{
										this_l->read_next_request ();
									}
									else
									{
										this_l->node.logger.error (nano::log::type::ipc, "Write failed: {}", error_a.message ());
									}
								});
							});
						}
					});
				});
			}
			else
			{
				this_l->node.logger.error (nano::log::type::ipc, "Unsupported payload encoding");
			}
		});
	}

	/** Shut down and close socket. This is also called if the timer expires. */
	void close () override
	{
		boost::system::error_code ec_ignored;
		socket.shutdown (boost::asio::ip::tcp::socket::shutdown_both, ec_ignored);
		socket.close (ec_ignored);
	}

	// Close the socket on the strand, where reads and writes use it; can be called from any thread
	void close_async ()
	{
		boost::asio::post (strand, [this_l = this->shared_from_this ()] () {
			this_l->close ();
		});
	}

private:
	/** Holds the buffer and callback for queued writes */
	class queue_item
	{
	public:
		boost::asio::const_buffer buffer;
		std::function<void (boost::system::error_code const &, std::size_t)> callback;
	};
	std::size_t const queue_size_max = 64 * 1024;

	nano::ipc::ipc_server & server;
	nano::node & node;

	/** Unique session id */
	std::atomic<uint64_t> session_id;

	/** Service name associated with this session. This is set through the ServiceRegister API */
	nano::locked<std::string> service_name;

	/**
	 * The payload encoding currently in use by this session. This is set as requests are
	 * received and usually never changes (although a client technically can)
	 */
	std::atomic<nano::ipc::payload_encoding> active_encoding;

	/** Timer for measuring the duration of ipc calls */
	nano::timer<std::chrono::microseconds> session_timer;

	/** IO strand for synchronizing */
	boost::asio::strand<boost::asio::io_context::executor_type> strand;

	/** The send queue is protected by always being accessed through the strand */
	std::deque<queue_item> send_queue;

	/** A socket of the given asio type */
	SOCKET_TYPE socket;

	/** Buffer sizes are read into this */
	uint32_t buffer_size{ 0 };

	/** Buffer used to store data received from the client */
	std::vector<uint8_t> buffer;

	/** Transport configuration */
	nano::ipc::ipc_config_transport & config_transport;

	/** Handler for Flatbuffers requests. This is created lazily on the first request. */
	std::shared_ptr<nano::ipc::flatbuffers_handler> flatbuffers_handler;

	/** Session subscriber */
	std::shared_ptr<nano::ipc::subscriber> subscriber;
};

/** Domain and TCP socket transport */
template <typename ACCEPTOR_TYPE, typename SOCKET_TYPE, typename ENDPOINT_TYPE>
class socket_transport : public nano::ipc::transport
{
public:
	socket_transport (nano::ipc::ipc_server & server_a, ENDPOINT_TYPE endpoint_a, nano::ipc::ipc_config_transport & config_transport_a, int concurrency_a) :
		server (server_a),
		config_transport (config_transport_a)
	{
		io_ctx = std::make_shared<boost::asio::io_context> ();

		// SO_REUSEADDR rebinds a configured port in TIME_WAIT (Windows treats it as port stealing); port 0 skips it, as on BSD it can be handed a port held on a specific address
		bool reuse_address = false;
		if constexpr (std::is_same_v<ENDPOINT_TYPE, boost::asio::ip::tcp::endpoint>)
		{
			reuse_address = !nano::is_windows_build () && endpoint_a.port () != 0;
		}

		boost::asio::socket_base::keep_alive option_keepalive (true);
		acceptor = std::make_unique<ACCEPTOR_TYPE> (context (), endpoint_a, reuse_address);
		acceptor->set_option (option_keepalive);

		{
			std::lock_guard<std::mutex> lock{ mutex };
			accept ();
		}

		runner = std::make_unique<nano::thread_runner> (io_ctx, server.logger, static_cast<unsigned> (std::max (1, concurrency_a)), nano::thread_role::name::io_ipc);
	}

	boost::asio::io_context & context () const
	{
		release_assert (io_ctx);
		return *io_ctx;
	}

	// Start accepting the next connection; the caller holds mutex
	void accept ()
	{
		debug_assert (!mutex.try_lock ());

		// Prepare the next session
		auto new_session (std::make_shared<session<SOCKET_TYPE>> (server, io_ctx, config_transport));

		std::weak_ptr<nano::node> nano_weak = server.node.shared ();
		acceptor->async_accept (new_session->get_socket (), [this, new_session, nano_weak] (boost::system::error_code const & ec) {
			auto node = nano_weak.lock ();
			if (!node)
			{
				return;
			}

			// The mutex keeps stop from closing the acceptor or the new session while they are used here
			std::lock_guard<std::mutex> lock{ mutex };
			if (stopped)
			{
				// A connection accepted in the meantime closes with its session
				node->logger.info (nano::log::type::ipc, "Shutting down");
				return;
			}

			if (!ec)
			{
				// Track the session so it can be closed on shutdown
				sessions.remove_if ([] (auto const & ws) { return ws.expired (); });
				sessions.push_back (new_session);

				new_session->read_next_request ();
			}
			else
			{
				node->logger.error (nano::log::type::ipc, "Acceptor error: {}", ec.message ());
			}

			accept ();
		});
	}

	void stop ()
	{
		release_assert (io_ctx);
		release_assert (runner);

		{
			std::lock_guard<std::mutex> lock{ mutex };
			stopped = true;
			acceptor->close ();

			// Close all active sessions to cancel pending async operations
			for (auto const & session_weak : sessions)
			{
				if (auto session = session_weak.lock ())
				{
					session->close_async ();
				}
			}
			sessions.clear ();
		}

		// Let io_context drain naturally - don't call io_ctx->stop()
		// The cancelled handlers need to run to release their captured shared_ptrs
		runner->join ();
	}

	std::optional<std::uint16_t> listening_port () const;

private:
	nano::ipc::ipc_server & server;
	nano::ipc::ipc_config_transport & config_transport;
	std::unique_ptr<nano::thread_runner> runner;
	std::shared_ptr<boost::asio::io_context> io_ctx;
	std::unique_ptr<ACCEPTOR_TYPE> acceptor;
	std::list<std::weak_ptr<session<SOCKET_TYPE>>> sessions; // Accepted connections, some of which may have ended
	bool stopped{ false };
	mutable std::mutex mutex; // Guards the acceptor, sessions and stopped
};

using tcp_socket_transport = socket_transport<boost::asio::ip::tcp::acceptor, boost::asio::ip::tcp::socket, boost::asio::ip::tcp::endpoint>;
#if defined(BOOST_ASIO_HAS_LOCAL_SOCKETS)
using domain_socket_transport = socket_transport<boost::asio::local::stream_protocol::acceptor, boost::asio::local::stream_protocol::socket, boost::asio::local::stream_protocol::endpoint>;
#endif

template <typename ACCEPTOR_TYPE, typename SOCKET_TYPE, typename ENDPOINT_TYPE>
std::optional<std::uint16_t> socket_transport<ACCEPTOR_TYPE, SOCKET_TYPE, ENDPOINT_TYPE>::listening_port () const
{
	using self = socket_transport<ACCEPTOR_TYPE, SOCKET_TYPE, ENDPOINT_TYPE>;
	if constexpr (std::is_same_v<self, tcp_socket_transport>)
	{
		std::lock_guard<std::mutex> lock{ mutex };
		return acceptor->local_endpoint ().port ();
	}

	return std::nullopt;
}

}

nano::ipc::ipc_server::ipc_server (nano::node & node_a, nano::node_rpc_config const & node_rpc_config_a) :
	node (node_a),
	node_rpc_config (node_rpc_config_a),
	broker (std::make_shared<nano::ipc::broker> (node_a))
{
	try
	{
		nano::error access_config_error (reload_access_config ());
		if (access_config_error)
		{
			std::exit (1);
		}
		if (node_a.config.ipc_config->transport_domain.enabled)
		{
#if defined(BOOST_ASIO_HAS_LOCAL_SOCKETS)
			auto threads = node_a.config.ipc_config->transport_domain.io_threads;
			file_remover = std::make_unique<dsock_file_remover> (node_a.config.ipc_config->transport_domain.path);
			boost::asio::local::stream_protocol::endpoint ep{ node_a.config.ipc_config->transport_domain.path };
			transports.push_back (std::make_shared<domain_socket_transport> (*this, ep, node_a.config.ipc_config->transport_domain, threads));
#else
			node.logger.error (nano::log::type::ipc_server, "Domain sockets are not supported on this platform");
#endif
		}

		if (node_a.config.ipc_config->transport_tcp.enabled)
		{
			auto threads = node_a.config.ipc_config->transport_tcp.io_threads;
			transports.push_back (std::make_shared<tcp_socket_transport> (*this, boost::asio::ip::tcp::endpoint (boost::asio::ip::tcp::v6 (), node_a.config.ipc_config->transport_tcp.port), node_a.config.ipc_config->transport_tcp, threads));
		}

		node.logger.debug (nano::log::type::ipc_server, "Server started");

		if (!transports.empty ())
		{
			broker->start ();
		}
	}
	catch (std::runtime_error const & ex)
	{
		node.logger.error (nano::log::type::ipc_server, "Error: {}", ex.what ());
	}
}

nano::ipc::ipc_server::~ipc_server ()
{
	node.logger.debug (nano::log::type::ipc_server, "Server stopped");

	stop ();
}

void nano::ipc::ipc_server::stop ()
{
	for (auto & transport : transports)
	{
		transport->stop ();
	}
	if (signals)
	{
		signals->cancel ();
	}
}

std::optional<std::uint16_t> nano::ipc::ipc_server::listening_tcp_port () const
{
	for (const auto & transport : transports)
	{
		const auto actual_transport = std::dynamic_pointer_cast<tcp_socket_transport> (transport);
		if (actual_transport)
		{
			return actual_transport->listening_port ();
		}
	}

	return std::nullopt;
}

std::shared_ptr<nano::ipc::broker> nano::ipc::ipc_server::get_broker ()
{
	return broker;
}

nano::ipc::access & nano::ipc::ipc_server::get_access ()
{
	return access;
}

nano::error nano::ipc::ipc_server::reload_access_config ()
{
	nano::error access_config_error (nano::ipc::read_access_config_toml (node.get_data_path (), access));
	if (access_config_error)
	{
		node.logger.error (nano::log::type::ipc_server, "Invalid access configuration file: {}", access_config_error.get_message ());
	}
	return access_config_error;
}
