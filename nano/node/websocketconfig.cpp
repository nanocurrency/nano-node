#include <nano/boost/asio/ip/address_v6.hpp>
#include <nano/lib/tomlconfig.hpp>
#include <nano/node/websocketconfig.hpp>

nano::websocket::config::config (nano::network_constants const & network_constants) :
	network_constants{ network_constants },
	port{ network_constants.default_websocket_port },
	address{ boost::asio::ip::address_v6::loopback ().to_string () }
{
}

nano::error nano::websocket::config::serialize_toml (nano::tomlconfig & toml) const
{
	toml.put ("enable", enabled, "Enable or disable WebSocket server.\ntype:bool");
	toml.put ("address", address, "WebSocket server bind address.\ntype:string,ip");
	toml.put ("port", port, "WebSocket server listening port.\ntype:uint16");
	toml.put ("handshake_timeout", handshake_timeout.count (), "Time in seconds a connection may take to complete the WebSocket upgrade, and a closing handshake the server starts. Use 0 to disable.\ntype:seconds");
	toml.put ("idle_timeout", idle_timeout.count (), "Time in seconds a session may receive no data before it is closed. A ping, which clients answer automatically, is sent halfway. Use 0 to disable.\ntype:seconds");
	toml.put ("accept_retry_delay", accept_retry_delay.count (), "Time in milliseconds the server waits after a failed accept, such as when the process runs out of file descriptors, before it accepts again.\ntype:milliseconds");
	return toml.get_error ();
}

nano::error nano::websocket::config::deserialize_toml (nano::tomlconfig & toml)
{
	toml.get<bool> ("enable", enabled);
	boost::asio::ip::address_v6 address_l;
	toml.get_optional<boost::asio::ip::address_v6> ("address", address_l, boost::asio::ip::address_v6::loopback ());
	address = address_l.to_string ();
	toml.get<uint16_t> ("port", port);
	toml.get_duration ("handshake_timeout", handshake_timeout);
	toml.get_duration ("idle_timeout", idle_timeout);
	toml.get_duration ("accept_retry_delay", accept_retry_delay);
	return toml.get_error ();
}
