#include <nano/lib/block_type.hpp>
#include <nano/lib/networks.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/stream.hpp>
#include <nano/secure/endpoint_key.hpp>
#include <nano/test_common/hex.hpp>

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace
{
// Whether the writer takes a value of the type on its own, without a byte order
template <typename Writer, typename T>
concept writes_alone = requires (Writer writer, T value) { writer.write (value); };

// Whether the writer takes a value of the type together with a byte order
template <typename Writer, typename T>
concept writes_ordered = requires (Writer writer, T value) { writer.write (value, std::endian::little); };

// Whether the writer can be read from
template <typename Writer>
concept reads = requires (Writer writer, uint8_t value) { writer.read (value); };

// A plain enum over a fixed byte, which is not an enum class
enum plain_byte : uint8_t
{
	plain_byte_value = 1
};

// A plain enum wider than a byte, which is not an enum class
enum plain_field : uint16_t
{
	plain_field_value = 0x0102
};

// A plain enum without a fixed underlying type, which holds only the values of its enumerators
enum plain_unfixed
{
	plain_unfixed_off,
	plain_unfixed_on
};

// An enum class over bool, whose byte can hold values that are neither of its two
enum class bool_flag : bool
{
	off,
	on
};

// A struct whose bytes member is a reference, so that its memory is a pointer
struct bytes_reference
{
	std::array<uint8_t, 8> & bytes;
};

// A struct with a static bytes member beside an integer of the same size
struct bytes_static
{
	uint64_t value;
	static std::array<uint8_t, 8> bytes;
};

// A struct with an integer member and padding, which is neither a byte nor an array of bytes
struct padded
{
	uint8_t tag;
	uint32_t value;
};
}

/*
 * A one-byte value, an array of bytes and a number type go into the stream as they are
 */
TEST (stream_writer, bytes)
{
	// A plain byte, an enum over a byte, an array and a 256-bit number
	nano::stream_writer writer;
	writer.write (uint8_t{ 0xab });
	writer.write (nano::block_type::state);
	writer.write (std::array<uint8_t, 3>{ 1, 2, 3 });
	writer.write (nano::block_hash{ std::string (64, '7') });

	// The bytes follow each other in the order written
	auto const expected = std::string{ "AB" } // the byte
	+ "06" // the enum
	+ "010203" // the array
	+ std::string (64, '7'); // the number
	ASSERT_EQ (expected, nano::test::to_hex (writer.release ()));
}

/*
 * An integer goes into the stream as its bytes in the order the call names
 */
