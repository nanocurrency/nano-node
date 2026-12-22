#include <nano/lib/balance_formatting.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/numbers_templ.hpp>
#include <nano/lib/ratios.hpp>
#include <nano/lib/stream.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/network_params.hpp>

#include <gtest/gtest.h>

#include <boost/container_hash/hash.hpp>

#include <array>
#include <numeric>
#include <sstream>
#include <thread>
#include <unordered_set>
#include <vector>

TEST (numbers, identity)
{
	ASSERT_EQ (1, nano::uint128_union (1).number ().convert_to<uint8_t> ());
	ASSERT_EQ (1, nano::uint256_union (1).number ().convert_to<uint8_t> ());
	ASSERT_EQ (1, nano::uint512_union (1).number ().convert_to<uint8_t> ());
}

namespace
{
template <typename Type>
void check_operator_less_than (Type lhs, Type rhs)
{
	ASSERT_TRUE (lhs < rhs);
	ASSERT_FALSE (rhs < lhs);
	ASSERT_FALSE (lhs < lhs);
	ASSERT_FALSE (rhs < rhs);
}

template <typename Type>
void test_operator_less_than ()
{
	using underlying_t = typename Type::underlying_type;

	// Small
	check_operator_less_than (Type{ 123 }, Type{ 124 });
	check_operator_less_than (Type{ 124 }, Type{ 125 });

	// Medium
	check_operator_less_than (Type{ std::numeric_limits<uint16_t>::max () - 1 }, Type{ std::numeric_limits<uint16_t>::max () + 1 });
	check_operator_less_than (Type{ std::numeric_limits<uint32_t>::max () - 12345678 }, Type{ std::numeric_limits<uint32_t>::max () - 123456 });

	// Large
	check_operator_less_than (Type{ std::numeric_limits<uint64_t>::max () - 555555555555 }, Type{ std::numeric_limits<uint64_t>::max () - 1 });

	// Boundary values
	check_operator_less_than (Type{ std::numeric_limits<underlying_t>::min () }, Type{ std::numeric_limits<underlying_t>::max () });
}

template <typename Type>
void check_operator_greater_than (Type lhs, Type rhs)
{
	ASSERT_TRUE (lhs > rhs);
	ASSERT_FALSE (rhs > lhs);
	ASSERT_FALSE (lhs > lhs);
	ASSERT_FALSE (rhs > rhs);
}

template <typename Type>
void test_operator_greater_than ()
{
	using underlying_t = typename Type::underlying_type;

	// Small
	check_operator_greater_than (Type{ 124 }, Type{ 123 });
	check_operator_greater_than (Type{ 125 }, Type{ 124 });

	// Medium
	check_operator_greater_than (Type{ std::numeric_limits<uint16_t>::max () + 1 }, Type{ std::numeric_limits<uint16_t>::max () - 1 });
	check_operator_greater_than (Type{ std::numeric_limits<uint32_t>::max () - 123456 }, Type{ std::numeric_limits<uint32_t>::max () - 12345678 });

	// Large
	check_operator_greater_than (Type{ std::numeric_limits<uint64_t>::max () - 1 }, Type{ std::numeric_limits<uint64_t>::max () - 555555555555 });

	// Boundary values
	check_operator_greater_than (Type{ std::numeric_limits<underlying_t>::max () }, Type{ std::numeric_limits<underlying_t>::min () });
}

template <typename Type>
void test_comparison ()
{
	test_operator_less_than<Type> ();
	test_operator_greater_than<Type> ();
}
}

TEST (numbers, comparison)
{
	test_comparison<nano::uint128_union> ();
	test_comparison<nano::uint256_union> ();
	test_comparison<nano::uint512_union> ();
	test_comparison<nano::block_hash> ();
	test_comparison<nano::public_key> ();
	test_comparison<nano::hash_or_account> ();
	test_comparison<nano::link> ();
	test_comparison<nano::root> ();
	test_comparison<nano::raw_key> ();
	test_comparison<nano::wallet_id> ();
	test_comparison<nano::qualified_root> ();
}

namespace
{
template <typename Type, template <typename> class Hash>
void test_hashing ()
{
	Hash<Type> hash;
	using underlying_t = typename Type::underlying_type;

	// Basic equality tests
	ASSERT_EQ (hash (Type{}), hash (Type{}));
	ASSERT_EQ (hash (Type{ 123 }), hash (Type{ 123 }));

	// Basic inequality tests
	ASSERT_NE (hash (Type{ 123 }), hash (Type{ 124 }));
	ASSERT_NE (hash (Type{ 0 }), hash (Type{ 1 }));

	// Boundary value tests
	constexpr auto min_val = std::numeric_limits<underlying_t>::min ();
	constexpr auto max_val = std::numeric_limits<underlying_t>::max ();

	// Min/Max tests
	ASSERT_EQ (hash (Type{ min_val }), hash (Type{ min_val }));
	ASSERT_EQ (hash (Type{ max_val }), hash (Type{ max_val }));
	ASSERT_NE (hash (Type{ min_val }), hash (Type{ max_val }));

	// Near boundary tests
	ASSERT_NE (hash (Type{ min_val }), hash (Type{ min_val + 1 }));
	ASSERT_NE (hash (Type{ max_val }), hash (Type{ max_val - 1 }));
	ASSERT_NE (hash (Type{ min_val + 1 }), hash (Type{ max_val }));
	ASSERT_NE (hash (Type{ max_val - 1 }), hash (Type{ min_val }));

	// Common value tests
	std::vector<underlying_t> common_values = {
		0, // Zero
		1, // One
		42, // Common test value
		0xFF, // Byte boundary
		0xFFFF, // Word boundary
		min_val, // Minimum
		max_val, // Maximum
		max_val / 2, // Middle value
		min_val + (max_val / 2) // Offset middle
	};

	// Test all common values against each other
	for (size_t i = 0; i < common_values.size (); ++i)
	{
		for (size_t j = i + 1; j < common_values.size (); ++j)
		{
			if (common_values[i] != common_values[j])
			{
				ASSERT_NE (hash (Type{ common_values[i] }), hash (Type{ common_values[j] }));
			}
			else
			{
				ASSERT_EQ (hash (Type{ common_values[i] }), hash (Type{ common_values[j] }));
			}
		}
	}
}
}

