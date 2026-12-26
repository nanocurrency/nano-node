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
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace
{
// Whether the reader fills a value of the type on its own, without a byte order
template <typename Reader, typename T>
concept reads_alone = requires (Reader reader, T value) { reader.read (value); };

// Whether the reader fills a value of the type together with a byte order
template <typename Reader, typename T>
concept reads_ordered = requires (Reader reader, T value) { reader.read (value, std::endian::little); };

// Whether the reader gives a value of the type on its own, without a byte order
template <typename Reader, typename T>
concept tries_alone = requires (Reader reader) { reader.template try_read<T> (); };

// Whether the reader gives a value of the type together with a byte order
template <typename Reader, typename T>
concept tries_ordered = requires (Reader reader) { reader.template try_read<T> (std::endian::little); };

// Whether the reader can be written to
template <typename Reader>
concept writes = requires (Reader reader, uint8_t value) { reader.write (value); };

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

// A part nested in parsed_value, one byte that refuses zero
struct parsed_part
{
	uint8_t value{ 0 };

	void deserialize (nano::stream_reader & stream)
	{
		stream.read (value);
		if (value == 0)
		{
			throw nano::deserialization_error{};
		}
	}
};

// A value read by its constructor: a number raised by a base the caller gives, then a nested part; it can be neither copied nor moved
struct parsed_value
{
	uint16_t number{ 0 };
	parsed_part part;

	parsed_value (nano::stream_reader & stream, uint16_t base)
	{
		stream.read (number, std::endian::big);
		number += base;
		part.deserialize (stream);
	}
	parsed_value (parsed_value const &) = delete;
	parsed_value & operator= (parsed_value const &) = delete;
};

// A value whose constructor fails for a reason other than its bytes
struct broken_value
{
	explicit broken_value (nano::stream_reader &)
	{
		throw std::runtime_error ("Not about the bytes");
	}
};
}

/*
 * A one-byte value, an array of bytes and a number type come out of the stream as they are
 */
TEST (stream_reader, bytes)
{
	// A plain byte, an enum over a byte, an array and a 256-bit number, one after the other
	auto const bytes = nano::test::from_hex ("AB06010203" + std::string (64, '7'));
	nano::stream_reader reader{ bytes };

	// Each read takes the next bytes
	uint8_t byte{ 0 };
	nano::block_type type{ nano::block_type::invalid };
	std::array<uint8_t, 3> array{};
	nano::block_hash hash{ 0 };
	reader.read (byte);
	reader.read (type);
	reader.read (array);
	reader.read (hash);
	ASSERT_EQ (0xab, byte);
	ASSERT_EQ (nano::block_type::state, type);
	ASSERT_EQ ((std::array<uint8_t, 3>{ 1, 2, 3 }), array);
	ASSERT_EQ (nano::block_hash{ std::string (64, '7') }, hash);
	ASSERT_TRUE (reader.at_end ());
}

/*
 * An integer comes out of the stream from its bytes in the order the call names
 */
