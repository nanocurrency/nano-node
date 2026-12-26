#include <nano/lib/ipc.hpp>
#include <nano/lib/utility.hpp>

/*
 * socket_base
 */

nano::ipc::socket_base::socket_base (std::shared_ptr<boost::asio::io_context> io_ctx_a) :
	io_ctx{ *io_ctx_a },
	io_ctx_shared{ std::move (io_ctx_a) },
	io_timer{ io_ctx }
{
}

nano::ipc::socket_base::~socket_base ()
{
	timer_cancel ();
}

void nano::ipc::socket_base::timer_start (std::chrono::seconds timeout)
{
	if (timeout < std::chrono::seconds::max ())
	{
		io_timer.expires_after (timeout);
		io_timer.async_wait ([this_w = weak_socket ()] (boost::system::error_code const & ec) {
			// A timer that has already expired cannot be cancelled anymore, so the socket may be gone by now
			auto this_l = this_w.lock ();
			if (this_l && !ec)
			{
				this_l->timer_expired ();
			}
		});
	}
}

void nano::ipc::socket_base::timer_expired ()
{
	close ();
}

void nano::ipc::socket_base::timer_cancel ()
{
	io_timer.cancel ();
}

/*
 * dsock_file_remover
 */

nano::ipc::dsock_file_remover::dsock_file_remover (std::string const & file_a) :
	filename (file_a)
{
	std::remove (filename.c_str ());
}

nano::ipc::dsock_file_remover::~dsock_file_remover ()
{
	std::remove (filename.c_str ());
}
