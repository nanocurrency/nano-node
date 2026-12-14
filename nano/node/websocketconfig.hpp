#pragma once

#include <nano/lib/constants.hpp>
#include <nano/lib/error.hpp>

#include <chrono>
#include <memory>

namespace nano
{
class tomlconfig;
namespace websocket
{
	/** websocket configuration */
	class config final
	{
	public:
		config (nano::network_constants const &);

		nano::error deserialize_toml (nano::tomlconfig &);
		nano::error serialize_toml (nano::tomlconfig &) const;

		nano::network_constants const & network_constants;
		bool enabled{ false };
		uint16_t port;
		std::string address;
		std::chrono::seconds handshake_timeout{ 30 }; // How long a connection may take to complete its upgrade, and a close the server starts, 0 disables
		std::chrono::seconds idle_timeout{ 60 }; // How long a session may receive nothing before it is closed, with a ping sent halfway, 0 disables
		std::chrono::milliseconds accept_retry_delay{ 100 }; // How long the server waits after a failed accept before it accepts again
	};
}
}
