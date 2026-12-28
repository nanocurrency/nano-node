#pragma once

#include <nano/lib/lmdbconfig.hpp>
#include <nano/store/lmdb/transaction_lmdb.hpp>

#include <filesystem>

namespace nano::store::lmdb
{
/**
 * RAII wrapper for MDB_env
 */
class env final
{
public:
	// Reader slots in the lock file, each open read transaction holds one and LMDB's default of 126 is below plausible thread counts
	static unsigned constexpr max_readers{ 1024 };

	/** Environment options, most of which originates from the config file. */
	class options final
	{
		friend class env;

	public:
		static options make ()
		{
			return options ();
		}

		options & set_config (nano::lmdb_config config_a)
		{
			config = config_a;
			return *this;
		}

		options & set_read_only (bool read_only_a)
		{
			read_only = read_only_a;
			return *this;
		}

		options & set_use_no_mem_init (int use_no_mem_init_a)
		{
			use_no_mem_init = use_no_mem_init_a;
			return *this;
		}

		/** Used by the wallet to override the config map size */
		options & override_config_map_size (std::size_t map_size_a)
		{
			config.map_size = map_size_a;
			return *this;
		}

		/** Used by the wallet to override the sync strategy */
		options & override_config_sync (nano::lmdb_config::sync_strategy sync_a)
		{
			config.sync = sync_a;
			return *this;
		}

	private:
		bool use_no_mem_init{ false };
		bool read_only{ false };
		nano::lmdb_config config;
	};

	env (std::filesystem::path const &, env::options options_a = env::options::make ());
	void init (std::filesystem::path const &, env::options options_a = env::options::make ());
	~env ();
	operator MDB_env * () const;
	store::read_transaction tx_begin_read (nano::store::txn_callbacks callbacks = {}) const;
	store::write_transaction tx_begin_write (nano::store::txn_callbacks callbacks = {}) const;
	// LMDB's own handle of the transaction, which must have been begun on this environment
	MDB_txn * tx (store::transaction const & transaction) const;
	void create_backup_file (std::filesystem::path const & filepath, nano::logger & logger) const;

public:
	std::unique_ptr<MDB_env, decltype (&mdb_env_close)> environment{ nullptr, mdb_env_close };
	std::filesystem::path const database_path;

	using table_handle = MDB_dbi;
};
}
