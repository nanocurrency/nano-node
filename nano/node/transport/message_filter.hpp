#pragma once

#include <nano/lib/duplicate_filter.hpp>
#include <nano/lib/fwd.hpp>
#include <nano/messages/fwd.hpp>
#include <nano/node/fwd.hpp>

#include <cstdint>
#include <span>

namespace nano::transport
{
/**
 * Duplicate filter for network messages, a front for a `nano::duplicate_filter`, which knows nothing of messages.
 * It says which messages are deduplicated, and a message goes in as its payload under a domain made of what the header says the payload is, so the same bytes carried as two kinds of message are two entries.
 * Thread-safe.
 */
class message_filter final
{
public:
	// Takes its table size and age cutoff from the config, along with whether it deduplicates at all
	explicit message_filter (nano::network_config const &);

	// Whether messages of this type go through the filter: blocks and votes do, and none does once deduplication is turned off
	bool deduplicates (nano::messages::message_type) const;

	// Digest of a message's payload, read the way its header says; a vote_publish's digest covers the body of its vote alone
	nano::filter_digest hash (nano::messages::message_header const &, std::span<uint8_t const> payload) const;

	// Digest of the publish that carries the block
	nano::filter_digest hash (nano::block const &) const;

	// Inserts the digest, returning false if it was already present, which marks the message as a duplicate
	bool insert (nano::filter_digest const & digest);

	// Whether the digest is present
	bool contains (nano::filter_digest const & digest) const;

	// Removes the digest if present, so the same message passes the filter again
	void erase (nano::filter_digest const & digest);
	void erase (nano::block const &);

	// Removes every entry
	void clear ();

	// Advances the epoch by `epochs`, which must be positive. Returns true when the epoch bits the entries keep have wrapped, which is when the caller clears the filter
	bool advance (uint64_t epochs = 1);

private:
	// Domain of a payload digested as a whole: the message type and, for a publish, the block type, which together decide how the bytes are read
	static uint64_t payload_domain (nano::messages::message_type, nano::block_type);
	// Domain of a vote body: the type of the message that carries it and the version that decides how its bytes are read
	static uint64_t vote_domain (nano::messages::message_type, nano::vote_version);

private: // Dependencies
	nano::network_config const & config;

private:
	// Safe to call from any thread, which is what makes this class so
	nano::duplicate_filter filter;
};
}
