#pragma once

#include <nano/lib/error_codes.hpp>

#include <functional>
#include <memory>
#include <string>
#include <system_error>
#include <type_traits>

namespace nano
{
/** Adapter for std/boost::error_code, std::exception and bool flags to facilitate unified error handling */
class error : public std::exception
{
public:
	error () = default;
	error (nano::error const &) = default;
	error (nano::error &&) = default;

	error (std::error_code);
	error (std::string message);
	error (std::exception const &);

	error & operator= (nano::error const &);
	error & operator= (nano::error &&);
	error & operator= (std::error_code);
	error & operator= (std::string message);
	error & operator= (std::exception const &);

	bool operator== (std::error_code code_a) const;

	error & then (std::function<nano::error &()> next);

	template <typename... ErrorCode>
	error & accept (ErrorCode... err)
	{
		auto codes = { std::error_code (err)... };
		for (auto const & code_a : codes)
		{
			if (code == code_a)
			{
				code.clear ();
				break;
			}
		}
		return *this;
	}

	operator std::error_code () const;
	explicit operator bool () const;
	explicit operator std::string () const;
	std::string get_message () const;
	/**
	 * The error code as an integer. Note that some error codes have platform dependent values.
	 * A return value of 0 signifies there is no error.
	 */
	int error_code_as_int () const;

	error & on_error (std::string message);
	error & on_error (std::error_code code, std::string message);
	error & set (std::string message, std::error_code code = nano::error_common::generic);
	error & set_message (std::string message);
	error & clear ();

private:
	std::error_code code;
	std::string message;
};

/**
 * A type that manages a nano::error.
 * The default return type is nano::error&, though shared_ptr<nano::error> is a good option in cases
 * where shared error state is desirable.
 */
template <typename RET_TYPE = nano::error &>
class error_aware
{
	static_assert (std::is_same<RET_TYPE, nano::error &>::value || std::is_same<RET_TYPE, std::shared_ptr<nano::error>>::value, "Must be nano::error& or shared_ptr<nano::error>");

public:
	/** Returns the error object managed by this object */
	virtual RET_TYPE get_error () = 0;
};
}
