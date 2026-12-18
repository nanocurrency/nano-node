#pragma once

#include <nano/boost/asio/ip/tcp.hpp>
#include <nano/lib/thread_pool.hpp>
#include <nano/node/fwd.hpp>

#include <string>

namespace nano
{
class http_callbacks_config final
{
public:
	nano::error deserialize (nano::tomlconfig &);
	nano::error serialize (nano::tomlconfig &) const;

public:
	std::string address; // Host that receives an HTTP POST for each confirmed block, empty disables the callbacks
	uint16_t port{ 0 }; // Port of the callback host
	std::string target; // Path the callbacks are posted to
};

class http_callbacks
{
public:
	http_callbacks (nano::http_callbacks_config const &, nano::node &);

	void start ();
	void stop ();

	nano::container_info container_info () const;

private: // Dependencies
	nano::http_callbacks_config const & config;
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