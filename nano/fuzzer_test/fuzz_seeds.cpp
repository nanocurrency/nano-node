#include <nano/lib/stream.hpp>
#include <nano/messages/messages.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/vote.hpp>
#include <nano/test_common/message_samples.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <fmt/format.h>

/*
 * Writes the seed corpora of the fuzz targets, built from the message samples the parser tests use:
 * <directory>/fuzz_messages gets every sample, and copies of the messages that name or carry votes a byte away from a sample, which this node must mostly skip or refuse.
 * <directory>/fuzz_vote gets the votes, qualified hashes and compact roots the samples carry.
 * It is built like the fuzz targets, so it starts through libFuzzer and exits from LLVMFuzzerInitialize before any fuzzing.
 */

namespace
{
std::size_t constexpr header_size = nano::messages::message_header::size;

// Bytes for a fuzz target to start from
struct seed
{
	std::string name; // Case the bytes show, which names their file
	std::vector<uint8_t> bytes;
};

// Whether the type is one of the vote messages, whose payload leads with its version and whose header holds the payload length
bool is_vote_message (nano::messages::message_type type)
{
	switch (type)
	{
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
		case nano::messages::message_type::telemetry_ack:
		case nano::messages::message_type::asc_pull_req:
		case nano::messages::message_type::asc_pull_ack:
			return false;
	}
	// No default case, so the compiler flags a message type missing above; values outside the enum end up here
	return false;
}

// The votes a message carries
std::vector<std::shared_ptr<nano::vote>> votes_of (nano::messages::message const & message)
{
	if (auto const * ack = dynamic_cast<nano::messages::confirm_ack const *> (&message))
	{
		return { ack->vote };
	}
	if (auto const * publish = dynamic_cast<nano::messages::vote_publish const *> (&message))
	{
		return { publish->vote };
	}
	if (auto const * answer = dynamic_cast<nano::messages::vote_ack const *> (&message))
	{
		return answer->votes;
	}
	if (auto const * relayed = dynamic_cast<nano::messages::vote_relay_ack const *> (&message))
	{
		return relayed->votes;
	}
	return {};
}

// The vote framed with its hash count and version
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

// The wire form of a qualified hash
std::vector<uint8_t> qualified_hash_bytes (nano::qualified_hash const & qual_hash)
{
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		qual_hash.serialize (stream);
		bytes = stream.release ();
	}
	return bytes;
}

// The wire form of a compact root
std::vector<uint8_t> compact_root_bytes (nano::compact_root const & compact)
{
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		compact.serialize (stream);
		bytes = stream.release ();
	}
	return bytes;
}

// Offset of the first copy of the part within the bytes, none if they hold no copy
std::optional<std::size_t> offset_of (std::span<uint8_t const> bytes, std::span<uint8_t const> part)
{
	auto const found = std::ranges::search (bytes, part);
	if (found.empty ())
	{
		return std::nullopt;
	}
	return static_cast<std::size_t> (found.begin () - bytes.begin ());
}

// The bytes with the one at the offset replaced
std::vector<uint8_t> with_byte (std::vector<uint8_t> bytes, std::size_t offset, uint8_t value)
{
	bytes.at (offset) = value;
	return bytes;
}

// The message with its header rewritten by the change and its payload left as it is, for headers a message would not write itself
template <typename Change>
std::vector<uint8_t> with_header (std::vector<uint8_t> bytes, Change const & change)
{
	bool error = false;
	nano::stream_reader in{ std::span{ bytes }.first (header_size) };
	nano::messages::message_header header{ error, in };
	change (header);

	std::vector<uint8_t> written;
	{
		nano::stream_writer out;
		header.serialize (out);
		written = out.release ();
	}
	std::ranges::copy (written, bytes.begin ());
	return bytes;
}

// The message with bytes appended that a newer version may add, which the header's payload length counts
std::vector<uint8_t> with_trailing_bytes (std::vector<uint8_t> const & bytes)
{
	std::array<uint8_t, 3> constexpr trailing{ 0x01, 0x02, 0x03 };

	// The vote messages hold their payload length in the header extensions
	auto result = with_header (bytes, [&trailing] (nano::messages::message_header & header) {
		header.extensions = nano::messages::message_header::extensions_bitset_t{ header.extensions.to_ulong () + trailing.size () };
	});
	result.insert (result.end (), trailing.begin (), trailing.end ());
	return result;
}

