#include <nano/lib/files.hpp>
#include <nano/lib/formatting.hpp>
#include <nano/lib/logging.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <ostream>
#include <stdexcept>
#include <system_error>

using namespace std::chrono_literals;

namespace
{
struct non_copyable
{
	non_copyable () = default;
	non_copyable (non_copyable const &) = delete;
	non_copyable (non_copyable &&) = default;
	non_copyable & operator= (non_copyable const &) = delete;
	non_copyable & operator= (non_copyable &&) = default;

	friend std::ostream & operator<< (std::ostream & os, non_copyable const & nc)
	{
		os << "non_copyable";
		return os;
	}
};
}

TEST (tracing, no_copy)
{
	non_copyable nc;

	nano::logger logger;
	logger.trace (nano::log::type::test, nano::log::detail::test, nano::log::arg{ "non_copyable", nc });
}

namespace
{
struct non_moveable
{
	non_moveable () = default;
	non_moveable (non_moveable const &) = delete;
	non_moveable (non_moveable &&) = delete;
	non_moveable & operator= (non_moveable const &) = delete;
	non_moveable & operator= (non_moveable &&) = delete;

	friend std::ostream & operator<< (std::ostream & os, non_moveable const & nm)
	{
		os << "non_moveable";
		return os;
	}
};
}

TEST (tracing, no_move)
{
	non_moveable nm;

	nano::logger logger;
	logger.trace (nano::log::type::test, nano::log::detail::test, nano::log::arg{ "non_moveable", nm });
}

TEST (log_format, as_size)
{
	auto format = [] (std::uintmax_t value) {
		return fmt::format ("{}", nano::log::as_size (value));
	};

	ASSERT_EQ (format (0), "0 B");
	ASSERT_EQ (format (1023), "1023 B");
	ASSERT_EQ (format (1024), "1.00 KiB");
	ASSERT_EQ (format (1024 * 1024), "1.00 MiB");
	ASSERT_EQ (format (3ULL * 1024 * 1024 * 1024 / 2), "1.50 GiB");
	ASSERT_EQ (format (1024ULL * 1024 * 1024 * 1024), "1.00 TiB");
	// Largest unit is used even when the value overflows it
	ASSERT_EQ (format (2048ULL * 1024 * 1024 * 1024 * 1024), "2048.00 TiB");
}

TEST (log_format, as_disk_space)
{
	auto format = [] (std::uintmax_t capacity, std::uintmax_t available) {
		return fmt::format ("{}", nano::log::as_disk_space (nano::disk_space_info{ .capacity = capacity, .available = available }));
	};

	ASSERT_EQ (format (1024ULL * 1024 * 1024 * 1024, 512ULL * 1024 * 1024 * 1024), "512.00 GiB available of 1.00 TiB (50.0% free)");
	ASSERT_EQ (format (1024 * 1024, 0), "0 B available of 1.00 MiB (0.0% free)");
	// An unknown capacity must not divide by zero
	ASSERT_EQ (format (0, 0), "0 B available of 0 B (0.0% free)");
}

TEST (log_parse, parse_level)
{
	ASSERT_EQ (nano::log::parse_level ("error"), nano::log::level::error);
	ASSERT_EQ (nano::log::parse_level ("off"), nano::log::level::off);
	ASSERT_THROW (nano::log::parse_level ("enumnotpresent"), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_level (""), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_level ("_last"), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_level ("_error"), std::invalid_argument);
}

TEST (log_parse, parse_type)
{
	ASSERT_EQ (nano::log::parse_type ("node"), nano::log::type::node);
	ASSERT_THROW (nano::log::parse_type ("enumnotpresent"), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_type (""), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_type ("_last"), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_type ("_node"), std::invalid_argument);
}

TEST (log_parse, parse_detail)
{
	ASSERT_EQ (nano::log::parse_detail ("all"), nano::log::detail::all);
	ASSERT_EQ (nano::log::parse_detail ("test"), nano::log::detail::test);
	ASSERT_THROW (nano::log::parse_detail ("enumnotpresent"), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_detail (""), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_detail ("_last"), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_detail ("_all"), std::invalid_argument);
}

TEST (log_parse, parse_logger_id)
{
	ASSERT_EQ (nano::log::parse_logger_id ("node"), std::make_pair (nano::log::type::node, nano::log::detail::all));
	ASSERT_EQ (nano::log::parse_logger_id ("node::all"), std::make_pair (nano::log::type::node, nano::log::detail::all));
	ASSERT_EQ (nano::log::parse_logger_id ("node::test"), std::make_pair (nano::log::type::node, nano::log::detail::test));
	ASSERT_THROW (nano::log::parse_logger_id ("_last"), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_logger_id ("node::enumnotpresent"), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_logger_id ("node::"), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_logger_id ("node::_all"), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_logger_id ("enumnotpresent"), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_logger_id ("invalid."), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_logger_id ("invalid._all"), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_logger_id ("::"), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_logger_id ("::all"), std::invalid_argument);
	ASSERT_THROW (nano::log::parse_logger_id (""), std::invalid_argument);
}
/*
 * An error code is rendered as its message followed by its value and category, whatever the category.
 */
