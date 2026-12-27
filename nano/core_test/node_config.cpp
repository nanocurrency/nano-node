#include <nano/lib/files.hpp>
#include <nano/lib/rocksdbconfig.hpp>
#include <nano/node/nodeconfig.hpp>

#include <gtest/gtest.h>

#include <algorithm>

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
