#include <nano/lib/assert.hpp>
#include <nano/lib/constants.hpp>
#include <nano/lib/object_stream_adapters.hpp>
#include <nano/lib/stream.hpp>
#include <nano/lib/utility.hpp>
#include <nano/messages/deserialize_message.hpp>
#include <nano/messages/message.hpp>
#include <nano/messages/message_visitor.hpp>
#include <nano/messages/messages.hpp>
#include <nano/messages/uniquers.hpp>
#include <nano/node/network.hpp>
#include <nano/node/transport/message_filter.hpp>
#include <nano/secure/vote.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <variant>
#include <vector>

namespace
{
nano::block_uniquer block_uniquer;
nano::vote_uniquer vote_uniquer;

// Dev network constants with no work required, so that every block the fuzzer makes up passes the parser's work check
nano::work_thresholds const zero_work{ 0, 0, 0 };
nano::network_constants const network{ zero_work, nano::network_type::nano_dev_network };

// The duplicate filter a node runs, asked only for the digests it keys messages by
nano::transport::message_filter const & filter ()
{
	// Built on first use, since the random pool its key comes from may not be set up during static initialization
	static nano::network_config const config{ network };
	static nano::transport::message_filter const instance{ config };
	return instance;
}

std::size_t constexpr header_size = nano::messages::message_header::size;

// The header ends with its extensions, which hold the payload length of the types that declare it
std::size_t constexpr extensions_offset = header_size - sizeof (uint16_t);

// Rendering a message and its votes costs more than every check together and takes the same paths at any size, so only messages up to this size are rendered
std::size_t constexpr rendered_size_max = 1024;

// Collects the votes a message carries
class vote_collector final : public nano::messages::message_visitor
{
public:
	void confirm_ack (nano::messages::confirm_ack const & message) override;
	void vote_publish (nano::messages::vote_publish const & message) override;
	void vote_ack (nano::messages::vote_ack const & message) override;
	void vote_relay_ack (nano::messages::vote_relay_ack const & message) override;

public:
	std::vector<std::shared_ptr<nano::vote>> votes;
};

void vote_collector::confirm_ack (nano::messages::confirm_ack const & message)
{
	votes.push_back (message.vote);
}

void vote_collector::vote_publish (nano::messages::vote_publish const & message)
{
	votes.push_back (message.vote);
}

void vote_collector::vote_ack (nano::messages::vote_ack const & message)
{
	votes.insert (votes.end (), message.votes.begin (), message.votes.end ());
}

void vote_collector::vote_relay_ack (nano::messages::vote_relay_ack const & message)
{
	votes.insert (votes.end (), message.votes.begin (), message.votes.end ());
}

// Whether the type leaves room for fields of newer versions, so its payload may go on past the fields this node reads
bool extensible (nano::messages::message_type type)
{
	switch (type)
	{
		case nano::messages::message_type::telemetry_ack:
		case nano::messages::message_type::asc_pull_req:
		case nano::messages::message_type::asc_pull_ack:
		case nano::messages::message_type::vote_req:
		case nano::messages::message_type::vote_ack:
		case nano::messages::message_type::vote_publish:
		case nano::messages::message_type::vote_relay_req:
		case nano::messages::message_type::vote_relay_ack:
			return true;
		case nano::messages::message_type::invalid:
		case nano::messages::message_type::not_a_type:
		case nano::messages::message_type::keepalive:
		case nano::messages::message_type::publish:
		case nano::messages::message_type::confirm_req:
		case nano::messages::message_type::confirm_ack:
		case nano::messages::message_type::bulk_pull:
		case nano::messages::message_type::bulk_push:
		case nano::messages::message_type::frontier_req:
		case nano::messages::message_type::node_id_handshake:
		case nano::messages::message_type::bulk_pull_account:
		case nano::messages::message_type::telemetry_req:
			return false;
	}
	// No default case, so the compiler flags a message type missing above; values outside the enum end up here
	return false;
}

// Whether the request names as many random block hashes as a request takes, after which its parser reads the place of the terminator without checking it
bool full_random_list (nano::messages::asc_pull_req const & request)
{
	// Only a list of random block hashes stops at a limit
	auto const * random = std::get_if<nano::messages::asc_pull_req::blocks_random_payload> (&request.payload);
	if (random == nullptr)
	{
		return false;
	}
	return random->hashes.size () == nano::messages::asc_pull_req::blocks_random_payload::max_hashes;
}

// Whether every payload of the message's kind that reads is one it writes, so that the message has a single encoding
bool canonical (nano::messages::message const & message)
{
	switch (message.type ())
	{
		// Its lists end where the parser stops, not always at the terminator serialization writes: a full list leaves it unchecked, and frontiers end at any pair with a zero half
		case nano::messages::message_type::asc_pull_ack:
		// The reserved bytes of the extended parameters are never read
		case nano::messages::message_type::bulk_pull:
			return false;
		// The 32 bytes after a full list of random block hashes are read without a check that they hold the terminator its serialization writes
		case nano::messages::message_type::asc_pull_req:
			return !full_random_list (dynamic_cast<nano::messages::asc_pull_req const &> (message));
		case nano::messages::message_type::invalid:
		case nano::messages::message_type::not_a_type:
		case nano::messages::message_type::keepalive:
		case nano::messages::message_type::publish:
		case nano::messages::message_type::confirm_req:
		case nano::messages::message_type::confirm_ack:
		case nano::messages::message_type::bulk_push:
		case nano::messages::message_type::frontier_req:
		case nano::messages::message_type::node_id_handshake:
		case nano::messages::message_type::bulk_pull_account:
		case nano::messages::message_type::telemetry_req:
		case nano::messages::message_type::telemetry_ack:
		case nano::messages::message_type::vote_req:
		case nano::messages::message_type::vote_ack:
		case nano::messages::message_type::vote_publish:
		case nano::messages::message_type::vote_relay_req:
		case nano::messages::message_type::vote_relay_ack:
			return true;
	}
	// No default case, so the compiler flags a message type missing above; values outside the enum end up here
	return false;
}

// The vote framed with its hash count and version, as the vote messages carry it
std::vector<uint8_t> framed_bytes (nano::vote const & vote)
{
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		vote.serialize (stream);
		bytes = stream.release ();
	}
	return bytes;
}

