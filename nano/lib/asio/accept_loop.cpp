#include <nano/lib/asio/accept_loop.hpp>

/*
 *
 */

bool nano::async::aborted_by_peer (boost::system::error_code const & error)
{
	// The peer reset the connection while it waited to be accepted
	if (error == asio::error::connection_aborted)
	{
		return true;
	}
	// Some systems report such a connection as a protocol error, which asio retries the same way
	if (error == boost::system::errc::protocol_error)
	{
		return true;
	}
	return false;
}
