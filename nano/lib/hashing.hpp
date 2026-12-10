#pragma once

#include <cstdint>
#include <source_location>
#include <string_view>

namespace nano
{
// Spreads a 64-bit value over the whole range, the finalizer of splitmix64: a bijection in which every output bit depends on every input bit, so values that differ in a few bits fall into different buckets
constexpr uint64_t mix64 (uint64_t value)
{
	value ^= value >> 30;
	value *= 0xbf58476d1ce4e5b9ULL;
	value ^= value >> 27;
	value *= 0x94d049bb133111ebULL;
	value ^= value >> 31;
	return value;
}

// Hash of an address for picking a bucket; addresses of objects allocated one after another share their low bits and differ in few others, so the address is mixed first
inline uint64_t pointer_hash (void const * pointer)
{
	return mix64 (reinterpret_cast<uintptr_t> (pointer));
}

// FNV-1a hash of a text, which can be taken while compiling; its low bits mix poorly for short texts, so mix it before picking a bucket
constexpr uint64_t fnv1a (std::string_view text)
{
	uint64_t hash = 0xcbf29ce484222325ULL;
	for (auto const character : text)
	{
		hash ^= static_cast<uint8_t> (character);
		hash *= 0x100000001b3ULL;
	}
	return hash;
}

// Hash of a place in the source, from its file, line and column, which can be taken while compiling
constexpr uint64_t location_hash (std::source_location const & location)
{
	auto const file = fnv1a (location.file_name ());
	auto const position = (uint64_t{ location.line () } << 32) | location.column ();
	return mix64 (file ^ mix64 (position));
}
}