TEST (numbers, hashing)
{
	// Using std::hash
	test_hashing<nano::uint128_union, std::hash> ();
	test_hashing<nano::uint256_union, std::hash> ();
	test_hashing<nano::uint512_union, std::hash> ();
	test_hashing<nano::block_hash, std::hash> ();
	test_hashing<nano::public_key, std::hash> ();
	test_hashing<nano::hash_or_account, std::hash> ();
	test_hashing<nano::link, std::hash> ();
	test_hashing<nano::root, std::hash> ();
	test_hashing<nano::raw_key, std::hash> ();
	test_hashing<nano::wallet_id, std::hash> ();
	test_hashing<nano::qualified_root, std::hash> ();

	// Using boost::hash
	test_hashing<nano::uint128_union, boost::hash> ();
	test_hashing<nano::uint256_union, boost::hash> ();
	test_hashing<nano::uint512_union, boost::hash> ();
	test_hashing<nano::block_hash, boost::hash> ();
	test_hashing<nano::public_key, boost::hash> ();
	test_hashing<nano::hash_or_account, boost::hash> ();
	test_hashing<nano::link, boost::hash> ();
	test_hashing<nano::root, boost::hash> ();
	test_hashing<nano::raw_key, boost::hash> ();
	test_hashing<nano::wallet_id, boost::hash> ();
	test_hashing<nano::qualified_root, boost::hash> ();
}

TEST (numbers, uint128_union_decode_dec)
{
	nano::uint128_union value;
	std::string text ("16");
	ASSERT_FALSE (value.decode_dec (text));
	ASSERT_EQ (16, value.bytes[15]);
}

TEST (numbers, uint128_union_decode_dec_negative)
{
	nano::uint128_union value;
	std::string text ("-1");
	auto error (value.decode_dec (text));
	ASSERT_TRUE (error);
}

TEST (numbers, uint128_union_decode_dec_zero)
{
	nano::uint128_union value;
	std::string text ("0");
	ASSERT_FALSE (value.decode_dec (text));
	ASSERT_TRUE (value.is_zero ());
}

TEST (numbers, uint128_union_decode_dec_leading_zero)
{
	nano::uint128_union value;
	std::string text ("010");
	auto error (value.decode_dec (text));
	ASSERT_TRUE (error);
}

TEST (numbers, uint128_union_decode_dec_overflow)
{
	nano::uint128_union value;
	std::string text ("340282366920938463463374607431768211456");
	auto error (value.decode_dec (text));
	ASSERT_TRUE (error);
}

struct test_punct : std::moneypunct<char>
{
	pattern do_pos_format () const
	{
		return { { value, none, none, none } };
	}
	int do_frac_digits () const
	{
		return 0;
	}
	char_type do_decimal_point () const
	{
		return '+';
	}
	char_type do_thousands_sep () const
	{
		return '-';
	}
	string_type do_grouping () const
	{
		return "\3\4";
	}
};

TEST (numbers, uint128_union_format_balance)
{
	ASSERT_EQ ("0", nano::amount (nano::uint128_t ("0")).format_balance (nano::nano_ratio, 0, false));
	ASSERT_EQ ("0", nano::amount (nano::uint128_t ("0")).format_balance (nano::nano_ratio, 2, true));
	ASSERT_EQ ("340,282,366", nano::amount (nano::uint128_t ("0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF")).format_balance (nano::nano_ratio, 0, true));
	ASSERT_EQ ("340,282,366.920938463463374607431768211455", nano::amount (nano::uint128_t ("0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF")).format_balance (nano::nano_ratio, 64, true));
	ASSERT_EQ ("340,282,366,920,938,463,463,374,607,431,768,211,455", nano::amount (nano::uint128_t ("0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF")).format_balance (1, 4, true));
	ASSERT_EQ ("340,282,366", nano::amount (nano::uint128_t ("0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFE")).format_balance (nano::nano_ratio, 0, true));
	ASSERT_EQ ("340,282,366.920938463463374607431768211454", nano::amount (nano::uint128_t ("0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFE")).format_balance (nano::nano_ratio, 64, true));
	ASSERT_EQ ("340282366920938463463374607431768211454", nano::amount (nano::uint128_t ("0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFE")).format_balance (1, 4, false));
	ASSERT_EQ ("170,141,183", nano::amount (nano::uint128_t ("0x7FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFE")).format_balance (nano::nano_ratio, 0, true));
	ASSERT_EQ ("170,141,183.460469231731687303715884105726", nano::amount (nano::uint128_t ("0x7FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFE")).format_balance (nano::nano_ratio, 64, true));
	ASSERT_EQ ("170141183460469231731687303715884105726", nano::amount (nano::uint128_t ("0x7FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFE")).format_balance (1, 4, false));
	ASSERT_EQ ("1", nano::amount (nano::uint128_t ("1000000000000000000000000000000")).format_balance (nano::nano_ratio, 2, true));
	ASSERT_EQ ("1.2", nano::amount (nano::uint128_t ("1200000000000000000000000000000")).format_balance (nano::nano_ratio, 2, true));
	ASSERT_EQ ("1.23", nano::amount (nano::uint128_t ("1230000000000000000000000000000")).format_balance (nano::nano_ratio, 2, true));
	ASSERT_EQ ("1.2", nano::amount (nano::uint128_t ("1230000000000000000000000000000")).format_balance (nano::nano_ratio, 1, true));
	ASSERT_EQ ("1", nano::amount (nano::uint128_t ("1230000000000000000000000000000")).format_balance (nano::nano_ratio, 0, true));
	ASSERT_EQ ("123456789", nano::amount (nano::nano_ratio * 123456789).format_balance (nano::nano_ratio, 2, false));
	ASSERT_EQ ("123,456,789", nano::amount (nano::nano_ratio * 123456789).format_balance (nano::nano_ratio, 2, true));
	ASSERT_EQ ("0.5", nano::amount (nano::nano_ratio / 2).format_balance (nano::nano_ratio, 1, true));
	ASSERT_EQ ("< 0.01", nano::amount (1).format_balance (nano::nano_ratio, 2, true));
}

