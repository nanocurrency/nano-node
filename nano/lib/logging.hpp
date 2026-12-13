#pragma once

#include <nano/lib/formatting.hpp>
#include <nano/lib/fwd.hpp>
#include <nano/lib/hashing.hpp>
#include <nano/lib/locks.hpp>
#include <nano/lib/log_pacing.hpp>
#include <nano/lib/logging_enums.hpp>
#include <nano/lib/logging_utils.hpp>
#include <nano/lib/object_stream.hpp>
#include <nano/lib/object_stream_adapters.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <concepts>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <source_location>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <fmt/ostream.h>
#include <spdlog/spdlog.h>

namespace nano::log
{
template <class T>
struct arg
{
	std::string_view name;
	T const & value;
};

using logger_id = std::pair<nano::log::type, nano::log::detail>;

std::string to_string (logger_id);
logger_id parse_logger_id (std::string const &);

// Whether a logger logging from `threshold` paces the lines it logs at `level` in the given mode rather than logging every one
bool is_paced (nano::log::level level, nano::log::level threshold, nano::log::pace_mode mode);

/**
 * Log type of a paced call together with the place it was written, which names the paced message.
 * Made implicitly where such a call names its log type, which therefore has to be a constant
 */
class site final
{
public:
	consteval site (nano::log::type type, std::source_location location = std::source_location::current ());

public:
	nano::log::type const type;
	uint64_t const id; // Hash of the file, line and column
	std::source_location const location; // Where the call is written
};

/**
 * Line of a lazy paced logging call, empty when its pace holds it back.
 * Returned for the caller to check and format, or handed to the call's callback once the pace lets it out.
 * It borrows the logger the call was made on, which has to outlive it
 */
class line final
{
public:
	// Whether the pace let the line out, so that it is worth computing and formatting
	explicit operator bool () const;

	// Formats the line and logs it, an empty line logs nothing
	template <class... Args>
	void format (spdlog::format_string_t<Args...> fmt, Args &&... args);

private:
	friend class nano::paced_logger;

	line () = default;
	line (spdlog::logger &, nano::log::level);

private:
	spdlog::logger * const spd_logger{ nullptr }; // Null for an empty line
	nano::log::level const level{};
};
}

namespace nano
{
consteval bool is_tracing_enabled ()
{
#ifdef NANO_TRACING
	return true;
#else
	return false;
#endif
}

class log_config final
{
public:
	nano::error serialize_toml (nano::tomlconfig &) const;
	nano::error deserialize_toml (nano::tomlconfig &);

	/** Keys of the log config file that environment variables set, see read_config_file */
	static std::vector<nano::env_override> env_overrides ();

private:
	void serialize (nano::tomlconfig &) const;
	void deserialize (nano::tomlconfig &);

public:
	nano::log::level default_level{ nano::log::level::info };
	nano::log::level flush_level{ nano::log::level::error };

	std::map<nano::log::logger_id, nano::log::level> levels;

	struct console_config
	{
		bool enable{ true };
		bool colors{ true };
		bool to_cerr{ false };
	};

	struct file_config
	{
		bool enable{ true };
		std::size_t max_size{ 32 * 1024 * 1024 };
		std::size_t rotation_count{ 4 };
	};

	console_config console;
	file_config file;

	nano::log::tracing_format tracing_format{ nano::log::tracing_format::standard };

public: // Predefined defaults
	static log_config cli_default (nano::log::level default_level = nano::log::level::critical);
	static log_config daemon_default ();
	static log_config tests_default ();
	static log_config dummy_default (); // For empty logger
	static log_config sample_config (); // For auto-generated sample config files

private:
	/// Returns placeholder log levels for all loggers
	static std::map<nano::log::logger_id, nano::log::level> default_levels (nano::log::level);
};

nano::log_config load_log_config (nano::log_config fallback, std::filesystem::path const & data_path, std::vector<std::string> const & config_overrides = {});

// Conversions between the node's log levels and spdlog's
spdlog::level::level_enum to_spdlog_level (nano::log::level);
nano::log::level from_spdlog_level (spdlog::level::level_enum);

/**
 * Logging calls, made through logger::paced or logger::throttled, that let a message out at most once per period for each combination of keys.
 * A message is named by the place its call is written, so every line logged from there shares a pace.
 * Its pace mode says whether a logger running more verbose than the message logs every line of it
 */
class paced_logger final
{
public:
	using clock = std::chrono::steady_clock;

public:
	template <class... Args>
	void debug (nano::log::site site, spdlog::format_string_t<Args...> fmt, Args &&... args);

