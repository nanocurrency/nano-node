#include <nano/lib/jsonconfig.hpp>
#include <nano/lib/keypair.hpp>
#include <nano/lib/object_stream.hpp>
#include <nano/lib/stream.hpp>
#include <nano/lib/utility.hpp>
#include <nano/messages/message_visitor.hpp>
#include <nano/messages/telemetry.hpp>

namespace
{
// Largest millisecond count the system clock's time point can hold
constexpr uint64_t max_timestamp_ms = std::chrono::duration_cast<std::chrono::milliseconds> (std::chrono::system_clock::duration::max ()).count ();
}

namespace nano::messages
{
/*
 * telemetry_req
 */

telemetry_req::telemetry_req (nano::network_constants const & constants) :
	message (constants, message_type::telemetry_req)
{
}

telemetry_req::telemetry_req (message_header const & header_a) :
	message (header_a)
{
}

bool telemetry_req::deserialize (nano::stream_reader & stream)
{
	debug_assert (header.type == message_type::telemetry_req);
	return false;
}

void telemetry_req::serialize (nano::stream_writer & stream) const
{
	header.serialize (stream);
}

void telemetry_req::visit (message_visitor & visitor_a) const
{
	visitor_a.telemetry_req (*this);
}

void telemetry_req::operator() (nano::object_stream & obs) const
{
	message::operator() (obs); // Write common data
}

/*
 * telemetry_ack
 */

telemetry_ack::telemetry_ack (nano::network_constants const & constants) :
	message (constants, message_type::telemetry_ack)
{
}

telemetry_ack::telemetry_ack (bool & error_a, nano::stream_reader & stream_a, message_header const & message_header) :
	message (message_header)
{
	if (!error_a)
	{
		error_a = deserialize (stream_a);
	}
}

telemetry_ack::telemetry_ack (nano::network_constants const & constants, telemetry_data const & telemetry_data_a) :
	message (constants, message_type::telemetry_ack),
	data (telemetry_data_a)
{
	debug_assert (telemetry_data_a.serialized_size () <= message_header::telemetry_size_mask.to_ulong ()); // Maximum size the mask allows
	header.extensions &= ~message_header::telemetry_size_mask;
	header.extensions |= std::bitset<16> (static_cast<unsigned long long> (telemetry_data_a.serialized_size ()));
}

void telemetry_ack::serialize (nano::stream_writer & stream) const
{
	header.serialize (stream);
	if (!is_empty_payload ())
	{
		data.serialize (stream);
	}
}

bool telemetry_ack::deserialize (nano::stream_reader & stream)
{
	auto error (false);
	debug_assert (header.type == message_type::telemetry_ack);
	try
	{
		if (!is_empty_payload ())
		{
			data.deserialize (stream, size ());
		}
	}
	catch (std::runtime_error const &)
	{
		error = true;
	}

	return error;
}

void telemetry_ack::visit (message_visitor & visitor_a) const
{
	visitor_a.telemetry_ack (*this);
}

uint16_t telemetry_ack::size () const
{
	return size (header);
}

uint16_t telemetry_ack::size (message_header const & message_header_a)
{
	return static_cast<uint16_t> ((message_header_a.extensions & message_header::telemetry_size_mask).to_ullong ());
}

bool telemetry_ack::is_empty_payload () const
{
	return size () == 0;
}

void telemetry_ack::operator() (nano::object_stream & obs) const
{
	message::operator() (obs); // Write common data

	if (!is_empty_payload ())
	{
		obs.write ("data", data);
	}
}

/*
 * telemetry_data
 */

void telemetry_data::deserialize (nano::stream_reader & stream, uint16_t payload_length)
{
	stream.read (signature);
	stream.read (node_id);
	stream.read (block_count, std::endian::big);
	stream.read (cemented_count, std::endian::big);
	stream.read (unchecked_count, std::endian::big);
	stream.read (account_count, std::endian::big);
	stream.read (bandwidth_cap, std::endian::big);
	stream.read (peer_count, std::endian::big);
	stream.read (protocol_version);
	stream.read (uptime, std::endian::big);
	stream.read (genesis_block.bytes);
	stream.read (major_version);
	stream.read (minor_version);
	stream.read (patch_version);
	stream.read (pre_release_version);
	uint8_t maker_l;
	stream.read (maker_l);
	maker = static_cast<telemetry_maker> (maker_l);

	uint64_t timestamp_l;
	stream.read (timestamp_l, std::endian::big);
	// Converting a count the clock cannot hold would overflow its representation
	if (timestamp_l > max_timestamp_ms)
	{
		throw std::runtime_error ("Telemetry timestamp out of range");
	}
	timestamp = std::chrono::system_clock::time_point (std::chrono::milliseconds (timestamp_l));
	stream.read (active_difficulty, std::endian::big);
	if (payload_length >= size_v2)
	{
		uint8_t database_backend_l;
		stream.read (database_backend_l);
		database_backend = static_cast<telemetry_database_backend> (database_backend_l);
		stream.read (confirmation_latency_ms_p50, std::endian::big);
		stream.read (confirmation_latency_ms_p90, std::endian::big);
		stream.read (confirmation_latency_ms_p99, std::endian::big);
		uint8_t bootstrap_status_l;
		stream.read (bootstrap_status_l);
		bootstrap_status = static_cast<telemetry_bootstrap_status> (bootstrap_status_l);
		version = telemetry_data_version::v2;
	}
	else
	{
		version = telemetry_data_version::v1;
	}
	auto known_size = size_for_version (version);
	if (payload_length > known_size)
	{
		unknown_data = stream.read_bytes (payload_length - known_size);
	}
}

void telemetry_data::serialize_without_signature (nano::stream_writer & stream) const
{
	// All values should be serialized in big endian
	stream.write (node_id);
	stream.write (block_count, std::endian::big);
	stream.write (cemented_count, std::endian::big);
	stream.write (unchecked_count, std::endian::big);
	stream.write (account_count, std::endian::big);
	stream.write (bandwidth_cap, std::endian::big);
	stream.write (peer_count, std::endian::big);
	stream.write (protocol_version);
	stream.write (uptime, std::endian::big);
	stream.write (genesis_block.bytes);
	stream.write (major_version);
	stream.write (minor_version);
	stream.write (patch_version);
	stream.write (pre_release_version);
	stream.write (static_cast<uint8_t> (maker));
	stream.write (std::chrono::duration_cast<std::chrono::milliseconds> (timestamp.time_since_epoch ()).count (), std::endian::big);
	stream.write (active_difficulty, std::endian::big);
	if (version >= telemetry_data_version::v2)
	{
		stream.write (static_cast<uint8_t> (database_backend));
		stream.write (confirmation_latency_ms_p50, std::endian::big);
		stream.write (confirmation_latency_ms_p90, std::endian::big);
		stream.write (confirmation_latency_ms_p99, std::endian::big);
		stream.write (static_cast<uint8_t> (bootstrap_status));
	}
	stream.write (unknown_data);
}

void telemetry_data::serialize (nano::stream_writer & stream) const
{
	stream.write (signature);
	serialize_without_signature (stream);
}

nano::error telemetry_data::serialize_json (nano::jsonconfig & json, bool ignore_identification_metrics_a) const
{
	json.put ("block_count", block_count);
	json.put ("cemented_count", cemented_count);
	json.put ("unchecked_count", unchecked_count);
	json.put ("account_count", account_count);
	json.put ("bandwidth_cap", bandwidth_cap);
	json.put ("peer_count", peer_count);
	json.put ("protocol_version", protocol_version);
	json.put ("uptime", uptime);
	json.put ("genesis_block", genesis_block.to_string ());
	json.put ("major_version", major_version);
	json.put ("minor_version", minor_version);
	json.put ("patch_version", patch_version);
	json.put ("pre_release_version", pre_release_version);
	json.put ("maker", to_string (maker));
	json.put ("timestamp", std::chrono::duration_cast<std::chrono::milliseconds> (timestamp.time_since_epoch ()).count ());
	json.put ("active_difficulty", nano::to_string_hex (active_difficulty));
	if (version >= telemetry_data_version::v2)
	{
		json.put ("database_backend", to_string (database_backend));
		json.put ("confirmation_latency_ms_p50", confirmation_latency_ms_p50);
		json.put ("confirmation_latency_ms_p90", confirmation_latency_ms_p90);
		json.put ("confirmation_latency_ms_p99", confirmation_latency_ms_p99);
		json.put ("bootstrap_status", to_string (bootstrap_status));
	}
	// Keep these last for UI purposes
	if (!ignore_identification_metrics_a)
	{
		json.put ("node_id", node_id.to_node_id ());
		json.put ("signature", signature.to_string ());
	}
	return json.get_error ();
}

nano::error telemetry_data::deserialize_json (nano::jsonconfig & json, bool ignore_identification_metrics_a)
{
	if (!ignore_identification_metrics_a)
	{
		std::string signature_l;
		json.get ("signature", signature_l);
		if (!json.get_error ())
		{
			if (signature.decode_hex (signature_l))
			{
				json.get_error ().set ("Could not deserialize signature");
			}
		}

		std::string node_id_l;
		json.get ("node_id", node_id_l);
		if (!json.get_error ())
		{
			if (node_id.decode_node_id (node_id_l))
			{
				json.get_error ().set ("Could not deserialize node id");
			}
		}
	}

	json.get ("block_count", block_count);
	json.get ("cemented_count", cemented_count);
	json.get ("unchecked_count", unchecked_count);
	json.get ("account_count", account_count);
	json.get ("bandwidth_cap", bandwidth_cap);
	json.get ("peer_count", peer_count);
	json.get ("protocol_version", protocol_version);
	json.get ("uptime", uptime);
	std::string genesis_block_l;
	json.get ("genesis_block", genesis_block_l);
	if (!json.get_error ())
	{
		if (genesis_block.decode_hex (genesis_block_l))
		{
			json.get_error ().set ("Could not deserialize genesis block");
		}
	}
	json.get ("major_version", major_version);
	json.get ("minor_version", minor_version);
	json.get ("patch_version", patch_version);
	json.get ("pre_release_version", pre_release_version);
	auto maker_l = json.get<std::string> ("maker");
	maker = telemetry_maker_from_string (maker_l);
	auto timestamp_l = json.get<uint64_t> ("timestamp");
	if (timestamp_l > max_timestamp_ms)
	{
		json.get_error ().set ("Telemetry timestamp out of range");
	}
	else
	{
		timestamp = std::chrono::system_clock::time_point (std::chrono::milliseconds (timestamp_l));
	}
	auto current_active_difficulty_text = json.get<std::string> ("active_difficulty");
	auto ec = nano::from_string_hex (current_active_difficulty_text, active_difficulty);
	debug_assert (!ec);
	if (json.has_key ("database_backend"))
	{
		auto database_backend_l = json.get<std::string> ("database_backend");
		database_backend = telemetry_database_backend_from_string (database_backend_l);
		json.get ("confirmation_latency_ms_p50", confirmation_latency_ms_p50);
		json.get ("confirmation_latency_ms_p90", confirmation_latency_ms_p90);
		json.get ("confirmation_latency_ms_p99", confirmation_latency_ms_p99);
		auto bootstrap_status_l = json.get<std::string> ("bootstrap_status");
		bootstrap_status = telemetry_bootstrap_status_from_string (bootstrap_status_l);
		version = telemetry_data_version::v2;
	}
	else
	{
		version = telemetry_data_version::v1;
	}
	return json.get_error ();
}

bool telemetry_data::operator== (telemetry_data const & data_a) const
{
	return (signature == data_a.signature && node_id == data_a.node_id && block_count == data_a.block_count && cemented_count == data_a.cemented_count && unchecked_count == data_a.unchecked_count && account_count == data_a.account_count && bandwidth_cap == data_a.bandwidth_cap && uptime == data_a.uptime && peer_count == data_a.peer_count && protocol_version == data_a.protocol_version && genesis_block == data_a.genesis_block && major_version == data_a.major_version && minor_version == data_a.minor_version && patch_version == data_a.patch_version && pre_release_version == data_a.pre_release_version && maker == data_a.maker && timestamp == data_a.timestamp && active_difficulty == data_a.active_difficulty && version == data_a.version && database_backend == data_a.database_backend && confirmation_latency_ms_p50 == data_a.confirmation_latency_ms_p50 && confirmation_latency_ms_p90 == data_a.confirmation_latency_ms_p90 && confirmation_latency_ms_p99 == data_a.confirmation_latency_ms_p99 && bootstrap_status == data_a.bootstrap_status && unknown_data == data_a.unknown_data);
}

bool telemetry_data::operator!= (telemetry_data const & data_a) const
{
	return !(*this == data_a);
}

void telemetry_data::sign (nano::keypair const & node_id_a)
{
	debug_assert (node_id == node_id_a.pub);
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		serialize_without_signature (stream);
		bytes = stream.release ();
	}