TEST (numbers, uint128_union_encode_balance)
{
	auto encode = [] (nano::uint128_t value, nano::uint128_t scale, int precision, bool group_digits) {
		std::ostringstream stream;
		nano::uint128_union{ value }.encode_balance (stream, scale, precision, group_digits);
		return stream.str ();
	};
	ASSERT_EQ ("0", encode (0, nano::nano_ratio, 0, false));
	ASSERT_EQ ("0", encode (0, nano::nano_ratio, 2, true));
	ASSERT_EQ ("340,282,366", encode (nano::uint128_t ("0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF"), nano::nano_ratio, 0, true));
	ASSERT_EQ ("1", encode (nano::uint128_t ("1000000000000000000000000000000"), nano::nano_ratio, 2, true));
	ASSERT_EQ ("1.2", encode (nano::uint128_t ("1200000000000000000000000000000"), nano::nano_ratio, 2, true));
	ASSERT_EQ ("1.23", encode (nano::uint128_t ("1230000000000000000000000000000"), nano::nano_ratio, 2, true));
	ASSERT_EQ ("1.2", encode (nano::uint128_t ("1230000000000000000000000000000"), nano::nano_ratio, 1, true));
	ASSERT_EQ ("1", encode (nano::uint128_t ("1230000000000000000000000000000"), nano::nano_ratio, 0, true));
	ASSERT_EQ ("123,456,789", encode (nano::nano_ratio * 123456789, nano::nano_ratio, 2, true));
	ASSERT_EQ ("123456789", encode (nano::nano_ratio * 123456789, nano::nano_ratio, 2, false));
	ASSERT_EQ ("< 0.01", encode (nano::nano_ratio / 1000, nano::nano_ratio, 2, true));
	ASSERT_EQ ("< 0.1", encode (nano::nano_ratio / 1000, nano::nano_ratio, 1, true));
	ASSERT_EQ ("< 1", encode (nano::nano_ratio / 1000, nano::nano_ratio, 0, true));
	ASSERT_EQ ("0.5", encode (nano::nano_ratio / 2, nano::nano_ratio, 1, true));
	ASSERT_EQ ("< 0.01", encode (1, nano::nano_ratio, 2, true));
}

TEST (numbers, uint128_union_decode_decimal)
{
	nano::amount amount;
	ASSERT_FALSE (amount.decode_dec ("340282366920938463463374607431768211455", nano::raw_ratio));
	ASSERT_EQ (std::numeric_limits<nano::uint128_t>::max (), amount.number ());
	ASSERT_TRUE (amount.decode_dec ("340282366920938463463374607431768211456", nano::raw_ratio));
	ASSERT_TRUE (amount.decode_dec ("340282366920938463463374607431768211455.1", nano::raw_ratio));
	ASSERT_TRUE (amount.decode_dec ("0.1", nano::raw_ratio));
	ASSERT_FALSE (amount.decode_dec ("1", nano::raw_ratio));
	ASSERT_EQ (1, amount.number ());
	ASSERT_FALSE (amount.decode_dec ("340282366.920938463463374607431768211454", nano::nano_ratio));
	ASSERT_EQ (std::numeric_limits<nano::uint128_t>::max () - 1, amount.number ());
	ASSERT_TRUE (amount.decode_dec ("340282366.920938463463374607431768211456", nano::nano_ratio));
	ASSERT_TRUE (amount.decode_dec ("340282367", nano::nano_ratio));
	ASSERT_FALSE (amount.decode_dec ("0.000000000000000000000001", nano::nano_ratio));
	ASSERT_EQ (1000000, amount.number ());
	ASSERT_FALSE (amount.decode_dec ("0.000000000000000000000000000001", nano::nano_ratio));
	ASSERT_EQ (1, amount.number ());
	ASSERT_TRUE (amount.decode_dec ("0.0000000000000000000000000000001", nano::nano_ratio));
	ASSERT_TRUE (amount.decode_dec (".1", nano::nano_ratio));
	ASSERT_TRUE (amount.decode_dec ("0.", nano::nano_ratio));
	ASSERT_FALSE (amount.decode_dec ("9.999999999999999999999999999999", nano::nano_ratio));
	ASSERT_EQ (nano::uint128_t ("9999999999999999999999999999999"), amount.number ());
	ASSERT_FALSE (amount.decode_dec ("170141183.460469231731687303715884105727", nano::nano_ratio));
	ASSERT_EQ (nano::uint128_t ("170141183460469231731687303715884105727"), amount.number ());
	ASSERT_FALSE (amount.decode_dec ("1230", nano::Knano_ratio));
	ASSERT_EQ (1230 * nano::Knano_ratio, amount.number ());
}

TEST (numbers, uint256_union_key_encryption)
{
	nano::keypair key1;
	nano::raw_key secret_key;
	secret_key.clear ();
	nano::uint256_union encrypted;
	encrypted.encrypt (key1.prv, secret_key, key1.pub.owords[0]);
	nano::raw_key key4;
	key4.decrypt (encrypted, secret_key, key1.pub.owords[0]);
	ASSERT_EQ (key1.prv, key4);
	auto pub (nano::pub_key (key4));
	ASSERT_EQ (key1.pub, pub);
}

TEST (numbers, uint256_union_encryption)
{
	nano::raw_key key;
	key.clear ();
	nano::raw_key number1;
	number1 = 1;
	nano::uint256_union encrypted1;
	encrypted1.encrypt (number1, key, key.owords[0]);
	nano::uint256_union encrypted2;
	encrypted2.encrypt (number1, key, key.owords[0]);
	ASSERT_EQ (encrypted1, encrypted2);
	nano::raw_key number2;
	number2.decrypt (encrypted1, key, key.owords[0]);
	ASSERT_EQ (number1, number2);
}

TEST (numbers, uint256_union_decode_empty)
{
	std::string text;
	nano::uint256_union val;
	ASSERT_TRUE (val.decode_hex (text));
}

TEST (numbers, uint256_union_parse_zero)
{
	nano::uint256_union input (nano::uint256_t (0));
	std::string text = input.to_string ();
	nano::uint256_union output;
	auto error (output.decode_hex (text));
	ASSERT_FALSE (error);
	ASSERT_EQ (input, output);
	ASSERT_TRUE (output.number ().is_zero ());
}

TEST (numbers, uint256_union_parse_zero_short)
{
	std::string text ("0");
	nano::uint256_union output;
	auto error (output.decode_hex (text));
	ASSERT_FALSE (error);
	ASSERT_TRUE (output.number ().is_zero ());
}

TEST (numbers, uint256_union_parse_one)
{
	nano::uint256_union input (nano::uint256_t (1));
	std::string text = input.to_string ();
	nano::uint256_union output;
	auto error (output.decode_hex (text));
	ASSERT_FALSE (error);
	ASSERT_EQ (input, output);
	ASSERT_EQ (1, output.number ());
}

TEST (numbers, uint256_union_parse_error_symbol)
{
	nano::uint256_union input (nano::uint256_t (1000));
	std::string text = input.to_string ();
	text[5] = '!';
	nano::uint256_union output;
	auto error (output.decode_hex (text));
	ASSERT_TRUE (error);
}

