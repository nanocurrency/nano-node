#include <nano/boost/asio/ip/address_v6.hpp>
#include <nano/lib/config.hpp>
#include <nano/lib/config_file.hpp>
#include <nano/lib/config_template.hpp>
#include <nano/lib/env.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/tomlconfig.hpp>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

TEST (tomlconfig, optional_child)
{
	std::stringstream ss;
	ss << R"toml(
		[child]
		val=1
	)toml";

	nano::tomlconfig t;
	t.read (ss);
	auto c1 = t.get_required_child ("child");
	int val = 0;
	c1.get_required ("val", val);
	ASSERT_EQ (val, 1);
	auto c2 = t.get_optional_child ("child2");
	ASSERT_FALSE (c2);
}

/** A missing required child sets an error and yields an empty table instead of aliasing the parent */
TEST (tomlconfig, required_child_missing)
{
	std::stringstream ss;
	ss << R"toml(
		val=1
	)toml";

	nano::tomlconfig t;
	t.read (ss);
	auto child = t.get_required_child ("child");
	ASSERT_TRUE (t.get_error ());
	ASSERT_EQ (t.get_error (), nano::error_config::missing_value);
	ASSERT_TRUE (child.empty ());
	ASSERT_FALSE (child.has_key ("val"));
}

/** A key holding a plain value cannot be opened as a child table */
TEST (tomlconfig, child_not_table)
{
	std::stringstream ss;
	ss << R"toml(
		child=1
	)toml";

	nano::tomlconfig t;
	t.read (ss);
	ASSERT_FALSE (t.get_optional_child ("child"));
	ASSERT_TRUE (t.get_error ());
	ASSERT_EQ (t.get_error (), nano::error_config::invalid_value);
	t.get_error ().clear ();

	auto child = t.get_required_child ("child");
	ASSERT_TRUE (t.get_error ());
	ASSERT_EQ (t.get_error (), nano::error_config::invalid_value);
	ASSERT_TRUE (child.empty ());
}

/** The first failure a document produces survives a later structural error */
TEST (tomlconfig, first_error_wins)
{
	std::stringstream ss;
	ss << R"toml(
		num = "not a number"
		child = 1
	)toml";

	nano::tomlconfig t;
	t.read (ss);
	uint16_t num = 0;
	t.get<uint16_t> ("num", num);
	std::string const expected = "num is not an integer between 0 and 65535";
	ASSERT_EQ (t.get_error ().get_message (), expected);

	// Both child lookups fail on `child`, neither may replace the error already recorded
	t.get_required_child ("child");
	ASSERT_EQ (t.get_error ().get_message (), expected);
	ASSERT_FALSE (t.get_optional_child ("child"));
	ASSERT_EQ (t.get_error ().get_message (), expected);
	t.get_required_child ("missing");
	ASSERT_EQ (t.get_error ().get_message (), expected);
}

/** Negative numbers are rejected for unsigned targets instead of wrapping around */
TEST (tomlconfig, negative_unsigned)
{
	std::stringstream ss;
	ss << R"toml(
		a = -1
		b = 5
	)toml";

	nano::tomlconfig t;
	t.read (ss);
	uint64_t a{ 7 }, b{ 0 };
	t.get ("a", a);
	t.get ("b", b);
	ASSERT_EQ (a, 7);
	ASSERT_EQ (b, 5);
	ASSERT_EQ (t.get_error (), nano::error_config::invalid_value);
	ASSERT_NE (t.get_error ().get_message ().find ("a is not a 64-bit unsigned integer"), std::string::npos) << t.get_error ().get_message ();
}