// Copies of a sample with a vote version field set to one this node refuses or cannot read
void add_vote_version_seeds (nano::test::message_sample const & sample, std::vector<uint8_t> const & bytes, std::vector<seed> & seeds)
{
	auto const & message = *sample.message;
	switch (message.type ())
	{
		case nano::messages::message_type::confirm_req:
		{
			// A request reads at least version 1
			auto const version_0 = with_header (bytes, [] (nano::messages::message_header & header) {
				header.vote_version_set (static_cast<nano::vote_version> (0));
			});
			seeds.push_back ({ sample.name + " vote version 0", version_0 });
		}
		break;
		case nano::messages::message_type::confirm_ack:
		{
			// Zero reads as version 1, as RsNano sends it, while a version this node cannot read leaves the payload length undefined
			for (uint8_t const version : { 0, 3 })
			{
				auto const unreadable = with_header (bytes, [version] (nano::messages::message_header & header) {
					header.vote_version_set (static_cast<nano::vote_version> (version));
				});
				seeds.push_back ({ sample.name + " vote version " + std::to_string (version), unreadable });
			}
		}
		break;
		case nano::messages::message_type::vote_req:
		{
			// A request reads at least version 1
			auto copy = dynamic_cast<nano::messages::vote_req const &> (message);
			copy.vote_version = static_cast<nano::vote_version> (0);
			seeds.push_back ({ sample.name + " vote version 0", *copy.to_bytes () });
		}
		break;
		case nano::messages::message_type::vote_relay_req:
		{
			// A request reads at least version 1
			auto copy = dynamic_cast<nano::messages::vote_relay_req const &> (message);
			copy.vote_version = static_cast<nano::vote_version> (0);
			seeds.push_back ({ sample.name + " vote version 0", *copy.to_bytes () });
		}
		break;
		default:
			break;
	}
}

// Copies of a sample whose first vote is framed in a version this node cannot read, or holds a compact root in a form it refuses
void add_carried_vote_seeds (nano::test::message_sample const & sample, std::vector<uint8_t> const & bytes, std::vector<seed> & seeds)
{
	auto const votes = votes_of (*sample.message);
	if (votes.empty ())
	{
		return;
	}
	auto const & vote = *votes.front ();

	// Version 0 is never one, 3 is not one yet, and 32 stays unused since its digest prefix would be version 1's; confirm_ack carries no frame, its header holds the count and version
	auto const frame = is_vote_message (sample.message->type ()) ? offset_of (bytes, framed_bytes (vote)) : std::nullopt;
	if (frame)
	{
		for (uint8_t const version : { 0, 3, 32 })
		{
			seeds.push_back ({ sample.name + " frame version " + std::to_string (version), with_byte (bytes, frame.value () + 1, version) });
		}
	}

	// A compact root takes flag 0 or 1, and the zero root only the 1 that compact () writes
	if (vote.version == nano::vote_version::v2 && !vote.hashes.empty ())
	{
		std::size_t constexpr flag_offset = sizeof (nano::block_hash) + sizeof (nano::root);
		if (auto const entry = offset_of (bytes, vote.hashes.front ().hash.bytes))
		{
			seeds.push_back ({ sample.name + " flag 2", with_byte (bytes, entry.value () + flag_offset, 2) });
		}
		auto const zero_root = std::ranges::find_if (vote.hashes, [] (auto const & qual_hash) { return qual_hash.root.is_zero (); });
		if (zero_root != vote.hashes.end ())
		{
			if (auto const entry = offset_of (bytes, zero_root->hash.bytes))
			{
				seeds.push_back ({ sample.name + " zero root flag 0", with_byte (bytes, entry.value () + flag_offset, 0) });
			}
		}
	}

	// A refusal carries no votes
	if (auto const * answer = dynamic_cast<nano::messages::vote_ack const *> (sample.message.get ()))
	{
		auto copy = *answer;
		copy.flags |= nano::messages::vote_ack::flag_refused;
		seeds.push_back ({ sample.name + " refused", *copy.to_bytes () });
	}
}