	template <class... Args>
	void info (nano::log::site site, spdlog::format_string_t<Args...> fmt, Args &&... args);

	template <class... Args>
	void warn (nano::log::site site, spdlog::format_string_t<Args...> fmt, Args &&... args);

	template <class... Args>
	void error (nano::log::site site, spdlog::format_string_t<Args...> fmt, Args &&... args);

	template <class... Args>
	void critical (nano::log::site site, spdlog::format_string_t<Args...> fmt, Args &&... args);

	// Lazy forms, for a line whose arguments take work to compute: the line comes back empty when it is held back, so its arguments are worth computing only when it is not
	[[nodiscard]] nano::log::line debug (nano::log::site site);
	[[nodiscard]] nano::log::line info (nano::log::site site);
	[[nodiscard]] nano::log::line warn (nano::log::site site);
	[[nodiscard]] nano::log::line error (nano::log::site site);
	[[nodiscard]] nano::log::line critical (nano::log::site site);

	// Lazy forms with a callback, which runs only when the line goes out and formats the line it is handed
	template <std::invocable<nano::log::line &> Callback>
	void debug (nano::log::site site, Callback callback);

	template <std::invocable<nano::log::line &> Callback>
	void info (nano::log::site site, Callback callback);

	template <std::invocable<nano::log::line &> Callback>
	void warn (nano::log::site site, Callback callback);

	template <std::invocable<nano::log::line &> Callback>
	void error (nano::log::site site, Callback callback);

	template <std::invocable<nano::log::line &> Callback>
	void critical (nano::log::site site, Callback callback);

	// Whether a line at `level` written here would go out now, for code only worth running when it does; a true answer counts as that line
	bool due (nano::log::site site, nano::log::level level);

private:
	friend class logger;

	paced_logger (logger & owner, nano::log::pace_mode mode, clock::duration period, uint64_t key);

	// Logs the line if its message is not held back
	template <class... Args>
	void log (nano::log::level level, nano::log::site site, spdlog::format_string_t<Args...> fmt, Args &&... args);

	// Hands the line to the callback if its message is not held back
	template <std::invocable<nano::log::line &> Callback>
	void log (nano::log::level level, nano::log::site site, Callback && callback);

	// The line at `level` written at the site, empty when its message is held back
	nano::log::line admit (nano::log::level level, nano::log::site site);

private:
	logger & owner;
	nano::log::pace_mode const mode; // Levels at which the message is held back
	clock::duration const period; // How long a logged line holds its message back
	uint64_t const key; // Hash of the keys the message is paced under
};

class logger final
{
public:
	using clock = std::chrono::steady_clock;

public:
	explicit logger (std::string identifier = "");
	~logger ();

	// Disallow copies
	logger (logger const &) = delete;

public:
	static void initialize (nano::log_config fallback, std::optional<std::filesystem::path> data_path = std::nullopt, std::vector<std::string> const & config_overrides = {});
	static void initialize_for_tests (nano::log_config fallback);
	static void initialize_dummy (); // TODO: This is less than ideal, provide `nano::dummy_logger ()` instead
	static void flush ();

private:
	static bool global_initialized;
	static nano::log_config global_config;
	static std::vector<spdlog::sink_ptr> global_sinks;
	static std::function<std::string (nano::log::logger_id, std::string identifier)> global_name_formatter;
	static nano::object_stream_config global_tracing_config;

	static void initialize_common (nano::log_config const &, std::optional<std::filesystem::path> data_path);

public:
	// Logs the type from this level up on this logger only, in place of the level the config gives the type; its trace events keep the configured levels
	void set_level (nano::log::type type, nano::log::level level);

	template <class... Args>
	void log (nano::log::level level, nano::log::type type, spdlog::format_string_t<Args...> fmt, Args &&... args);

	template <class... Args>
	void debug (nano::log::type type, spdlog::format_string_t<Args...> fmt, Args &&... args);

	template <class... Args>
	void info (nano::log::type type, spdlog::format_string_t<Args...> fmt, Args &&... args);

	template <class... Args>
	void warn (nano::log::type type, spdlog::format_string_t<Args...> fmt, Args &&... args);

	template <class... Args>
	void error (nano::log::type type, spdlog::format_string_t<Args...> fmt, Args &&... args);

	template <class... Args>
	void critical (nano::log::type type, spdlog::format_string_t<Args...> fmt, Args &&... args);

