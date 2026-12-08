#include <nano/lib/error.hpp>

nano::error::error (std::error_code code_a)
{
	code = code_a;
}

nano::error::error (std::string message_a)
{
	code = nano::error_common::generic;
	message = std::move (message_a);
}

nano::error::error (std::exception const & exception_a)
{
	code = nano::error_common::exception;
	message = exception_a.what ();
}

nano::error & nano::error::operator= (nano::error const & err_a)
{
	code = err_a.code;
	message = err_a.message;
	return *this;
}

nano::error & nano::error::operator= (nano::error && err_a)
{
	code = err_a.code;
	message = std::move (err_a.message);
	return *this;
}

/** Assign error code */
nano::error & nano::error::operator= (std::error_code const code_a)
{
	code = code_a;
	message.clear ();
	return *this;
}

/** Set the error to nano::error_common::generic and the error message to \p message_a */
nano::error & nano::error::operator= (std::string message_a)
{
	code = nano::error_common::generic;
	message = std::move (message_a);
	return *this;
}

/** Sets the error to nano::error_common::exception and adopts the exception error message. */
nano::error & nano::error::operator= (std::exception const & exception_a)
{
	code = nano::error_common::exception;
	message = exception_a.what ();
	return *this;
}

/** Return true if this#error_code equals the parameter */
bool nano::error::operator== (std::error_code const code_a) const
{
	return code == code_a;
}

/** Call the function iff the current error is zero */
nano::error & nano::error::then (std::function<nano::error &()> next)
{
	return code ? *this : next ();
}

/** Implicit error_code conversion */
nano::error::operator std::error_code () const
{
	return code;
}

int nano::error::error_code_as_int () const
{
	return code.value ();
}

/** Implicit bool conversion; true if there's an error */
nano::error::operator bool () const
{
	return code.value () != 0;
}

/** Implicit string conversion; returns the error message or an empty string. */
nano::error::operator std::string () const
{
	return get_message ();
}

/**
 * Get error message, or an empty string if there's no error. If a custom error message is set,
 * that will be returned, otherwise the error_code#message() is returned.
 */
std::string nano::error::get_message () const
{
	std::string res = message;
	if (code && res.empty ())
	{
		res = code.message ();
	}
	return res;
}

/** Set an error message, but only if the error code is already set */
nano::error & nano::error::on_error (std::string message_a)
{
	if (code)
	{
		message = std::move (message_a);
	}
	return *this;
}

/** Set an error message if the current error code matches \p code_a */
nano::error & nano::error::on_error (std::error_code code_a, std::string message_a)
{
	if (code == code_a)
	{
		message = std::move (message_a);
	}
	return *this;
}

/** Set an error message and an error code */
nano::error & nano::error::set (std::string message_a, std::error_code code_a)
{
	message = std::move (message_a);
	code = code_a;
	return *this;
}

/** Set a custom error message. If the error code is not set, it will be set to nano::error_common::generic. */
nano::error & nano::error::set_message (std::string message_a)
{
	if (!code)
	{
		code = nano::error_common::generic;
	}
	message = std::move (message_a);
	return *this;
}

/** Clear an errors */
nano::error & nano::error::clear ()
{
	code.clear ();
	message.clear ();
	return *this;
}