TEST (numbers, uint256_union_max_hex)
{
	nano::uint256_union input (std::numeric_limits<nano::uint256_t>::max ());
	std::string text = input.to_string ();
	nano::uint256_union output;
	auto error (output.decode_hex (text));
	ASSERT_FALSE (error);
	ASSERT_EQ (input, output);
	ASSERT_EQ (nano::uint256_t ("0xffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"), output.number ());
}

TEST (numbers, uint256_union_decode_dec)
{
	nano::uint256_union value;
	std::string text ("16");
	ASSERT_FALSE (value.decode_dec (text));
	ASSERT_EQ (16, value.bytes[31]);
}

TEST (numbers, uint256_union_max_dec)
{
	nano::uint256_union input (std::numeric_limits<nano::uint256_t>::max ());
	std::string text = input.to_string_dec ();
	nano::uint256_union output;
	auto error (output.decode_dec (text));
	ASSERT_FALSE (error);
	ASSERT_EQ (input, output);
	ASSERT_EQ (nano::uint256_t ("0xffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"), output.number ());
}

TEST (numbers, uint256_union_decode_dec_negative)
{
	nano::uint256_union value;
	std::string text ("-1");
	auto error (value.decode_dec (text));
	ASSERT_TRUE (error);
}

TEST (numbers, uint256_union_decode_dec_zero)
{
	nano::uint256_union value;
	std::string text ("0");
	ASSERT_FALSE (value.decode_dec (text));
	ASSERT_TRUE (value.is_zero ());
}

TEST (numbers, uint256_union_decode_dec_leading_zero)
{
	nano::uint256_union value;
	std::string text ("010");
	auto error (value.decode_dec (text));
	ASSERT_TRUE (error);
}

TEST (numbers, uint256_union_parse_error_overflow)
{
	nano::uint256_union input (std::numeric_limits<nano::uint256_t>::max ());
	std::string text = input.to_string ();
	text.push_back (0);
	nano::uint256_union output;
	auto error (output.decode_hex (text));
	ASSERT_TRUE (error);
}

TEST (numbers, uint256_union_big_endian_union_constructor)
{
	nano::uint256_t value1 (1);
	nano::uint256_union bytes1 (value1);
	ASSERT_EQ (1, bytes1.bytes[31]);
	nano::uint512_t value2 (1);
	nano::uint512_union bytes2 (value2);
	ASSERT_EQ (1, bytes2.bytes[63]);
}

TEST (numbers, uint256_union_big_endian_union_function)
{
	nano::uint256_union bytes1 ("FEDCBA9876543210FEDCBA9876543210FEDCBA9876543210FEDCBA9876543210");
	ASSERT_EQ (0xfe, bytes1.bytes[0x00]);
	ASSERT_EQ (0xdc, bytes1.bytes[0x01]);
	ASSERT_EQ (0xba, bytes1.bytes[0x02]);
	ASSERT_EQ (0x98, bytes1.bytes[0x03]);
	ASSERT_EQ (0x76, bytes1.bytes[0x04]);
	ASSERT_EQ (0x54, bytes1.bytes[0x05]);
	ASSERT_EQ (0x32, bytes1.bytes[0x06]);
	ASSERT_EQ (0x10, bytes1.bytes[0x07]);
	ASSERT_EQ (0xfe, bytes1.bytes[0x08]);
	ASSERT_EQ (0xdc, bytes1.bytes[0x09]);
	ASSERT_EQ (0xba, bytes1.bytes[0x0a]);
	ASSERT_EQ (0x98, bytes1.bytes[0x0b]);
	ASSERT_EQ (0x76, bytes1.bytes[0x0c]);
	ASSERT_EQ (0x54, bytes1.bytes[0x0d]);
	ASSERT_EQ (0x32, bytes1.bytes[0x0e]);
	ASSERT_EQ (0x10, bytes1.bytes[0x0f]);
	ASSERT_EQ (0xfe, bytes1.bytes[0x10]);
	ASSERT_EQ (0xdc, bytes1.bytes[0x11]);
	ASSERT_EQ (0xba, bytes1.bytes[0x12]);
	ASSERT_EQ (0x98, bytes1.bytes[0x13]);
	ASSERT_EQ (0x76, bytes1.bytes[0x14]);
	ASSERT_EQ (0x54, bytes1.bytes[0x15]);
	ASSERT_EQ (0x32, bytes1.bytes[0x16]);
	ASSERT_EQ (0x10, bytes1.bytes[0x17]);
	ASSERT_EQ (0xfe, bytes1.bytes[0x18]);
	ASSERT_EQ (0xdc, bytes1.bytes[0x19]);
	ASSERT_EQ (0xba, bytes1.bytes[0x1a]);
	ASSERT_EQ (0x98, bytes1.bytes[0x1b]);
	ASSERT_EQ (0x76, bytes1.bytes[0x1c]);
	ASSERT_EQ (0x54, bytes1.bytes[0x1d]);
	ASSERT_EQ (0x32, bytes1.bytes[0x1e]);
	ASSERT_EQ (0x10, bytes1.bytes[0x1f]);
	ASSERT_EQ ("FEDCBA9876543210FEDCBA9876543210FEDCBA9876543210FEDCBA9876543210", bytes1.to_string ());
	ASSERT_EQ (nano::uint256_t ("0xFEDCBA9876543210FEDCBA9876543210FEDCBA9876543210FEDCBA9876543210"), bytes1.number ());
	nano::uint512_union bytes2;
	bytes2.clear ();
	bytes2.bytes[63] = 1;
	ASSERT_EQ (nano::uint512_t (1), bytes2.number ());
}

TEST (numbers, uint256_union_decode_nano_variant)
{
	nano::account key;
	ASSERT_FALSE (key.decode_account ("xrb_1111111111111111111111111111111111111111111111111111hifc8npp"));
	ASSERT_FALSE (key.decode_account ("nano_1111111111111111111111111111111111111111111111111111hifc8npp"));
}

/**
 * It used to be the case that when the address was wrong only in the checksum part
 * then the decode_account would return error and it would also write the address with
 * fixed checksum into 'key', which is not desirable.
 */
TEST (numbers, uint256_union_key_is_not_updated_on_checksum_error)
{
	nano::account key;
	ASSERT_EQ (key, 0);
	bool result = key.decode_account ("nano_3e3j5tkog48pnny9dmfzj1r16pg8t1e76dz5tmac6iq689wyjfpiij4txtd1");
	ASSERT_EQ (key, 0);
	ASSERT_TRUE (result);
}

