#include <nano/lib/config.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/keypair.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/node/node_id.hpp>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace
{
// A private key made up for these tests, in the letter case the node writes and in the other one
std::string const upper = "3F28D035B8AA75EA53DF753BFD065CF6138E742971B2C99B84FD8FE328FED2D9";
std::string const lower = "3f28d035b8aa75ea53df753bfd065cf6138e742971b2c99b84fd8fe328fed2d9";

// Puts the text into the file, in place of whatever it held
void write_file (std::filesystem::path const & path, std::string const & text)
{
	std::ofstream stream{ path, std::ofstream::trunc };
	stream << text;
}

// Everything the file holds, whitespace included
std::string read_file (std::filesystem::path const & path)
{
	std::ifstream stream{ path };
	return { std::istreambuf_iterator<char>{ stream }, std::istreambuf_iterator<char>{} };
}
}

/*
 * A key is read in either letter case, and the whitespace an editor leaves around it is not part of it.
 */
TEST (node_id, read_formats)
{
	auto const key_file = nano::unique_path () / "node_id_private.key";

	// One key, written in every form that is accepted
	std::vector<std::string> const valid{
		upper, // As the node writes it
		lower, // Lowercase
		lower.substr (0, 32) + upper.substr (32), // Both letter cases
		upper + "\r\n", // A Windows line ending
		"\n  " + upper + "\t\n\n", // Blank lines, spaces and a tab
	};

	for (auto const & text : valid)
	{
		SCOPED_TRACE ("\"" + text + "\"");
		write_file (key_file, text);

		// Each form gives the same private key and the public key that belongs to it
		auto const node_id = nano::read_node_id (key_file);
		ASSERT_TRUE (node_id);
		ASSERT_EQ (nano::raw_key{ upper }, node_id.value ().prv);
		ASSERT_EQ (nano::pub_key (nano::raw_key{ upper }), node_id.value ().pub);
	}
}

/*
 * A file that holds anything but exactly 64 hex digits is refused.
 * The error names the file and does not repeat what is in it, since most of that can be a private key.
 */
TEST (node_id, read_malformed)
{
	auto const key_file = nano::unique_path () / "node_id_private.key";

	// Slips that an edit by hand can leave behind
	std::vector<std::string> const malformed{
		"\n", // Nothing but a line break
		upper.substr (0, 63), // A digit missing
		upper + "0", // A digit too many
		"3x" + upper.substr (2), // A letter past F, still 64 characters
		"0x" + upper.substr (2), // A 0x prefix, still 64 characters
		"+" + upper.substr (1), // A plus sign, still 64 characters
		"-" + upper.substr (1), // A minus sign, still 64 characters
		upper.substr (0, 63) + "-", // A minus sign at the end, still 64 characters
		std::string (64, 'z'), // 64 characters and no hex digit among them
		upper.substr (0, 32) + " " + upper.substr (32), // A space in the middle
		upper + "\n" + upper, // A second key on the next line
	};

	for (auto const & text : malformed)
	{
		SCOPED_TRACE ("\"" + text + "\"");
		write_file (key_file, text);

		// The error says that the key is bad
		auto const node_id = nano::read_node_id (key_file);
		ASSERT_FALSE (node_id);
		auto const message = node_id.error ().get_message ();
		ASSERT_TRUE (node_id.error () == nano::error_common::bad_private_key) << message;

		// Its message names the file and leaves out the digits
		ASSERT_NE (std::string::npos, message.find (key_file.string ())) << message;
		ASSERT_EQ (std::string::npos, message.find (upper.substr (40, 16))) << message;
	}
}

/*
 * A missing file is reported as missing, and so is an empty one, which a save that was cut short can leave behind.
 */
TEST (node_id, read_missing)
{
	auto const key_file = nano::unique_path () / "node_id_private.key";

	// The error says that there is no such file
	auto const missing = nano::read_node_id (key_file);
	ASSERT_FALSE (missing);
	ASSERT_TRUE (missing.error () == std::make_error_code (std::errc::no_such_file_or_directory)) << missing.error ().get_message ();

	// Looking for the file did not create it
	ASSERT_FALSE (std::filesystem::exists (key_file));

	// A file without a single byte in it gives the same error
	write_file (key_file, "");
	auto const empty = nano::read_node_id (key_file);
	ASSERT_FALSE (empty);
	ASSERT_TRUE (empty.error () == std::make_error_code (std::errc::no_such_file_or_directory)) << empty.error ().get_message ();
}

