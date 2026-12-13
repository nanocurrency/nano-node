#include <nano/lib/config.hpp>
#include <nano/lib/config_file.hpp>
#include <nano/lib/enum_util.hpp>
#include <nano/lib/env.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/logging_enums.hpp>
#include <nano/lib/tomlconfig.hpp>
#include <nano/lib/utility.hpp>

#include <algorithm>
#include <iostream>
#include <mutex>

#include <fmt/chrono.h>
#include <spdlog/pattern_formatter.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/sinks/stdout_sinks.h>

nano::logger & nano::default_logger ()
{
	static nano::logger logger{ "default" };
	return logger;
}

/*
 * logger
 */

bool nano::logger::global_initialized{ false };
nano::log_config nano::logger::global_config{};
std::vector<spdlog::sink_ptr> nano::logger::global_sinks{};
nano::object_stream_config nano::logger::global_tracing_config{};

// By default, use only the tag as the logger name, since only one node is running in the process
std::function<std::string (nano::log::logger_id, std::string identifier)> nano::logger::global_name_formatter{ [] (nano::log::logger_id logger_id, std::string identifier) {
	return to_string (logger_id);
} };

void nano::logger::initialize (nano::log_config fallback, std::optional<std::filesystem::path> data_path, std::vector<std::string> const & config_overrides)
{
	// Only load log config from file if data_path is available (i.e. not running in cli mode)
	nano::log_config config = data_path ? nano::load_log_config (fallback, *data_path, config_overrides) : fallback;
	initialize_common (config, data_path);
	global_initialized = true;
}

// Custom log formatter flags
namespace
{
/// Takes a qualified identifier in the form `node_identifier::tag` and splits it into a pair of `identifier` and `tag`
/// It is a limitation of spldlog that we cannot attach additional data to the logger, so we have to encode the node identifier in the logger name
/// @returns <node identifier, tag>
std::pair<std::string_view, std::string_view> split_qualified_identifier (std::string_view qualified_identifier)
{
	auto pos = qualified_identifier.find ("::");
	debug_assert (pos != std::string_view::npos); // This should never happen, since the default logger name formatter always adds the tag
	if (pos == std::string_view::npos)
	{
		return { std::string_view{}, qualified_identifier };
	}
	else
	{
		return { qualified_identifier.substr (0, pos), qualified_identifier.substr (pos + 2) };
	}
}

class identifier_formatter_flag : public spdlog::custom_flag_formatter
{
public:
	void format (const spdlog::details::log_msg & msg, const std::tm & tm, spdlog::memory_buf_t & dest) override
	{
		// Extract identifier and tag from logger name
		auto [identifier, tag] = split_qualified_identifier (std::string_view (msg.logger_name.data (), msg.logger_name.size ()));
		dest.append (identifier.data (), identifier.data () + identifier.size ());
	}

	std::unique_ptr<custom_flag_formatter> clone () const override
	{
		return spdlog::details::make_unique<identifier_formatter_flag> ();
	}
};

class tag_formatter_flag : public spdlog::custom_flag_formatter
{
public:
	void format (const spdlog::details::log_msg & msg, const std::tm & tm, spdlog::memory_buf_t & dest) override
	{
		// Extract identifier and tag from logger name
		auto [identifier, tag] = split_qualified_identifier (std::string_view (msg.logger_name.data (), msg.logger_name.size ()));
		dest.append (tag.data (), tag.data () + tag.size ());
	}

	std::unique_ptr<custom_flag_formatter> clone () const override
	{
		return spdlog::details::make_unique<tag_formatter_flag> ();
	}
};
}