/** A table or an array where a scalar is expected is rejected and leaves the target alone */
TEST (tomlconfig, non_scalar_value)
{
	std::stringstream ss;
	ss << R"toml(
		arr = ["a", "b"]
		[tbl]
		x = 1
	)toml";

	nano::tomlconfig t;
	ASSERT_FALSE (t.read (ss)) << t.get_error ().get_message ();

	std::size_t from_array{ 42 };
	t.get<std::size_t> ("arr", from_array);
	ASSERT_EQ (t.get_error (), nano::error_config::invalid_value);
	ASSERT_EQ (t.get_error ().get_message (), "arr is not a 64-bit unsigned integer");
	ASSERT_EQ (from_array, 42);
	t.get_error ().clear ();

	std::size_t from_table{ 42 };
	t.get<std::size_t> ("tbl", from_table);
	ASSERT_EQ (t.get_error (), nano::error_config::invalid_value);
	ASSERT_EQ (t.get_error ().get_message (), "tbl is not a 64-bit unsigned integer");
	ASSERT_EQ (from_table, 42);
	t.get_error ().clear ();

	// An empty string converts successfully, so a string target needs the value to be present
	std::string text{ "original" };
	t.get<std::string> ("arr", text);
	ASSERT_EQ (t.get_error (), nano::error_config::invalid_value);
	ASSERT_EQ (t.get_error ().get_message (), "arr is not a string");
	ASSERT_EQ (text, "original");
	t.get_error ().clear ();

	t.get<std::string> ("tbl", text);
	ASSERT_EQ (t.get_error (), nano::error_config::invalid_value);
	ASSERT_EQ (text, "original");
}

/** Type descriptions are derived from the type, so aliases such as size_t get a real one */
TEST (tomlconfig, type_description)
{
	std::stringstream ss;
	ss << R"toml(
		a = "not a number"
		b = 70000
		c = "not an address"
	)toml";

	nano::tomlconfig t;
	t.read (ss);

	std::size_t a{ 0 };
	t.get ("a", a);
	ASSERT_EQ (t.get_error ().get_message (), "a is not a 64-bit unsigned integer");
	t.get_error ().clear ();

	uint16_t b{ 0 };
	t.get ("b", b);
	ASSERT_EQ (t.get_error ().get_message (), "b is not an integer between 0 and 65535");
	t.get_error ().clear ();

	boost::asio::ip::address_v6 c;
	t.get_optional<boost::asio::ip::address_v6> ("c", c, boost::asio::ip::address_v6::loopback ());
	ASSERT_EQ (t.get_error ().get_message (), "c is not an IPv6 address such as ::1 or ::ffff:127.0.0.1");
}

/** Overrides with dotted keys land in the addressed table and keep its other keys */
TEST (tomlconfig, override_dotted_keys)
{
	std::stringstream ss;
	ss << R"toml(
		[node]
		b=5
		c=3
	)toml";

	nano::tomlconfig t;
	t.read (ss);
	ASSERT_FALSE (t.apply_overrides ({ "node.a = 1", "node.b = 2" }));

	auto node = t.get_required_child ("node");
	uint16_t a, b, c;
	node.get<uint16_t> ("a", a);
	ASSERT_EQ (a, 1);
	node.get<uint16_t> ("b", b);
	ASSERT_EQ (b, 2);
	node.get<uint16_t> ("c", c);
	ASSERT_EQ (c, 3);
}

/** An override replaces the file's value and later overrides win over earlier ones */
TEST (tomlconfig, override_precedence)
{
	std::stringstream ss;
	ss << R"toml(
		node.peering_port=7075
	)toml";

	nano::tomlconfig t;
	t.read (ss);
	ASSERT_FALSE (t.apply_overrides ({ "node.peering_port=8075", "node.peering_port=9075" }));

	uint16_t port = 0;
	t.get_optional<uint16_t> ("node.peering_port", port);
	ASSERT_EQ (port, 9075);
	ASSERT_FALSE (t.get_error ());
}

/** Overrides create missing tables and arrays replace the whole array */
TEST (tomlconfig, override_creates_tables)
{
	nano::tomlconfig t;
	std::stringstream ss;
	ss << R"toml(
		[node]
		items = ["old"]
	)toml";
	t.read (ss);
	ASSERT_FALSE (t.apply_overrides ({ "node.child.value=1", "node.items=[\"a\",\"b\"]" }));

	uint16_t value = 0;
	t.get_required<uint16_t> ("node.child.value", value);
	ASSERT_EQ (value, 1);

	std::vector<std::string> items;
	t.get_required_child ("node").array_entries_required<std::string> ("items", [&items] (std::string item) {
		items.push_back (item);
	});
	ASSERT_EQ (items, (std::vector<std::string>{ "a", "b" }));
}

