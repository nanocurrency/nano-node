#include <nano/wallet/wallet_result.hpp>

#include <system_error>

void nano::throw_exception_from_error (nano::error_wallet const & error, boost::source_location const &)
{
	throw std::system_error (make_error_code (error));
}