void nano::logger::initialize_for_tests (nano::log_config fallback)
{
	auto config = nano::load_log_config (std::move (fallback), /* load log config from current workdir */ std::filesystem::current_path ());
	initialize_common (config, /* store log file in current workdir */ std::filesystem::current_path ());

	// Use tag and identifier as the logger name, since multiple nodes may be running in the same process
	global_name_formatter = [] (nano::log::logger_id logger_id, std::string identifier) {
		return fmt::format ("{}::{}", identifier, to_string (logger_id));
	};

	// Setup formatter to include information about node identifier `[%i]` and tag `[%n]`
	auto formatter = std::make_unique<spdlog::pattern_formatter> ();
	formatter->add_flag<identifier_formatter_flag> ('i');
	formatter->add_flag<tag_formatter_flag> ('n');
	formatter->set_pattern ("[%Y-%m-%d %H:%M:%S.%e] [%i] [%n] [%l] %v");

	for (auto & sink : global_sinks)
	{
		sink->set_formatter (formatter->clone ());
	}

	global_initialized = true;
}

void nano::logger::initialize_dummy ()
{
	initialize_common (nano::log_config::dummy_default (), std::nullopt);
	global_initialized = true;
}

// Using std::cerr here, since logging may not be initialized yet
void nano::logger::initialize_common (nano::log_config const & config, std::optional<std::filesystem::path> data_path)
{
	global_config = config;

	spdlog::set_automatic_registration (false);
	spdlog::set_level (to_spdlog_level (config.default_level));

	global_sinks.clear ();

	// Console setup
	if (config.console.enable)
	{
		if (!config.console.to_cerr)
		{
			// Only use colors if not writing to cerr
			if (config.console.colors)
			{
				auto console_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt> ();
				global_sinks.push_back (console_sink);
			}
			else
			{
				auto console_sink = std::make_shared<spdlog::sinks::stdout_sink_mt> ();
				global_sinks.push_back (console_sink);
			}
		}
		else
		{
			if (config.console.colors)
			{
				std::cerr << "WARNING: Logging to cerr is enabled, console colors will be disabled" << std::endl;
			}

			auto cerr_sink = std::make_shared<spdlog::sinks::stderr_sink_mt> ();
			global_sinks.push_back (cerr_sink);
		}
	}

	// File setup
	if (config.file.enable)
	{
		// In cases where data_path is not available, file logging should always be disabled
		release_assert (data_path);

		auto now = std::chrono::system_clock::now ();
		auto time = std::chrono::system_clock::to_time_t (now);

		auto filename = fmt::format ("log_{:%Y-%m-%d_%H-%M}-{:%S}", fmt::localtime (time), now.time_since_epoch ());
		std::replace (filename.begin (), filename.end (), '.', '_'); // Replace millisecond dot separator with underscore

		std::filesystem::path log_path{ data_path.value () / "log" / (filename + ".log") };
		log_path = std::filesystem::absolute (log_path);

		std::cerr << "Logging to file: " << log_path.string () << std::endl;

		// If either max_size or rotation_count is 0, then disable file rotation
		if (config.file.max_size == 0 || config.file.rotation_count == 0)
		{
			std::cerr << "WARNING: Log file rotation is disabled, log file size may grow without bound" << std::endl;

			auto file_sink = std::make_shared<spdlog::sinks::basic_file_sink_mt> (log_path.string (), true);
			global_sinks.push_back (file_sink);
		}
		else
		{
			auto file_sink = std::make_shared<spdlog::sinks::rotating_file_sink_mt> (log_path.string (), config.file.max_size, config.file.rotation_count);
			global_sinks.push_back (file_sink);
		}
	}

	// Tracing setup
	switch (config.tracing_format)
	{
		case nano::log::tracing_format::standard:
			global_tracing_config = nano::object_stream_config::default_config ();
			break;
		case nano::log::tracing_format::json:
			global_tracing_config = nano::object_stream_config::json_config ();
			break;
	}
}

void nano::logger::flush ()
{
	for (auto & sink : global_sinks)
	{
		sink->flush ();
	}
}

/*
 * logger
 */

nano::logger::logger (std::string identifier) :
	identifier{ std::move (identifier) }
{
	if (!global_initialized)
	{
		throw std::runtime_error{ "logging should be initialized before creating a logger" };
	}
}

nano::logger::~logger ()
{
	flush ();
}

void nano::logger::set_level (nano::log::type type, nano::log::level level)
{
	get_logger (type).set_level (to_spdlog_level (level));
}

