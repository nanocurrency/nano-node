#include <nano/lib/blocks.hpp>
#include <nano/lib/object_stream.hpp>
#include <nano/lib/stream.hpp>
#include <nano/lib/utility.hpp>
#include <nano/messages/asc_pull.hpp>
#include <nano/messages/message_visitor.hpp>

namespace
{
// Bytes a topology key takes on the wire
std::size_t constexpr topo_key_size = sizeof (nano::topo_key::topo_height) + sizeof (nano::topo_key::hash);
}

namespace nano::messages
{
/*
 * asc_pull_req
 */

asc_pull_req::asc_pull_req (const nano::network_constants & constants) :
	message (constants, message_type::asc_pull_req)
{
}

asc_pull_req::asc_pull_req (bool & error, nano::stream & stream, const message_header & header) :
	message (header)
{
	error = deserialize (stream);
}

void asc_pull_req::visit (message_visitor & visitor) const
{
	visitor.asc_pull_req (*this);
}

void asc_pull_req::serialize (nano::stream & stream) const
{
	// The header declares the length of what follows type and id
	auto const payload_length = payload_size () - partial_size;
	debug_assert (payload_length > 0);
	serialize_header (stream, payload_length);
	nano::write (stream, type);
	nano::write_big_endian (stream, id);

	serialize_payload (stream);
}

bool asc_pull_req::deserialize (nano::stream & stream)
{
	debug_assert (header.type == message_type::asc_pull_req);
	bool error = false;
	try
	{
		nano::read (stream, type);
		nano::read_big_endian (stream, id);

		deserialize_payload (stream);
	}
	catch (std::runtime_error const &)
	{
		error = true;
	}
	return error;
}

void asc_pull_req::serialize_payload (nano::stream & stream) const
{
	debug_assert (verify_consistency ());

	std::visit ([&stream] (auto && pld) { pld.serialize (stream); }, payload);
}

void asc_pull_req::deserialize_payload (nano::stream & stream)
{
	switch (type)
	{
		case asc_pull_type::blocks:
		{
			blocks_payload pld{};
			pld.deserialize (stream);
			payload = pld;
			break;
		}
		case asc_pull_type::account_info:
		{
			account_info_payload pld{};
			pld.deserialize (stream);
			payload = pld;
			break;
		}
		case asc_pull_type::frontiers:
		{
			frontiers_payload pld{};
			pld.deserialize (stream);
			payload = pld;
			break;
		}
		case asc_pull_type::blocks_random:
		{
			blocks_random_payload pld{};
			pld.deserialize (stream);
			payload = pld;
			break;
		}
		case asc_pull_type::topo_index:
		{
			topo_index_payload pld{};
			pld.deserialize (stream);
			payload = pld;
			break;
		}
		default:
			throw std::runtime_error ("Unknown asc_pull_type");
	}
}

std::size_t asc_pull_req::size (const message_header & header)
{
	uint16_t payload_length = nano::narrow_cast<uint16_t> (header.extensions.to_ulong ());
	return partial_size + payload_length;
}

std::size_t asc_pull_req::payload_size () const
{
	return partial_size + std::visit ([] (auto const & pld) { return pld.serialized_size (); }, payload);
}

bool asc_pull_req::verify_consistency () const
{
	struct consistency_visitor
	{
		asc_pull_type type;

		void operator() (empty_payload) const
		{
			debug_assert (false, "missing payload");
		}
		void operator() (blocks_payload) const
		{
			debug_assert (type == asc_pull_type::blocks);
		}
		void operator() (account_info_payload) const
		{
			debug_assert (type == asc_pull_type::account_info);
		}
		void operator() (frontiers_payload) const
		{
			debug_assert (type == asc_pull_type::frontiers);
		}
		void operator() (blocks_random_payload) const
		{
			debug_assert (type == asc_pull_type::blocks_random);
		}
		void operator() (topo_index_payload) const
		{
			debug_assert (type == asc_pull_type::topo_index);
		}
	};
	std::visit (consistency_visitor{ type }, payload);
	return true; // Just for convenience of calling from asserts
}

void asc_pull_req::operator() (nano::object_stream & obs) const
{
	message::operator() (obs); // Write common data

	obs.write ("type", type);
	obs.write ("id", id);

	std::visit ([&obs] (auto && pld) { pld (obs); }, payload); // Log payload
}

/*
 * asc_pull_req::blocks_payload
 */

void asc_pull_req::blocks_payload::serialize (nano::stream & stream) const
{
	nano::write (stream, start);
	nano::write (stream, count);
	nano::write (stream, start_type);
}

void asc_pull_req::blocks_payload::deserialize (nano::stream & stream)
{
	nano::read (stream, start);
	nano::read (stream, count);
	nano::read (stream, start_type);
}

std::size_t asc_pull_req::blocks_payload::serialized_size () const
{
	return sizeof (start) + sizeof (count) + sizeof (start_type);
}

void asc_pull_req::blocks_payload::operator() (nano::object_stream & obs) const
{
	obs.write ("start", start);
	obs.write ("start_type", start_type);
	obs.write ("count", count);
}

/*
 * asc_pull_req::account_info_payload
 */

void asc_pull_req::account_info_payload::serialize (stream & stream) const
{
	nano::write (stream, target);
	nano::write (stream, target_type);
}

void asc_pull_req::account_info_payload::deserialize (stream & stream)
{
	nano::read (stream, target);
	nano::read (stream, target_type);
}

std::size_t asc_pull_req::account_info_payload::serialized_size () const
{
	return sizeof (target) + sizeof (target_type);
}

void asc_pull_req::account_info_payload::operator() (nano::object_stream & obs) const
{
	obs.write ("target", target);
	obs.write ("target_type", target_type);
}

/*
 * asc_pull_req::frontiers_payload
 */

void asc_pull_req::frontiers_payload::serialize (nano::stream & stream) const
{
	nano::write (stream, start);
	nano::write_big_endian (stream, count);
}

void asc_pull_req::frontiers_payload::deserialize (nano::stream & stream)
{
	nano::read (stream, start);
	nano::read_big_endian (stream, count);
}

std::size_t asc_pull_req::frontiers_payload::serialized_size () const
{
	return sizeof (start) + sizeof (count);
}

void asc_pull_req::frontiers_payload::operator() (nano::object_stream & obs) const
{
	obs.write ("start", start);
	obs.write ("count", count);
}

/*
 * asc_pull_req::blocks_random_payload
 */

void asc_pull_req::blocks_random_payload::serialize (nano::stream & stream) const
{
	debug_assert (hashes.size () <= max_hashes);

	for (auto const & hash : hashes)
	{
		nano::write (stream, hash);
	}
	// Terminator: zero hash
	nano::write (stream, nano::block_hash{ 0 });
}

void asc_pull_req::blocks_random_payload::deserialize (nano::stream & stream)
{
	nano::block_hash hash;
	nano::read (stream, hash);
	while (!hash.is_zero () && hashes.size () < max_hashes)
	{
		hashes.push_back (hash);
		nano::read (stream, hash);
	}
}

std::size_t asc_pull_req::blocks_random_payload::serialized_size () const
{
	// Hashes end with a zero hash as terminator
	return (hashes.size () + 1) * sizeof (nano::block_hash);
}

void asc_pull_req::blocks_random_payload::operator() (nano::object_stream & obs) const
{
	obs.write_range ("hashes", hashes);
}

/*
 * asc_pull_req::topo_index_payload
 */

void asc_pull_req::topo_index_payload::serialize (nano::stream & stream) const
{
	start.serialize (stream);
	nano::write_big_endian (stream, count);
}

void asc_pull_req::topo_index_payload::deserialize (nano::stream & stream)
{
	if (start.deserialize (stream))
	{
		throw std::runtime_error ("Failed to deserialize topo_key");
	}
	nano::read_big_endian (stream, count);
}

std::size_t asc_pull_req::topo_index_payload::serialized_size () const
{
	return topo_key_size + sizeof (count);
}

void asc_pull_req::topo_index_payload::operator() (nano::object_stream & obs) const
{
	obs.write ("start_height", start.topo_height);
	obs.write ("start_hash", start.hash);
	obs.write ("count", count);
}

/*
 * asc_pull_ack
 */

asc_pull_ack::asc_pull_ack (const nano::network_constants & constants) :
	message (constants, message_type::asc_pull_ack)
{
}

asc_pull_ack::asc_pull_ack (bool & error, nano::stream & stream, const message_header & header) :
	message (header)
{
	error = deserialize (stream);
}

void asc_pull_ack::visit (message_visitor & visitor) const
{
	visitor.asc_pull_ack (*this);
}

void asc_pull_ack::serialize (nano::stream & stream) const
{
	// The header declares the length of what follows type and id
	auto const payload_length = payload_size () - partial_size;
	debug_assert (payload_length > 0); // Block payload must have at least `not_a_block` terminator
	serialize_header (stream, payload_length);
	nano::write (stream, type);
	nano::write_big_endian (stream, id);

	serialize_payload (stream);
}

bool asc_pull_ack::deserialize (nano::stream & stream)
{
	debug_assert (header.type == message_type::asc_pull_ack);
	bool error = false;
	try
	{
		nano::read (stream, type);
		nano::read_big_endian (stream, id);

		deserialize_payload (stream);
	}
	catch (std::runtime_error const &)
	{
		error = true;
	}
	return error;
}

void asc_pull_ack::serialize_payload (nano::stream & stream) const
{
	debug_assert (verify_consistency ());

	std::visit ([&stream] (auto && pld) { pld.serialize (stream); }, payload);
}

void asc_pull_ack::deserialize_payload (nano::stream & stream)
{
	switch (type)
	{
		case asc_pull_type::blocks:
		{
			blocks_payload pld{};
			pld.deserialize (stream);
			payload = pld;
			break;
		}
		case asc_pull_type::account_info:
		{
			account_info_payload pld{};
			pld.deserialize (stream);
			payload = pld;
			break;
		}
		case asc_pull_type::frontiers:
		{
			frontiers_payload pld{};
			pld.deserialize (stream);
			payload = pld;
			break;
		}
		case asc_pull_type::blocks_random:
		{
			// Response reuses blocks_payload format
			blocks_payload pld{};
			pld.deserialize (stream);
			payload = pld;
			break;
		}
		case asc_pull_type::topo_index:
		{
			topo_index_payload pld{};
			pld.deserialize (stream);
			payload = pld;
			break;
		}
		default:
			throw std::runtime_error ("Unknown asc_pull_type");
	}
}

std::size_t asc_pull_ack::size (const message_header & header)
{
	uint16_t payload_length = nano::narrow_cast<uint16_t> (header.extensions.to_ulong ());
	return partial_size + payload_length;
}

std::size_t asc_pull_ack::payload_size () const
{
	return partial_size + std::visit ([] (auto const & pld) { return pld.serialized_size (); }, payload);
}

bool asc_pull_ack::verify_consistency () const
{
	struct consistency_visitor
	{
		asc_pull_type type;

		void operator() (empty_payload) const
		{
			debug_assert (false, "missing payload");
		}
		void operator() (blocks_payload) const
		{
			debug_assert (type == asc_pull_type::blocks || type == asc_pull_type::blocks_random);
		}
		void operator() (account_info_payload) const
		{
			debug_assert (type == asc_pull_type::account_info);
		}
		void operator() (frontiers_payload) const
		{
			debug_assert (type == asc_pull_type::frontiers);
		}
		void operator() (topo_index_payload) const
		{
			debug_assert (type == asc_pull_type::topo_index);
		}
	};
	std::visit (consistency_visitor{ type }, payload);
	return true; // Just for convenience of calling from asserts
}

void asc_pull_ack::operator() (nano::object_stream & obs) const
{
	message::operator() (obs); // Write common data

	obs.write ("type", type);
	obs.write ("id", id);

	std::visit ([&obs] (auto && pld) { pld (obs); }, payload); // Log payload
}

/*
 * asc_pull_ack::blocks_payload
 */

// A payload travels with its length in the 16-bit header field, so each cap is checked against the largest serialization it allows, terminator included
static_assert (asc_pull_ack::blocks_payload::max_blocks * (sizeof (nano::block_type) + nano::state_block::size) + sizeof (nano::block_type) <= std::numeric_limits<uint16_t>::max ());
static_assert ((asc_pull_ack::frontiers_payload::max_frontiers + 1) * (sizeof (nano::account) + sizeof (nano::block_hash)) <= std::numeric_limits<uint16_t>::max ());
static_assert ((asc_pull_ack::topo_index_payload::max_entries + 1) * (sizeof (uint64_t) + sizeof (nano::block_hash)) <= std::numeric_limits<uint16_t>::max ());

void asc_pull_ack::blocks_payload::serialize (nano::stream & stream) const
{
	debug_assert (blocks.size () <= max_blocks);

	for (auto & block : blocks)
	{
		debug_assert (block != nullptr);
		nano::serialize_block (stream, *block);
	}
	// For convenience, end with null block terminator
	nano::write (stream, nano::block_type::not_a_block);
}

void asc_pull_ack::blocks_payload::deserialize (nano::stream & stream)
{
	// Only the terminator ends the list, so a block that fails to parse fails the whole payload
	nano::block_type type;
	nano::read (stream, type);
	while (type != nano::block_type::not_a_block && blocks.size () < max_blocks)
	{
		auto block = nano::deserialize_block (stream, type);
		if (!block)
		{
			throw std::runtime_error ("Failed to deserialize block");
		}
		blocks.push_back (block);
		nano::read (stream, type);
	}
}

std::size_t asc_pull_ack::blocks_payload::serialized_size () const
{
	// Each block goes after its type, and the list ends with the not_a_block type as terminator
	std::size_t result = sizeof (nano::block_type);
	for (auto const & block : blocks)
	{
		result += sizeof (nano::block_type) + nano::block::size (block->type ());
	}
	return result;
}

void asc_pull_ack::blocks_payload::operator() (nano::object_stream & obs) const
{
	obs.write_range ("blocks", blocks);
}

/*
 * asc_pull_ack::account_info_payload
 */

void asc_pull_ack::account_info_payload::serialize (nano::stream & stream) const
{
	nano::write (stream, account);
	nano::write (stream, account_open);
	nano::write (stream, account_head);
	nano::write_big_endian (stream, account_block_count);
	nano::write (stream, account_conf_frontier);
	nano::write_big_endian (stream, account_conf_height);
}

void asc_pull_ack::account_info_payload::deserialize (nano::stream & stream)
{
	nano::read (stream, account);
	nano::read (stream, account_open);
	nano::read (stream, account_head);
	nano::read_big_endian (stream, account_block_count);
	nano::read (stream, account_conf_frontier);
	nano::read_big_endian (stream, account_conf_height);
}

std::size_t asc_pull_ack::account_info_payload::serialized_size () const
{
	return sizeof (account) + sizeof (account_open) + sizeof (account_head) + sizeof (account_block_count) + sizeof (account_conf_frontier) + sizeof (account_conf_height);
}

void asc_pull_ack::account_info_payload::operator() (nano::object_stream & obs) const
{
	obs.write ("account", account);
	obs.write ("open", account_open);
	obs.write ("head", account_head);
	obs.write ("block_count", account_block_count);
	obs.write ("conf_frontier", account_conf_frontier);
	obs.write ("conf_height", account_conf_height);
}

/*
 * asc_pull_ack::frontiers_payload
 */

void asc_pull_ack::frontiers_payload::serialize_frontier (nano::stream & stream, asc_pull_ack::frontiers_payload::frontier const & frontier)
{
	auto const & [account, hash] = frontier;
	nano::write (stream, account);
	nano::write (stream, hash);
}

asc_pull_ack::frontiers_payload::frontier asc_pull_ack::frontiers_payload::deserialize_frontier (nano::stream & stream)
{
	nano::account account;
	nano::block_hash hash;
	nano::read (stream, account);
	nano::read (stream, hash);
	return { account, hash };
}

void asc_pull_ack::frontiers_payload::serialize (nano::stream & stream) const
{
	debug_assert (frontiers.size () <= max_frontiers);

	for (auto const & frontier : frontiers)
	{
		serialize_frontier (stream, frontier);
	}
	serialize_frontier (stream, { nano::account{ 0 }, nano::block_hash{ 0 } });
}

void asc_pull_ack::frontiers_payload::deserialize (nano::stream & stream)
{
	auto current = deserialize_frontier (stream);
	while ((!current.first.is_zero () && !current.second.is_zero ()) && frontiers.size () < max_frontiers)
	{
		frontiers.push_back (current);
		current = deserialize_frontier (stream);
	}
}

std::size_t asc_pull_ack::frontiers_payload::serialized_size () const
{
	// Frontiers end with a zero frontier as terminator
	return (frontiers.size () + 1) * (sizeof (nano::account) + sizeof (nano::block_hash));
}

void asc_pull_ack::frontiers_payload::operator() (nano::object_stream & obs) const
{
	obs.write_range ("frontiers", frontiers, [] (auto const & entry, nano::object_stream & obs) {
		auto & [account, hash] = entry;
		obs.write ("account", account);
		obs.write ("hash", hash);
	});
}

/*
 * asc_pull_ack::topo_index_payload
 */

void asc_pull_ack::topo_index_payload::serialize (nano::stream & stream) const
{
	debug_assert (entries.size () <= max_entries);

	for (auto const & entry : entries)
	{
		entry.serialize (stream);
	}
	// Terminator: zero topo_key (topo_height=0, hash=0)
	nano::topo_key{}.serialize (stream);
}

void asc_pull_ack::topo_index_payload::deserialize (nano::stream & stream)
{
	nano::topo_key current;
	if (current.deserialize (stream))
	{
		throw std::runtime_error ("Failed to deserialize topo_key");
	}
	while ((current.topo_height != 0 || !current.hash.is_zero ()) && entries.size () < max_entries)
	{
		entries.push_back (current);
		if (current.deserialize (stream))
		{
			throw std::runtime_error ("Failed to deserialize topo_key");
		}
	}
}

std::size_t asc_pull_ack::topo_index_payload::serialized_size () const
{
	// Entries end with a zero key as terminator
	return (entries.size () + 1) * topo_key_size;
}

void asc_pull_ack::topo_index_payload::operator() (nano::object_stream & obs) const
{
	obs.write_range ("entries", entries, [] (auto const & entry, nano::object_stream & obs) {
		obs.write ("topo_height", entry.topo_height);
		obs.write ("hash", entry.hash);
	});
}
}
