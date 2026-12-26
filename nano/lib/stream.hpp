#pragma once

#include <nano/lib/char_traits.hpp>

#include <boost/endian/conversion.hpp>
#include <boost/iostreams/device/array.hpp>
#include <boost/iostreams/device/back_inserter.hpp>
#include <boost/iostreams/stream_buffer.hpp>

#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

namespace nano
{
// An enum class over an integer; a plain enum is left out, since one without a fixed underlying type cannot hold every value its bytes can, and so is one over bool
template <typename T>
concept stream_enum = std::is_enum_v<T> && !std::is_convertible_v<T, std::underlying_type_t<T>> && !std::same_as<std::underlying_type_t<T>, bool>;

// A value one byte wide, which reads the same on every CPU; bool is left out, since a byte off the wire is rarely a valid one
template <typename T>
concept stream_byte = sizeof (T) == 1 && !std::same_as<T, bool> && (std::integral<T> || nano::stream_enum<T>);

// Whether a type is a std::array of one or more single bytes; an empty array is left out, since its object is not empty
template <typename T>
constexpr bool is_byte_array = false;
template <typename Byte, std::size_t Size>
constexpr bool is_byte_array<std::array<Byte, Size>> = Size > 0 && nano::stream_byte<Byte>;

// A number type that is nothing but its `bytes` member, a std::array of bytes as large as the object; a reference or static member is left out
template <typename T>
concept stream_number = std::is_member_object_pointer_v<decltype (&T::bytes)> && std::same_as<decltype (T::bytes), std::array<uint8_t, sizeof (T)>>;

// A value that is nothing but its bytes: a single byte, a non-empty std::array of them, or a number type
template <typename T>
concept stream_bytes = nano::stream_byte<T> || nano::is_byte_array<T> || nano::stream_number<T>;

// An integer or enum class wider than a byte, which has no bytes of its own until a byte order is named
template <typename T>
concept stream_integer = sizeof (T) > 1 && (std::integral<T> || nano::stream_enum<T>);

/*
 * Serializes values into a vector of bytes
 * Bytes go as they are and an integer goes in the byte order its call names; nothing else can be written
 */
class stream_writer final
{
public:
	stream_writer ();
	stream_writer (stream_writer const &) = delete;
	stream_writer & operator= (stream_writer const &) = delete;

	// Makes room for a known number of bytes ahead of writing them
	void reserve (std::size_t size);

	// Writes a byte, an array of bytes or a number type as it is
	template <nano::stream_bytes T>
	stream_writer & write (T const & value);
	// Writes an integer as its bytes in the given order
	template <nano::stream_integer T>
	stream_writer & write (T value, std::endian order);
	// Refuses an integer wider than a byte without a byte order
	template <nano::stream_integer T>
	stream_writer & write (T value) = delete;
	// Writes a run of bytes
	stream_writer & write (std::span<uint8_t const> bytes);

	// Hands over the bytes written so far and starts over empty; throws std::runtime_error if the bytes still buffered cannot be appended
	[[nodiscard]] std::vector<uint8_t> release ();

private:
	std::vector<uint8_t> written;
	boost::iostreams::stream_buffer<boost::iostreams::back_insert_device<std::vector<uint8_t>>, uint8_char_traits> buffer;
};

/*
 * Thrown when bytes do not parse: by a stream_reader asked for more than is left, and by a deserialize function that refuses a value it read
 * Only the functions a parse starts from catch it, such as try_deserialize; a deserialize function lets it through and leaves its object half read
 * A throw costs far more than a parse, so a peer must not get to cause one after another: whoever takes bytes from a peer stops after the first that do not parse, the way tcp_server ends the connection
 */
class deserialization_error final : public std::exception
{
};

/*
 * Parses values out of a span of bytes
 * Bytes come as they are and an integer comes in the byte order its call names
 */
class stream_reader final
{
public:
	// Reads the given bytes, which must outlive the reader; a null or empty span is a stream at its end
	explicit stream_reader (std::span<uint8_t const> bytes);
	stream_reader (stream_reader const &) = delete;
	stream_reader & operator= (stream_reader const &) = delete;

