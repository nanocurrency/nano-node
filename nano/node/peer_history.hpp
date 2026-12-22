#pragma once

#include <nano/lib/locks.hpp>
#include <nano/node/endpoint.hpp>
#include <nano/node/fwd.hpp>

#include <atomic>
#include <chrono>
#include <thread>

namespace nano
{
class peer_history_config final
{
public:
	explicit peer_history_config (nano::network_constants const & network);

	nano::error deserialize (nano::tomlconfig & toml);
	nano::error serialize (nano::tomlconfig & toml) const;

public:
	std::chrono::seconds erase_cutoff{ 60 * 60s }; // How long a peer stays recorded without being connected, only time since the start counts
	std::chrono::seconds check_interval{ 15s }; // Time between passes
};

class peer_history final
{
public:
	peer_history (peer_history_config const &, nano::store::ledger_store &, nano::network &, nano::logger &, nano::stats &);
	~peer_history ();

	void start ();
	void stop ();

	// Every recorded peer, however long ago it was last connected
	std::vector<nano::endpoint> peers () const;
	// Whether the peer has a record
	bool exists (nano::endpoint const & endpoint) const;
	// The number of recorded peers
	size_t size () const;

	// Makes the next pass run now instead of when the check interval elapses
	void trigger ();

private:
	void run ();
	// Records the connected peers and erases the expired ones, `uptime` being how long the history has been running
	void run_one (std::chrono::steady_clock::duration uptime);

private: // Dependencies
	peer_history_config const & config;
	nano::store::ledger_store & store;
	nano::network & network;
	nano::logger & logger;
	nano::stats & stats;

private:
	// Set by a trigger and cleared by the loop, under mutex
	bool triggered{ false };

	std::atomic<bool> stopped{ false };
	mutable nano::mutex mutex;
	nano::condition_variable condition;
	std::thread thread;
};
}
