#include <nano/lib/blake2b.hpp>

#include <gtest/gtest.h>

#include <boost/algorithm/hex.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <string>

namespace
{
// Bytes as uppercase hex, the form digests are published in
std::string to_hex (std::span<uint8_t const> bytes)
{
	std::string result;
	boost::algorithm::hex (bytes.begin (), bytes.end (), std::back_inserter (result));
	return result;
}
}

/*
 * The 64-byte digest of "abc" is the one RFC 7693, the BLAKE2 specification, gives in its appendix
 */
TEST (blake2b, rfc_7693_example)
{
	// The three characters of the text, without a terminator
	auto const digest = nano::blake2b<64>{}.update ("abc").final ();

	// The digest the RFC gives
	ASSERT_EQ ("BA80A53F981C4D0D6A2797B69F12F6E94C212F14685AC4B74B12BB6FDBFFA2D17D87C5392AAB792DC252D5DE4533CC9518D38AA8DBF1925AB92386EDD4009923", to_hex (digest));
}

/*
 * The digest size is part of the hash function: the 32-byte digest of "abc" has a value of its own, not the first half of the 64-byte digest
 */
TEST (blake2b, size_defines_function)
{
	// Digests of the same text at both sizes
	auto const digest32 = nano::blake2b<32>{}.update ("abc").final ();
	auto const digest64 = nano::blake2b<64>{}.update ("abc").final ();

	// The 32-byte digest computed outside the node
	ASSERT_EQ ("BDDD813C634239723171EF3FEE98579B94964E3BB1CB3E427262C8C068D52319", to_hex (digest32));

	// It is not a prefix of the 64-byte digest
	ASSERT_FALSE (std::ranges::equal (digest32, std::span{ digest64 }.first<32> ()));
}

/*
 * Updates concatenate: an input fed in pieces, as bytes or as text, hashes like the whole of it fed at once
 */
TEST (blake2b, updates_concatenate)
{
	// The whole input at once, as bytes
	std::array<uint8_t, 3> const bytes{ 'a', 'b', 'c' };
	auto const whole = nano::blake2b<32>{}.update (bytes).final ();

	// The same input in two pieces, the first as text and the rest as bytes
	auto const pieces = nano::blake2b<32>{}
						.update ("a")
						.update (std::span{ bytes }.subspan (1))
						.final ();
	ASSERT_EQ (whole, pieces);

	// The same characters as text
	auto const text = nano::blake2b<32>{}.update ("abc").final ();
	ASSERT_EQ (whole, text);
}

/*
 * An integer goes in as its bytes in the order the caller names, so one value hashes differently in little-endian and big-endian order
 */
TEST (blake2b, integer_byte_order)
{
	// 0x0102 in little-endian order hashes as the bytes 02 01
	auto const little = nano::blake2b<32>{}.update (uint16_t{ 0x0102 }, std::endian::little).final ();
	auto const little_bytes = nano::blake2b<32>{}.update (std::array<uint8_t, 2>{ 0x02, 0x01 }).final ();
	ASSERT_EQ (little_bytes, little);

	// In big-endian order it hashes as the bytes 01 02
	auto const big = nano::blake2b<32>{}.update (uint16_t{ 0x0102 }, std::endian::big).final ();
	auto const big_bytes = nano::blake2b<32>{}.update (std::array<uint8_t, 2>{ 0x01, 0x02 }).final ();
	ASSERT_EQ (big_bytes, big);
	ASSERT_NE (little, big);

	// A 64-bit value goes in as all eight of its bytes
	auto const wide = nano::blake2b<32>{}.update (uint64_t{ 0x7b42'a00e'e91d'5810 }, std::endian::little).final ();
	auto const wide_bytes = nano::blake2b<32>{}.update (std::array<uint8_t, 8>{ 0x10, 0x58, 0x1d, 0xe9, 0x0e, 0xa0, 0x42, 0x7b }).final ();
	ASSERT_EQ (wide_bytes, wide);
}

/*
 * The integer form of a digest reads its bytes in the order the caller names, a digest shorter than the integer filling its low bytes
 */
TEST (blake2b, integer_digest)
{
	// The 8-byte digest of "abc" is D8BB14D833D59559, read in either order
	ASSERT_EQ (0x5995'd533'd814'bbd8ULL, nano::blake2b<8>{}.update ("abc").final<uint64_t> (std::endian::little));
	ASSERT_EQ (0xd8bb'14d8'33d5'9559ULL, nano::blake2b<8>{}.update ("abc").final<uint64_t> (std::endian::big));

	// The 5-byte digest of "abc" is 44229FC0EF, read in either order
	ASSERT_EQ (0x00ef'c09f'2244ULL, nano::blake2b<5>{}.update ("abc").final<uint64_t> (std::endian::little));
	ASSERT_EQ (0x0044'229f'c0efULL, nano::blake2b<5>{}.update ("abc").final<uint64_t> (std::endian::big));
}

/*
 * Wiping zeroes the whole state, which holds what was hashed
 */
TEST (blake2b, wipe)
{
	// A hash over secret input, its state anything but zero
	nano::blake2b<32> hasher;
	hasher.update ("secret");
	auto const state = std::as_bytes (std::span{ &hasher, 1 });
	std::array<std::byte, sizeof (hasher)> const zeros{};
	ASSERT_FALSE (std::ranges::equal (state, zeros));

	// Wiping leaves no byte of it
	hasher.wipe ();
	ASSERT_TRUE (std::ranges::equal (state, zeros));
}