/** A malformed override is reported with the offending entry and leaves the document untouched */
TEST (tomlconfig, override_invalid)
{
	std::stringstream ss;
	ss << R"toml(
		[node]
		a=1
	)toml";

	nano::tomlconfig t;
	t.read (ss);
	ASSERT_TRUE (t.apply_overrides ({ "node.b=2", "node.foo" }));
	ASSERT_NE (t.get_error ().get_message ().find ("node.foo"), std::string::npos);

	// The valid override before the malformed one was applied, the document itself is intact
	t.get_error ().clear ();
	uint16_t a = 0, b = 0;
	t.get_required<uint16_t> ("node.a", a);
	t.get_required<uint16_t> ("node.b", b);
	ASSERT_EQ (a, 1);
	ASSERT_EQ (b, 2);
}

/** An override replaces a value whose shape differs, in either direction */
TEST (tomlconfig, override_changes_shape)
{
	std::stringstream ss;
	ss << R"toml(
		scalar = 1
		[table]
		x = 1
	)toml";

	nano::tomlconfig t;
	t.read (ss);
	ASSERT_FALSE (t.apply_overrides ({ "scalar.x = 5", "table = 7" }));

	uint16_t x = 0, table = 0;
	t.get_required<uint16_t> ("scalar.x", x);
	ASSERT_EQ (x, 5);
	t.get_required<uint16_t> ("table", table);
	ASSERT_EQ (table, 7);
}

/** Type errors on overridden values are reported like any other value */
TEST (tomlconfig, override_type_error)
{
	nano::tomlconfig t;
	ASSERT_FALSE (t.apply_overrides ({ "node.too_big=70000" }));

	uint16_t port = 65535;
	t.get_optional<uint16_t> ("node.missing", port);
	ASSERT_EQ (port, 65535);
	ASSERT_FALSE (t.get_error ());

	t.get_required<uint16_t> ("node.missing", port);
	ASSERT_EQ (t.get_error (), nano::error_config::missing_value);
	t.get_error ().clear ();

	t.get_required<uint16_t> ("node.too_big", port);
	ASSERT_EQ (t.get_error (), nano::error_config::invalid_value);
}

TEST (tomlconfig, put)
{
	nano::tomlconfig config;
	nano::tomlconfig config_node;
	// Overwrite value and add to child node
	config_node.put ("port", "7074");
	config_node.put ("port", "7075");
	config.put_child ("node", config_node);
	uint16_t port;
	config.get_required<uint16_t> ("node.port", port);
	ASSERT_EQ (port, 7075);
	ASSERT_FALSE (config.get_error ());
}

TEST (tomlconfig, array)
{
	nano::tomlconfig config;
	nano::tomlconfig config_node;
	config.put_child ("node", config_node);
	config_node.push<std::string> ("items", "item 1");
	config_node.push<std::string> ("items", "item 2");
	int i = 1;
	config_node.array_entries_required<std::string> ("items", [&i] (std::string item) {
		ASSERT_EQ (item, std::string ("item ") + std::to_string (i));
		i++;
	});
}

/** Each value is preceded by its documentation and tables are introduced by a header of their own */
TEST (config_template, annotates_values)
{
	nano::tomlconfig doc;
	nano::tomlconfig child;
	child.put ("io_threads", 4u, "Threads the process uses.\ntype:uint32");
	doc.put ("port", 7076u, "Listening port");
	doc.put_child ("process", child);

	auto rendered = nano::render_config_template (doc, /* comment_values */ false);
	ASSERT_NE (rendered.find ("\t# Listening port\n\tport = 7076\n"), std::string::npos) << rendered;
	ASSERT_NE (rendered.find ("\n[process]\n"), std::string::npos) << rendered;
	ASSERT_NE (rendered.find ("\t# Threads the process uses.\n\t# type:uint32\n\tio_threads = 4\n"), std::string::npos) << rendered;
}