/*
 * A file that cannot be opened is not reported as missing, and the error names it.
 */
TEST (node_id, read_unreadable)
{
	auto const key_file = nano::unique_path () / "node_id_private.key";

	// A written key that can no longer be read
	ASSERT_TRUE (nano::write_node_id (key_file, nano::keypair{}));
	std::filesystem::permissions (key_file, std::filesystem::perms::owner_write);
	if (std::ifstream{ key_file })
	{
		GTEST_SKIP () << "Permissions do not restrict reading here, as for root or on Windows";
	}

	// The error says why the file did not open, and which one it is
	auto const node_id = nano::read_node_id (key_file);
	ASSERT_FALSE (node_id);
	auto const message = node_id.error ().get_message ();
	ASSERT_TRUE (node_id.error () == std::make_error_code (std::errc::permission_denied)) << message;
	ASSERT_NE (std::string::npos, message.find (key_file.string ())) << message;
}

/*
 * A written node ID reads back as the same key pair, and a second one replaces the first.
 */
TEST (node_id, write_read)
{
	auto const key_file = nano::unique_path () / "node_id_private.key";

	// Two node IDs, written to the same file one after the other
	for (auto const & written : { nano::keypair{}, nano::keypair{} })
	{
		ASSERT_TRUE (nano::write_node_id (key_file, written));

		// The file gives the last one written
		auto const node_id = nano::read_node_id (key_file);
		ASSERT_TRUE (node_id);
		ASSERT_EQ (written.prv, node_id.value ().prv);
		ASSERT_EQ (written.pub, node_id.value ().pub);
	}
}

/*
 * Only the owner can read a written key, also when it went into a file that everyone could read.
 */
TEST (node_id, write_permissions)
{
	if (nano::is_windows_build ())
	{
		GTEST_SKIP () << "Windows does not have these permissions";
	}

	auto const key_file = nano::unique_path () / "node_id_private.key";

	// An empty file with the permissions that touch usually gives it
	write_file (key_file, "");
	std::filesystem::permissions (key_file, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write | std::filesystem::perms::group_read | std::filesystem::perms::others_read);

	// Writing a key to it leaves the owner's permissions only
	ASSERT_TRUE (nano::write_node_id (key_file, nano::keypair{}));
	auto const permissions = std::filesystem::status (key_file).permissions ();
	ASSERT_EQ (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write, permissions);
}

/*
 * A node ID that cannot be written is reported with the name of the file, and nothing is created or removed to make room for it.
 */
TEST (node_id, write_failure)
{
	// A file in a directory that does not exist, and a directory that has the name of the file
	auto const missing = nano::unique_path () / "missing";
	auto const blocked = nano::unique_path () / "node_id_private.key";
	std::filesystem::create_directories (blocked);

	// The error names the file
	for (auto const & key_file : { missing / "node_id_private.key", blocked })
	{
		auto const written = nano::write_node_id (key_file, nano::keypair{});
		ASSERT_FALSE (written);
		auto const message = written.error ().get_message ();
		ASSERT_NE (std::string::npos, message.find (key_file.string ())) << message;
	}

	// Both are as they were
	ASSERT_FALSE (std::filesystem::exists (missing));
	ASSERT_TRUE (std::filesystem::is_directory (blocked));
}

/*
 * The node id key is generated when its file is missing, read back from the file afterwards, and taken as written when the file was edited by hand.
 */