	// Reads a byte, an array of bytes or a number type
	// @throws nano::deserialization_error
	template <nano::stream_bytes T>
	stream_reader & read (T & value);
	// Reads an integer from its bytes in the given order
	// @throws nano::deserialization_error
	template <nano::stream_integer T>
	stream_reader & read (T & value, std::endian order);
	// Refuses an integer wider than a byte without a byte order
	template <nano::stream_integer T>
	stream_reader & read (T & value) = delete;
	// Reads a run of bytes of the given length, which is checked against what is left before anything is allocated
	// @throws nano::deserialization_error
	[[nodiscard]] std::vector<uint8_t> read_bytes (std::size_t size);

	// The same reads, giving nothing where the others throw
	template <nano::stream_bytes T>
	[[nodiscard]] std::optional<T> try_read ();
	template <nano::stream_integer T>
	[[nodiscard]] std::optional<T> try_read (std::endian order);

	// Bytes not read yet
	[[nodiscard]] std::size_t remaining ();
	// Whether every byte has been read; reads nothing itself
	[[nodiscard]] bool at_end ();

private:
	// Copies the next bytes out
	// @throws nano::deserialization_error
	void copy (std::span<uint8_t> target);

	boost::iostreams::stream_buffer<boost::iostreams::basic_array_source<uint8_t>, uint8_char_traits> buffer;
};

// Builds a T with its constructor from the stream and the arguments, giving nothing where that throws deserialization_error; any other exception passes through
template <typename T, typename... Args>
[[nodiscard]] std::optional<T> try_deserialize (stream_reader &, Args &&...);
}

template <nano::stream_bytes T>
nano::stream_writer & nano::stream_writer::write (T const & value)
{
	// A number type goes as its bytes member, anything else as the bytes it is
	if constexpr (nano::stream_number<T>)
	{
		return write (value.bytes);
	}
	else
	{
		return write (std::span<uint8_t const>{ reinterpret_cast<uint8_t const *> (&value), sizeof (value) });
	}
}

template <nano::stream_integer T>
nano::stream_writer & nano::stream_writer::write (T value, std::endian order)
{
	auto const ordered = order == std::endian::big ? boost::endian::native_to_big (value) : boost::endian::native_to_little (value);
	return write (std::bit_cast<std::array<uint8_t, sizeof (T)>> (ordered));
}

template <nano::stream_bytes T>
nano::stream_reader & nano::stream_reader::read (T & value)
{
	// A number type comes as its bytes member, anything else as the bytes it is
	if constexpr (nano::stream_number<T>)
	{
		return read (value.bytes);
	}
	else
	{
		copy (std::span<uint8_t>{ reinterpret_cast<uint8_t *> (&value), sizeof (value) });
		return *this;
	}
}

template <nano::stream_integer T>
nano::stream_reader & nano::stream_reader::read (T & value, std::endian order)
{
	std::array<uint8_t, sizeof (T)> bytes;
	read (bytes);
	auto const ordered = std::bit_cast<T> (bytes);
	value = order == std::endian::big ? boost::endian::big_to_native (ordered) : boost::endian::little_to_native (ordered);
	return *this;
}

template <nano::stream_bytes T>
std::optional<T> nano::stream_reader::try_read ()
{
	if (sizeof (T) > remaining ())
	{
		return std::nullopt;
	}
	T value;
	read (value);
	return value;
}

template <nano::stream_integer T>
std::optional<T> nano::stream_reader::try_read (std::endian order)
{
	if (sizeof (T) > remaining ())
	{
		return std::nullopt;
	}
	T value;
	read (value, order);
	return value;
}

template <typename T, typename... Args>
std::optional<T> nano::try_deserialize (nano::stream_reader & stream, Args &&... args)
{
	try
	{
		return std::optional<T> (std::in_place, stream, std::forward<Args> (args)...);
	}
	catch (nano::deserialization_error const &)
	{
		// The bytes were cut short or refused
	}
	return std::nullopt;
}