TEST (numbers, uint256_union_account_transcode)
{
	nano::account value;
	auto text (nano::dev::genesis_key.pub.to_account ());
	ASSERT_FALSE (value.decode_account (text));
	ASSERT_EQ (nano::dev::genesis_key.pub, value);

	/*
	 * Handle different offsets for the underscore separator
	 * for "xrb_" prefixed and "nano_" prefixed accounts
	 */
	unsigned offset = (text.front () == 'x') ? 3 : 4;
	ASSERT_EQ ('_', text[offset]);
	text[offset] = '-';
	nano::account value2;
	ASSERT_FALSE (value2.decode_account (text));
	ASSERT_EQ (value, value2);
}

TEST (numbers, uint256_union_account_encode_lex)
{
	nano::account min ("0000000000000000000000000000000000000000000000000000000000000000");
	nano::account max ("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff");
	auto min_text (min.to_account ());
	auto max_text (max.to_account ());

	/*
	 * Handle different lengths for "xrb_" prefixed and "nano_" prefixed accounts
	 */
	unsigned length = (min_text.front () == 'x') ? 64 : 65;
	ASSERT_EQ (length, min_text.size ());
	ASSERT_EQ (length, max_text.size ());

	auto previous (min_text);
	for (auto i (1); i != 1000; ++i)
	{
		nano::account number (min.number () + i);
		auto text (number.to_account ());
		nano::account output;
		output.decode_account (text);
		ASSERT_EQ (number, output);
		ASSERT_GT (text, previous);
		previous = text;
	}
	for (auto i (1); i != 1000; ++i)
	{
		nano::keypair key;
		auto text (key.pub.to_account ());
		nano::account output;
		output.decode_account (text);
		ASSERT_EQ (key.pub, output);
	}
}

TEST (numbers, uint256_union_bounds)
{
	nano::account key;
	std::string bad1 (64, '\x000');
	bad1[0] = 'x';
	bad1[1] = 'r';
	bad1[2] = 'b';
	bad1[3] = '-';
	ASSERT_TRUE (key.decode_account (bad1));
	std::string bad2 (64, '\x0ff');
	bad2[0] = 'x';
	bad2[1] = 'r';
	bad2[2] = 'b';
	bad2[3] = '-';
	ASSERT_TRUE (key.decode_account (bad2));
}

TEST (numbers, uint64_t_parse)
{
	uint64_t value0 (1);
	ASSERT_FALSE (nano::from_string_hex ("0", value0));
	ASSERT_EQ (0, value0);
	uint64_t value1 (1);
	ASSERT_FALSE (nano::from_string_hex ("ffffffffffffffff", value1));
	ASSERT_EQ (0xffffffffffffffffULL, value1);
	uint64_t value2 (1);
	ASSERT_TRUE (nano::from_string_hex ("g", value2));
	uint64_t value3 (1);
	ASSERT_TRUE (nano::from_string_hex ("ffffffffffffffff0", value3));
	uint64_t value4 (1);
	ASSERT_TRUE (nano::from_string_hex ("", value4));
}

TEST (numbers, uint256_union_hash)
{
	ASSERT_EQ (4, nano::uint256_union{}.qwords.size ());
	std::hash<nano::uint256_union> h{};
	for (size_t i (0), n (nano::uint256_union{}.bytes.size ()); i < n; ++i)
	{
		nano::uint256_union x1{ 0 };
		nano::uint256_union x2{ 0 };
		x2.bytes[i] = 1;
		ASSERT_NE (h (x1), h (x2));
	}
}

TEST (numbers, uint512_union_hash)
{
	ASSERT_EQ (2, nano::uint512_union{}.uint256s.size ());
	std::hash<nano::uint512_union> h{};
	for (size_t i (0), n (nano::uint512_union{}.bytes.size ()); i < n; ++i)
	{
		nano::uint512_union x1{ 0 };
		nano::uint512_union x2{ 0 };
		x2.bytes[i] = 1;
		ASSERT_NE (h (x1), h (x2));
	}
	for (auto part (0); part < nano::uint512_union{}.uint256s.size (); ++part)
	{
		for (size_t i (0), n (nano::uint512_union{}.uint256s[part].bytes.size ()); i < n; ++i)
		{
			nano::uint512_union x1{ 0 };
			nano::uint512_union x2{ 0 };
			x2.uint256s[part].bytes[i] = 1;
			ASSERT_NE (h (x1), h (x2));
		}
	}
}

TEST (numbers, uint512_union_parse_zero)
{
	nano::uint512_union input (nano::uint512_t (0));
	std::string text = input.to_string ();
	nano::uint512_union output;
	auto error (output.decode_hex (text));
	ASSERT_FALSE (error);
	ASSERT_EQ (input, output);
	ASSERT_TRUE (output.number ().is_zero ());
}

TEST (numbers, uint512_union_parse_zero_short)
{
	std::string text ("0");
	nano::uint512_union output;
	auto error (output.decode_hex (text));
	ASSERT_FALSE (error);
	ASSERT_TRUE (output.number ().is_zero ());
}

TEST (numbers, uint512_union_parse_one)
{
	nano::uint512_union input (nano::uint512_t (1));
	std::string text = input.to_string ();
	nano::uint512_union output;
	auto error (output.decode_hex (text));
	ASSERT_FALSE (error);
	ASSERT_EQ (input, output);
	ASSERT_EQ (1, output.number ());
}

TEST (numbers, uint512_union_parse_error_symbol)
{
	nano::uint512_union input (nano::uint512_t (1000));
	std::string text = input.to_string ();
	text[5] = '!';
	nano::uint512_union output;
	auto error (output.decode_hex (text));
	ASSERT_TRUE (error);
}

TEST (numbers, uint512_union_max)
{
	nano::uint512_union input (std::numeric_limits<nano::uint512_t>::max ());
	std::string text = input.to_string ();
	nano::uint512_union output;
	auto error (output.decode_hex (text));
	ASSERT_FALSE (error);
	ASSERT_EQ (input, output);
	ASSERT_EQ (nano::uint512_t ("0xffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"), output.number ());
}

TEST (numbers, uint512_union_parse_error_overflow)
{
	nano::uint512_union input (std::numeric_limits<nano::uint512_t>::max ());
	std::string text = input.to_string ();
	text.push_back (0);
	nano::uint512_union output;
	auto error (output.decode_hex (text));
	ASSERT_TRUE (error);
}