	/**
	 * Returns a handle whose logging calls let each message out at most once per period for each combination of keys.
	 * A logger at debug or trace logs every line of a message above its own level instead; info and above count as one level, so a logger at info still paces warnings.
	 * Example: `logger.paced (1h, peer).warn (...)`
	 */
	template <class... Keys>
	paced_logger paced (clock::duration period, Keys const &... keys) &;

	// The handle and the lines it hands out borrow the logger, so a temporary one cannot make them
	template <class... Keys>
	paced_logger paced (clock::duration period, Keys const &... keys) && = delete;

	/**
	 * Returns a handle whose logging calls let each message out at most once per period for each combination of keys, at every level the logger logs.
	 * Example: `logger.throttled (15s).info (...)`
	 */
	template <class... Keys>
	paced_logger throttled (clock::duration period, Keys const &... keys) &;

	// The handle and the lines it hands out borrow the logger, so a temporary one cannot make them
	template <class... Keys>
	paced_logger throttled (clock::duration period, Keys const &... keys) && = delete;

public:
	template <typename... Args>
	void trace (nano::log::type type, nano::log::detail detail, Args &&... args);

private:
	// Names a trace event by its type and detail
	struct event_formatter final
	{
		nano::log::type type;
		nano::log::detail detail;
	};

	// Renders a trace event as `type::detail`
	friend std::ostream & operator<< (std::ostream &, event_formatter const &);

private:
	const std::string identifier;

	// Loggers made so far, one for each type and detail in use
	std::map<nano::log::logger_id, std::shared_ptr<spdlog::logger>> spd_loggers;
	std::shared_mutex mutex;

	// Logger of each type once it is made, so that later lookups take no lock
	std::array<std::atomic<spdlog::logger *>, magic_enum::customize::enum_range<nano::log::type>::max + 1> spd_loggers_by_type{};

	// Paced messages currently held back
	nano::log::pacing_memo pacing;

	// Place each site id was first seen at, which debug builds keep to catch two places sharing an id
	nano::locked<std::unordered_map<uint64_t, std::source_location>> site_places;

private:
	friend class paced_logger;

	spdlog::logger & get_logger (nano::log::type, nano::log::detail = nano::log::detail::all);
	std::shared_ptr<spdlog::logger> make_logger (nano::log::logger_id);
	nano::log::level find_level (nano::log::logger_id) const;

	// Whether a line of the paced message written at the site goes out now through the spdlog logger of its type
	bool admit_paced (spdlog::logger const &, paced_logger const &, nano::log::level, nano::log::site);

	// Whether the site's id has only ever come from the site's own place, which is noted on first sight
	bool site_unique (nano::log::site const &);

	// Hash of the keys a message is paced under, in order
	template <class... Keys>
	static uint64_t hash_keys (Keys const &... keys);
};

/**
 * Returns a logger instance that can be used before node specific logging is available.
 * Should only be used for logging that happens during startup and initialization, since it won't contain node specific identifier.
 */
nano::logger & default_logger ();
}

consteval nano::log::site::site (nano::log::type type_a, std::source_location location_a) :
	type{ type_a },
	id{ nano::location_hash (location_a) },
	location{ location_a }
{
}

template <class... Args>
void nano::paced_logger::debug (nano::log::site site, spdlog::format_string_t<Args...> fmt, Args &&... args)
{
	log (nano::log::level::debug, site, fmt, std::forward<Args> (args)...);
}

template <class... Args>
void nano::paced_logger::info (nano::log::site site, spdlog::format_string_t<Args...> fmt, Args &&... args)
{
	log (nano::log::level::info, site, fmt, std::forward<Args> (args)...);
}

template <class... Args>
void nano::paced_logger::warn (nano::log::site site, spdlog::format_string_t<Args...> fmt, Args &&... args)
{
	log (nano::log::level::warn, site, fmt, std::forward<Args> (args)...);
}

template <class... Args>
void nano::paced_logger::error (nano::log::site site, spdlog::format_string_t<Args...> fmt, Args &&... args)
{
	log (nano::log::level::error, site, fmt, std::forward<Args> (args)...);
}

template <class... Args>
void nano::paced_logger::critical (nano::log::site site, spdlog::format_string_t<Args...> fmt, Args &&... args)
{
	log (nano::log::level::critical, site, fmt, std::forward<Args> (args)...);
}

template <std::invocable<nano::log::line &> Callback>
void nano::paced_logger::debug (nano::log::site site, Callback callback)
{
	log (nano::log::level::debug, site, std::move (callback));
}