	signature = nano::sign_message (node_id_a.prv, node_id_a.pub, bytes.data (), bytes.size ());
}

bool telemetry_data::validate_signature () const
{
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		serialize_without_signature (stream);
		bytes = stream.release ();
	}

	return nano::validate_message (node_id, bytes.data (), bytes.size (), signature);
}

uint16_t telemetry_data::serialized_size () const
{
	return size_for_version (version) + static_cast<uint16_t> (unknown_data.size ());
}

uint16_t telemetry_data::size_for_version (telemetry_data_version ver)
{
	switch (ver)
	{
		case telemetry_data_version::v1:
			return size_v1;
		case telemetry_data_version::v2:
			return size_v2;
		default:
			debug_assert (false, "unknown telemetry version");
			return size_v2;
	}
}

void telemetry_data::operator() (nano::object_stream & obs) const
{
	// TODO: Telemetry data
}
}

/*
 *
 */

namespace nano::messages
{
telemetry_database_backend to_telemetry_database_backend (nano::database_backend backend)
{
	switch (backend)
	{
		case nano::database_backend::lmdb:
			return telemetry_database_backend::lmdb;
		case nano::database_backend::rocksdb:
			return telemetry_database_backend::rocksdb;
		default:
			return telemetry_database_backend::unknown;
	}
}

std::string to_string (telemetry_maker maker)
{
	switch (maker)
	{
		case telemetry_maker::nf_node:
			return "nf_node";
		case telemetry_maker::nf_pruned_node:
			return "nf_pruned_node";
		case telemetry_maker::nf_peering_node:
			return "nf_peering_node";
		case telemetry_maker::rs_nano:
			return "rs_nano";
	}
	return "invalid";
}

std::string to_string (telemetry_database_backend backend)
{
	switch (backend)
	{
		case telemetry_database_backend::unknown:
			return "unknown";
		case telemetry_database_backend::lmdb:
			return "lmdb";
		case telemetry_database_backend::rocksdb:
			return "rocksdb";
	}
	return "invalid";
}

std::string to_string (telemetry_bootstrap_status status)
{
	switch (status)
	{
		case telemetry_bootstrap_status::unknown:
			return "unknown";
		case telemetry_bootstrap_status::syncing:
			return "syncing";
		case telemetry_bootstrap_status::synced:
			return "synced";
	}
	return "invalid";
}

telemetry_maker telemetry_maker_from_string (std::string const & str)
{
	if (str == "nf_node")
		return telemetry_maker::nf_node;
	if (str == "nf_pruned_node")
		return telemetry_maker::nf_pruned_node;
	if (str == "nf_peering_node")
		return telemetry_maker::nf_peering_node;
	if (str == "rs_nano")
		return telemetry_maker::rs_nano;
	return telemetry_maker::nf_node;
}

telemetry_database_backend telemetry_database_backend_from_string (std::string const & str)
{
	if (str == "lmdb")
		return telemetry_database_backend::lmdb;
	if (str == "rocksdb")
		return telemetry_database_backend::rocksdb;
	return telemetry_database_backend::unknown;
}

telemetry_bootstrap_status telemetry_bootstrap_status_from_string (std::string const & str)
{
	if (str == "syncing")
		return telemetry_bootstrap_status::syncing;
	if (str == "synced")
		return telemetry_bootstrap_status::synced;
	return telemetry_bootstrap_status::unknown;
}
}
