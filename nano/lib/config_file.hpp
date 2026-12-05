#pragma once

#include <nano/lib/errors.hpp>
#include <nano/lib/tomlconfig.hpp>

#include <filesystem>
#include <initializer_list>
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

/** Returns an override for each binding whose environment variable is set */
std::vector<nano::env_override> read_env_overrides (std::initializer_list<nano::env_binding> bindings);

/**
 * Reads the configuration file `filename` from `data_path` into `toml`, then applies `env_overrides` and `overrides` on top of it.
 * Overrides are `key=value` entries; they take precedence over the environment, which takes precedence over the file.
 * A missing file is not an error and is never created; the result then holds only the overrides.
 * Reports on stderr whether the file was found and what became of each environment override.
 * A returned error names `filename` in its message.
 */
nano::error read_config_file (nano::tomlconfig & toml, std::string_view filename, std::filesystem::path const & data_path, std::vector<std::string> const & overrides = {}, std::vector<nano::env_override> const & env_overrides = {});

/** Prefixes the message of a failed \p error with \p filename, so that the report names the file it is about */
nano::error prefix_config_error (nano::error error, std::string_view filename);

/** Reads the configuration file as above and deserializes it into `config`, which keeps its current values for every key the file does not mention */
template <typename T>
nano::error read_config_file (T & config, std::string_view filename, std::filesystem::path const & data_path, std::vector<std::string> const & overrides = {}, std::vector<nano::env_override> const & env_overrides = {})
{
	nano::tomlconfig toml;
	if (auto error = read_config_file (toml, filename, data_path, overrides, env_overrides))
	{
		return error;
	}
	return prefix_config_error (config.deserialize_toml (toml), filename);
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
