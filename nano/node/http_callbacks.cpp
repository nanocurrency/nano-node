#include <nano/boost/asio/strand.hpp>
#include <nano/boost/beast/core.hpp>
#include <nano/boost/beast/http.hpp>
#include <nano/lib/block_type.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/tomlconfig.hpp>
#include <nano/node/http_callbacks.hpp>
#include <nano/node/node.hpp>
#include <nano/node/node_observers.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/secure/election_ballot.hpp>
#include <nano/secure/election_status.hpp>
#include <nano/secure/ledger.hpp>

#include <boost/property_tree/json_parser.hpp>

nano::http_callbacks::http_callbacks (nano::http_callbacks_config const & config_a, nano::node & node_a) :
	config{ config_a },
	node{ node_a },
	observers{ node_a.observers },
	ledger{ node_a.ledger },
	logger{ node_a.logger },
	stats{ node_a.stats },
	workers{ 1, nano::thread_role::name::http_callbacks }
{
	// Only set up callbacks if a callback address is configured
	if (!config.address.empty ())
	{
		logger.info (nano::log::type::http_callbacks, "Callbacks enabled on {}:{}", config.address, config.port);
		setup_callbacks ();
	}
}

void nano::http_callbacks::start ()
{
	workers.start ();
}

void nano::http_callbacks::stop ()
{
	workers.stop ();
}

std::size_t nano::http_callbacks::in_flight () const
{
	return in_flight_count->load ();
}

bool nano::http_callbacks::admit ()
{
	// The count only grows while it is below the limit, so a refused callback never holds a place even briefly
	auto taken = in_flight_count->load ();
	while (taken < config.max_in_flight)
	{
		if (in_flight_count->compare_exchange_weak (taken, taken + 1))
		{
			return true;
		}
	}
	return false;
}

nano::container_info nano::http_callbacks::container_info () const
{
	return workers.container_info ();
}

void nano::http_callbacks::setup_callbacks ()
{
	// Add observer for block confirmations
	observers.block_confirmed.add ([this] (nano::block_confirmation_info const & confirmation) {
		// Only process blocks that have achieved quorum or confirmation height
		if ((confirmation.type == nano::confirmation_type::active_confirmed_quorum || confirmation.type == nano::confirmation_type::active_confirmation_height))
		{
			stats.inc (nano::stat::type::http_callbacks_notified, nano::stat::detail::block_confirmed);

			// A callback past the limit of callbacks in flight is dropped
			if (!admit ())
			{
				stats.inc (nano::stat::type::http_callbacks, nano::stat::detail::overfill);
				logger.paced (15s).warn (nano::log::type::http_callbacks, "Dropped a callback, the limit of {} callbacks in flight is reached", config.max_in_flight);
				return;
			}

			// The place goes back once the last step of the callback lets go of its slot
			auto slot = std::shared_ptr<void> (nullptr, [count = in_flight_count] (void *) {
				count->fetch_sub (1);
			});

			if (workers.queued_tasks () > nano::queue_warning_threshold ())
			{
				stats.inc (nano::stat::type::http_callbacks, nano::stat::detail::large_backlog);
				logger.throttled (15s).warn (nano::log::type::http_callbacks, "Backlog of {} http callback notifications to process", workers.queued_tasks ());
			}

			// Post callback processing to worker thread
			// Safe to capture 'this' by reference as workers are stopped before this component destruction
			workers.post ([this, slot, block = confirmation.status.winner, account = confirmation.account, amount = confirmation.amount, is_state_send = confirmation.is_state_send, is_state_epoch = confirmation.is_state_epoch] () {
				// Construct the callback payload as a property tree
				boost::property_tree::ptree event;
				event.add ("account", account.to_account ());
				event.add ("hash", block->hash ().to_string ());
				std::string block_text;
				block->serialize_json (block_text);
				event.add ("block", block_text);
				event.add ("amount", amount.to_string_dec ());

				// Add transaction type information
				if (is_state_send)
				{
					event.add ("is_send", is_state_send);
					event.add ("subtype", "send");
				}

				// Handle different state block subtypes
				else if (block->type () == nano::block_type::state)
				{
					if (block->is_change ())
					{
						event.add ("subtype", "change");
					}
					else if (is_state_epoch)
					{
						debug_assert (amount == 0 && ledger.is_epoch_link (block->link_field ().value ()));
						event.add ("subtype", "epoch");
					}
					else
					{
						event.add ("subtype", "receive");
					}
				}

				// Serialize the event to JSON
				std::stringstream ostream;
				boost::property_tree::write_json (ostream, event);
				ostream.flush ();

				// Prepare callback request parameters
				auto body = std::make_shared<std::string> (ostream.str ());
				auto address = config.address;
				auto port = config.port;
				auto target = std::make_shared<std::string> (config.target);
				// Every step of the callback runs on one strand, which keeps a stream's timeout handler from running alongside the operations it closes
				auto resolver = std::make_shared<boost::asio::ip::tcp::resolver> (boost::asio::make_strand (node.io_ctx));

				// Resolve the callback address
				// Safe to capture 'this' as io_context is stopped before node destruction
				resolver->async_resolve (address, std::to_string (port),
				[this, address, port, target, body, resolver, slot] (boost::system::error_code const & ec,
				boost::asio::ip::tcp::resolver::results_type results) {
					if (!ec)
					{
						auto results_ptr = std::make_shared<boost::asio::ip::tcp::resolver::results_type> (std::move (results));
						do_http_callback (results_ptr->begin (), results_ptr->end (), address, port, target, body, resolver, results_ptr, slot);
					}
					else
					{
						stats.inc (nano::stat::type::http_callbacks, nano::stat::detail::error_resolving);
						stats.inc (nano::stat::type::http_callbacks_ec, to_stat_detail (ec));

						logger.paced (15s).error (nano::log::type::http_callbacks, "Error resolving callback: {}:{} ({})", address, port, ec.message ());
					}
				});
			});
		}
	});
}