/** With every value commented out the template parses into a document holding only empty tables */
TEST (config_template, commented_is_empty)
{
	nano::tomlconfig doc;
	nano::tomlconfig child;
	child.put ("io_threads", 4u);
	doc.put ("port", 7076u, "Listening port");
	doc.put_child ("process", child);

	auto rendered = nano::render_config_template (doc, /* comment_values */ true);
	ASSERT_NE (rendered.find ("\t# port = 7076\n"), std::string::npos) << rendered;

	std::stringstream ss{ rendered };
	nano::tomlconfig parsed;
	ASSERT_FALSE (parsed.read (ss)) << parsed.get_error ().get_message ();
	ASSERT_FALSE (parsed.has_key ("port"));
	ASSERT_TRUE (parsed.get_required_child ("process").empty ());
}

/** An update comments out values that still match the defaults and leaves every other value active */
TEST (config_template, update)
{
	nano::tomlconfig defaults;
	nano::tomlconfig defaults_child;
	defaults_child.put ("threshold", 10u);
	defaults.put ("io_threads", 4u);
	defaults.put_child ("bootstrap", defaults_child);

	nano::tomlconfig current;
	nano::tomlconfig current_child;
	current_child.put ("threshold", 33333u);
	current.put ("io_threads", 4u);
	// The defaults write no peering port at all
	current.put ("peering_port", 7075u);
	current.put_child ("bootstrap", current_child);

	auto updated = nano::render_config_update (current, defaults);
	ASSERT_NE (updated.find ("\t# io_threads = 4\n"), std::string::npos) << updated;
	ASSERT_NE (updated.find ("\tpeering_port = 7075\n"), std::string::npos) << updated;
	ASSERT_NE (updated.find ("\tthreshold = 33333\n"), std::string::npos) << updated;
	ASSERT_EQ (updated.find ("\tio_threads = "), std::string::npos) << updated;
}

/** Writing creates the file and replaces any previous content */
TEST (tomlconfig, write_replaces_content)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	auto file = path / "config.toml";

	nano::tomlconfig longer;
	longer.put ("a_long_key_name", "a long value that takes up space");
	longer.put ("another_key", "more");
	longer.write (file);

	nano::tomlconfig shorter;
	shorter.put ("a", "b");
	shorter.write (file);

	auto stream = nano::open_file (file);
	ASSERT_TRUE (stream);
	nano::tomlconfig read;
	ASSERT_FALSE (read.read (stream.value ()));
	ASSERT_TRUE (read.has_key ("a"));
	ASSERT_FALSE (read.has_key ("another_key"));
}

/** A missing config file yields an empty document and is not created */
TEST (config_file, missing_file)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);

	nano::tomlconfig toml;
	ASSERT_FALSE (nano::read_config_file (toml, "config-test.toml", path));
	ASSERT_TRUE (toml.empty ());
	ASSERT_FALSE (std::filesystem::exists (path / "config-test.toml"));
}

/** A reused document keeps nothing from before, with or without a file */
TEST (config_file, reused_document)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);

	nano::tomlconfig toml;
	toml.put ("stale", "value");
	ASSERT_FALSE (nano::read_config_file (toml, "config-test.toml", path, { "node.port=2" }));
	ASSERT_FALSE (toml.has_key ("stale"));
	uint16_t port{ 0 };
	toml.get_required<uint16_t> ("node.port", port);
	ASSERT_EQ (port, 2);

	{
		std::ofstream file{ path / "config-test.toml" };
		file << "[node]\nport = 1\n";
	}
	toml.put ("stale", "value");
	ASSERT_FALSE (nano::read_config_file (toml, "config-test.toml", path));
	ASSERT_FALSE (toml.has_key ("stale"));
	toml.get_required<uint16_t> ("node.port", port);
	ASSERT_EQ (port, 1);
}

