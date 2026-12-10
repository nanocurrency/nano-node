#include <nano/lib/hashing.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <map>
#include <set>
#include <source_location>

/*
 * The mix is the finalizer of splitmix64, pinned by reference values so that a change to it is a deliberate one.
 */
TEST (hashing, mix64_reference)
{
	ASSERT_EQ (0x0ULL, nano::mix64 (0));
	ASSERT_EQ (0x5692161d100b05e5ULL, nano::mix64 (1));
	ASSERT_EQ (0xdbd238973a2b148aULL, nano::mix64 (2));
	ASSERT_EQ (0xe220a8397b1dcdafULL, nano::mix64 (0x9e3779b97f4a7c15ULL));
	ASSERT_EQ (0xb4d055fcf2cbbd7bULL, nano::mix64 (0xffffffffffffffffULL));
}

/*
 * The mix is a bijection: distinct inputs, even ones a single bit apart, never collide.
 */
TEST (hashing, mix64_distinct)
{
	std::set<uint64_t> inputs;
	for (uint64_t value = 0; value < 4096; ++value)
	{
		inputs.insert (value);
	}
	for (unsigned bit = 0; bit < 64; ++bit)
	{
		inputs.insert (uint64_t{ 1 } << bit);
	}

	std::set<uint64_t> outputs;
	for (auto value : inputs)
	{
		outputs.insert (nano::mix64 (value));
	}
	ASSERT_EQ (inputs.size (), outputs.size ());
}

/*
 * Addresses of objects allocated one after another share their low bits and differ in few others.
 * Hashed, they spread over any small number of buckets, where the raw address leaves whole buckets empty.
 */
TEST (hashing, pointer_hash_spreads_addresses)
{
	constexpr size_t count = 256;
	for (uintptr_t stride : { uintptr_t{ 16 }, uintptr_t{ 64 }, uintptr_t{ 4096 } })
	{
		for (size_t buckets = 2; buckets <= 6; ++buckets)
		{
			std::map<uint64_t, size_t> raw;
			std::map<uint64_t, size_t> hashed;
			for (size_t i = 0; i < count; ++i)
			{
				auto const address = uintptr_t{ 0x10000000 } + i * stride;
				++raw[address % buckets];
				++hashed[nano::pointer_hash (reinterpret_cast<void const *> (address)) % buckets];
			}

			// Every bucket gets between half and one and a half times its share
			ASSERT_EQ (buckets, hashed.size ()) << "stride " << stride << " buckets " << buckets;
			for (auto const & [bucket, size] : hashed)
			{
				ASSERT_GE (size, count / buckets / 2) << "stride " << stride << " buckets " << buckets << " bucket " << bucket;
				ASSERT_LE (size, count / buckets * 3 / 2) << "stride " << stride << " buckets " << buckets << " bucket " << bucket;
			}

			// The raw address never reaches every bucket of an even count, since the stride is even
			if (buckets % 2 == 0)
			{
				ASSERT_LT (raw.size (), buckets) << "stride " << stride << " buckets " << buckets;
			}
		}
	}
}

/*
 * The pointer hash is the mix of the address, with the null pointer at zero.
 */
TEST (hashing, pointer_hash_of_address)
{
	int object{};
	ASSERT_EQ (nano::mix64 (reinterpret_cast<uintptr_t> (&object)), nano::pointer_hash (&object));
	ASSERT_EQ (0, nano::pointer_hash (nullptr));
}

/*
 * The text hash is 64-bit FNV-1a, pinned by the algorithm's published reference values, and can be taken while compiling.
 */
TEST (hashing, fnv1a_reference)
{
	// Taken while compiling
	static_assert (nano::fnv1a ("a") == 0xaf63dc4c8601ec8cULL);

	// Taken at runtime, the empty text giving the offset basis
	ASSERT_EQ (0xcbf29ce484222325ULL, nano::fnv1a (""));
	ASSERT_EQ (0xaf63dc4c8601ec8cULL, nano::fnv1a ("a"));
	ASSERT_EQ (0x85944171f73967e8ULL, nano::fnv1a ("foobar"));
}

/*
 * The location hash tells places in the source apart and gives one place the same hash every time, and it can be taken while compiling.
 */
TEST (hashing, location_hash)
{
	// Two places, hashed while compiling
	constexpr auto first = nano::location_hash (std::source_location::current ());
	constexpr auto second = nano::location_hash (std::source_location::current ());
	ASSERT_NE (first, second);

	// One place, hashed each time it is reached
	auto const place = [] () {
		return nano::location_hash (std::source_location::current ());
	};
	ASSERT_EQ (place (), place ());
}
