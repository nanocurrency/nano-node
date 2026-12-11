#include <nano/lib/assert.hpp>
#include <nano/lib/stream.hpp>

#include <stdexcept>
#include <utility>

namespace
{
// What a reader over a null span reads instead, since Boost's source refuses to read through a null pointer
uint8_t const no_bytes{ 0 };
}

/*
 * stream_writer
 */

nano::stream_writer::stream_writer () :
	buffer{ written }
{
}

void nano::stream_writer::reserve (std::size_t size)
{
	written.reserve (size);
}

nano::stream_writer & nano::stream_writer::write (std::span<uint8_t const> bytes)
{
	[[maybe_unused]] auto const count = buffer.sputn (bytes.data (), static_cast<std::streamsize> (bytes.size ()));
	debug_assert (static_cast<std::size_t> (count) == bytes.size ());
	return *this;
}

std::vector<uint8_t> nano::stream_writer::release ()
{
	// The buffer holds back what it has not appended to the vector yet, and reports a failed append only through the result
	if (buffer.pubsync () != 0)
	{
		throw std::runtime_error ("Failed to append the written bytes");
	}
	return std::exchange (written, {});
}

/*
 * stream_reader
 */

nano::stream_reader::stream_reader (std::span<uint8_t const> bytes) :
	buffer{ bytes.data () != nullptr ? bytes.data () : &no_bytes, bytes.size () }
{
	// The buffer knows how much it holds only once something was asked of it, and a peek is enough
	buffer.sgetc ();
}

std::vector<uint8_t> nano::stream_reader::read_bytes (std::size_t size)
{
	if (size > remaining ())
	{
		throw std::runtime_error ("Failed to read this number of bytes");
	}
	std::vector<uint8_t> result (size);
	copy (result);
	return result;
}

std::size_t nano::stream_reader::remaining ()
{
	return static_cast<std::size_t> (buffer.in_avail ());
}

bool nano::stream_reader::at_end ()
{
	return remaining () == 0;
}

void nano::stream_reader::copy (std::span<uint8_t> target)
{
	if (target.size () > remaining ())
	{
		throw std::runtime_error ("Failed to read type");
	}
	[[maybe_unused]] auto const count = buffer.sgetn (target.data (), static_cast<std::streamsize> (target.size ()));
	debug_assert (static_cast<std::size_t> (count) == target.size ());
}