/**
 * Performs the actual HTTP callback request
 * Handles connection establishment, request sending, and response processing
 * Includes retry logic for failed connection attempts
 */
void nano::http_callbacks::do_http_callback (boost::asio::ip::tcp::resolver::results_type::iterator current,
boost::asio::ip::tcp::resolver::results_type::iterator end,
std::string const & address,
uint16_t port,
std::shared_ptr<std::string> const & target,
std::shared_ptr<std::string> const & body,
std::shared_ptr<boost::asio::ip::tcp::resolver> const & resolver,
std::shared_ptr<boost::asio::ip::tcp::resolver::results_type> const & results,
std::shared_ptr<void> const & slot)
{
	// Check if we have more endpoints to try
	if (current != end)
	{
		stats.inc (nano::stat::type::http_callbacks, nano::stat::detail::initiate);

		// Create socket on the callback's strand and attempt connection, one timeout covers the connect, the request and the response unless it is 0
		auto sock = std::make_shared<boost::beast::tcp_stream> (resolver->get_executor ());
		if (config.timeout.count () > 0)
		{
			sock->expires_after (config.timeout);
		}

		sock->async_connect (current->endpoint (),
		[this, target, body, sock, address, port, current, end, resolver, results, slot] (boost::system::error_code const & ec) mutable {
			if (!ec)
			{
				// Connection successful, prepare and send HTTP request
				auto req = std::make_shared<boost::beast::http::request<boost::beast::http::string_body>> ();
				req->method (boost::beast::http::verb::post);
				req->target (*target);
				req->version (11);
				req->insert (boost::beast::http::field::host, address);
				req->insert (boost::beast::http::field::content_type, "application/json");
				req->body () = *body;
				req->prepare_payload ();

				// Send the HTTP request
				boost::beast::http::async_write (*sock, *req,
				[this, sock, address, port, req, current, end, target, body, resolver, results, slot] (
				boost::system::error_code const & ec, std::size_t bytes_transferred) mutable {
					if (!ec)
					{
						// Request sent successfully, prepare to receive response
						auto sb = std::make_shared<boost::beast::flat_buffer> ();
						auto resp = std::make_shared<boost::beast::http::response<boost::beast::http::string_body>> ();

						// Read the HTTP response
						boost::beast::http::async_read (*sock, *sb, *resp,
						[this, sb, resp, sock, address, port, current, end, target, body, resolver, results, slot] (
						boost::system::error_code const & ec, std::size_t bytes_transferred) mutable {
							if (!ec)
							{
								// Check response status
								if (boost::beast::http::to_status_class (resp->result ()) == boost::beast::http::status_class::successful)
								{
									stats.inc (nano::stat::type::http_callbacks, nano::stat::detail::success);
								}
								else
								{
									stats.inc (nano::stat::type::http_callbacks, nano::stat::detail::bad_status);

									logger.paced (15s).error (nano::log::type::http_callbacks, "Callback to {}:{} failed [status: {}]",
									address, port, nano::util::to_str (resp->result ()));
								}
							}
							else
							{
								stats.inc (nano::stat::type::http_callbacks, nano::stat::detail::error_completing);
								stats.inc (nano::stat::type::http_callbacks_ec, to_stat_detail (ec));

								logger.paced (15s).error (nano::log::type::http_callbacks, "Unable to complete callback: {}:{} ({})",
								address, port, ec.message ());
							}
						});
					}
					else
					{
						stats.inc (nano::stat::type::http_callbacks, nano::stat::detail::error_sending);
						stats.inc (nano::stat::type::http_callbacks_ec, to_stat_detail (ec));

						logger.paced (15s).error (nano::log::type::http_callbacks, "Unable to send callback: {}:{} ({})", address, port, ec.message ());
					}
				});
			}
			else // Connection failed, try next endpoint if available
			{
				stats.inc (nano::stat::type::http_callbacks, nano::stat::detail::error_connecting);
				stats.inc (nano::stat::type::http_callbacks_ec, to_stat_detail (ec));

				logger.paced (15s).error (nano::log::type::http_callbacks, "Unable to connect to callback address({}): {}:{} ({})",
				address, current->endpoint ().address ().to_string (), port, ec.message ());

				++current;
				do_http_callback (current, end, address, port, target, body, resolver, results, slot);
			}
		});
	}
}

/*
 * http_callbacks_config
 */

nano::error nano::http_callbacks_config::serialize (nano::tomlconfig & toml) const
{
	toml.put ("address", address, "Callback address.\ntype:string,ip");
	toml.put ("port", port, "Callback port number.\ntype:uint16");
	toml.put ("target", target, "Callback target path.\ntype:string,uri");
	toml.put ("timeout", timeout.count (), "Time in milliseconds a callback may take to connect, send its request and receive the response, for each address it tries. Use 0 to disable.\ntype:milliseconds");
	toml.put ("max_in_flight", max_in_flight, "Maximum number of callbacks under way at once. A confirmation past the limit sends no callback.\ntype:uint64");

	return toml.get_error ();
}

nano::error nano::http_callbacks_config::deserialize (nano::tomlconfig & toml)
{
	toml.get ("address", address);
	toml.get ("port", port);
	toml.get ("target", target);
	toml.get_duration ("timeout", timeout);
	toml.get ("max_in_flight", max_in_flight);

	return toml.get_error ();
}