TEST (stream_writer, integer_byte_order)
{
	// 0x0102 in little-endian order is the bytes 02 01, in big-endian order 01 02
	nano::stream_writer writer;
	writer.write (uint16_t{ 0x0102 }, std::endian::little);
	writer.write (uint16_t{ 0x0102 }, std::endian::big);
	ASSERT_EQ ("02010102", nano::test::to_hex (writer.release ()));

	// Wider integers go as all of their bytes
	writer.write (uint32_t{ 0x0102'0304 }, std::endian::little);
	writer.write (uint64_t{ 0x0102'0304'0506'0708 }, std::endian::little);
	writer.write (uint64_t{ 0x0102'0304'0506'0708 }, std::endian::big);
	ASSERT_EQ ("0403020108070605040302010102030405060708", nano::test::to_hex (writer.release ()));

	// An enum wider than a byte goes like the integer under it: 0x5243 is 'R' 'C', the live network
	writer.write (nano::network_type::nano_live_network, std::endian::big);
	ASSERT_EQ ("5243", nano::test::to_hex (writer.release ()));

	// A negative integer goes as its two's complement bytes in either order
	writer.write (int64_t{ -2 }, std::endian::little);
	writer.write (int64_t{ -2 }, std::endian::big);
	ASSERT_EQ ("FEFFFFFFFFFFFFFFFFFFFFFFFFFFFFFE", nano::test::to_hex (writer.release ()));

	// The native order is the order of the machine the test runs on
	writer.write (uint16_t{ 0x0102 }, std::endian::native);
	auto const native = std::endian::native == std::endian::little ? "0201" : "0102";
	ASSERT_EQ (native, nano::test::to_hex (writer.release ()));
}

/*
 * A run of bytes of any length goes into the stream as it is, an empty one adding nothing
 */
TEST (stream_writer, run_of_bytes)
{
	// A vector, then nothing as an empty span and as an empty array, then part of an array
	std::vector<uint8_t> const run{ 0xaa, 0xbb, 0xcc };
	std::array<uint8_t, 4> const array{ 1, 2, 3, 4 };
	nano::stream_writer writer;
	writer.write (run);
	writer.write (std::span<uint8_t const>{});
	writer.write (std::array<uint8_t, 0>{});
	writer.write (std::span{ array }.first (2));

	ASSERT_EQ ("AABBCC0102", nano::test::to_hex (writer.release ()));
}

/*
 * Releasing hands over everything written so far and leaves the writer empty, ready for the next bytes
 */
TEST (stream_writer, release)
{
	// A writer that was never written to gives no bytes
	nano::stream_writer writer;
	ASSERT_TRUE (writer.release ().empty ());

	// More bytes than any buffer inside the writer would hold back
	std::vector<uint8_t> large (100'000);
	for (std::size_t index = 0; index < large.size (); ++index)
	{
		large[index] = static_cast<uint8_t> (index);
	}
	writer.write (large);
	ASSERT_EQ (large, writer.release ());

	// What is written after a release is all the next release gives
	writer.write (uint8_t{ 7 });
	ASSERT_EQ ((std::vector<uint8_t>{ 7 }), writer.release ());
	ASSERT_TRUE (writer.release ().empty ());
}

/*
 * Reserving makes room for the bytes to come and changes nothing about them
 */
TEST (stream_writer, reserve)
{
	// Room for more than is written
	nano::stream_writer writer;
	writer.reserve (1000);
	writer.write (uint8_t{ 1 });
	writer.write (uint8_t{ 2 });

	// The bytes are the ones written, in a vector that already had the room
	auto const bytes = writer.release ();
	ASSERT_EQ ((std::vector<uint8_t>{ 1, 2 }), bytes);
	ASSERT_GE (bytes.capacity (), 1000u);
}

/*
 * What has no single form as bytes is refused at compile time: an integer wider than a byte without a byte order, a plain enum, a bool, and an object that is more than an array of bytes
 */
TEST (stream_writer, integer_needs_byte_order)
{
	// Bytes, arrays of bytes and number types go alone, and a byte order means nothing to them
	ASSERT_TRUE ((writes_alone<nano::stream_writer, uint8_t>));
	ASSERT_TRUE ((writes_alone<nano::stream_writer, nano::block_type>));
	ASSERT_TRUE ((writes_alone<nano::stream_writer, std::array<uint8_t, 16>>));
	ASSERT_TRUE ((writes_alone<nano::stream_writer, std::array<char, 64>>));
	ASSERT_TRUE ((writes_alone<nano::stream_writer, nano::account>));
	ASSERT_TRUE ((writes_alone<nano::stream_writer, nano::amount>));
	ASSERT_TRUE ((writes_alone<nano::stream_writer, nano::signature>));
	ASSERT_FALSE ((writes_ordered<nano::stream_writer, uint8_t>));
	ASSERT_FALSE ((writes_ordered<nano::stream_writer, nano::account>));

	// An integer or enum class wider than a byte goes only with its order
	ASSERT_FALSE ((writes_alone<nano::stream_writer, uint16_t>));
	ASSERT_FALSE ((writes_alone<nano::stream_writer, uint32_t>));
	ASSERT_FALSE ((writes_alone<nano::stream_writer, uint64_t>));
	ASSERT_FALSE ((writes_alone<nano::stream_writer, int64_t>));
	ASSERT_FALSE ((writes_alone<nano::stream_writer, nano::network_type>));
	ASSERT_TRUE ((writes_ordered<nano::stream_writer, uint16_t>));
	ASSERT_TRUE ((writes_ordered<nano::stream_writer, uint32_t>));
	ASSERT_TRUE ((writes_ordered<nano::stream_writer, uint64_t>));
	ASSERT_TRUE ((writes_ordered<nano::stream_writer, int64_t>));
	ASSERT_TRUE ((writes_ordered<nano::stream_writer, nano::network_type>));

	// A plain enum does not go at any width, with an order or without one
	ASSERT_FALSE ((writes_alone<nano::stream_writer, plain_byte>));
	ASSERT_FALSE ((writes_alone<nano::stream_writer, plain_field>));
	ASSERT_FALSE ((writes_ordered<nano::stream_writer, plain_field>));
	ASSERT_FALSE ((writes_ordered<nano::stream_writer, plain_unfixed>));

	// A bool does not go at all, nor an enum class over one
	ASSERT_FALSE ((writes_alone<nano::stream_writer, bool>));
	ASSERT_FALSE ((writes_ordered<nano::stream_writer, bool>));
	ASSERT_FALSE ((writes_alone<nano::stream_writer, bool_flag>));

	// Neither does the memory of a struct, even one with a bytes member that is a reference or static, nor an array of anything wider than bytes
	ASSERT_FALSE ((writes_alone<nano::stream_writer, padded>));
	ASSERT_FALSE ((writes_alone<nano::stream_writer, bytes_reference>));
	ASSERT_FALSE ((writes_alone<nano::stream_writer, bytes_static>));
	ASSERT_FALSE ((writes_alone<nano::stream_writer, nano::endpoint_key>));
	ASSERT_FALSE ((writes_alone<nano::stream_writer, std::array<uint16_t, 4>>));

	// A writer cannot be read from
	ASSERT_FALSE ((reads<nano::stream_writer>));
}
