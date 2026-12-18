#pragma once

#include <nano/boost/asio/ip/tcp.hpp>
#include <nano/lib/thread_pool.hpp>
#include <nano/node/fwd.hpp>

#include <atomic>
#include <chrono>
#include <memory>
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
	std::chrono::milliseconds timeout{ 10 * 1000 }; // How long a callback may take to connect, send its request and receive the response, 0 disables
	std::size_t max_in_flight{ 10000 }; // Callbacks that may be under way at once, a confirmation past the limit sends none
};

class http_callbacks
{
public:
	http_callbacks (nano::http_callbacks_config const &, nano::node &);

	void start ();
	void stop ();

	// Callbacks between their confirmation and the end of their last connection attempt
	std::size_t in_flight () const;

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
	// Takes a place among the callbacks in flight, false when all are taken
	bool admit ();
	// Sends the callback to the resolved endpoints in turn, `slot` keeps its place among the callbacks in flight until the last step lets go of it
	void do_http_callback (boost::asio::ip::tcp::resolver::results_type::iterator current, boost::asio::ip::tcp::resolver::results_type::iterator end, std::string const & address, uint16_t port, std::shared_ptr<std::string> const & target, std::shared_ptr<std::string> const & body, std::shared_ptr<boost::asio::ip::tcp::resolver> const & resolver, std::shared_ptr<boost::asio::ip::tcp::resolver::results_type> const & results, std::shared_ptr<void> const & slot);

	nano::thread_pool workers;

	// Shared with the slots of the callbacks, which the io_context can let go of after the component is gone
	std::shared_ptr<std::atomic<std::size_t>> in_flight_count{ std::make_shared<std::atomic<std::size_t>> (0) };
};
}