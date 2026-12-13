#include <nano/lib/error_codes.hpp>

#include <gtest/gtest.h>

#include <system_error>

/*
 * The zero value of an error code enum, which no family defines, converts to the default error code, so that a
 * value-initialized enum reads as no error. Every defined value converts to a code of its own family
 */
TEST (error_codes, zero_value)
{
	// A value-initialized enum of any family is no error
	ASSERT_EQ (std::error_code{}, make_error_code (nano::error_common{}));
	ASSERT_EQ (std::error_code{}, make_error_code (nano::error_wallet{}));
	std::error_code const converted = nano::error_rpc{};
	ASSERT_FALSE (converted);
	ASSERT_EQ (std::error_code{}, converted);

	// A defined value is an error of its family
	std::error_code const generic = nano::error_common::generic;
	ASSERT_TRUE (generic);
	ASSERT_NE (std::error_code{}, generic);
	ASSERT_TRUE (nano::error_common_category () == generic.category ());
	ASSERT_EQ ("Unknown error", generic.message ());
}
