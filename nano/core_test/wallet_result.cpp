#include <nano/lib/error_codes.hpp>
#include <nano/wallet/wallet_result.hpp>

#include <gtest/gtest.h>

#include <stdexcept>
#include <system_error>

/*
 * A successful result reports no error and a failed one the reason it was given, both as an error code, so that
 * the error can be passed on without first asking whether there is one
 */
TEST (wallet_result, error)
{
	// A successful operation without a value
	nano::wallet::wallet_result<void> const succeeded{};
	ASSERT_TRUE (succeeded);
	std::error_code const no_error = succeeded.error ();
	ASSERT_FALSE (no_error);
	ASSERT_EQ (std::error_code{}, no_error);

	// A failed one keeps its reason
	nano::wallet::wallet_result<void> const failed{ nano::error_wallet::account_watch_only };
	ASSERT_FALSE (failed);
	ASSERT_EQ (nano::error_wallet::account_watch_only, failed.error ());
	std::error_code const reason = failed.error ();
	ASSERT_EQ (nano::error_wallet::account_watch_only, reason);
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
	nano::wallet::wallet_result<int> const failed{ nano::error_wallet::account_not_found };
	try
	{
		failed.value ();
		FAIL () << "value () of a failed result returned";
	}
	catch (std::system_error const & error)
	{
		ASSERT_EQ (nano::error_wallet::account_not_found, error.code ());
	}
}

/*
 * Each wallet error reads as the text that RPC and the CLI report it with
 */
TEST (wallet_result, error_message)
{
	ASSERT_EQ ("Account not found in wallet", make_error_code (nano::error_wallet::account_not_found).message ());
	ASSERT_EQ ("Account not found", make_error_code (nano::error_wallet::account_not_opened).message ());
	ASSERT_EQ ("Account is watch-only", make_error_code (nano::error_wallet::account_watch_only).message ());
	ASSERT_EQ ("Wallet action was cancelled", make_error_code (nano::error_wallet::action_cancelled).message ());
	ASSERT_EQ ("Amount is below the receive minimum", make_error_code (nano::error_wallet::amount_below_minimum).message ());
	ASSERT_EQ ("Bad private key", make_error_code (nano::error_wallet::bad_private_key).message ());
	ASSERT_EQ ("Bad public key", make_error_code (nano::error_wallet::bad_public_key).message ());
	ASSERT_EQ ("Block is a fork", make_error_code (nano::error_wallet::block_fork).message ());
	ASSERT_EQ ("Previous block is missing", make_error_code (nano::error_wallet::block_gap_previous).message ());
	ASSERT_EQ ("Source block is missing", make_error_code (nano::error_wallet::block_gap_source).message ());
	ASSERT_EQ ("Block not found", make_error_code (nano::error_wallet::block_not_found).message ());
	ASSERT_EQ ("Unreceivable", make_error_code (nano::error_wallet::block_not_receivable).message ());
	ASSERT_EQ ("Block is already in the ledger", make_error_code (nano::error_wallet::block_old).message ());
	ASSERT_EQ ("Node did not report the outcome of the block", make_error_code (nano::error_wallet::block_outcome_unknown).message ());
	ASSERT_EQ ("Block was rejected by the node", make_error_code (nano::error_wallet::block_rejected).message ());
	ASSERT_EQ ("Insufficient balance", make_error_code (nano::error_wallet::insufficient_balance).message ());
	ASSERT_EQ ("Invalid password", make_error_code (nano::error_wallet::invalid_password).message ());
	ASSERT_EQ ("Send id could not be stored", make_error_code (nano::error_wallet::send_id_rejected).message ());
	ASSERT_EQ ("Wallet already exists", make_error_code (nano::error_wallet::wallet_already_exists).message ());
	ASSERT_EQ ("Failed to create wallet", make_error_code (nano::error_wallet::wallet_create_failed).message ());
	ASSERT_EQ ("Failed to import wallet", make_error_code (nano::error_wallet::wallet_import_failed).message ());
	ASSERT_EQ ("No room for another wallet. Increase node.lmdb.max_databases in node config", make_error_code (nano::error_wallet::wallet_lmdb_max_dbs).message ());
	ASSERT_EQ ("Wallet is locked", make_error_code (nano::error_wallet::wallet_locked).message ());
	ASSERT_EQ ("Wallet not found", make_error_code (nano::error_wallet::wallet_not_found).message ());
	ASSERT_EQ ("Work generation cancellation or failure", make_error_code (nano::error_wallet::work_generation_failed).message ());
}

/*
 * An error thrown with a wallet's reason gives that reason back, whether value () of a failed result threw it or a store that added what went wrong
 * Any other error gives the fallback, also when it has a code of another category with the number of a wallet's reason
 */
TEST (wallet_result, to_error_wallet)
{
	auto const fallback = nano::error_wallet::generic;

	// The error that value () of a failed result throws
	nano::wallet::wallet_result<int> const failed{ nano::error_wallet::account_not_found };
	try
	{
		failed.value ();
		FAIL () << "value () of a failed result returned";
	}
	catch (std::exception const & error)
	{
		ASSERT_EQ (nano::error_wallet::account_not_found, nano::wallet::to_error_wallet (error, fallback));
	}

	// An error with a text of its own next to the reason
	std::system_error const detailed{ make_error_code (nano::error_wallet::wallet_import_failed), "detail" };
	ASSERT_EQ (nano::error_wallet::wallet_import_failed, nano::wallet::to_error_wallet (detailed, fallback));

	// An error without a code, and one whose code is no wallet's reason
	std::runtime_error const plain{ "no code" };
	ASSERT_EQ (fallback, nano::wallet::to_error_wallet (plain, fallback));
	std::system_error const foreign{ static_cast<int> (nano::error_wallet::account_not_found), std::generic_category () };
	ASSERT_EQ (fallback, nano::wallet::to_error_wallet (foreign, fallback));
}
