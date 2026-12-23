#include <nano/wallet/wallet_result.hpp>

#include <system_error>

void nano::throw_exception_from_error (nano::error_wallet const & error, boost::source_location const &)
{
	throw std::system_error (make_error_code (error));
}

nano::error_wallet nano::wallet::to_error_wallet (std::exception const & error, nano::error_wallet fallback)
{
	auto const * held = dynamic_cast<std::system_error const *> (&error);
	if (held != nullptr && held->code ().category () == nano::error_wallet_category ())
	{
		// A code of the wallet's own category, whose number is a reason
		return static_cast<nano::error_wallet> (held->code ().value ());
	}
	else
	{
		// No code, or one of another category, whose number means something else
		return fallback;
	}
}