/** A file that exists but cannot be opened is an error naming the file, not a missing file */
TEST (config_file, unreadable_file)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	auto file = path / "config-test.toml";
	{
		std::ofstream stream{ file };
		stream << "[node]\nport = 1\n";
	}
	std::filesystem::permissions (file, std::filesystem::perms::none);
	if (std::ifstream{ file })
	{
		std::filesystem::permissions (file, std::filesystem::perms::all);
		GTEST_SKIP () << "Permissions do not restrict reading here, as for root or on Windows";
	}

	nano::tomlconfig toml;
	auto error = nano::read_config_file (toml, "config-test.toml", path);
	std::filesystem::permissions (file, std::filesystem::perms::all); // Cleanup
	ASSERT_TRUE (error);
	ASSERT_EQ (error.get_message ().find ("config-test.toml: Could not open "), 0) << error.get_message ();
	ASSERT_TRUE (toml.empty ());
}

/** Overrides apply even when there is no config file */
TEST (config_file, overrides_without_file)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);

	nano::tomlconfig toml;
	ASSERT_FALSE (nano::read_config_file (toml, "config-test.toml", path, { "node.port=7075" }));
	uint16_t port{ 0 };
	toml.get_required<uint16_t> ("node.port", port);
	ASSERT_EQ (port, 7075);
}

/** Overrides take precedence over the file and untouched keys keep the file's values */
TEST (config_file, overrides_over_file)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	{
		std::ofstream file{ path / "config-test.toml" };
		file << "[node]\nport = 1\nthreads = 2\n";
	}

	nano::tomlconfig toml;
	ASSERT_FALSE (nano::read_config_file (toml, "config-test.toml", path, { "node.port=3" }));
	uint16_t port{ 0 }, threads{ 0 };
	toml.get_required<uint16_t> ("node.port", port);
	toml.get_required<uint16_t> ("node.threads", threads);
	ASSERT_EQ (port, 3);
	ASSERT_EQ (threads, 2);
}

/** A key given more than once takes the last value, with and without a file */
TEST (config_file, repeated_override_last_wins)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	std::vector<std::string> const overrides{ "node.port=2", "node.port=3" };

	nano::tomlconfig without_file;
	ASSERT_FALSE (nano::read_config_file (without_file, "config-test.toml", path, overrides));
	uint16_t port{ 0 };
	without_file.get_required<uint16_t> ("node.port", port);
	ASSERT_EQ (port, 3);

	{
		std::ofstream file{ path / "config-test.toml" };
		file << "[node]\nport = 1\n";
	}
	nano::tomlconfig with_file;
	ASSERT_FALSE (nano::read_config_file (with_file, "config-test.toml", path, overrides));
	with_file.get_required<uint16_t> ("node.port", port);
	ASSERT_EQ (port, 3);
}

/** A file with invalid syntax is reported as an error that names the file and the line */
TEST (config_file, invalid_file)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	{
		std::ofstream file{ path / "config-test.toml" };
		file << "[node]\nport = \n";
	}

	nano::tomlconfig toml;
	auto error = nano::read_config_file (toml, "config-test.toml", path);
	ASSERT_TRUE (error);
	ASSERT_EQ (error.get_message ().find ("config-test.toml: "), 0) << error.get_message ();
	ASSERT_NE (error.get_message ().find ("at line 2"), std::string::npos) << error.get_message ();
}

namespace
{
/** Minimal config type for the deserializing loaders */
struct sample_config
{
	uint16_t port{ 1 };
	uint16_t threads{ 2 };

	nano::error deserialize_toml (nano::tomlconfig & toml)
	{
		toml.get ("port", port);
		toml.get ("threads", threads);
		return toml.get_error ();
	}
};

/** Collects what is written to std::cerr while in scope, where the loader reports */
class cerr_capture
{
public:
	cerr_capture () :
		previous{ std::cerr.rdbuf (stream.rdbuf ()) }
	{
	}

	~cerr_capture ()
	{
		std::cerr.rdbuf (previous);
	}

	std::string str () const
	{
		return stream.str ();
	}

private:
	std::stringstream stream;
	std::streambuf * previous;
};
}

