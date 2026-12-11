#pragma once

#include <nano/lib/error_codes.hpp>

#include <boost/system/result.hpp>

namespace nano::wallet
{
// Outcome of a wallet operation: its value, void when it has none, or the reason it failed
template <typename T>
using wallet_result = boost::system::result<T, nano::error_wallet>;
}

namespace nano
{
// Lets value () of a failed wallet_result throw, as a std::system_error holding the reason
[[noreturn]] void throw_exception_from_error (nano::error_wallet const &, boost::source_location const &);
}
