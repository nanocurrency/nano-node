#pragma once

#include <nano/lib/enum_util.hpp>
#include <nano/lib/error_codes.hpp>

#include <boost/system/result.hpp>

#include <exception>

namespace nano::wallet
{
// Outcome of a wallet operation: its value, void when it has none, or the reason it failed
template <typename T>
using wallet_result = boost::system::result<T, nano::error_wallet>;

// Reason held by an error that a wallet operation threw, fallback for an error that holds none
nano::error_wallet to_error_wallet (std::exception const & error, nano::error_wallet fallback);
}
