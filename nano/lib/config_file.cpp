#include <nano/lib/config_file.hpp>
#include <nano/lib/env.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/utility.hpp>

#include <algorithm>
#include <iostream>
#include <iterator>
#include <map>

#include <fmt/format.h>

namespace
{
/** Quotes `text` as a toml basic string, escaping every character the format does not allow as is */
std::string quote (std::string const & text)
{
	std::string result{ '"' };
	for (unsigned char c : text)
	{
		if (c == '"' || c == '\\')
		{
			result += '\\';
			result += static_cast<char> (c);
		}
		else if (c < 0x20 || c == 0x7f)
		{
			result += fmt::format ("\\u{:04x}", c);
		}
		else
		{
			result += static_cast<char> (c);
		}
	}
	result += '"';
	return result;
}

/** An environment override written into the document */
struct written_env_override
{
	nano::env_override source;
	std::shared_ptr<cpptoml::base> value; // The value as written, which a command line override of the key replaces
	std::optional<std::string> file_value; // The value it replaced, when the file set one
};

/** Returns the plain value at `key`, if the document holds one */
std::optional<std::string> find_value (nano::tomlconfig & toml, std::string const & key)
{
	if (auto value = toml.get_tree ()->get_qualified_as<std::string> (key))
	{
		return *value;
	}
	return std::nullopt;
}

/** Writes each environment override into the document, the last one winning for a key given more than once */
std::map<std::string, written_env_override> write_env_overrides (nano::tomlconfig & toml, std::vector<nano::env_override> const & env_overrides)
{
	std::map<std::string, written_env_override> result;
	for (auto const & item : env_overrides)
	{
		// A repeated key keeps the file's value found for its first occurrence
		auto file_value = result.contains (item.key) ? result.at (item.key).file_value : find_value (toml, item.key);

		// Quoting every key part and the value lets any text through the override parser
		if (toml.apply_override (nano::util::join (nano::util::split (item.key, "."), ".", quote) + "=" + quote (item.value)))
		{
			break; // The error stays on the document and fails the read
		}

		result.insert_or_assign (item.key, written_env_override{ item, toml.get_tree ()->get_qualified (item.key), file_value });
	}
	return result;
}

/** Tells for each written environment override whether it is still in the document or a command line override replaced it */
std::vector<nano::applied_env_override> check_env_overrides (nano::tomlconfig & toml, std::map<std::string, written_env_override> const & written)
{
	auto tree = toml.get_tree ();
	std::vector<nano::applied_env_override> result;
	for (auto const & [key, entry] : written)
	{
		bool const overridden = !tree->contains_qualified (key) || tree->get_qualified (key) != entry.value;
		result.push_back ({ entry.source, entry.file_value, overridden });
	}
	return result;
}
}

std::vector<nano::env_override> nano::read_env_overrides (std::initializer_list<nano::env_binding> bindings)
{
	std::vector<nano::env_override> result;
	for (auto const & [variable, key] : bindings)
	{
		if (auto value = nano::env::get (variable))
		{
			result.push_back ({ std::string{ variable }, std::string{ key }, *value });
		}
	}
	return result;
}

nano::error nano::read_config_file (nano::tomlconfig & toml, std::string_view filename, std::filesystem::path const & data_path, std::vector<std::string> const & overrides)
{
	std::vector<nano::applied_env_override> applied;
	return read_config_file (toml, filename, data_path, overrides, {}, applied);
}

// Using std::cerr here, since logging may not be initialized yet
nano::error nano::read_config_file (nano::tomlconfig & toml, std::string_view filename, std::filesystem::path const & data_path, std::vector<std::string> const & overrides, std::vector<nano::env_override> const & env_overrides, std::vector<nano::applied_env_override> & applied)
{
	auto const path = data_path / filename;
	auto file = nano::open_file (path);
	if (file)
	{
		if (auto error = toml.read (file.value ()))
		{
			return prefix_config_error (error, filename);
		}
		std::cerr << "Config file `" << filename << "` loaded from node data directory: " << path.string () << std::endl;
	}
	else if (file.error () == std::make_error_code (std::errc::no_such_file_or_directory))
	{
		// Reading a file replaces the document, so a missing one starts from an empty document too
		toml = nano::tomlconfig{};
		std::cerr << "Config file `" << filename << "` not found, using default configuration" << std::endl;
	}
	else
	{
		return prefix_config_error (file.error (), filename);
	}

	auto const written = write_env_overrides (toml, env_overrides);
	if (auto error = toml.apply_overrides (overrides))
	{
		return prefix_config_error (error, filename);
	}
	applied = check_env_overrides (toml, written);
	return {};
}

// Using std::cerr here, since logging may not be initialized yet
void nano::report_env_overrides (std::vector<nano::applied_env_override> const & applied, std::string_view filename)
{
	for (auto const & [source, file_value, overridden] : applied)
	{
		if (overridden)
		{
			std::cerr << "Ignoring " << source.variable << " environment variable for " << source.key << ", a command line override sets it" << std::endl;
		}
		else if (file_value)
		{
			std::cerr << "Using " << source.variable << " environment variable for " << source.key << ": " << source.value << ", instead of " << *file_value << " from " << filename << std::endl;
		}
		else
		{
			std::cerr << "Using " << source.variable << " environment variable for " << source.key << ": " << source.value << std::endl;
		}
	}
}

nano::error nano::name_env_overrides (nano::error error, std::vector<nano::applied_env_override> const & applied)
{
	std::vector<nano::applied_env_override> in_effect;
	std::copy_if (applied.begin (), applied.end (), std::back_inserter (in_effect), [] (auto const & item) { return !item.overridden; });
	if (error && !in_effect.empty ())
	{
		auto const names = nano::util::join (in_effect, ", ", [] (auto const & item) { return item.source.variable + " for " + item.source.key; });
		error.set_message (error.get_message () + " (environment overrides in effect: " + names + ")");
	}
	return error;
}

nano::error nano::prefix_config_error (nano::error error, std::string_view filename)
{
	if (error)
	{
		error.set_message (std::string{ filename } + ": " + error.get_message ());
	}
	return error;
}
