#pragma once

#include <nano/lib/epoch.hpp>
#include <nano/lib/fwd.hpp>
#include <nano/lib/numbers.hpp>

#include <cstdint>
#include <memory>

namespace nano
{
class block_details
{
	static_assert (std::is_same<std::underlying_type<nano::epoch>::type, uint8_t> (), "Epoch enum is not the proper type");
	static_assert (static_cast<uint8_t> (nano::epoch::max) < (1 << 5), "Epoch max is too large for the sideband");

public:
	block_details () = default;
	block_details (nano::epoch epoch, bool is_send, bool is_receive, bool is_epoch);

	static constexpr size_t size ()
	{
		return 1;
	}
	bool operator== (block_details const &) const;
	void serialize (nano::stream_writer &) const;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error

public:
	nano::epoch epoch{ nano::epoch::epoch_0 };
	bool is_send{ false };
	bool is_receive{ false };
	bool is_epoch{ false };

private:
	uint8_t packed () const;
	void unpack (uint8_t);

public: // Logging
	void operator() (nano::object_stream &) const;
};

std::string state_subtype (nano::block_details);

// WARNING: Sideband layout is block-type dependent. Not all fields below are serialized for every block type
// Use nano::block accessors (e.g. block.account(), block.balance(), block.previous()) for canonical values
class block_sideband final
{
public:
	block_sideband () = default;
	block_sideband (nano::account const & account, nano::amount const & balance, uint64_t height, nano::seconds_t timestamp, nano::block_details const & details, nano::epoch source_epoch, uint64_t topo_height = 0);
	block_sideband (nano::account const & account, nano::amount const & balance, uint64_t height, nano::seconds_t timestamp, nano::epoch epoch, bool is_send, bool is_receive, bool is_epoch, nano::epoch source_epoch, uint64_t topo_height = 0);

	block_sideband (nano::stream_reader &, nano::block_type); // @throws nano::deserialization_error
	void serialize (nano::stream_writer &, nano::block_type) const;
	void deserialize (nano::stream_reader &, nano::block_type); // @throws nano::deserialization_error

	static size_t size (nano::block_type);

	static bool includes_account (nano::block_type);
	static bool includes_height (nano::block_type);
	static bool includes_balance (nano::block_type);
	static bool includes_details (nano::block_type);

public:
	nano::account account{}; // Not serialized for state/open blocks
	nano::amount balance{ 0 }; // Serialized only for receive/change/open blocks
	uint64_t height{ 0 }; // Not serialized for open blocks (deserialized as 1)
	uint64_t topo_height{ 0 };
	uint64_t timestamp{ 0 };
	nano::block_details details; // Serialized only for state blocks
	nano::epoch source_epoch{ nano::epoch::epoch_0 }; // Serialized only for state blocks

public: // Logging
	void operator() (nano::object_stream &) const;
};

/**
 * Snapshot of the block sideband format at v25 (includes successor field).
 * Used during v24->v25 and v25->v26 database migrations.
 */
class block_sideband_v25 final
{
public:
	block_sideband_v25 () = default;

	block_sideband_v25 (nano::stream_reader &, nano::block_type); // @throws nano::deserialization_error
	void serialize (nano::stream_writer &, nano::block_type) const;
	void deserialize (nano::stream_reader &, nano::block_type); // @throws nano::deserialization_error
	static size_t size (nano::block_type);

public:
	nano::block_hash successor{ 0 };
	nano::account account{};
	nano::amount balance{ 0 };
	uint64_t height{ 0 };
	uint64_t timestamp{ 0 };
	nano::block_details details;
	nano::epoch source_epoch{ nano::epoch::epoch_0 };
};
}
