#pragma once

#include <nano/lib/error_codes.hpp>
#include <nano/lib/tomlconfig.hpp>

#include <filesystem>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace nano
{
/** Environment variable that sets a config key */
struct env_binding
{
	std::string_view variable;
	std::string_view key; // Dotted path of the key in the config file
};

/** A config key set by an environment variable, which takes precedence over the config file and yields to command line overrides */
struct env_override
{
	std::string variable; // Environment variable the value came from
	std::string key; // Dotted path of the key in the config file
	std::string value;
};

/** An environment override as it ended up in a config document */
struct applied_env_override
{
	nano::env_override source;
	std::optional<std::string> file_value; // The file's value it replaced, if the file set one
	bool overridden{ false }; // A command line override set the same key, so the environment value is not used
};

/** Returns an override for each binding whose environment variable is set */
std::vector<nano::env_override> read_env_overrides (std::initializer_list<nano::env_binding> bindings);

/**
 * Reads the configuration file `filename` from `data_path` into `toml` and applies `overrides` on top of it.
 * Overrides are `key=value` entries and take precedence over the file.
 * A missing file is not an error and is never created; the result then holds only the overrides.
 * Reports on stderr whether the file was found.
 * A returned error names `filename` in its message.
 */
nano::error read_config_file (nano::tomlconfig & toml, std::string_view filename, std::filesystem::path const & data_path, std::vector<std::string> const & overrides = {});

/**
 * As above, with `env_overrides` applied between the file and `overrides`, so the command line takes precedence over the environment and the environment over the file.
 * `applied` receives what became of each environment override, for reporting once the config is known to be valid.
 */
nano::error read_config_file (nano::tomlconfig & toml, std::string_view filename, std::filesystem::path const & data_path, std::vector<std::string> const & overrides, std::vector<nano::env_override> const & env_overrides, std::vector<nano::applied_env_override> & applied);

/** Reports on stderr which environment overrides a config uses and which a command line override replaced */
void report_env_overrides (std::vector<nano::applied_env_override> const & applied, std::string_view filename);

/** Adds the environment overrides in effect to the message of a failed \p error, since the rejected value may be one of theirs */
nano::error name_env_overrides (nano::error error, std::vector<nano::applied_env_override> const & applied);

/** Prefixes the message of a failed \p error with \p filename, so that the report names the file it is about */
nano::error prefix_config_error (nano::error error, std::string_view filename);

/**
 * Reads the configuration file as above and deserializes it into `config`, which keeps its current values for every key the file does not mention.
 * Environment overrides are reported only when deserialization succeeds; otherwise the returned error names those in effect.
 */
template <typename T>
nano::error read_config_file (T & config, std::string_view filename, std::filesystem::path const & data_path, std::vector<std::string> const & overrides = {}, std::vector<nano::env_override> const & env_overrides = {})
{
	nano::tomlconfig toml;
	std::vector<nano::applied_env_override> applied;
	if (auto error = read_config_file (toml, filename, data_path, overrides, env_overrides, applied))
	{
		return error;
	}
	if (auto error = config.deserialize_toml (toml))
	{
		return prefix_config_error (name_env_overrides (error, applied), filename);
	}
	report_env_overrides (applied, filename);
	return {};
}

/**
 * Reads the configuration file on top of `config` as `read_config_file` and returns the result.
 * @throws std::runtime_error if the file or overrides are not valid toml or deserialization fails
 */
template <typename T>
T load_config_file (T config, std::string_view filename, std::filesystem::path const & data_path, std::vector<std::string> const & overrides = {}, std::vector<nano::env_override> const & env_overrides = {})
{
	if (auto error = read_config_file (config, filename, data_path, overrides, env_overrides))
	{
		throw std::runtime_error (error.get_message ());
	}
	return config;
}

/** As above, on top of a default-constructed `T` */
template <typename T>
T load_config_file (std::string_view filename, std::filesystem::path const & data_path, std::vector<std::string> const & overrides = {}, std::vector<nano::env_override> const & env_overrides = {})
{
	return load_config_file (T{}, filename, data_path, overrides, env_overrides);
}
}
