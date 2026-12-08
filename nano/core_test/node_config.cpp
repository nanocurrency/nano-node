#include <nano/lib/files.hpp>
#include <nano/lib/rocksdbconfig.hpp>
#include <nano/node/node.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/test_common/system.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>

/*
 * A random representative is always one of the configured preconfigured representatives.
 */
TEST (node_config, random_rep)
{
	// A default config, which holds the dev network's preconfigured representatives
	auto path (nano::unique_path ());
	nano::node_config config1;
	config1.peering_port = 100;

	// The pick comes from that list
	auto rep (config1.random_representative ());
	ASSERT_NE (config1.preconfigured_representatives.end (), std::find (config1.preconfigured_representatives.begin (), config1.preconfigured_representatives.end (), rep));
}

/*
 * The node id key is generated when its file is missing, read back from the file afterwards, and taken as written when the file was edited by hand.
 */
TEST (node_config, node_id_private_key_persistence)
{
	nano::test::system system;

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
 * The ledger is kept in the configured backend, except that the deprecated `[node.rocksdb] enable` still selects RocksDB.
 * Commands that work on the ledger files ask this to find them, so they must agree with the store that opens them.
 */
TEST (node_config, effective_database_backend)
{
	// The configured backend is used as is
	nano::node_config config;
	config.database_backend = nano::database_backend::lmdb;
	ASSERT_EQ (nano::database_backend::lmdb, config.effective_database_backend ());
	config.database_backend = nano::database_backend::rocksdb;
	ASSERT_EQ (nano::database_backend::rocksdb, config.effective_database_backend ());

	// The deprecated flag turns an LMDB config into RocksDB
	config.database_backend = nano::database_backend::lmdb;
	config.rocksdb_config->enable = true;
	ASSERT_EQ (nano::database_backend::rocksdb, config.effective_database_backend ());
}
