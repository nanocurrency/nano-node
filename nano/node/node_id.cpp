#include <nano/lib/assert.hpp>
#include <nano/lib/keypair.hpp>
#include <nano/lib/logging.hpp>
#include <nano/node/node_id.hpp>

#include <fstream>
#include <string>

nano::keypair nano::load_or_create_node_id (std::filesystem::path const & application_path)
{
	auto & logger = nano::default_logger ();

	logger.info (nano::log::type::init, "Using data directory: {}", application_path.string ());

	auto node_private_key_path = application_path / "node_id_private.key";
	std::ifstream ifs (node_private_key_path.c_str ());
	if (ifs.good ())
	{
		std::string node_private_key;
		ifs >> node_private_key;
		release_assert (node_private_key.size () == 64);
		nano::keypair kp = nano::keypair (node_private_key);

		logger.info (nano::log::type::init, "Loaded local node ID: {}",
		kp.pub.to_node_id ());

		return kp;
	}
	else
	{
		nano::keypair kp;
		std::ofstream ofs (node_private_key_path.c_str (), std::ofstream::out | std::ofstream::trunc);
		ofs << kp.prv.to_string () << std::endl
			<< std::flush;
		ofs.close ();
		release_assert (!ofs.fail ());

		logger.info (nano::log::type::init, "Generated new local node ID: {}",
		kp.pub.to_node_id ());

		return kp;
	}
}
