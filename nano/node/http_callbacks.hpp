#pragma once

#include <nano/boost/asio/ip/tcp.hpp>
#include <nano/lib/thread_pool.hpp>
#include <nano/node/fwd.hpp>

namespace nano
{
class http_callbacks
{
public:
	explicit http_callbacks (nano::node &);

	void start ();
	void stop ();

	nano::container_info container_info () const;

private: // Dependencies
	nano::node_config const & config;
	nano::node & node;
	nano::node_observers & observers;
	nano::ledger & ledger;
	nano::logger & logger;
	nano::stats & stats;

private:
	void setup_callbacks ();
	// Sends the callback to the resolved endpoints in turn
	void do_http_callback (boost::asio::ip::tcp::resolver::results_type::iterator current, boost::asio::ip::tcp::resolver::results_type::iterator end, std::string const & address, uint16_t port, std::shared_ptr<std::string> const & target, std::shared_ptr<std::string> const & body, std::shared_ptr<boost::asio::ip::tcp::resolver> const & resolver, std::shared_ptr<boost::asio::ip::tcp::resolver::results_type> const & results);

	nano::thread_pool workers;
};
}