spdlog::logger & nano::logger::get_logger (nano::log::type type, nano::log::detail detail)
{
	// A whole type's logger, which every call but tracing asks for, is read without the lock once it is made
	auto const whole_type = detail == nano::log::detail::all;
	if (whole_type)
	{
		auto const index = static_cast<std::size_t> (type);
		debug_assert (index < spd_loggers_by_type.size ());

		if (auto * existing = spd_loggers_by_type[index].load (std::memory_order_acquire))
		{
			return *existing;
		}
	}
	else
	{
		std::shared_lock lock{ mutex };

		if (auto it = spd_loggers.find ({ type, detail }); it != spd_loggers.end ())
		{
			return *it->second;
		}
	}
	// Not found, create a new logger
	{
		std::unique_lock lock{ mutex };

		auto [it, inserted] = spd_loggers.emplace (std::make_pair (type, detail), make_logger ({ type, detail }));
		if (whole_type)
		{
			spd_loggers_by_type[static_cast<std::size_t> (type)].store (it->second.get (), std::memory_order_release);
		}
		return *it->second;
	}
}

std::shared_ptr<spdlog::logger> nano::logger::make_logger (nano::log::logger_id logger_id)
{
	auto const & config = global_config;
	auto const & sinks = global_sinks;

	auto name = global_name_formatter (logger_id, identifier);
	auto spd_logger = std::make_shared<spdlog::logger> (name, sinks.begin (), sinks.end ());

	spd_logger->set_level (to_spdlog_level (find_level (logger_id)));
	spd_logger->flush_on (to_spdlog_level (config.flush_level));

	return spd_logger;
}

nano::log::level nano::logger::find_level (nano::log::logger_id logger_id) const
{
	auto const & config = global_config;
	auto const & [type, detail] = logger_id;

	// Check for a specific level for this logger
	if (auto it = config.levels.find (logger_id); it != config.levels.end ())
	{
		return it->second;
	}
	// Check for a default level for this logger type
	if (auto it = config.levels.find ({ type, nano::log::detail::all }); it != config.levels.end ())
	{
		return it->second;
	}
	// Use the default level
	return config.default_level;
}

bool nano::logger::admit_paced (spdlog::logger const & spd_logger, paced_logger const & pace, nano::log::level level, nano::log::site site)
{
	// Two places hashing to one id would share a pace without anyone noticing
	debug_assert (site_unique (site));

	auto const threshold = from_spdlog_level (spd_logger.level ());

	// A line the logger filters out holds nothing back
	if (level < threshold)
	{
		return false;
	}

	// A line its pace mode does not hold back at this level goes out every time
	if (!nano::log::is_paced (level, threshold, pace.mode))
	{
		return true;
	}

	// A message is the site it is written at, its type and its level, paced apart for each key
	auto id = nano::mix64 (site.id ^ static_cast<uint64_t> (site.type));
	id = nano::mix64 (id ^ static_cast<uint64_t> (level));
	id = nano::mix64 (id ^ pace.key);

	return pacing.admit (id, pace.period, clock::now ());
}

bool nano::logger::site_unique (nano::log::site const & site)
{
	auto places = site_places.lock ();

	auto const [existing, inserted] = places->try_emplace (site.id, site.location);
	if (inserted)
	{
		return true;
	}

	// A header's place reaches here from every file that includes it, so places compare by what they say
	auto const & known = existing->second;
	auto const same_file = std::string_view{ known.file_name () } == site.location.file_name ();
	auto const same_position = known.line () == site.location.line () && known.column () == site.location.column ();
	auto const same_place = same_file && same_position;

	if (!same_place)
	{
		std::cerr << "Paced log sites share an id: " << known.file_name () << ":" << known.line () << ":" << known.column () << " and " << site.location.file_name () << ":" << site.location.line () << ":" << site.location.column () << std::endl;
	}
	return same_place;
}

// Declared as a friend of the logger only, so it is defined in its namespace
namespace nano
{
std::ostream & operator<< (std::ostream & os, logger::event_formatter const & self)
{
	return os << to_string (self.type) << "::" << to_string (self.detail);
}
}