// The vote's bare body, as confirm_ack carries it
std::vector<uint8_t> body_bytes (nano::vote const & vote)
{
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		vote.serialize_body (stream);
		bytes = stream.release ();
	}
	return bytes;
}

// The digest the duplicate filter gives a message as this node writes it
nano::filter_digest digest_of (nano::messages::message const & message)
{
	auto const bytes = message.to_bytes ();
	auto const header = nano::try_deserialize_message_header (*bytes, network);
	release_assert (header.has_value (), "a serialized message has a header this node refuses", nano::to_string (header.error ()));
	return filter ().hash (header.value (), nano::buffer_view{ *bytes }.subspan (header_size));
}

// A message serializes back to the bytes it was read from, so it has a single encoding, and what it writes parses again
void check_encoding (nano::messages::message const & message, nano::buffer_view bytes)
{
	auto const written = message.to_bytes ();
	nano::buffer_view const written_bytes{ *written };

	if (extensible (message.type ()))
	{
		// Bytes a newer version may add are neither kept nor written, and the header's length counts them
		bool const shorter = written_bytes.size () <= bytes.size ();
		release_assert (shorter, "a message writes more than it was read from");
		bool const same_header = std::ranges::equal (written_bytes.first (extensions_offset), bytes.first (extensions_offset));
		bool const same_payload = std::ranges::equal (written_bytes.subspan (header_size), bytes.subspan (header_size, written_bytes.size () - header_size));
		release_assert (same_header && same_payload, "a message does not serialize back to the bytes it was read from");
	}
	else
	{
		bool const same = std::ranges::equal (written_bytes, bytes);
		release_assert (same, "a message does not serialize back to the bytes it was read from");
	}

	auto const reread = nano::try_deserialize_message (written_bytes, network);
	bool const parses = reread.has_value () && reread.value () != nullptr;
	release_assert (parses, "a serialized message does not parse", nano::to_string (reread.error ()));
}

