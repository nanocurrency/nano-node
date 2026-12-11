#include <nano/lib/assert.hpp>
#include <nano/lib/error_codes.hpp>
#include <nano/wallet/wallet_result.hpp>

std::error_code nano::wallet::to_error_code (nano::wallet::wallet_error error)
{
	switch (error)
	{
		case wallet_error::none:
			return {};
		case wallet_error::wallet_not_found:
			return nano::error_common::wallet_not_found;
		case wallet_error::account_not_found:
			return nano::error_common::account_not_found_wallet;
		case wallet_error::account_watch_only:
			return nano::error_common::account_watch_only;
	}
	debug_assert (false);
	return nano::error_common::generic;
}

void nano::wallet::throw_exception_from_error (nano::wallet::wallet_error const & error, boost::source_location const &)
{
	throw std::system_error (to_error_code (error));
}