/*
 * paced_logger
 */

nano::paced_logger::paced_logger (nano::logger & owner_a, nano::log::pace_mode mode_a, clock::duration period_a, uint64_t key_a) :
	owner{ owner_a },
	mode{ mode_a },
	period{ period_a },
	key{ key_a }
{
}

nano::log::line nano::paced_logger::debug (nano::log::site site)
{
	return admit (nano::log::level::debug, site);
}

nano::log::line nano::paced_logger::info (nano::log::site site)
{
	return admit (nano::log::level::info, site);
}

nano::log::line nano::paced_logger::warn (nano::log::site site)
{
	return admit (nano::log::level::warn, site);
}

nano::log::line nano::paced_logger::error (nano::log::site site)
{
	return admit (nano::log::level::error, site);
}

nano::log::line nano::paced_logger::critical (nano::log::site site)
{
	return admit (nano::log::level::critical, site);
}

bool nano::paced_logger::due (nano::log::site site, nano::log::level level)
{
	auto const & spd_logger = owner.get_logger (site.type);
	return owner.admit_paced (spd_logger, *this, level, site);
}

nano::log::line nano::paced_logger::admit (nano::log::level level, nano::log::site site)
{
	auto & spd_logger = owner.get_logger (site.type);
	if (owner.admit_paced (spd_logger, *this, level, site))
	{
		return { spd_logger, level };
	}
	return {};
}

/*
 * line
 */

nano::log::line::line (spdlog::logger & spd_logger_a, nano::log::level level_a) :
	spd_logger{ &spd_logger_a },
	level{ level_a }
{
}

nano::log::line::operator bool () const
{
	return spd_logger != nullptr;
}

/*
 * logging config presets
 */

nano::log_config nano::log_config::cli_default (nano::log::level default_level)
{
	log_config config{};
	config.default_level = default_level;
	config.console.colors = false;
	config.console.to_cerr = true; // Use cerr to avoid interference with CLI output that goes to stdout
	config.file.enable = false;
	return config;
}

nano::log_config nano::log_config::daemon_default ()
{
	log_config config{};
	config.default_level = nano::log::level::info;
	return config;
}

nano::log_config nano::log_config::tests_default ()
{
	log_config config{};
	config.default_level = nano::log::level::off;
	config.file.enable = false;
	return config;
}

nano::log_config nano::log_config::dummy_default ()
{
	log_config config{};
	config.default_level = nano::log::level::off;
	config.flush_level = nano::log::level::off;
	config.console.enable = false;
	config.file.enable = false;
	return config;
}

nano::log_config nano::log_config::sample_config ()
{
	log_config config{};
	config.default_level = nano::log::level::info;
	config.levels = default_levels (nano::log::level::info); // Populate with default levels
	return config;
}

/*
 * logging config
 */

nano::error nano::log_config::serialize_toml (nano::tomlconfig & toml) const
{
	nano::tomlconfig config_toml;
	serialize (config_toml);
	toml.put_child ("log", config_toml);

	return toml.get_error ();
}

nano::error nano::log_config::deserialize_toml (nano::tomlconfig & toml)
{
	try
	{
		auto logging_l = toml.get_optional_child ("log");
		if (logging_l)
		{
			deserialize (*logging_l);
		}
	}
	catch (std::invalid_argument const & ex)
	{
		toml.get_error ().set (ex.what ());
	}

	return toml.get_error ();
}

void nano::log_config::serialize (nano::tomlconfig & toml) const
{
	toml.put ("default_level", std::string{ to_string (default_level) });
	toml.put ("flush_level", std::string{ to_string (flush_level) });

	nano::tomlconfig console_config;
	console_config.put ("enable", console.enable);
	console_config.put ("to_cerr", console.to_cerr);
	console_config.put ("colors", console.colors);
	toml.put_child ("console", console_config);

	nano::tomlconfig file_config;
	file_config.put ("enable", file.enable);
	file_config.put ("max_size", file.max_size);
	file_config.put ("rotation_count", file.rotation_count);
	toml.put_child ("file", file_config);

	nano::tomlconfig levels_config;
	for (auto const & [logger_id, level] : levels)
	{
		auto logger_name = to_string (logger_id.first);
		levels_config.put (std::string{ logger_name }, std::string{ to_string (level) });
	}
	toml.put_child ("levels", levels_config);
}