/** Deserializing on top of a config applies the keys the file has and keeps the current values for the rest */
TEST (config_file, deserialize_keeps_defaults)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	{
		std::ofstream file{ path / "config-test.toml" };
		file << "port = 3\n";
	}

	sample_config config;
	ASSERT_FALSE (nano::read_config_file (config, "config-test.toml", path));
	ASSERT_EQ (config.port, 3);
	ASSERT_EQ (config.threads, 2);
}

/** An invalid value names the file it came from, in the returned error and in the exception of the throwing loader */
TEST (config_file, value_error_names_file)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	{
		std::ofstream file{ path / "config-test.toml" };
		file << "port = \"not a number\"\n";
	}

	sample_config config;
	auto error = nano::read_config_file (config, "config-test.toml", path);
	ASSERT_EQ (error.get_message (), "config-test.toml: port is not an integer between 0 and 65535");

	try
	{
		nano::load_config_file (config, "config-test.toml", path);
		FAIL () << "expected the throwing loader to throw";
	}
	catch (std::runtime_error const & ex)
	{
		ASSERT_EQ (std::string{ ex.what () }, error.get_message ());
	}
}

/** The throwing loader returns the config read on top of the given one and throws when reading fails */
TEST (config_file, load_or_throw)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	{
		std::ofstream file{ path / "config-test.toml" };
		file << "port = 3\n";
	}

	sample_config fallback;
	fallback.threads = 5;
	auto config = nano::load_config_file (fallback, "config-test.toml", path);
	ASSERT_EQ (config.port, 3);
	ASSERT_EQ (config.threads, 5);
	ASSERT_EQ (fallback.port, 1);
	ASSERT_EQ (nano::load_config_file<sample_config> ("config-test.toml", path).threads, 2);

	ASSERT_THROW (nano::load_config_file (fallback, "config-test.toml", path, { "port" }), std::runtime_error);
}

/** An environment override applies when there is no config file, with no file value to replace */
TEST (config_file, env_without_file)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);

	// Only the environment sets the port
	nano::tomlconfig toml;
	std::vector<nano::applied_env_override> applied;
	ASSERT_FALSE (nano::read_config_file (toml, "config-test.toml", path, {}, { { "NANO_TEST_CONFIG_PORT", "node.port", "4" } }, applied));

	uint16_t port{ 0 };
	toml.get_required<uint16_t> ("node.port", port);
	ASSERT_EQ (port, 4);

	// The override is in effect and replaced nothing
	ASSERT_EQ (applied.size (), 1);
	ASSERT_EQ (applied[0].source.variable, "NANO_TEST_CONFIG_PORT");
	ASSERT_FALSE (applied[0].file_value);
	ASSERT_FALSE (applied[0].overridden);
}

/** An environment override takes precedence over the file, keys it does not set keep the file's values, and the file value it replaced is kept for the report */
TEST (config_file, env_over_file)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	{
		std::ofstream file{ path / "config-test.toml" };
		file << "[node]\nport = 1\nthreads = 2\n";
	}

	// The environment sets the port the file also sets
	nano::tomlconfig toml;
	std::vector<nano::applied_env_override> applied;
	ASSERT_FALSE (nano::read_config_file (toml, "config-test.toml", path, {}, { { "NANO_TEST_CONFIG_PORT", "node.port", "4" } }, applied));

	// The port comes from the environment and the threads from the file
	uint16_t port{ 0 }, threads{ 0 };
	toml.get_required<uint16_t> ("node.port", port);
	toml.get_required<uint16_t> ("node.threads", threads);
	ASSERT_EQ (port, 4);
	ASSERT_EQ (threads, 2);

	ASSERT_EQ (applied.size (), 1);
	ASSERT_EQ (applied[0].file_value, "1");
	ASSERT_FALSE (applied[0].overridden);
}

