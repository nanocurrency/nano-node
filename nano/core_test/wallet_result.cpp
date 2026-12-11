#include <nano/lib/error_codes.hpp>
#include <nano/wallet/wallet_result.hpp>

#include <gtest/gtest.h>

#include <system_error>

/*
 * A successful result reports no error and a failed one the reason it was given, so that the reason can be read
 * without first asking whether there is one
 */
TEST (wallet_result, error)
{
	// A successful operation without a value
	nano::wallet::wallet_result<void> const succeeded{};
	ASSERT_TRUE (succeeded);
	ASSERT_EQ (nano::wallet::wallet_error::none, succeeded.error ());

	// A failed one keeps its reason
	nano::wallet::wallet_result<void> const failed{ nano::wallet::wallet_error::account_watch_only };
	ASSERT_FALSE (failed);
	ASSERT_EQ (nano::wallet::wallet_error::account_watch_only, failed.error ());
}

/*
 * A successful result hands out its value through value (), and value () of a failed one throws the error code of
 * its reason, so that a caller who is certain of success need not check first
 */
TEST (wallet_result, value)
{
	// A successful result has its value, or nothing to hand out when the operation has none
	nano::wallet::wallet_result<int> const valued{ 7 };
	ASSERT_EQ (7, valued.value ());
	nano::wallet::wallet_result<void> const succeeded{};
	ASSERT_NO_THROW (succeeded.value ());

	// A failed one throws its reason as an error code
	nano::wallet::wallet_result<int> const failed{ nano::wallet::wallet_error::account_not_found };
	try
	{
		failed.value ();
		FAIL () << "value () of a failed result returned";
	}
	catch (std::system_error const & error)
	{
		ASSERT_EQ (nano::error_common::account_not_found_wallet, error.code ());
	}
}

/*
 * Each reason a wallet operation fails for maps to the error code that reports it, and no error maps to none
 */
TEST (wallet_result, to_error_code)
{
	ASSERT_FALSE (nano::wallet::to_error_code (nano::wallet::wallet_error::none));
	ASSERT_EQ (nano::error_common::wallet_not_found, nano::wallet::to_error_code (nano::wallet::wallet_error::wallet_not_found));
	ASSERT_EQ (nano::error_common::account_not_found_wallet, nano::wallet::to_error_code (nano::wallet::wallet_error::account_not_found));
	ASSERT_EQ (nano::error_common::account_watch_only, nano::wallet::to_error_code (nano::wallet::wallet_error::account_watch_only));
}