template <std::invocable<nano::log::line &> Callback>
void nano::paced_logger::info (nano::log::site site, Callback callback)
{
	log (nano::log::level::info, site, std::move (callback));
}

template <std::invocable<nano::log::line &> Callback>
void nano::paced_logger::warn (nano::log::site site, Callback callback)
{
	log (nano::log::level::warn, site, std::move (callback));
}

template <std::invocable<nano::log::line &> Callback>
void nano::paced_logger::error (nano::log::site site, Callback callback)
{
	log (nano::log::level::error, site, std::move (callback));
}

template <std::invocable<nano::log::line &> Callback>
void nano::paced_logger::critical (nano::log::site site, Callback callback)
{
	log (nano::log::level::critical, site, std::move (callback));
}

template <class... Args>
void nano::paced_logger::log (nano::log::level level, nano::log::site site, spdlog::format_string_t<Args...> fmt, Args &&... args)
{
	auto & spd_logger = owner.get_logger (site.type);
	if (owner.admit_paced (spd_logger, *this, level, site))
	{
		spd_logger.log (nano::to_spdlog_level (level), fmt, std::forward<Args> (args)...);
	}
}

template <std::invocable<nano::log::line &> Callback>
void nano::paced_logger::log (nano::log::level level, nano::log::site site, Callback && callback)
{
	if (auto line = admit (level, site))
	{
		std::invoke (std::forward<Callback> (callback), line);
	}
}

template <class... Args>
void nano::log::line::format (spdlog::format_string_t<Args...> fmt, Args &&... args)
{
	if (spd_logger)
	{
		spd_logger->log (nano::to_spdlog_level (level), fmt, std::forward<Args> (args)...);
	}
}

template <class... Args>
void nano::logger::log (nano::log::level level, nano::log::type type, spdlog::format_string_t<Args...> fmt, Args &&... args)
{
	get_logger (type).log (nano::to_spdlog_level (level), fmt, std::forward<Args> (args)...);
}

template <class... Args>
void nano::logger::debug (nano::log::type type, spdlog::format_string_t<Args...> fmt, Args &&... args)
{
	get_logger (type).debug (fmt, std::forward<Args> (args)...);
}

template <class... Args>
void nano::logger::info (nano::log::type type, spdlog::format_string_t<Args...> fmt, Args &&... args)
{
	get_logger (type).info (fmt, std::forward<Args> (args)...);
}

template <class... Args>
void nano::logger::warn (nano::log::type type, spdlog::format_string_t<Args...> fmt, Args &&... args)
{
	get_logger (type).warn (fmt, std::forward<Args> (args)...);
}

template <class... Args>
void nano::logger::error (nano::log::type type, spdlog::format_string_t<Args...> fmt, Args &&... args)
{
	get_logger (type).error (fmt, std::forward<Args> (args)...);
}

template <class... Args>
void nano::logger::critical (nano::log::type type, spdlog::format_string_t<Args...> fmt, Args &&... args)
{
	get_logger (type).critical (fmt, std::forward<Args> (args)...);
}

template <class... Keys>
auto nano::logger::paced (clock::duration period, Keys const &... keys) & -> paced_logger
{
	return { *this, nano::log::pace_mode::own_level, period, hash_keys (keys...) };
}

template <class... Keys>
auto nano::logger::throttled (clock::duration period, Keys const &... keys) & -> paced_logger
{
	return { *this, nano::log::pace_mode::all_levels, period, hash_keys (keys...) };
}

template <class... Keys>
uint64_t nano::logger::hash_keys (Keys const &... keys)
{
	// Hashed in order, so a message paced per peer keeps a separate pace for each peer; the offset makes a key hashing to zero count too
	uint64_t key = 0;
	((key = nano::mix64 (key ^ (std::hash<Keys>{}(keys) + 0x9e3779b97f4a7c15ULL))), ...);
	return key;
}

template <typename... Args>
void nano::logger::trace (nano::log::type type, nano::log::detail detail, Args &&... args)
{
	if constexpr (is_tracing_enabled ())
	{
		debug_assert (detail != nano::log::detail::all);

		// Include info about precise time of the event
		auto now = std::chrono::high_resolution_clock::now ();

		auto & logger = get_logger (type, detail);
		logger.trace ("{}",
		nano::streamed_args (global_tracing_config,
		nano::log::arg{ "event", event_formatter{ type, detail } },
		nano::log::arg{ "time", nano::log::microseconds (now) },
		std::forward<Args> (args)...));
	}
}