TEST (numbers, account_encode_zero)
{
	nano::account number0{};
	std::stringstream stream;
	number0.encode_account (stream);
	auto str0 = stream.str ();

	/*
	 * Handle different lengths for "xrb_" prefixed and "nano_" prefixed accounts
	 */
	ASSERT_EQ ((str0.front () == 'x') ? 64 : 65, str0.size ());
	ASSERT_EQ (65, str0.size ());
	nano::account number1;
	ASSERT_FALSE (number1.decode_account (str0));
	ASSERT_EQ (number0, number1);
}

TEST (numbers, account_encode_all)
{
	nano::account number0;
	number0.decode_hex ("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff");
	std::stringstream stream;
	number0.encode_account (stream);
	auto str0 = stream.str ();

	/*
	 * Handle different lengths for "xrb_" prefixed and "nano_" prefixed accounts
	 */
	ASSERT_EQ ((str0.front () == 'x') ? 64 : 65, str0.size ());
	nano::account number1;
	ASSERT_FALSE (number1.decode_account (str0));
	ASSERT_EQ (number0, number1);
}

TEST (numbers, account_encode_fail)
{
	nano::account number0{};
	std::stringstream stream;
	number0.encode_account (stream);
	auto str0 = stream.str ();
	str0[16] ^= 1;
	nano::account number1;
	ASSERT_TRUE (number1.decode_account (str0));
}

TEST (numbers, account_known_addresses)
{
	nano::account account1{ "0000000000000000000000000000000000000000000000000000000000000000" };
	ASSERT_EQ (account1.to_account (), "nano_1111111111111111111111111111111111111111111111111111hifc8npp");

	nano::account account2{ "B0311EA55708D6A53C75CDBF88300259C6D018522FE3D4D0A242E431F9E8B6D0" };
	ASSERT_EQ (account2.to_account (), "nano_3e3j5tkog48pnny9dmfzj1r16pg8t1e76dz5tmac6iq689wyjfpiij4txtdo");

	nano::account account3{ "45C6FF9D1706D61F0821327752671BDA9F9ED2DA40326B01935AB566FB9E08ED" };
	ASSERT_EQ (account3.to_account (), "nano_1jg8zygjg3pp5w644emqcbmjqpnzmubfni3kfe1s8pooeuxsw49fdq1mco9j");

	nano::account account4{ "E89208DD038FBB269987689621D52292AE9C35941A7484756ECCED92A65093BA" };
	ASSERT_EQ (account4.to_account (), "nano_3t6k35gi95xu6tergt6p69ck76ogmitsa8mnijtpxm9fkcm736xtoncuohr3");

	nano::account account5{ "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF" };
	ASSERT_EQ (account5.to_account (), "nano_3zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzc3yoon41");
}

TEST (numbers, balance_formatting_encode_balance)
{
	auto encode = [] (nano::uint128_t value, nano::uint128_t scale, int precision) {
		std::ostringstream stream;
		std::string grouping = "\3";
		nano::encode_balance (stream, value, scale, precision, true, ',', '.', grouping);
		return stream.str ();
	};
	ASSERT_EQ ("0", encode (0, nano::nano_ratio, 0));
	ASSERT_EQ ("1", encode (nano::nano_ratio, nano::nano_ratio, 0));
	ASSERT_EQ ("1.5", encode (nano::nano_ratio + nano::nano_ratio / 2, nano::nano_ratio, 1));
	ASSERT_EQ ("1,000", encode (nano::nano_ratio * 1000, nano::nano_ratio, 0));
	ASSERT_EQ ("< 0.01", encode (nano::nano_ratio / 1000, nano::nano_ratio, 2));
	ASSERT_EQ ("< 0.000001", encode (1, nano::nano_ratio, 6));
}

/*
 * Seeds and keys parse from exactly 64 hex digits in either letter case.
 * Leading zeros count toward the 64 digits, so even zero is written out in full.
 */
TEST (numbers, try_parse_key)
{
	// Every hex digit in both letter cases parses to the key that prints as the same digits in uppercase
	std::string const mixed = "0123456789abcdefABCDEF0123456789abcdefABCDEF0123456789abcdefABCD";
	std::string const upper = "0123456789ABCDEFABCDEF0123456789ABCDEFABCDEF0123456789ABCDEFABCD";
	auto const prv = nano::try_parse_raw_key (mixed);
	ASSERT_TRUE (prv);
	ASSERT_EQ (upper, prv->to_string ());

	// Public keys follow the same rule
	auto const pub = nano::try_parse_public_key (mixed);
	ASSERT_TRUE (pub);
	ASSERT_EQ (upper, pub->to_string ());

	// Zero and the largest value, both written out in full
	ASSERT_EQ (nano::raw_key{ 0 }, nano::try_parse_raw_key (std::string (64, '0')));
	ASSERT_EQ (nano::raw_key{ std::numeric_limits<nano::uint256_t>::max () }, nano::try_parse_raw_key (std::string (64, 'F')));
}

/*
 * Any text other than exactly 64 hex digits is refused, including text that decode_hex accepts.
 * A seed missing a digit, or one with a 0x prefix, would otherwise decode as a different seed.
 */
TEST (numbers, try_parse_key_malformed)
{
	// Variations of a valid key, some of which decode_hex would still accept
	std::string const digits = "0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF";
	std::vector<std::string> const malformed{
		"",
		digits.substr (0, 63), // A digit missing
		"1", // A single digit
		digits + "0", // A digit too many
		"0x" + digits.substr (0, 62), // A 0x prefix, still 64 characters
		"-" + digits.substr (0, 63), // A minus sign, still 64 characters
		"+" + digits.substr (0, 63), // A plus sign, still 64 characters
		digits.substr (0, 63) + "G", // A letter past F
		" " + digits.substr (0, 63), // A leading space
		digits.substr (0, 63) + "\n", // A trailing newline
		digits.substr (0, 62) + "\xc3\xa9", // A non-ASCII letter, two bytes in UTF-8
	};

	// Neither parser takes any of them
	for (auto const & text : malformed)
	{
		ASSERT_FALSE (nano::try_parse_raw_key (text)) << "\"" << text << "\"";
		ASSERT_FALSE (nano::try_parse_public_key (text)) << "\"" << text << "\"";
	}
}

/*
 * Deterministic keys keep their known values: the BLAKE2b-256 digest of the seed and the index in big-endian byte order
 */