// Seeds of fuzz_messages: every sample, and copies a byte away from the samples that name or carry votes
std::vector<seed> message_seeds (std::vector<nano::test::message_sample> const & samples)
{
	std::vector<seed> seeds;
	for (auto const & sample : samples)
	{
		auto const bytes = *sample.message->to_bytes ();
		seeds.push_back ({ sample.name, bytes });

		// A newer payload version is skipped, version 0 is malformed, and bytes past the fields of version 1 are left for newer versions
		if (is_vote_message (sample.message->type ()))
		{
			seeds.push_back ({ sample.name + " message version 0", with_byte (bytes, header_size, 0) });
			seeds.push_back ({ sample.name + " message version 2", with_byte (bytes, header_size, 2) });
			seeds.push_back ({ sample.name + " trailing bytes", with_trailing_bytes (bytes) });
		}

		add_vote_version_seeds (sample, bytes, seeds);
		add_carried_vote_seeds (sample, bytes, seeds);
	}
	return seeds;
}

// Seeds of fuzz_vote: the first and the last vote of every sample, framed, and the first qualified hash and compact root of each of version 2 with compact roots a byte away that this node refuses
std::vector<seed> vote_seeds (std::vector<nano::test::message_sample> const & samples)
{
	std::vector<seed> seeds;
	for (auto const & sample : samples)
	{
		auto votes = votes_of (*sample.message);
		if (votes.size () > 2)
		{
			votes = { votes.front (), votes.back () };
		}

		for (auto const & vote : votes)
		{
			seeds.push_back ({ sample.name + " vote", framed_bytes (*vote) });
			if (vote->version == nano::vote_version::v2 && !vote->hashes.empty ())
			{
				auto const & qual_hash = vote->hashes.front ();
				auto const compact = qual_hash.root.compact ();
				seeds.push_back ({ sample.name + " qualified hash", qualified_hash_bytes (qual_hash) });
				seeds.push_back ({ sample.name + " compact root", compact_root_bytes (compact) });

				// A flag that names neither shape, and for the zero root the flag that compact () never writes
				seeds.push_back ({ sample.name + " compact root flag 2", compact_root_bytes ({ compact.root, 2 }) });
				if (compact.root.is_zero ())
				{
					seeds.push_back ({ sample.name + " compact root flag 0", compact_root_bytes ({ compact.root, 0 }) });
				}
			}
		}
	}
	return seeds;
}

// Writes each seed into a file of its own, named after its case and numbered so that equal names stay apart, and exits with a failure if a file cannot be written
void write_seeds (std::filesystem::path const & directory, std::vector<seed> const & seeds)
{
	std::filesystem::create_directories (directory);
	for (std::size_t n = 0; n < seeds.size (); ++n)
	{
		auto name = seeds[n].name;
		std::ranges::replace_if (
		name, [] (unsigned char c) { return !std::isalnum (c); }, '_');
		auto const path = directory / fmt::format ("{:03}_{}", n, name);
		std::ofstream file{ path, std::ios::binary };
		file.write (reinterpret_cast<char const *> (seeds[n].bytes.data ()), static_cast<std::streamsize> (seeds[n].bytes.size ()));
		file.close ();

		// A failed open, write or close leaves the stream failed
		if (file.fail ())
		{
			std::cerr << "Cannot write " << path << std::endl;
			std::exit (EXIT_FAILURE);
		}
	}
}
}

// Writes the seeds into the directory the only argument names, then exits before libFuzzer would start fuzzing
extern "C" int LLVMFuzzerInitialize (int * argc, char *** argv)
{
	if (*argc != 2)
	{
		std::cerr << "Usage: " << (*argv)[0] << " <directory>" << std::endl;
		std::exit (EXIT_FAILURE);
	}

	std::filesystem::path const directory{ (*argv)[1] };
	auto const samples = nano::test::message_samples ();
	auto const messages = message_seeds (samples);
	auto const votes = vote_seeds (samples);
	write_seeds (directory / "fuzz_messages", messages);
	write_seeds (directory / "fuzz_vote", votes);

	std::cout << "Wrote " << messages.size () << " seeds for fuzz_messages and " << votes.size () << " for fuzz_vote to " << directory << std::endl;
	std::exit (EXIT_SUCCESS);
}

// Never reached, the seeds are written before any fuzzing
extern "C" int LLVMFuzzerTestOneInput (uint8_t const *, size_t)
{
	return 0;
}
