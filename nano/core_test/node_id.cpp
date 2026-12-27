#include <nano/lib/files.hpp>
#include <nano/lib/keypair.hpp>
#include <nano/node/node_id.hpp>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

/*
 * A missing file is reported as missing, and looking for it does not create it.
 */
TEST (node_id, read_missing)
{
	auto const key_file = nano::unique_path () / "node_id_private.key";

	// The error says that there is no such file
	auto const node_id = nano::read_node_id (key_file);
	ASSERT_FALSE (node_id);
	ASSERT_TRUE (node_id.error () == std::make_error_code (std::errc::no_such_file_or_directory)) << node_id.error ().get_message ();

	// There still is no file
	ASSERT_FALSE (std::filesystem::exists (key_file));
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