TEST (numbers, deterministic_key_known_answer)
{
	// The zero seed
	nano::raw_key const seed{ 0 };

	// Its key at index 0, the digests computed outside the node
	ASSERT_EQ ("9F0E444C69F77A49BD0BE89DB92C38FE713E0963165CCA12FAF5712D7657120F", nano::deterministic_key (seed, 0).to_string ());

	// Its key at index 1, which a little-endian index would change
	ASSERT_EQ ("B73B723BF7BD042B66AD3332718BA98DE7312F95ED3D05A130C9204552A7AFFF", nano::deterministic_key (seed, 1).to_string ());
}

/*
 * A uint256_union made from 32 bytes holds them unchanged, so the first byte is the most significant of its number, and the types built on it take bytes the same way
 */
TEST (numbers, uint256_union_from_bytes)
{
	// The bytes 00 01 .. 1F
	std::array<uint8_t, 32> bytes;
	std::iota (bytes.begin (), bytes.end (), uint8_t{ 0 });

	// They come through unchanged and read as a big-endian number
	nano::uint256_union const value{ bytes };
	ASSERT_EQ (bytes, value.bytes);
	ASSERT_EQ ("000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F", value.to_string ());

	// A block hash takes them the same way
	nano::block_hash const hash{ bytes };
	ASSERT_EQ (bytes, hash.bytes);
}

/*
 * A block hash travels as its 32 bytes and reads back to the same hash
 */
TEST (numbers, block_hash_serialization)
{
	nano::block_hash const hash{ "000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F" };
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		hash.serialize (stream);
		bytes = stream.release ();
	}

	// The bytes of the hash and nothing else
	ASSERT_EQ (sizeof (nano::block_hash), bytes.size ());
	ASSERT_TRUE (std::equal (hash.bytes.begin (), hash.bytes.end (), bytes.begin ()));

	// Reading it back gives the same hash
	nano::stream_reader stream{ bytes };
	nano::block_hash read{};
	read.deserialize (stream);
	ASSERT_EQ (hash, read);
}

/*
 * Reading a block hash fails on a stream that ends before its 32 bytes
 */
TEST (numbers, block_hash_truncated)
{
	// One byte short of a hash
	{
		std::vector<uint8_t> const bytes (sizeof (nano::block_hash) - 1, 0x11);
		nano::stream_reader stream{ bytes };
		nano::block_hash read{};
		ASSERT_THROW (read.deserialize (stream), nano::deserialization_error);
	}

	// Nothing at all
	{
		std::vector<uint8_t> const empty;
		nano::stream_reader stream{ empty };
		nano::block_hash read{};
		ASSERT_THROW (read.deserialize (stream), nano::deserialization_error);
	}
}

/*
 * A qualified root takes one of two shapes, previous equal to the root or zero for the first block of an account, and its compact form keeps the root with a flag for the shape, 0 and 1.
 * Each shape turns into its compact form and back into the qualified root it came from.
 */
TEST (numbers, qualified_root_compact)
{
	nano::root const root{ 42 };
	nano::qualified_root const successor{ root, root.as_block_hash () };
	nano::qualified_root const first_block{ root, nano::block_hash{ 0 } };

	for (auto const & [expected, flag] : { std::pair{ successor, uint8_t{ 0 } }, std::pair{ first_block, uint8_t{ 1 } } })
	{
		auto const compact = expected.compact ();
		ASSERT_EQ (root, compact.root);
		ASSERT_EQ (flag, compact.flag);
		ASSERT_EQ (expected, nano::qualified_root{ compact });
	}
}

/*
 * The compact form travels as the root, then the flag byte, and reads back to the same parts for both flags
 */
TEST (numbers, compact_root_serialization)
{
	nano::root const root{ 42 };
	for (uint8_t const flag : { uint8_t{ 0 }, uint8_t{ 1 } })
	{
		nano::compact_root const compact{ root, flag };
		std::vector<uint8_t> bytes;
		{
			nano::stream_writer stream;
			compact.serialize (stream);
			bytes = stream.release ();
		}

		// The root, then the flag
		ASSERT_EQ (nano::compact_root::size, bytes.size ());
		ASSERT_TRUE (std::equal (root.bytes.begin (), root.bytes.end (), bytes.begin ()));
		ASSERT_EQ (flag, bytes.back ());

		// Reading it back gives the same parts
		nano::stream_reader stream{ bytes };
		nano::compact_root read{};
		read.deserialize (stream);
		ASSERT_EQ (root, read.root);
		ASSERT_EQ (flag, read.flag);
	}
}

/*
 * Reading the compact form fails on a flag other than 0 and 1, and on a stream too short to hold the form
 */
TEST (numbers, compact_root_malformed)
{
	// A root followed by flags no shape has
	for (uint8_t const flag : { uint8_t{ 2 }, uint8_t{ 0x80 }, uint8_t{ 0xff } })
	{
		std::vector<uint8_t> bytes (sizeof (nano::root), 0x11);
		bytes.push_back (flag);
		nano::stream_reader stream{ bytes };
		nano::compact_root read{};
		ASSERT_THROW (read.deserialize (stream), nano::deserialization_error);
	}

	// A root without its flag
	{
		std::vector<uint8_t> const bytes (sizeof (nano::root), 0x11);
		nano::stream_reader stream{ bytes };
		nano::compact_root read{};
		ASSERT_THROW (read.deserialize (stream), nano::deserialization_error);
	}

	// Nothing at all
	{
		std::vector<uint8_t> const empty;
		nano::stream_reader stream{ empty };
		nano::compact_root read{};
		ASSERT_THROW (read.deserialize (stream), nano::deserialization_error);
	}
}

/*
 * A zero root fits both shapes of a qualified root, and its compact form reads only with flag 1, the one compact () writes for it, so every form that reads writes back the same bytes
 */
TEST (numbers, compact_root_zero_root)
{
	// The zero qualified root compacts to flag 1
	ASSERT_EQ (1, nano::qualified_root{}.compact ().flag);

	// Reads a zero root with the given flag
	auto read = [] (uint8_t flag) {
		std::vector<uint8_t> bytes (sizeof (nano::root), 0);
		bytes.push_back (flag);
		nano::stream_reader stream{ bytes };
		nano::compact_root compact{};
		compact.deserialize (stream);
		return compact;
	};

	// Flag 1 reads, while flag 0 would come back out as flag 1
	ASSERT_EQ (1, read (1).flag);
	ASSERT_THROW (read (0), nano::deserialization_error);
}

