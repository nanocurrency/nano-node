#pragma once

#include <nano/crypto/blake2/blake2.h>
#include <nano/crypto_lib/secure_memory.hpp>
#include <nano/lib/assert.hpp>

#include <boost/endian/conversion.hpp>

#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace nano
{
// An unsigned integer that can be hashed or read from a digest; bool is left out, since a digest byte is rarely a valid one
template <typename T>
concept blake2b_integer = std::unsigned_integral<T> && !std::same_as<T, bool>;

/*
 * Incremental BLAKE2b with a digest of Size bytes
 * BLAKE2b mixes the digest size into its initial state, so each size is its own hash function: a 32-byte digest is not a prefix of the 64-byte one
 */
template <std::size_t Size>
class blake2b
{
public:
	static_assert (Size >= 1 && Size <= BLAKE2B_OUTBYTES, "blake2b digests are 1 to 64 bytes");

	blake2b () noexcept;

	// Adds bytes to the hash
	blake2b & update (std::span<uint8_t const> bytes) noexcept;
	// Adds the characters of a text, without a terminator
	blake2b & update (std::string_view text) noexcept;
	// Adds an integer as its bytes in the given order
	template <nano::blake2b_integer T>
	blake2b & update (T value, std::endian order) noexcept;
	// Refuses an integer without a byte order, a literal zero included, which would otherwise pass as a null text
	template <std::integral T>
	blake2b & update (T value) = delete;

	// Finishes the hash and returns the digest; a hash can be finished once, and not after a wipe
	[[nodiscard]] std::array<uint8_t, Size> final () noexcept;
	// Finishes the hash and returns the digest read as an integer in the given order
	template <nano::blake2b_integer T>
	[[nodiscard]] T final (std::endian order) noexcept;
	// Finishes the hash and writes the digest in place; for a secret digest, which must not pass through a temporary copy
	void final (std::span<uint8_t, Size> digest) noexcept;

	// Zeroes the state once a hash over secret input is finished
	void wipe () noexcept;

private:
	blake2b_state state;
};
}

template <std::size_t Size>
nano::blake2b<Size>::blake2b () noexcept
{
	// Cannot fail, the static_assert keeps the size in range
	::blake2b_init (&state, Size);
}

template <std::size_t Size>
nano::blake2b<Size> & nano::blake2b<Size>::update (std::span<uint8_t const> bytes) noexcept
{
	// Cannot fail, both implementations always return 0
	::blake2b_update (&state, bytes.data (), bytes.size ());
	return *this;
}

template <std::size_t Size>
nano::blake2b<Size> & nano::blake2b<Size>::update (std::string_view text) noexcept
{
	::blake2b_update (&state, text.data (), text.size ());
	return *this;
}

template <std::size_t Size>
template <nano::blake2b_integer T>
nano::blake2b<Size> & nano::blake2b<Size>::update (T value, std::endian order) noexcept
{
	auto const ordered = order == std::endian::big ? boost::endian::native_to_big (value) : boost::endian::native_to_little (value);
	return update (std::bit_cast<std::array<uint8_t, sizeof (T)>> (ordered));
}

template <std::size_t Size>
std::array<uint8_t, Size> nano::blake2b<Size>::final () noexcept
{
	std::array<uint8_t, Size> digest;
	final (digest);
	return digest;
}

template <std::size_t Size>
template <nano::blake2b_integer T>
T nano::blake2b<Size>::final (std::endian order) noexcept
{
	static_assert (Size <= sizeof (T), "digest does not fit the integer");
	auto const digest = final ();
	return order == std::endian::big ? boost::endian::endian_load<T, Size, boost::endian::order::big> (digest.data ()) : boost::endian::endian_load<T, Size, boost::endian::order::little> (digest.data ());
}

template <std::size_t Size>
void nano::blake2b<Size>::final (std::span<uint8_t, Size> digest) noexcept
{
	// A wiped state has no digest size, and finishing it would succeed without writing a digest
	release_assert (state.outlen == Size, "blake2b hash used after wipe");

	auto const status = ::blake2b_final (&state, digest.data (), digest.size ());
	release_assert (status == 0, "blake2b hash finished twice");
}

template <std::size_t Size>
void nano::blake2b<Size>::wipe () noexcept
{
	nano::secure_wipe_memory (&state, sizeof (state));
}
