#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/keypair.hpp>
#include <nano/lib/stream.hpp>
#include <nano/secure/common.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <vector>

namespace
{
std::vector<uint8_t> serialize (nano::qualified_hash const & entry)
{
	std::vector<uint8_t> bytes;
	{
		nano::vectorstream stream{ bytes };
		entry.serialize (stream);
	}
	return bytes;
}
}

/*
 * A qualified hash travels as the block hash, the root and one shape byte, and reads back exactly for an account's first block and for any later block
 */
TEST (qualified_hash, serialization)
{
	nano::keypair key;
	nano::block_builder builder;

	// An account's first block sits at the account, the block after it at the first block's hash
	auto open = builder.state ().account (key.pub).previous (0).representative (key.pub).balance (2).link (1).sign (key.prv, key.pub).work (0).build ();
	auto send = builder.state ().account (key.pub).previous (open->hash ()).representative (key.pub).balance (1).link (2).sign (key.prv, key.pub).work (0).build ();

	for (auto const & block : { open, send })
	{
		nano::qualified_hash const qual_hash{ block->hash (), block->qualified_root () };
		auto const bytes = serialize (qual_hash);

		// The hash, then the root, then the shape: 1 for the first block, 0 for the later one
		ASSERT_EQ (nano::qualified_hash::size, bytes.size ());
		auto const hash = block->hash ();
		auto const root = block->root ();
		ASSERT_TRUE (std::equal (hash.bytes.begin (), hash.bytes.end (), bytes.begin ()));
		ASSERT_TRUE (std::equal (root.bytes.begin (), root.bytes.end (), bytes.begin () + sizeof (nano::block_hash)));
		ASSERT_EQ (block == open ? 1 : 0, bytes.back ());

		// Reading it back gives the same block at the same qualified root
		nano::bufferstream stream{ bytes.data (), bytes.size () };
		nano::qualified_hash read;
		ASSERT_FALSE (read.deserialize (stream));
		ASSERT_EQ (qual_hash, read);
	}
}

/*
 * One 32 byte value can be both an account and the hash of a block, and the first block of that account and the block after that hash sit at different qualified roots.
 * The wire form keeps them apart through the shape byte alone.
 */
TEST (qualified_hash, same_root_value_apart)
{
	nano::block_hash const value{ 42 };
	nano::qualified_hash const first_block{ nano::block_hash{ 1 }, nano::qualified_root{ value, nano::block_hash{ 0 } } };
	nano::qualified_hash const successor{ nano::block_hash{ 1 }, nano::qualified_root{ value, value } };
	ASSERT_NE (first_block.root, successor.root);

	// The two forms differ in their last byte only
	auto const first_bytes = serialize (first_block);
	auto const successor_bytes = serialize (successor);
	ASSERT_TRUE (std::equal (first_bytes.begin (), first_bytes.end () - 1, successor_bytes.begin ()));
	ASSERT_NE (first_bytes.back (), successor_bytes.back ());

	// Each reads back to its own qualified root
	nano::bufferstream first_stream{ first_bytes.data (), first_bytes.size () };
	nano::qualified_hash first_read;
	ASSERT_FALSE (first_read.deserialize (first_stream));
	ASSERT_EQ (first_block, first_read);
	nano::bufferstream successor_stream{ successor_bytes.data (), successor_bytes.size () };
	nano::qualified_hash successor_read;
	ASSERT_FALSE (successor_read.deserialize (successor_stream));
	ASSERT_EQ (successor, successor_read);
}

/*
 * Reading fails when the stream ends inside the hash or before the shape byte, and when the shape byte is neither shape
 */
TEST (qualified_hash, malformed)
{
	auto const bytes = serialize ({ nano::block_hash{ 7 }, nano::qualified_root{ nano::root{ 9 }, nano::block_hash{ 9 } } });

	// Every truncation of the wire form
	for (std::size_t length = 0; length < bytes.size (); ++length)
	{
		nano::bufferstream stream{ bytes.data (), length };
		nano::qualified_hash read;
		ASSERT_TRUE (read.deserialize (stream)) << length;
	}

	// The full form with a shape byte no qualified root has
	auto corrupted = bytes;
	corrupted.back () = 2;
	nano::bufferstream stream{ corrupted.data (), corrupted.size () };
	nano::qualified_hash read;
	ASSERT_TRUE (read.deserialize (stream));
}
