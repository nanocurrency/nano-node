#pragma once

#include <boost/system/result.hpp>

#include <system_error>

namespace nano::wallet
{
// Why a wallet operation did nothing
enum class wallet_error
{
	none, // No error, which is what a successful result reports
	wallet_not_found, // The wallet was destroyed while it was still held
	account_not_found, // The wallet holds no entry for the account
	account_watch_only, // The wallet holds the account without a key
};

// Outcome of a wallet operation: its value, void when it has none, or the reason it failed
template <typename T>
using wallet_result = boost::system::result<T, wallet_error>;

// Maps the reason a wallet operation failed to the error code that reports it, no error for none
std::error_code to_error_code (wallet_error);

// Lets value () of a failed wallet_result throw, as a std::system_error holding the error code of the reason
[[noreturn]] void throw_exception_from_error (wallet_error const &, boost::source_location const &);
}