// The duplicate filter keys a message by what it carries, so a copy written by this node and a copy with other flags share its digest
void check_digests (nano::messages::message const & message, nano::messages::message_header const & header, nano::buffer_view payload)
{
	if (!filter ().deduplicates (message.type ()))
	{
		return;
	}

	// The copy this node writes, which drops bytes a newer version may add
	auto const digest = filter ().hash (header, payload);
	release_assert (digest_of (message) == digest, "a message written again has another digest");

	switch (message.type ())
	{
		case nano::messages::message_type::confirm_ack:
		{
			// A peer passing a vote on marks it rebroadcasted in the header
			auto copy = dynamic_cast<nano::messages::confirm_ack const &> (message);
			copy.header.flag_set (nano::messages::confirm_ack::rebroadcasted_flag, !copy.is_rebroadcasted ());
			release_assert (digest_of (copy) == digest, "the header flags change the digest of a confirm_ack");

			// RsNano leaves the version bits zero for a version 1 vote, which is the same vote as one naming version 1
			if (copy.vote->version == nano::vote_version::v1)
			{
				bool const zero_bits = (copy.header.extensions & nano::messages::message_header::vote_version_mask).none ();
				copy.header.vote_version_set (zero_bits ? nano::vote_version::v1 : static_cast<nano::vote_version> (0));
				release_assert (digest_of (copy) == digest, "the RsNano form of a version 1 confirm_ack has another digest");
			}
		}
		break;
		case nano::messages::message_type::vote_publish:
		{
			// The filter digests the vote body it finds in the payload, which must be the body of the vote that parsed
			auto const & publish = dynamic_cast<nano::messages::vote_publish const &> (message);
			auto const body = nano::messages::vote_publish::vote_body (payload);
			release_assert (body.has_value (), "the duplicate filter finds no vote body in a vote_publish that parsed");
			bool const same_version = body.value ().version == publish.vote->version;
			bool const same_bytes = std::ranges::equal (body.value ().bytes, body_bytes (*publish.vote));
			release_assert (same_version && same_bytes, "the duplicate filter digests another vote body than the one that parsed");

			// A peer passing a vote on sets other flags
			auto copy = publish;
			copy.flags = static_cast<uint8_t> (~copy.flags);
			release_assert (digest_of (copy) == digest, "the flags change the digest of a vote_publish");
		}
		break;
		default:
			break;
	}
}

// A vote that parsed is in a version this node reads, hashes without tripping an assert, and frames into the bytes the size and filter functions expect
void check_vote (nano::vote const & vote)
{
	release_assert (nano::vote::readable (vote.version), "a vote of a version this node cannot read parsed");

	// The digests the uniquer and the signature check compute, which assert on a version without a digest
	vote.hash ();
	vote.full_hash ();

	// The framed vote reads back as the same vote, and its size and body are what the size and filter functions give
	auto const framed = framed_bytes (vote);
	release_assert (framed.size () == vote.serialized_size (), "serialized_size differs from the bytes serialize writes");
	auto const body = nano::vote::framed_body (framed);
	release_assert (body.has_value (), "framed_body finds no body in a vote this node framed");
	bool const same_version = body.value ().version == vote.version;
	bool const same_bytes = std::ranges::equal (body.value ().bytes, body_bytes (vote));
	release_assert (same_version && same_bytes, "framed_body finds another body than serialize_body writes");
	nano::stream_reader stream{ framed };
	auto const reread = nano::try_deserialize<nano::vote> (stream);
	bool const same_vote = reread.has_value () && reread.value () == vote;
	release_assert (same_vote, "a framed vote does not read back as the same vote");

	// Version 1 signs no roots, so none may come with it
	if (vote.version == nano::vote_version::v1)
	{
		bool const unrooted = std::ranges::all_of (vote.hashes, [] (auto const & qual_hash) { return qual_hash.root.is_zero (); });
		release_assert (unrooted, "a version 1 vote holds a root");
	}

	// What the vote processor and the router read from a vote
	vote.timestamp ();
	vote.duration ();
	vote.is_final ();
}

// Checks a message parsed from the bytes, which are its header and as much of the payload as the header declares
void check_message (nano::messages::message const & message, nano::messages::message_header const & header, nano::buffer_view bytes)
{
	// One encoding per message
	if (canonical (message))
	{
		check_encoding (message, bytes);
	}

	// One digest per content
	check_digests (message, header, bytes.subspan (header_size));

	// Every vote the message carries
	vote_collector collector;
	message.visit (collector);
	for (auto const & vote : collector.votes)
	{
		check_vote (*vote);
	}

	// What the dispatcher's trace log writes of a message, and the websocket of its votes
	if (bytes.size () <= rendered_size_max)
	{
		nano::object_stream_adapters::to_json (message);
		for (auto const & vote : collector.votes)
		{
			vote->to_json ();
		}
	}
}

// Sets a confirmation's hash count the way its constructors do, in the wide field from 16 hashes on
void set_hash_count (nano::messages::message_header & header, std::size_t count)
{
	auto const narrow = nano::narrow_cast<uint8_t> (count);
	bool const wide = count >= 16;
	header.confirm_set_v2 (wide);
	if (wide)
	{
		header.count_v2_set (narrow);
	}
	else
	{
		header.count_set (narrow);
	}
}

