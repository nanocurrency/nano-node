#include <nano/lib/env.hpp>

#include <boost/algorithm/string.hpp>

#include <string>

std::optional<std::string> nano::env::get (std::string_view name)
{
	std::string name_str{ name };
	if (auto value = std::getenv (name_str.c_str ()))
	{
		return std::string{ value };
	}
	return std::nullopt;
}

template <>
std::optional<bool> nano::env::get (std::string_view name)
{
	if (auto value = get (name))
	{
		if (auto parsed = parse_bool (*value))
		{
			return parsed;
		}

		throw std::invalid_argument ("Invalid environment boolean value: " + *value);
	}
	return std::nullopt;
}

std::optional<bool> nano::env::parse_bool (std::string_view value)
{
	std::vector<std::string> const on_values{ "1", "true", "on" };
	std::vector<std::string> const off_values{ "0", "false", "off" };

	// Using case-insensitive comparison
	if (std::any_of (on_values.begin (), on_values.end (), [&value] (auto const & on) { return boost::iequals (value, on); }))
	{
		return true;
	}
	if (std::any_of (off_values.begin (), off_values.end (), [&value] (auto const & off) { return boost::iequals (value, off); }))
	{
		return false;
	}
	return std::nullopt;
}