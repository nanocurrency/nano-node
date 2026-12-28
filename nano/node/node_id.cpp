#include <nano/lib/error.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/keypair.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/node/node_id.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>

nano::result<nano::keypair> nano::read_node_id (std::filesystem::path const & path)
{
	auto file = nano::open_file (path);
	if (!file)
	{
		return file.error ();
	}

	// A save that was cut short can leave an empty file, which counts as a missing one
	std::error_code ec;
	if (std::filesystem::is_empty (path, ec))
	{
		return nano::error{ std::make_error_code (std::errc::no_such_file_or_directory) }.set_message ("No node ID key in " + path.string ());
	}

	// The key has to be the only word in the file
	std::string private_key;
	std::string trailing;
	file.value () >> private_key >> trailing;

	auto prv = nano::try_parse_raw_key (private_key);
	if (!prv || !trailing.empty ())
	{
		// What the file holds stays out of the message, since most of it can be a private key
		return nano::error{ nano::error_common::bad_private_key }.set_message ("Invalid node ID key in " + path.string () + ": expected exactly 64 hex digits. Correct it, or delete the file to generate a new node ID");
	}
	return nano::keypair{ std::move (prv.value ()) };
}

nano::result<void> nano::write_node_id (std::filesystem::path const & path, nano::keypair const & node_id)
{
	std::ofstream file{ path, std::ofstream::trunc };
	if (file)
	{
		// Only the owner may read the key, whatever permissions the file came with
		std::error_code ec; // Ignored, since not every filesystem has permissions
		nano::set_secure_perm_file (path, ec);
	}

	file << node_id.prv.to_string () << std::endl;
	file.close ();
	if (!file)
	{
		return nano::error{ std::make_error_code (std::errc::io_error) }.set_message ("Could not write " + path.string ());
	}
	return outcome::success ();
}

nano::keypair nano::load_or_create_node_id (std::filesystem::path const & application_path)
{
	auto & logger = nano::default_logger ();

	auto const path = application_path / "node_id_private.key";
	auto const loaded = nano::read_node_id (path);
	if (loaded)
	{
		logger.info (nano::log::type::init, "Loaded local node ID: {}", loaded.value ().pub.to_node_id ());
		return loaded.value ();
	}

	// Save a new key where there is none, but not over a file that holds something else or cannot be read
	nano::keypair const node_id;
	bool const missing = loaded.error () == std::make_error_code (std::errc::no_such_file_or_directory);
	auto const saved = missing ? nano::write_node_id (path, node_id) : nano::result<void>{ loaded.error () };
	if (saved)
	{
		logger.info (nano::log::type::init, "Generated new local node ID: {}", node_id.pub.to_node_id ());
	}
	else
	{
		logger.warn (nano::log::type::init, "WARNING: {}. Using a temporary node ID until the next restart: {}", saved.error ().get_message (), node_id.pub.to_node_id ());
	}
	return node_id;
}