void nano::log_config::deserialize (nano::tomlconfig & toml)
{
	if (toml.has_key ("default_level"))
	{
		auto default_level_l = toml.get<std::string> ("default_level");
		default_level = nano::log::parse_level (default_level_l);
	}

	if (toml.has_key ("flush_level"))
	{
		auto flush_level_l = toml.get<std::string> ("flush_level");
		flush_level = nano::log::parse_level (flush_level_l);
	}

	if (toml.has_key ("console"))
	{
		auto console_config = toml.get_required_child ("console");
		console_config.get ("enable", console.enable);
		console_config.get ("to_cerr", console.to_cerr);
		console_config.get ("colors", console.colors);
	}

	if (toml.has_key ("file"))
	{
		auto file_config = toml.get_required_child ("file");
		file_config.get ("enable", file.enable);
		file_config.get ("max_size", file.max_size);
		file_config.get ("rotation_count", file.rotation_count);
	}

	if (toml.has_key ("levels"))
	{
		auto levels_config = toml.get_required_child ("levels");
		for (auto & level : levels_config.get_values<std::string> ())
		{
			try
			{
				auto & [name_str, level_str] = level;
				auto logger_level = nano::log::parse_level (level_str);
				auto logger_id = nano::log::parse_logger_id (name_str);

				levels[logger_id] = logger_level;
			}
			catch (std::invalid_argument const & ex)
			{
				// Ignore but warn about invalid logger names
				std::cerr << "Problem processing log config: " << ex.what () << std::endl;
			}
		}
	}
}

std::map<nano::log::logger_id, nano::log::level> nano::log_config::default_levels (nano::log::level default_level)
{
	std::map<nano::log::logger_id, nano::log::level> result;
	for (auto const & type : nano::log::all_types ())
	{
		result.emplace (std::make_pair (type, nano::log::detail::all), default_level);
	}
	return result;
}

/*
 * config loading
 */

std::vector<nano::env_override> nano::log_config::env_overrides ()
{
	// Default log level, e.g. "NANO_LOG=debug"
	auto result = nano::read_env_overrides ({
	{ "NANO_LOG", "log.default_level" },
	});

	// Per logger levels, e.g. "NANO_LOG_LEVELS=ledger=debug,node=trace"
	if (auto levels = nano::env::get ("NANO_LOG_LEVELS"))
	{
		for (auto const & entry : nano::util::split (*levels, ","))
		{
			// Checked here, since deserializing skips an invalid entry that would otherwise be reported as used
			try
			{
				auto parts = nano::util::split (entry, "=");
				if (parts.size () != 2)
				{
					throw std::invalid_argument ("Invalid entry: " + entry);
				}
				auto logger_id = nano::log::parse_logger_id (parts[0]);
				auto level = nano::log::parse_level (parts[1]);
				result.push_back ({ "NANO_LOG_LEVELS", "log.levels." + nano::log::to_string (logger_id), std::string{ nano::log::to_string (level) } });
			}
			catch (std::invalid_argument const & ex)
			{
				std::cerr << "Invalid log level from NANO_LOG_LEVELS environment variable: " << ex.what () << std::endl;
			}
		}
	}
	return result;
}