/*
 * Account text is refused when it holds the character after '~', the last one the decoding table covers
 */
TEST (numbers, account_decode_past_tilde)
{
	// The burn account's text, with one character replaced
	std::string text{ "nano_1111111111111111111111111111111111111111111111111111hifc8npp" };
	text[10] = '\x7f';

	nano::account account;
	ASSERT_TRUE (account.decode_account (text));
}

/*
 * Hex text decodes to the number its digits spell, whatever the width of the number it is read into.
 * Digits missing in front count as zeros, letters can be in either case, and spaces and a 0x prefix in front are skipped.
 */
TEST (numbers, decode_hex)
{
	// Text that fits every width, and its number
	std::vector<std::pair<std::string, uint64_t>> const texts{
		{ "0", 0 },
		{ "5", 5 }, // A single digit
		{ "0005", 5 }, // Leading zeros
		{ "89abcdef", 0x89abcdef }, // Lowercase digits
		{ "89ABCDEF", 0x89abcdef }, // Uppercase digits
		{ "0x5", 5 }, // A 0x prefix
		{ " 5", 5 }, // A leading space
	};

	// Every width reads the same number from it
	for (auto const & [text, number] : texts)
	{
		uint64_t value64 = 1;
		ASSERT_FALSE (nano::from_string_hex (text, value64)) << "\"" << text << "\"";
		ASSERT_EQ (number, value64) << "\"" << text << "\"";

		nano::uint128_union value128;
		ASSERT_FALSE (value128.decode_hex (text)) << "\"" << text << "\"";
		ASSERT_EQ (number, value128.number ()) << "\"" << text << "\"";

		nano::uint256_union value256;
		ASSERT_FALSE (value256.decode_hex (text)) << "\"" << text << "\"";
		ASSERT_EQ (number, value256.number ()) << "\"" << text << "\"";

		nano::uint512_union value512;
		ASSERT_FALSE (value512.decode_hex (text)) << "\"" << text << "\"";
		ASSERT_EQ (number, value512.number ()) << "\"" << text << "\"";
	}
}

/*
 * A hex number has no sign, so text that holds a plus or a minus sign anywhere is refused at every width.
 * The digits behind a minus sign would otherwise decode as the negated number.
 */
TEST (numbers, decode_hex_sign)
{
	std::vector<std::string> const texts{
		"-", // A minus sign alone
		"+", // A plus sign alone
		"+-", // Several signs
		" -", // A sign behind a space
		"- 5", // A sign in front of other text
		"-5", // A negative number
		"+5", // A positive number
		" -5", // A negative number behind a space
		" +5", // A positive number behind a space
		"-0", // Negative zero
		"-0x5", // A sign in front of the prefix
		"0x-5", // A sign behind the prefix
		"5-", // A sign behind a number
		"5+5", // A sign inside a number
	};

	// No width takes any of them
	for (auto const & text : texts)
	{
		uint64_t value64;
		ASSERT_TRUE (nano::from_string_hex (text, value64)) << "\"" << text << "\"";
		ASSERT_TRUE (nano::uint128_union{}.decode_hex (text)) << "\"" << text << "\"";
		ASSERT_TRUE (nano::uint256_union{}.decode_hex (text)) << "\"" << text << "\"";
		ASSERT_TRUE (nano::uint512_union{}.decode_hex (text)) << "\"" << text << "\"";
	}

	// Nor text as long as the width, with a sign in place of the first digit
	uint64_t value64;
	ASSERT_TRUE (nano::from_string_hex ("-" + std::string (15, 'F'), value64));
	ASSERT_TRUE (nano::uint128_union{}.decode_hex ("-" + std::string (31, 'F')));
	ASSERT_TRUE (nano::uint256_union{}.decode_hex ("-" + std::string (63, 'F')));
	ASSERT_TRUE (nano::uint512_union{}.decode_hex ("-" + std::string (127, 'F')));
}

/*
 * The 128-bit decoder takes the 32 digits of its largest number and refuses longer text, even when only a leading zero makes it longer
 */
TEST (numbers, uint128_union_max_hex)
{
	// As many digits as the number has
	nano::uint128_union value;
	ASSERT_FALSE (value.decode_hex (std::string (32, 'F')));
	ASSERT_EQ (std::numeric_limits<nano::uint128_t>::max (), value.number ());

	// One digit more
	ASSERT_TRUE (value.decode_hex ("0" + std::string (32, 'F')));
}

/*
 * Text without a digit holds no number, so the 64-bit hex decoder refuses it the way it refuses empty text.
 * The whitespace and the 0x prefix that make up such text are skipped in front of a number.
 */
TEST (numbers, from_string_hex_no_digits)
{
	for (std::string const text : { "", " ", "\t", "\n", "\v", "\f", "\r", " \t\r\n", "0x", " 0x" })
	{
		// Without a digit
		uint64_t value;
		ASSERT_TRUE (nano::from_string_hex (text, value)) << testing::PrintToString (text);

		// The same text with a digit behind it
		ASSERT_FALSE (nano::from_string_hex (text + "5", value)) << testing::PrintToString (text);
		ASSERT_EQ (5, value) << testing::PrintToString (text);
	}
}

/*
 * Decimal text that holds a sign is refused by all three decimal decoders, also when whitespace in front hides it from a look at the first character.
 * The digits behind a minus sign would otherwise decode as the negated number.
 */
TEST (numbers, decode_dec_sign)
{
	std::vector<std::string> const texts{
		"-", // A minus sign alone
		"+", // A plus sign alone
		" -", // A sign behind a space
		"-5", // A negative number
		"+5", // A positive number
		" -5", // A negative number behind a space
		"\t-5", // A negative number behind a tab
		" +5", // A positive number behind a space
		"-0", // Negative zero
		"5-", // A sign behind a number
		"5+5", // A sign inside a number
	};

	// No decoder takes any of them
	for (auto const & text : texts)
	{
		ASSERT_TRUE (nano::uint128_union{}.decode_dec (text)) << testing::PrintToString (text);
		ASSERT_TRUE (nano::uint128_union{}.decode_dec (text, nano::nano_ratio)) << testing::PrintToString (text);
		ASSERT_TRUE (nano::uint256_union{}.decode_dec (text)) << testing::PrintToString (text);
	}

	// Without the sign, the number behind the space decodes
	nano::uint256_union value;
	ASSERT_FALSE (value.decode_dec (" 5"));
	ASSERT_EQ (5, value.number ());
}