TEST (log_format, as_error)
{
	auto format = [] (std::error_code const & ec) {
		return fmt::format ("{}", nano::log::as_error (ec));
	};

	// An error from the generic category
	auto const refused = std::make_error_code (std::errc::connection_refused);
	ASSERT_EQ (format (refused), fmt::format ("{} {}:generic", refused.message (), refused.value ()));

	// Success, from the system category
	std::error_code const success{};
	ASSERT_EQ (format (success), fmt::format ("{} 0:system", success.message ()));
}

/*
 * In its own level mode a logger paces the lines it logs at its own level, with info and above counting as one level, and logs every line of a level above that.
 * In all levels mode it paces every line it logs.
 */
TEST (log_pace_mode, is_paced)
{
	auto const own_level = nano::log::pace_mode::own_level;
	auto const all_levels = nano::log::pace_mode::all_levels;

	// A logger at trace logs every line above trace of its own level messages
	ASSERT_FALSE (nano::log::is_paced (nano::log::level::debug, nano::log::level::trace, own_level));
	ASSERT_FALSE (nano::log::is_paced (nano::log::level::info, nano::log::level::trace, own_level));
	ASSERT_FALSE (nano::log::is_paced (nano::log::level::warn, nano::log::level::trace, own_level));

	// A logger at debug paces debug lines and logs every line above them
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::debug, nano::log::level::debug, own_level));
	ASSERT_FALSE (nano::log::is_paced (nano::log::level::info, nano::log::level::debug, own_level));
	ASSERT_FALSE (nano::log::is_paced (nano::log::level::warn, nano::log::level::debug, own_level));
	ASSERT_FALSE (nano::log::is_paced (nano::log::level::error, nano::log::level::debug, own_level));
	ASSERT_FALSE (nano::log::is_paced (nano::log::level::critical, nano::log::level::debug, own_level));

	// A logger at info paces info and everything above it
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::info, nano::log::level::info, own_level));
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::warn, nano::log::level::info, own_level));
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::error, nano::log::level::info, own_level));
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::critical, nano::log::level::info, own_level));

	// A logger at warn paces warnings and errors
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::warn, nano::log::level::warn, own_level));
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::error, nano::log::level::warn, own_level));

	// In all levels mode even the most verbose logger paces every line
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::debug, nano::log::level::trace, all_levels));
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::info, nano::log::level::trace, all_levels));
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::info, nano::log::level::debug, all_levels));
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::warn, nano::log::level::debug, all_levels));
	ASSERT_TRUE (nano::log::is_paced (nano::log::level::info, nano::log::level::info, all_levels));
}

/*
 * A paced message is named by the place its log type is written: two places differ even for the same type, and one place keeps its identity however often it runs.
 */
TEST (log_site, identity)
{
	// One log type written at two places
	nano::log::site first{ nano::log::type::test };
	nano::log::site second{ nano::log::type::test };
	ASSERT_NE (first.id, second.id);
	ASSERT_EQ (nano::log::type::test, first.type);
	ASSERT_EQ (nano::log::type::test, second.type);

	// One place reached twice
	auto const place = [] () {
		nano::log::site here{ nano::log::type::test };
		return here.id;
	};
	ASSERT_EQ (place (), place ());
}

/*
 * A paced handle lets the first line out for a place and its keys and holds the place back until the period has passed, while other keys go out.
 * A paced line goes out every time from a logger more verbose than its level, and a line below the logger's level never goes out.
 */
TEST (log_site, due_holds_back)
{
	// Log nowhere for the length of the test, the test type at info and the generic type at debug, and go back to the test defaults after
	auto config = nano::log_config::tests_default ();
	config.console.enable = false;
	config.levels[{ nano::log::type::test, nano::log::detail::all }] = nano::log::level::info;
	config.levels[{ nano::log::type::generic, nano::log::detail::all }] = nano::log::level::debug;
	nano::logger::initialize_for_tests (config);
	struct restore_logging
	{
		~restore_logging ()
		{
			nano::logger::initialize_for_tests (nano::log_config::tests_default ());
		}
	} restore;

	nano::logger logger;
	auto const paced = [&logger] (int key) {
		return logger.paced (1h, key).due (nano::log::type::test, nano::log::level::warn);
	};
	auto const throttled = [&logger] (int key) {
		return logger.throttled (1h, key).due (nano::log::type::test, nano::log::level::info);
	};

	// A warning paced at info: the first line goes out, a repeat is held back, another key goes out
	ASSERT_TRUE (paced (/* key */ 1));
	ASSERT_FALSE (paced (/* key */ 1));
	ASSERT_TRUE (paced (/* key */ 2));

	// An info line throttled at info behaves the same
	ASSERT_TRUE (throttled (/* key */ 1));
	ASSERT_FALSE (throttled (/* key */ 1));
	ASSERT_TRUE (throttled (/* key */ 2));

	// A paced info line from a logger at debug goes out every time, a throttled one does not
	auto const verbose_paced = [&logger] () {
		return logger.paced (1h).due (nano::log::type::generic, nano::log::level::info);
	};
	auto const verbose_throttled = [&logger] () {
		return logger.throttled (1h).due (nano::log::type::generic, nano::log::level::info);
	};
	ASSERT_TRUE (verbose_paced ());
	ASSERT_TRUE (verbose_paced ());
	ASSERT_TRUE (verbose_throttled ());
	ASSERT_FALSE (verbose_throttled ());

	// A debug line from a logger at info never goes out
	ASSERT_FALSE (logger.throttled (1h).due (nano::log::type::test, nano::log::level::debug));
}