TEST (stream_reader, integer_byte_order)
{
	// The bytes 02 01 are 0x0102 in little-endian order, and 01 02 are 0x0102 in big-endian order
	auto const bytes = nano::test::from_hex ("0201010204030201080706050403020101020304050607085243");
	nano::stream_reader reader{ bytes };
	uint16_t little{ 0 };
	uint16_t big{ 0 };
	reader.read (little, std::endian::little);
	reader.read (big, std::endian::big);
	ASSERT_EQ (0x0102, little);
	ASSERT_EQ (0x0102, big);

	// Wider integers take all of their bytes
	uint32_t little_32{ 0 };
	uint64_t little_64{ 0 };
	uint64_t big_64{ 0 };
	reader.read (little_32, std::endian::little);
	reader.read (little_64, std::endian::little);
	reader.read (big_64, std::endian::big);
	ASSERT_EQ (0x0102'0304, little_32);
	ASSERT_EQ (0x0102'0304'0506'0708, little_64);
	ASSERT_EQ (0x0102'0304'0506'0708, big_64);

	// An enum wider than a byte comes like the integer under it: 'R' 'C' is the live network
	nano::network_type network{ nano::network_type::invalid };
	reader.read (network, std::endian::big);
	ASSERT_EQ (nano::network_type::nano_live_network, network);

	// A negative integer comes from its two's complement bytes in either order
	auto const negative = nano::test::from_hex ("FEFFFFFFFFFFFFFFFFFFFFFFFFFFFFFE");
	nano::stream_reader negative_reader{ negative };
	int64_t little_negative{ 0 };
	int64_t big_negative{ 0 };
	negative_reader.read (little_negative, std::endian::little);
	negative_reader.read (big_negative, std::endian::big);
	ASSERT_EQ (-2, little_negative);
	ASSERT_EQ (-2, big_negative);

	// The native order is the order of the machine the test runs on
	std::array<uint8_t, 2> const two{ 0x01, 0x02 };
	nano::stream_reader native_reader{ two };
	uint16_t native{ 0 };
	native_reader.read (native, std::endian::native);
	ASSERT_EQ (std::endian::native == std::endian::little ? 0x0201 : 0x0102, native);
}

/*
 * A read past the end throws, takes nothing, leaves the value it was given as it was, and leaves the reader usable for what is there
 */
TEST (stream_reader, past_end)
{
	// Three bytes, one short of a 32-bit integer
	std::vector<uint8_t> const bytes{ 1, 2, 3 };
	nano::stream_reader reader{ bytes };
	uint32_t wide{ 0xdead'beef };
	ASSERT_THROW (reader.read (wide, std::endian::big), nano::deserialization_error);
	std::array<uint8_t, 4> array{ 9, 9, 9, 9 };
	ASSERT_THROW (reader.read (array), nano::deserialization_error);

	// The values the failed reads were given keep what they held
	ASSERT_EQ (0xdead'beef, wide);
	ASSERT_EQ ((std::array<uint8_t, 4>{ 9, 9, 9, 9 }), array);

	// Nothing was taken, so the three bytes still read
	ASSERT_EQ (3, reader.remaining ());
	std::array<uint8_t, 3> all{};
	reader.read (all);
	ASSERT_EQ ((std::array<uint8_t, 3>{ 1, 2, 3 }), all);

	// At the end even a single byte is too much
	uint8_t byte{ 0 };
	ASSERT_THROW (reader.read (byte), nano::deserialization_error);
}

/*
 * The trying reads give the value when it is there and nothing when the stream runs out, without throwing or taking anything
 */
TEST (stream_reader, try_read)
{
	// A byte, a 16-bit integer in big-endian order, and one byte left over
	std::vector<uint8_t> const bytes{ 0xab, 0x01, 0x02, 0xcd };
	nano::stream_reader reader{ bytes };
	ASSERT_EQ (std::optional<uint8_t>{ 0xab }, reader.try_read<uint8_t> ());
	ASSERT_EQ (std::optional<uint16_t>{ 0x0102 }, reader.try_read<uint16_t> (std::endian::big));

	// One byte is too little for an integer or an array of two, and stays in the stream
	ASSERT_EQ (std::nullopt, reader.try_read<uint16_t> (std::endian::big));
	ASSERT_EQ (std::nullopt, (reader.try_read<std::array<uint8_t, 2>> ()));
	ASSERT_EQ (1, reader.remaining ());
	ASSERT_EQ (std::optional<uint8_t>{ 0xcd }, reader.try_read<uint8_t> ());

	// At the end there is nothing to give
	ASSERT_EQ (std::nullopt, reader.try_read<uint8_t> ());

	// An enum class wider than a byte and a number type come the same way, and one byte short of either gives nothing
	auto const more = nano::test::from_hex ("5243" + std::string (64, '7') + "52");
	nano::stream_reader more_reader{ more };
	ASSERT_EQ (std::optional<nano::network_type>{ nano::network_type::nano_live_network }, more_reader.try_read<nano::network_type> (std::endian::big));
	ASSERT_EQ (std::optional<nano::block_hash>{ nano::block_hash{ std::string (64, '7') } }, more_reader.try_read<nano::block_hash> ());
	ASSERT_EQ (std::nullopt, more_reader.try_read<nano::network_type> (std::endian::big));
	ASSERT_EQ (std::nullopt, more_reader.try_read<nano::block_hash> ());
	ASSERT_EQ (1, more_reader.remaining ());
}

/*
 * The reader knows how much is left from the start, and asking whether it is at its end reads nothing
 */
TEST (stream_reader, remaining)
{
	// Four bytes, counted before anything was read
	std::vector<uint8_t> const bytes{ 1, 2, 3, 4 };
	nano::stream_reader reader{ bytes };
	ASSERT_EQ (4, reader.remaining ());
	ASSERT_FALSE (reader.at_end ());

	// Asking again changes nothing, the first byte is still the next one
	ASSERT_FALSE (reader.at_end ());
	uint8_t byte{ 0 };
	reader.read (byte);
	ASSERT_EQ (1, byte);
	ASSERT_EQ (3, reader.remaining ());

	// The end comes with the last byte
	std::array<uint8_t, 3> rest{};
	reader.read (rest);
	ASSERT_EQ (0, reader.remaining ());
	ASSERT_TRUE (reader.at_end ());
}

/*
 * A span without bytes is a stream at its end, whether it points nowhere or at an empty range
 */
TEST (stream_reader, no_bytes)
{
	// A span that points nowhere
	nano::stream_reader null_reader{ std::span<uint8_t const>{} };
	ASSERT_TRUE (null_reader.at_end ());
	ASSERT_EQ (0, null_reader.remaining ());
	ASSERT_EQ (std::nullopt, null_reader.try_read<uint8_t> ());
	uint8_t byte{ 0 };
	ASSERT_THROW (null_reader.read (byte), nano::deserialization_error);

	// An empty vector
	std::vector<uint8_t> const empty;
	nano::stream_reader empty_reader{ empty };
	ASSERT_TRUE (empty_reader.at_end ());
	ASSERT_EQ (std::nullopt, empty_reader.try_read<uint8_t> ());

	// A run of no bytes can still be read from either
	ASSERT_TRUE (null_reader.read_bytes (0).empty ());
	ASSERT_TRUE (empty_reader.read_bytes (0).empty ());
}

/*
 * A run of bytes comes out at the length asked for, a run of none takes nothing, and a length the stream does not hold is refused before any memory is taken for it
 */
TEST (stream_reader, read_bytes)
{
	// Five bytes, read as a run of two and a run of three
	std::vector<uint8_t> const bytes{ 1, 2, 3, 4, 5 };
	nano::stream_reader reader{ bytes };
	ASSERT_EQ ((std::vector<uint8_t>{ 1, 2 }), reader.read_bytes (2));

	// A run of no bytes takes nothing
	ASSERT_TRUE (reader.read_bytes (0).empty ());
	ASSERT_EQ (3, reader.remaining ());

	// A length far past what any machine could allocate throws like any read past the end, and takes nothing
	ASSERT_THROW ((void)reader.read_bytes (std::numeric_limits<std::size_t>::max ()), nano::deserialization_error);
	ASSERT_THROW ((void)reader.read_bytes (4), nano::deserialization_error);
	ASSERT_EQ (3, reader.remaining ());
	ASSERT_EQ ((std::vector<uint8_t>{ 3, 4, 5 }), reader.read_bytes (3));
	ASSERT_TRUE (reader.at_end ());
}

/*
 * What has no single form as bytes is refused at compile time: an integer wider than a byte without a byte order, a plain enum, a bool, an empty array, and an object that is more than an array of bytes
 */
TEST (stream_reader, integer_needs_byte_order)
{
	// Bytes, arrays of bytes and number types come alone, and a byte order means nothing to them
	ASSERT_TRUE ((reads_alone<nano::stream_reader, uint8_t>));
	ASSERT_TRUE ((reads_alone<nano::stream_reader, nano::block_type>));
	ASSERT_TRUE ((reads_alone<nano::stream_reader, std::array<uint8_t, 16>>));
	ASSERT_TRUE ((reads_alone<nano::stream_reader, std::array<char, 64>>));
	ASSERT_TRUE ((reads_alone<nano::stream_reader, nano::account>));
	ASSERT_TRUE ((reads_alone<nano::stream_reader, nano::amount>));
	ASSERT_TRUE ((reads_alone<nano::stream_reader, nano::signature>));
	ASSERT_FALSE ((reads_ordered<nano::stream_reader, uint8_t>));
	ASSERT_FALSE ((reads_ordered<nano::stream_reader, nano::account>));

	// An integer or enum class wider than a byte comes only with its order
	ASSERT_FALSE ((reads_alone<nano::stream_reader, uint16_t>));
	ASSERT_FALSE ((reads_alone<nano::stream_reader, uint32_t>));
	ASSERT_FALSE ((reads_alone<nano::stream_reader, uint64_t>));
	ASSERT_FALSE ((reads_alone<nano::stream_reader, int64_t>));
	ASSERT_FALSE ((reads_alone<nano::stream_reader, nano::network_type>));
	ASSERT_TRUE ((reads_ordered<nano::stream_reader, uint16_t>));
	ASSERT_TRUE ((reads_ordered<nano::stream_reader, uint32_t>));
	ASSERT_TRUE ((reads_ordered<nano::stream_reader, uint64_t>));
	ASSERT_TRUE ((reads_ordered<nano::stream_reader, int64_t>));
	ASSERT_TRUE ((reads_ordered<nano::stream_reader, nano::network_type>));

	// A plain enum does not come at any width, with an order or without one
	ASSERT_FALSE ((reads_alone<nano::stream_reader, plain_byte>));
	ASSERT_FALSE ((reads_alone<nano::stream_reader, plain_field>));
	ASSERT_FALSE ((reads_ordered<nano::stream_reader, plain_field>));
	ASSERT_FALSE ((reads_ordered<nano::stream_reader, plain_unfixed>));
	ASSERT_FALSE ((tries_ordered<nano::stream_reader, plain_unfixed>));

	// The trying reads follow the same rule
	ASSERT_TRUE ((tries_alone<nano::stream_reader, uint8_t>));
	ASSERT_TRUE ((tries_alone<nano::stream_reader, nano::block_hash>));
	ASSERT_FALSE ((tries_alone<nano::stream_reader, uint64_t>));
	ASSERT_TRUE ((tries_ordered<nano::stream_reader, uint64_t>));
	ASSERT_FALSE ((tries_ordered<nano::stream_reader, uint8_t>));

	// A bool does not come at all, nor an enum class over one
	ASSERT_FALSE ((reads_alone<nano::stream_reader, bool>));
	ASSERT_FALSE ((reads_ordered<nano::stream_reader, bool>));
	ASSERT_FALSE ((reads_alone<nano::stream_reader, bool_flag>));
	ASSERT_FALSE ((tries_alone<nano::stream_reader, bool_flag>));

	// Neither does the memory of a struct, even one with a bytes member that is a reference or static, nor an array of anything wider than bytes, nor an empty array, whose object still takes a byte
	ASSERT_FALSE ((reads_alone<nano::stream_reader, padded>));
	ASSERT_FALSE ((reads_alone<nano::stream_reader, bytes_reference>));
	ASSERT_FALSE ((reads_alone<nano::stream_reader, bytes_static>));
	ASSERT_FALSE ((reads_alone<nano::stream_reader, nano::endpoint_key>));
	ASSERT_FALSE ((reads_alone<nano::stream_reader, std::array<uint16_t, 4>>));
	ASSERT_FALSE ((reads_alone<nano::stream_reader, std::array<uint8_t, 0>>));
	ASSERT_FALSE ((tries_alone<nano::stream_reader, std::array<uint8_t, 0>>));

	// A reader cannot be written to
	ASSERT_FALSE ((writes<nano::stream_reader>));
}

/*
 * try_deserialize gives the value its constructor reads, built in place with the arguments passed on, and leaves the bytes after it unread
 * Bytes cut short anywhere give nothing, and so does a value refused by a nested part
 */
TEST (stream_reader, try_deserialize)
{
	// A number of 0x0102, a part of 3 and one byte more
	std::vector<uint8_t> const bytes{ 1, 2, 3, 4 };
	nano::stream_reader reader{ bytes };
	auto const value = nano::try_deserialize<parsed_value> (reader, /* base */ 0x1000);
	ASSERT_TRUE (value.has_value ());
	ASSERT_EQ (0x1102, value.value ().number);
	ASSERT_EQ (3, value.value ().part.value);
	ASSERT_EQ (1, reader.remaining ());

	// Every length short of the three bytes ends inside the number or ahead of the part
	for (std::size_t length = 0; length < 3; ++length)
	{
		nano::stream_reader cut{ std::span{ bytes }.first (length) };
		ASSERT_FALSE (nano::try_deserialize<parsed_value> (cut, /* base */ 0).has_value ()) << length;
	}

	// All the bytes are there, but the part refuses its zero
	std::vector<uint8_t> const refused{ 1, 2, 0 };
	nano::stream_reader refusing{ refused };
	ASSERT_FALSE (nano::try_deserialize<parsed_value> (refusing, /* base */ 0).has_value ());
}

/*
 * Only bytes that do not parse count as such: any other exception, a std::runtime_error among them, leaves try_deserialize as it came, so a defect in a parser is not taken for bad input
 */
TEST (stream_reader, try_deserialize_other_exception)
{
	// The constructor fails before it reads anything
	std::vector<uint8_t> const bytes{ 1, 2, 3 };
	nano::stream_reader reader{ bytes };
	ASSERT_THROW ((void)nano::try_deserialize<broken_value> (reader), std::runtime_error);

	// The two failures share no base but std::exception, so a catch for one never takes the other
	ASSERT_FALSE ((std::is_base_of_v<std::runtime_error, nano::deserialization_error>));
}