TEST (node_id, load_or_create_persistence)
{
	// create the directory and the file
	auto path = nano::unique_path ();
	ASSERT_TRUE (std::filesystem::exists (path));
	auto priv_key_filename = path / "node_id_private.key";

	// check that the key generated is random when the key does not exist
	nano::keypair kp1 = nano::load_or_create_node_id (path);
	std::filesystem::remove (priv_key_filename);
	nano::keypair kp2 = nano::load_or_create_node_id (path);
	ASSERT_NE (kp1.prv, kp2.prv);

	// check that the key persists
	nano::keypair kp3 = nano::load_or_create_node_id (path);
	ASSERT_EQ (kp2.prv, kp3.prv);

	// write the key file manually and check that right key is loaded
	std::ofstream ofs (priv_key_filename.string (), std::ofstream::out | std::ofstream::trunc);
	ofs << "3F28D035B8AA75EA53DF753BFD065CF6138E742971B2C99B84FD8FE328FED2D9" << std::flush;
	ofs.close ();
	nano::keypair kp4 = nano::load_or_create_node_id (path);
	ASSERT_EQ (kp4.prv, nano::keypair ("3F28D035B8AA75EA53DF753BFD065CF6138E742971B2C99B84FD8FE328FED2D9").prv);
}

/*
 * An empty key file counts as a missing one: a new key is generated and saved in it, and the next start loads that key.
 */
TEST (node_id, load_or_create_empty)
{
	auto const path = nano::unique_path ();
	write_file (path / "node_id_private.key", "");

	// The file gets a real key, which stays the same from then on
	auto const generated = nano::load_or_create_node_id (path);
	auto const loaded = nano::load_or_create_node_id (path);
	ASSERT_NE (nano::raw_key{ 0 }, generated.prv);
	ASSERT_EQ (generated.prv, loaded.prv);
}

/*
 * A node whose key file holds anything but a key runs on a temporary ID and leaves the file alone, so the key in it is used once the file is corrected.
 */
TEST (node_id, load_or_create_malformed)
{
	auto const path = nano::unique_path ();
	auto const key_file = path / "node_id_private.key";

	// A key with its last digit missing, as a slip in an edit or a write that stopped part way leaves it
	auto const text = upper.substr (0, 63);
	write_file (key_file, text);

	// Each start gets a new ID
	auto const first = nano::load_or_create_node_id (path);
	auto const second = nano::load_or_create_node_id (path);
	ASSERT_NE (first.prv, second.prv);

	// The file still holds what was written
	ASSERT_EQ (text, read_file (key_file));

	// With the digit back, the key in the file is used
	write_file (key_file, upper);
	auto const corrected = nano::load_or_create_node_id (path);
	ASSERT_EQ (nano::raw_key{ upper }, corrected.prv);
}

/*
 * A node that cannot read its key file runs on a temporary ID instead of replacing the file, so its own ID is back once the file can be read again.
 */
TEST (node_id, load_or_create_unreadable)
{
	auto const path = nano::unique_path ();
	auto const key_file = path / "node_id_private.key";

	// A saved key that can no longer be read, though the file could still be written over
	auto const saved = nano::load_or_create_node_id (path);
	std::filesystem::permissions (key_file, std::filesystem::perms::owner_write);
	if (std::ifstream{ key_file })
	{
		GTEST_SKIP () << "Permissions do not restrict reading here, as for root or on Windows";
	}

	// Each start gets a new ID
	auto const first = nano::load_or_create_node_id (path);
	auto const second = nano::load_or_create_node_id (path);
	ASSERT_NE (saved.prv, first.prv);
	ASSERT_NE (saved.prv, second.prv);
	ASSERT_NE (first.prv, second.prv);

	// The file still holds the saved key
	std::filesystem::permissions (key_file, std::filesystem::perms::owner_all);
	auto const restored = nano::load_or_create_node_id (path);
	ASSERT_EQ (saved.prv, restored.prv);
}

/*
 * A node that cannot save the key it generated runs on it all the same, and the next start generates another one.
 */
TEST (node_id, load_or_create_unsaved)
{
	// A data directory that does not exist, and one where a directory has the name of the key file
	auto const missing = nano::unique_path () / "missing";
	auto const blocked = nano::unique_path ();
	std::filesystem::create_directories (blocked / "node_id_private.key");

	// Each start gets a new ID
	for (auto const & path : { missing, blocked })
	{
		SCOPED_TRACE (path.string ());

		auto const first = nano::load_or_create_node_id (path);
		auto const second = nano::load_or_create_node_id (path);
		ASSERT_NE (first.prv, second.prv);
	}

	// Neither directory was changed to make room for the file
	ASSERT_FALSE (std::filesystem::exists (missing));
	ASSERT_TRUE (std::filesystem::is_directory (blocked / "node_id_private.key"));
}
