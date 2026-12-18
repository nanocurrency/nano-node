#include <nano/lib/numbers.hpp>

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>

/** Fuzz decimal, hex and account parsing */
void fuzz_bignum_parsers (uint8_t const * Data, size_t Size)
{
	try
	{
		auto data (std::string (reinterpret_cast<char *> (const_cast<uint8_t *> (Data)), Size));
		nano::uint128_union u128;
		u128.decode_dec (data);
		u128.decode_hex (data);

		nano::uint256_union u256;
		u256.decode_dec (data);
		u256.decode_hex (data);

		nano::uint512_union u512;
		u512.decode_hex (data);

		nano::public_key pkey;
		pkey.decode_account (data);

		uint64_t out;
		nano::from_string_hex (data, out);
	}
	catch (std::out_of_range const &)
	{
	}
}

/** Fuzzer entry point */
extern "C" int LLVMFuzzerTestOneInput (uint8_t const * Data, size_t Size)
{
	fuzz_bignum_parsers (Data, Size);
	return 0;
}