/** A command line override takes precedence over the environment, which is then marked as overridden rather than in effect */
TEST (config_file, overrides_over_env)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	{
		std::ofstream file{ path / "config-test.toml" };
		file << "[node]\nport = 1\nthreads = 2\n";
	}

	// The environment sets both keys and the command line only the port
	nano::tomlconfig toml;
	std::vector<nano::env_override> const env_overrides{ { "NANO_TEST_CONFIG_PORT", "node.port", "4" }, { "NANO_TEST_CONFIG_THREADS", "node.threads", "5" } };
	std::vector<nano::applied_env_override> applied;
	ASSERT_FALSE (nano::read_config_file (toml, "config-test.toml", path, { "node.port=3" }, env_overrides, applied));

	// The port comes from the command line and the threads from the environment
	uint16_t port{ 0 }, threads{ 0 };
	toml.get_required<uint16_t> ("node.port", port);
	toml.get_required<uint16_t> ("node.threads", threads);
	ASSERT_EQ (port, 3);
	ASSERT_EQ (threads, 5);

	// Only the threads override is in effect, ordered by key
	ASSERT_EQ (applied.size (), 2);
	ASSERT_EQ (applied[0].source.key, "node.port");
	ASSERT_TRUE (applied[0].overridden);
	ASSERT_EQ (applied[1].source.key, "node.threads");
	ASSERT_FALSE (applied[1].overridden);
	ASSERT_EQ (applied[1].file_value, "2");
}

/** An environment key given more than once takes the last value and is recorded once, against the file's value */
TEST (config_file, repeated_env_last_wins)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	{
		std::ofstream file{ path / "config-test.toml" };
		file << "[node]\nport = 1\n";
	}

	// The same key comes twice from the environment
	nano::tomlconfig toml;
	std::vector<nano::env_override> const env_overrides{ { "NANO_TEST_CONFIG_PORT", "node.port", "4" }, { "NANO_TEST_CONFIG_PORT", "node.port", "5" } };
	std::vector<nano::applied_env_override> applied;
	ASSERT_FALSE (nano::read_config_file (toml, "config-test.toml", path, {}, env_overrides, applied));

	uint16_t port{ 0 };
	toml.get_required<uint16_t> ("node.port", port);
	ASSERT_EQ (port, 5);

	// The earlier value is not mistaken for one a command line override replaced
	ASSERT_EQ (applied.size (), 1);
	ASSERT_EQ (applied[0].source.value, "5");
	ASSERT_EQ (applied[0].file_value, "1");
	ASSERT_FALSE (applied[0].overridden);
}

/** Environment values and key parts reach the document as given, whatever characters they hold */
TEST (config_file, env_value_verbatim)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);

	// A key part outside the bare key characters and a value with quotes, a backslash and control characters
	std::string const value{ "a \"quoted\" \\ value\nwith\ta tab" };
	nano::tomlconfig toml;
	std::vector<nano::applied_env_override> applied;
	ASSERT_FALSE (nano::read_config_file (toml, "config-test.toml", path, {}, { { "NANO_TEST_CONFIG_LEVEL", "log.levels.ledger::detail", value } }, applied));

	std::string result;
	toml.get_required<std::string> ("log.levels.ledger::detail", result);
	ASSERT_EQ (result, value);
}

/** Environment values deserialize like values from the file, and an invalid one fails the read with an error naming the variable */
TEST (config_file, env_values_deserialize)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);

	// A number given as text becomes the typed value
	sample_config config;
	ASSERT_FALSE (nano::read_config_file (config, "config-test.toml", path, {}, { { "NANO_TEST_CONFIG_PORT", "port", "5" } }));
	ASSERT_EQ (config.port, 5);
	ASSERT_EQ (config.threads, 2);

	// A value that is not a number is a deserialization error naming the file and the variable in effect
	auto error = nano::read_config_file (config, "config-test.toml", path, {}, { { "NANO_TEST_CONFIG_PORT", "port", "not a number" } });
	ASSERT_EQ (error.get_message (), "config-test.toml: port is not an integer between 0 and 65535 (environment overrides in effect: NANO_TEST_CONFIG_PORT for port)");
}

