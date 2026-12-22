#pragma once

#include <nano/lib/assert.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/memory.hpp>
#include <nano/lib/stream.hpp>
#include <nano/secure/account_info.hpp>
#include <nano/secure/extended/account_block_by_height_key.hpp>
#include <nano/secure/extended/account_delegator_by_weight_key.hpp>
#include <nano/secure/extended/account_receivable_by_amount_info.hpp>
#include <nano/secure/extended/account_receivable_by_amount_key.hpp>
#include <nano/secure/pending_info.hpp>
#include <nano/store/db_val.hpp>

#include <algorithm>

namespace nano::store
{
// Constructor implementations

inline db_val::db_val (std::shared_ptr<std::vector<uint8_t>> buffer) noexcept :
	buffer{ buffer }
{
	convert_buffer_to_value ();
}

inline db_val::db_val (uint64_t value) :
	buffer{ std::make_shared<std::vector<uint8_t>> () }
{
	{
		nano::stream_writer stream;
		stream.write (value, std::endian::big);
		*buffer = stream.release ();
	}
	convert_buffer_to_value ();
}

inline db_val::db_val (nano::uint128_union const & value) :
	span_view{ value.bytes.data (), sizeof (value) }
{
}

inline db_val::db_val (nano::uint256_union const & value) :
	span_view{ value.bytes.data (), sizeof (value) }
{
}

inline db_val::db_val (nano::uint512_union const & value) :
	span_view{ value.bytes.data (), sizeof (value) }
{
}

inline db_val::db_val (nano::qualified_root const & value) :
	span_view{ reinterpret_cast<uint8_t const *> (&value), sizeof (value) }
{
}

inline db_val::db_val (nano::account_info const & value) :
	span_view{ reinterpret_cast<uint8_t const *> (&value), value.db_size () }
{
}

inline db_val::db_val (nano::account_info_v22 const & value) :
	span_view{ reinterpret_cast<uint8_t const *> (&value), value.db_size () }
{
}

inline db_val::db_val (nano::account_block_by_height_key const & value) :
	buffer{ std::make_shared<std::vector<uint8_t>> () }
{
	{
		nano::stream_writer stream;
		value.serialize (stream);
		*buffer = stream.release ();
	}
	convert_buffer_to_value ();
}

inline db_val::db_val (nano::account_delegator_by_weight_key const & value) :
	buffer{ std::make_shared<std::vector<uint8_t>> () }
{
	{
		nano::stream_writer stream;
		value.serialize (stream);
		*buffer = stream.release ();
	}
	convert_buffer_to_value ();
}

inline db_val::db_val (nano::account_receivable_by_amount_info const & value) :
	buffer{ std::make_shared<std::vector<uint8_t>> () }
{
	{
		nano::stream_writer stream;
		value.serialize (stream);
		*buffer = stream.release ();
	}
	convert_buffer_to_value ();
}

inline db_val::db_val (nano::account_receivable_by_amount_key const & value) :
	buffer{ std::make_shared<std::vector<uint8_t>> () }
{
	{
		nano::stream_writer stream;
		value.serialize (stream);
		*buffer = stream.release ();
	}
	convert_buffer_to_value ();
}

inline db_val::db_val (nano::pending_info const & value) :
	span_view{ reinterpret_cast<uint8_t const *> (&value), value.db_size () }
{
	static_assert (std::is_standard_layout<nano::pending_info>::value, "Standard layout is required");
}

inline db_val::db_val (nano::pending_key const & value) :
	span_view{ reinterpret_cast<uint8_t const *> (&value), sizeof (value) }
{
	static_assert (std::is_standard_layout<nano::pending_key>::value, "Standard layout is required");
}

inline db_val::db_val (nano::topo_key const & value) :
	buffer{ std::make_shared<std::vector<uint8_t>> () }
{
	{
		nano::stream_writer stream;
		value.serialize (stream);
		*buffer = stream.release ();
	}
	convert_buffer_to_value ();
}

inline db_val::db_val (nano::confirmation_height_info const & value) :
	buffer{ std::make_shared<std::vector<uint8_t>> () }
{
	{
		nano::stream_writer stream;
		value.serialize (stream);
		*buffer = stream.release ();
	}
	convert_buffer_to_value ();
}

inline db_val::db_val (nano::block_info const & value) :
	span_view{ reinterpret_cast<uint8_t const *> (&value), sizeof (value) }
{
	static_assert (std::is_standard_layout<nano::block_info>::value, "Standard layout is required");
}

inline db_val::db_val (nano::endpoint_key const & value) :
	span_view{ reinterpret_cast<uint8_t const *> (&value), sizeof (value) }
{
	static_assert (std::is_standard_layout<nano::endpoint_key>::value, "Standard layout is required");
}

inline db_val::db_val (std::shared_ptr<nano::block> const & block) :
	buffer{ std::make_shared<std::vector<uint8_t>> () }
{
	{
		nano::stream_writer stream;
		nano::serialize_block (stream, *block);
		*buffer = stream.release ();
	}
	convert_buffer_to_value ();
}

// Conversion operator implementations

inline db_val::operator uint64_t () const
{
	nano::stream_reader stream{ span_view };
	auto const result = stream.try_read<uint64_t> (std::endian::big);
	debug_assert (result.has_value ());
	return result.value_or (0);
}

inline db_val::operator nano::uint128_union () const
{
	return read_as_bytes<nano::uint128_union> ();
}

inline db_val::operator nano::uint256_union () const
{
	return read_as_bytes<nano::uint256_union> ();
}

inline db_val::operator nano::uint512_union () const
{
	return read_as_bytes<nano::uint512_union> ();
}

inline db_val::operator nano::qualified_root () const
{
	return read_as_bytes<nano::qualified_root> ();
}

inline db_val::operator nano::account_info () const
{
	nano::account_info result;
	debug_assert (span_view.size () == result.db_size ());
	std::copy (span_view.begin (), span_view.end (), reinterpret_cast<uint8_t *> (&result));
	return result;
}

inline db_val::operator nano::account_info_v22 () const
{
	nano::account_info_v22 result;
	debug_assert (span_view.size () == result.db_size ());
	std::copy (span_view.begin (), span_view.end (), reinterpret_cast<uint8_t *> (&result));
	return result;
}

inline db_val::operator nano::account_block_by_height_key () const
{
	nano::stream_reader stream{ span_view };
	auto const result = nano::try_deserialize<nano::account_block_by_height_key> (stream);
	debug_assert (result.has_value ());
	return result.value_or (nano::account_block_by_height_key{});
}

inline db_val::operator nano::account_delegator_by_weight_key () const
{
	nano::stream_reader stream{ span_view };
	auto const result = nano::try_deserialize<nano::account_delegator_by_weight_key> (stream);
	debug_assert (result.has_value ());
	return result.value_or (nano::account_delegator_by_weight_key{});
}

inline db_val::operator nano::account_receivable_by_amount_info () const
{
	nano::stream_reader stream{ span_view };
	auto const result = nano::try_deserialize<nano::account_receivable_by_amount_info> (stream);
	debug_assert (result.has_value ());
	return result.value_or (nano::account_receivable_by_amount_info{});
}

inline db_val::operator nano::account_receivable_by_amount_key () const
{
	nano::stream_reader stream{ span_view };
	auto const result = nano::try_deserialize<nano::account_receivable_by_amount_key> (stream);
	debug_assert (result.has_value ());
	return result.value_or (nano::account_receivable_by_amount_key{});
}

inline db_val::operator nano::pending_info () const
{
	nano::pending_info result;
	debug_assert (span_view.size () == result.db_size ());
	std::copy (span_view.begin (), span_view.end (), reinterpret_cast<uint8_t *> (&result));
	return result;
}

inline db_val::operator nano::pending_key () const
{
	nano::pending_key result;
	debug_assert (span_view.size () == sizeof (result));
	static_assert (sizeof (nano::pending_key::account) + sizeof (nano::pending_key::hash) == sizeof (result), "Packed class");
	std::copy (span_view.begin (), span_view.end (), reinterpret_cast<uint8_t *> (&result));
	return result;
}

inline db_val::operator nano::topo_key () const
{
	nano::stream_reader stream{ span_view };
	auto const result = nano::try_deserialize<nano::topo_key> (stream);
	debug_assert (result.has_value ());
	return result.value_or (nano::topo_key{});
}

inline db_val::operator nano::confirmation_height_info () const
{
	nano::stream_reader stream{ span_view };
	auto const result = nano::try_deserialize<nano::confirmation_height_info> (stream);
	debug_assert (result.has_value ());
	return result.value_or (nano::confirmation_height_info{});
}

inline db_val::operator block_info () const
{
	nano::block_info result;
	debug_assert (size () == sizeof (result));
	static_assert (sizeof (nano::block_info::account) + sizeof (nano::block_info::balance) == sizeof (result), "Packed class");
	std::copy (span_view.begin (), span_view.end (), reinterpret_cast<uint8_t *> (&result));
	return result;
}

inline db_val::operator nano::endpoint_key () const
{
	nano::endpoint_key result;
	debug_assert (span_view.size () == sizeof (result));
	std::copy (span_view.begin (), span_view.end (), reinterpret_cast<uint8_t *> (&result));
	return result;
}

inline db_val::operator std::shared_ptr<nano::block> () const
{
	nano::stream_reader stream{ span_view };
	return nano::try_deserialize_block (stream);
}

inline db_val::operator nano::amount () const
{
	return read_as_bytes<nano::amount> ();
}

inline db_val::operator nano::block_hash () const
{
	return read_as_bytes<nano::block_hash> ();
}

inline db_val::operator nano::public_key () const
{
	return read_as_bytes<nano::public_key> ();
}

inline db_val::operator nano::account () const
{
	return read_as_bytes<nano::account> ();
}

inline db_val::operator std::array<char, 64> () const
{
	nano::stream_reader stream{ span_view };
	auto const result = stream.try_read<std::array<char, 64>> ();
	debug_assert (result.has_value ());
	return result.value_or (std::array<char, 64>{});
}

inline db_val::operator nano::store::block_w_sideband () const
{
	nano::stream_reader stream{ span_view };
	auto const block = nano::try_deserialize_block (stream);
	release_assert (block != nullptr);
	auto const sideband = nano::try_deserialize<nano::block_sideband> (stream, block->type ());
	release_assert (sideband.has_value ());
	block->sideband_set (sideband.value ());
	return { .block = block, .sideband = sideband.value () };
}

inline db_val::operator nano::store::block_w_sideband_v25 () const
{
	nano::stream_reader stream{ span_view };
	auto const block = nano::try_deserialize_block (stream);
	release_assert (block != nullptr);
	auto const sideband = nano::try_deserialize<nano::block_sideband_v25> (stream, block->type ());
	release_assert (sideband.has_value ());
	return { .block = block, .sideband = sideband.value () };
}

inline db_val::operator std::nullptr_t () const
{
	return nullptr;
}

inline db_val::operator nano::no_value () const
{
	return no_value::dummy;
}

template <typename Block>
inline auto db_val::convert_to_block () const -> std::shared_ptr<Block>
{
	nano::stream_reader stream{ span_view };
	auto const block = nano::try_deserialize<Block> (stream);
	debug_assert (block.has_value ());
	return block ? nano::make_shared<Block> (block.value ()) : nullptr;
}

inline db_val::operator std::shared_ptr<nano::send_block> () const
{
	return convert_to_block<nano::send_block> ();
}

inline db_val::operator std::shared_ptr<nano::receive_block> () const
{
	return convert_to_block<nano::receive_block> ();
}

inline db_val::operator std::shared_ptr<nano::open_block> () const
{
	return convert_to_block<nano::open_block> ();
}

inline db_val::operator std::shared_ptr<nano::change_block> () const
{
	return convert_to_block<nano::change_block> ();
}

inline db_val::operator std::shared_ptr<nano::state_block> () const
{
	return convert_to_block<nano::state_block> ();
}

// Member function implementations

inline auto db_val::convert_buffer_to_value () noexcept -> void
{
	if (buffer)
	{
		span_view = std::span<uint8_t const>{ buffer->data (), buffer->size () };
	}
}

template <typename T>
inline auto db_val::read_as_bytes () const -> T
{
	T result;
	debug_assert (span_view.size () == sizeof (result));
	std::copy (span_view.begin (), span_view.end (), result.bytes.data ());
	return result;
}
}