// Using std::cerr here, since logging may not be initialized yet
nano::log_config nano::load_log_config (nano::log_config fallback, const std::filesystem::path & data_path, const std::vector<std::string> & config_overrides)
{
	try
	{
		auto config = nano::load_config_file<nano::log_config> (fallback, log_config_filename, data_path, config_overrides, nano::log_config::env_overrides ());

		// The trace format has no config file key, so the environment variable is its only setting
		if (auto env_tracing_format = nano::env::get ("NANO_TRACE_FORMAT"))
		{
			try
			{
				auto tracing_format = nano::log::parse_tracing_format (*env_tracing_format);
				config.tracing_format = tracing_format;

				std::cerr << "Using trace format from NANO_TRACE_FORMAT environment variable: " << to_string (tracing_format) << std::endl;
			}
			catch (std::invalid_argument const & ex)
			{
				std::cerr << "Invalid trace format from NANO_TRACE_FORMAT environment variable: " << ex.what () << std::endl;
			}
		}

		auto tracing_configured = [&] () {
			if (config.default_level == nano::log::level::trace)
			{
				return true;
			}
			for (auto const & [logger_id, level] : config.levels)
			{
				if (level == nano::log::level::trace)
				{
					return true;
				}
			}
			return false;
		};

		if (tracing_configured () && !is_tracing_enabled ())
		{
			std::cerr << "WARNING: Tracing is not enabled in this build, but log level is set to trace" << std::endl;
		}

		return config;
	}
	catch (std::runtime_error const & ex)
	{
		std::cerr << "Unable to load log config. Using defaults. Error: " << ex.what () << std::endl;
	}
	return fallback;
}

std::string nano::log::to_string (nano::log::logger_id logger_id)
{
	auto const & [type, detail] = logger_id;
	if (detail == nano::log::detail::all)
	{
		return fmt::format ("{}", to_string (type));
	}
	else
	{
		return fmt::format ("{}::{}", to_string (type), to_string (detail));
	}
}

/**
 * Parse `logger_name[:logger_detail]` into a pair of `log::type` and `log::detail`
 * @throw std::invalid_argument if `logger_name` or `logger_detail` are invalid
 */
nano::log::logger_id nano::log::parse_logger_id (const std::string & logger_name)
{
	auto parts = nano::util::split (logger_name, "::");
	if (parts.size () == 1)
	{
		return { nano::log::parse_type (parts[0]), nano::log::detail::all };
	}
	if (parts.size () == 2)
	{
		return { nano::log::parse_type (parts[0]), nano::log::parse_detail (parts[1]) };
	}
	throw std::invalid_argument ("Invalid logger name: " + logger_name);
}

/*
 *
 */

spdlog::level::level_enum nano::to_spdlog_level (nano::log::level level)
{
	switch (level)
	{
		case nano::log::level::off:
			return spdlog::level::off;
		case nano::log::level::critical:
			return spdlog::level::critical;
		case nano::log::level::error:
			return spdlog::level::err;
		case nano::log::level::warn:
			return spdlog::level::warn;
		case nano::log::level::info:
			return spdlog::level::info;
		case nano::log::level::debug:
			return spdlog::level::debug;
		case nano::log::level::trace:
			return spdlog::level::trace;
	}
	debug_assert (false, "Invalid log level");
	return spdlog::level::off;
}

nano::log::level nano::from_spdlog_level (spdlog::level::level_enum level)
{
	switch (level)
	{
		case spdlog::level::off:
			return nano::log::level::off;
		case spdlog::level::critical:
			return nano::log::level::critical;
		case spdlog::level::err:
			return nano::log::level::error;
		case spdlog::level::warn:
			return nano::log::level::warn;
		case spdlog::level::info:
			return nano::log::level::info;
		case spdlog::level::debug:
			return nano::log::level::debug;
		case spdlog::level::trace:
			return nano::log::level::trace;
		case spdlog::level::n_levels:
			break;
	}
	debug_assert (false, "Invalid log level");
	return nano::log::level::off;
}

bool nano::log::is_paced (nano::log::level level, nano::log::level threshold, nano::log::pace_mode mode)
{
	switch (mode)
	{
		case nano::log::pace_mode::own_level:
		{
			// Info and above count as one level, so a logger at info paces warnings and errors too
			auto const paced_from = std::min (level, nano::log::level::info);
			return threshold >= paced_from;
		}
		case nano::log::pace_mode::all_levels:
		{
			return true;
		}
	}
	debug_assert (false);
	return true;
}
