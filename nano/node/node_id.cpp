#include <nano/lib/assert.hpp>
#include <nano/lib/error.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/keypair.hpp>
#include <nano/lib/logging.hpp>
#include <nano/node/node_id.hpp>

#include <fstream>
#include <string>
#include <system_error>

nano::result<nano::keypair> nano::read_node_id (std::filesystem::path const & path)
{
	auto file = nano::open_file (path);
	if (!file)
	{
		return file.error ();
	}

	std::string private_key;
	file.value () >> private_key;
	release_assert (private_key.size () == 64);
	return nano::keypair{ private_key };
}

nano::result<void> nano::write_node_id (std::filesystem::path const & path, nano::keypair const & node_id)
{
	std::ofstream file{ path, std::ofstream::trunc };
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
	logger.info (nano::log::type::init, "Using data directory: {}", application_path.string ());

	auto const path = application_path / "node_id_private.key";
	auto const loaded = nano::read_node_id (path);
	if (loaded)
	{
		logger.info (nano::log::type::init, "Loaded local node ID: {}", loaded.value ().pub.to_node_id ());
		return loaded.value ();
	}

	nano::keypair const node_id;
	auto const saved = nano::write_node_id (path, node_id);
	release_assert (saved);
	logger.info (nano::log::type::init, "Generated new local node ID: {}", node_id.pub.to_node_id ());
	return node_id;
}
