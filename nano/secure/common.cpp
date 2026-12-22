#include <nano/crypto_lib/random_pool.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/config.hpp>
#include <nano/lib/enum_util.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/stream.hpp>
#include <nano/lib/timer.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/endpoint_key.hpp>
#include <nano/secure/network_params.hpp>

#include <boost/property_tree/json_parser.hpp>

#include <limits>
#include <queue>

#include <crypto/ed25519-donna/ed25519.h>

/*
 * unchecked_info
 */

nano::unchecked_info::unchecked_info (std::shared_ptr<nano::block> const & block_a) :
	block (block_a),
	modified_m (nano::seconds_since_epoch ())
{
}

void nano::unchecked_info::serialize (nano::stream_writer & stream) const
{
	debug_assert (block != nullptr);
	nano::serialize_block (stream, *block);
	// The database holds this value in the byte order of the machine
	stream.write (modified_m, std::endian::native);
}

bool nano::unchecked_info::deserialize (nano::stream_reader & stream)
{
	block = nano::deserialize_block (stream);
	bool error (block == nullptr);
	if (!error)
	{
		try
		{
			// The database holds this value in the byte order of the machine
			stream.read (modified_m, std::endian::native);
		}
		catch (nano::deserialization_error const &)
		{
			error = true;
		}
	}
	return error;
}

uint64_t nano::unchecked_info::modified () const
{
	return modified_m;
}

/*
 * confirmation_height_info
 */

nano::confirmation_height_info::confirmation_height_info (uint64_t confirmation_height_a, nano::block_hash const & confirmed_frontier_a) :
	height (confirmation_height_a),
	frontier (confirmed_frontier_a)
{
}

void nano::confirmation_height_info::serialize (nano::stream_writer & stream) const
{
	// The database holds the height in the byte order of the machine
	stream.write (height, std::endian::native);
	stream.write (frontier);
}

bool nano::confirmation_height_info::deserialize (nano::stream_reader & stream)
{
	auto error (false);
	try
	{
		// The database holds the height in the byte order of the machine
		stream.read (height, std::endian::native);
		stream.read (frontier);
	}
	catch (nano::deserialization_error const &)
	{
		error = true;
	}
	return error;
}

nano::block_info::block_info (nano::account const & account_a, nano::amount const & balance_a) :
	account (account_a),
	balance (balance_a)
{
}

nano::wallet_id nano::random_wallet_id ()
{
	nano::wallet_id wallet_id;
	nano::uint256_union dummy_secret;
	random_pool::generate_block (dummy_secret.bytes.data (), dummy_secret.bytes.size ());
	ed25519_publickey (dummy_secret.bytes.data (), wallet_id.bytes.data ());
	return wallet_id;
}

/*
 * unchecked_key
 */

nano::unchecked_key::unchecked_key (nano::hash_or_account const & dependency) :
	unchecked_key{ dependency, 0 }
{
}

nano::unchecked_key::unchecked_key (nano::hash_or_account const & previous_a, nano::block_hash const & hash_a) :
	previous (previous_a.as_block_hash ()),
	hash (hash_a)
{
}

nano::unchecked_key::unchecked_key (nano::uint512_union const & union_a) :
	previous (union_a.uint256s[0].number ()),
	hash (union_a.uint256s[1].number ())
{
}

bool nano::unchecked_key::deserialize (nano::stream_reader & stream)
{
	auto error (false);
	try
	{
		stream.read (previous.bytes);
		stream.read (hash.bytes);
	}
	catch (nano::deserialization_error const &)
	{
		error = true;
	}

	return error;
}

bool nano::unchecked_key::operator== (nano::unchecked_key const & other_a) const
{
	return previous == other_a.previous && hash == other_a.hash;
}

bool nano::unchecked_key::operator< (nano::unchecked_key const & other_a) const
{
	return previous != other_a.previous ? previous < other_a.previous : hash < other_a.hash;
}

nano::block_hash const & nano::unchecked_key::key () const
{
	return previous;
}

/*
 * topo_key
 */

void nano::topo_key::serialize (nano::stream_writer & stream) const
{
	stream.write (topo_height, std::endian::big);
	stream.write (hash.bytes);
}

bool nano::topo_key::deserialize (nano::stream_reader & stream)
{
	auto error (false);
	try
	{
		stream.read (topo_height, std::endian::big);
		stream.read (hash.bytes);
	}
	catch (nano::deserialization_error const &)
	{
		error = true;
	}
	return error;
}

/*
 * qualified_hash
 */

void nano::qualified_hash::serialize (nano::stream_writer & stream) const
{
	hash.serialize (stream);
	root.compact ().serialize (stream);
}

bool nano::qualified_hash::deserialize (nano::stream_reader & stream)
{
	nano::compact_root compact{};
	auto const error = hash.deserialize (stream) || compact.deserialize (stream);
	if (!error)
	{
		root = nano::qualified_root{ compact };
	}
	return error;
}

std::optional<nano::topo_key> nano::next_key (nano::topo_key const & current)
{
	if (current.hash.number () < std::numeric_limits<nano::uint256_t>::max ())
	{
		return nano::topo_key{ current.topo_height, nano::block_hash{ current.hash.number () + 1 } };
	}
	if (current.topo_height < std::numeric_limits<uint64_t>::max ())
	{
		return nano::topo_key{ current.topo_height + 1, nano::block_hash{ 0 } };
	}
	return std::nullopt;
}

/*
 *
 */

std::string_view nano::to_string (nano::block_status code)
{
	return nano::enum_to_string (code);
}

nano::stat::detail nano::to_stat_detail (nano::block_status code)
{
	return nano::enum_convert<nano::stat::detail> (code);
}