// Rewrites the header to declare the payload that follows it, for the types whose header holds the payload length or a count it follows from
void declare_payload (std::span<uint8_t> bytes)
{
	auto const parsed = nano::try_deserialize_message_header (bytes, network);
	if (!parsed)
	{
		return;
	}
	auto header = parsed.value ();

	auto const payload = bytes.size () - header_size;
	switch (header.type)
	{
		case nano::messages::message_type::vote_req:
		case nano::messages::message_type::vote_ack:
		case nano::messages::message_type::vote_publish:
		case nano::messages::message_type::vote_relay_req:
		case nano::messages::message_type::vote_relay_ack:
		{
			// The extensions hold the payload length
			header.extensions = nano::messages::message_header::extensions_bitset_t{ std::min<std::size_t> (payload, std::numeric_limits<uint16_t>::max ()) };
		}
		break;
		case nano::messages::message_type::asc_pull_req:
		case nano::messages::message_type::asc_pull_ack:
		{
			// The extensions hold the payload length past the type and the id
			if (payload < nano::messages::asc_pull_req::partial_size)
			{
				return;
			}
			header.extensions = nano::messages::message_header::extensions_bitset_t{ std::min<std::size_t> (payload - nano::messages::asc_pull_req::partial_size, std::numeric_limits<uint16_t>::max ()) };
		}
		break;
		case nano::messages::message_type::telemetry_ack:
		{
			// The low bits of the extensions hold the payload length
			auto const mask = nano::messages::message_header::telemetry_size_mask;
			if (payload > mask.to_ulong ())
			{
				return;
			}
			header.extensions = (header.extensions & ~mask) | nano::messages::message_header::extensions_bitset_t{ payload };
		}
		break;
		case nano::messages::message_type::confirm_req:
		{
			// Each requested block takes a hash and a root
			auto const entry = sizeof (nano::block_hash) + sizeof (nano::root);
			auto const count = payload / entry;
			bool const declarable = count >= 1 && count <= nano::messages::confirm_req::max_hashes && count * entry == payload;
			if (!declarable)
			{
				return;
			}
			set_hash_count (header, count);
		}
		break;
		case nano::messages::message_type::confirm_ack:
		{
			// A vote body takes a fixed part, then each hash in the size the vote version gives it
			auto const version = header.vote_version ();
			auto const fixed = nano::vote::body_size (0, version);
			auto const entry = nano::vote::body_size (1, version) - fixed;
			auto const count = (payload - std::min (payload, fixed)) / entry;
			bool const declarable = count <= nano::vote::max_hashes && fixed + count * entry == payload;
			if (!declarable)
			{
				return;
			}
			set_hash_count (header, count);
		}
		break;
		default:
			return;
	}

	std::vector<uint8_t> written;
	{
		nano::stream_writer stream;
		header.serialize (stream);
		written = stream.release ();
	}
	std::ranges::copy (written, bytes.begin ());
}
}

// Provided by libFuzzer: mutates the data in place the default way and returns its new size
extern "C" size_t LLVMFuzzerMutate (uint8_t * data, size_t size, size_t max_size);

// Parses the buffer the two ways the node does: whole, as the inproc channel does, and header first with whatever of the declared payload length follows, as the TCP server does, then checks what the latter parsed
void fuzz_message_parsing (uint8_t const * data, size_t size)
{
	nano::buffer_view const buffer{ data, size };

	nano::try_deserialize_message (buffer, network, &block_uniquer, &vote_uniquer);

	auto const header = nano::try_deserialize_message_header (buffer, network);
	if (header)
	{
		auto const payload = buffer.subspan (header_size);
		auto const declared = payload.first (std::min (payload.size (), header.value ().payload_length_bytes ()));
		auto const message = nano::try_deserialize_message_payload (declared, header.value (), /* digest */ 0, &block_uniquer, &vote_uniquer);
		if (message)
		{
			check_message (*message.value (), header.value (), buffer.first (header_size + declared.size ()));
		}
	}
}

// Fuzzer entry point
extern "C" int LLVMFuzzerTestOneInput (uint8_t const * data, size_t size)
{
	fuzz_message_parsing (data, size);
	return 0;
}

// Mutates the default way, then on every other call makes the header declare the payload that follows, so a payload that grew or shrank still parses whole
extern "C" size_t LLVMFuzzerCustomMutator (uint8_t * data, size_t size, size_t max_size, unsigned int seed)
{
	auto const mutated = LLVMFuzzerMutate (data, size, max_size);
	if (seed % 2 == 0)
	{
		declare_payload ({ data, mutated });
	}
	return mutated;
}