/** Reading the environment yields an override for each bound variable that is set and none for the others */
TEST (config_file, read_env_overrides)
{
	// PATH is set wherever the tests run, the other variable nowhere
	auto expected = nano::env::get ("PATH");
	ASSERT_TRUE (expected);
	auto overrides = nano::read_env_overrides ({ { "PATH", "node.path" }, { "NANO_TEST_CONFIG_UNSET", "node.unset" } });

	ASSERT_EQ (overrides.size (), 1);
	ASSERT_EQ (overrides[0].variable, "PATH");
	ASSERT_EQ (overrides[0].key, "node.path");
	ASSERT_EQ (overrides[0].value, *expected);
}

/** A config that deserializes reports the environment overrides it uses, with the file value each replaced, and those a command line override replaced */
TEST (config_file, env_reported_when_valid)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	{
		std::ofstream file{ path / "config-test.toml" };
		file << "port = 3\n";
	}

	// The environment sets both keys and the command line the threads
	cerr_capture output;
	sample_config config;
	std::vector<nano::env_override> const env_overrides{ { "NANO_TEST_CONFIG_PORT", "port", "5" }, { "NANO_TEST_CONFIG_THREADS", "threads", "6" } };
	ASSERT_FALSE (nano::read_config_file (config, "config-test.toml", path, { "threads=7" }, env_overrides));
	ASSERT_EQ (config.port, 5);
	ASSERT_EQ (config.threads, 7);

	ASSERT_NE (output.str ().find ("Using NANO_TEST_CONFIG_PORT environment variable for port: 5, instead of 3 from config-test.toml\n"), std::string::npos) << output.str ();
	ASSERT_NE (output.str ().find ("Ignoring NANO_TEST_CONFIG_THREADS environment variable for threads, a command line override sets it\n"), std::string::npos) << output.str ();
}

/** A config that fails to deserialize reports no environment override as used, whichever value was rejected, and its error names the overrides in effect */
TEST (config_file, env_not_reported_when_rejected)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);
	{
		std::ofstream file{ path / "config-test.toml" };
		file << "threads = \"not a number\"\n";
	}

	// A valid environment value next to an invalid file value
	cerr_capture output;
	sample_config config;
	auto error = nano::read_config_file (config, "config-test.toml", path, {}, { { "NANO_TEST_CONFIG_PORT", "port", "5" } });
	ASSERT_EQ (error.get_message (), "config-test.toml: threads is not an integer between 0 and 65535 (environment overrides in effect: NANO_TEST_CONFIG_PORT for port)");
	ASSERT_EQ (output.str ().find ("Using"), std::string::npos) << output.str ();

	// An invalid environment value is not reported as used either
	std::filesystem::remove (path / "config-test.toml");
	error = nano::read_config_file (config, "config-test.toml", path, {}, { { "NANO_TEST_CONFIG_PORT", "port", "not a number" } });
	ASSERT_TRUE (error);
	ASSERT_EQ (output.str ().find ("Using"), std::string::npos) << output.str ();
}

/** A boolean environment value takes the spellings of boolean environment variables in any case, and other text is not a boolean */
TEST (config_file, env_boolean_values)
{
	auto path = nano::unique_path ();
	std::filesystem::create_directories (path);

	// Each spelling reads as the boolean it names
	std::vector<std::pair<std::string, bool>> const spellings{ { "1", true }, { "true", true }, { "On", true }, { "0", false }, { "FALSE", false }, { "off", false } };
	for (auto const & [text, expected] : spellings)
	{
		nano::tomlconfig toml;
		std::vector<nano::applied_env_override> applied;
		ASSERT_FALSE (nano::read_config_file (toml, "config-test.toml", path, {}, { { "NANO_TEST_CONFIG_SWITCH", "switch", text } }, applied));
		bool value{ !expected };
		toml.get ("switch", value);
		ASSERT_FALSE (toml.get_error ()) << text;
		ASSERT_EQ (expected, value) << text;
	}

	// Any other text is an invalid value
	nano::tomlconfig toml;
	std::vector<nano::applied_env_override> applied;
	ASSERT_FALSE (nano::read_config_file (toml, "config-test.toml", path, {}, { { "NANO_TEST_CONFIG_SWITCH", "switch", "yes" } }, applied));
	bool value{ false };
	toml.get ("switch", value);
	ASSERT_TRUE (toml.get_error ());
}
