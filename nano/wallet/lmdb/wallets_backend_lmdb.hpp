#pragma once

#include <nano/lib/lmdbconfig.hpp>
#include <nano/store/lmdb/lmdb_env.hpp>
#include <nano/wallet/wallets_backend.hpp>

#include <string_view>

namespace nano::wallet::lmdb
{
class wallets_backend_lmdb final : public nano::wallet::wallets_backend
{
public:
	explicit wallets_backend_lmdb (std::filesystem::path const &, nano::lmdb_config const & = nano::lmdb_config{});

	nano::store::read_transaction tx_begin_read () const override;
	nano::store::write_transaction tx_begin_write () override;

	wallet_handle wallet_open (nano::store::write_transaction const &, std::string const & wallet_id_hex) override;
	wallet_handle wallet_create (nano::store::write_transaction const &, std::string const & wallet_id_hex) override;
	void wallet_drop (nano::store::write_transaction const &, wallet_handle &) override;

	std::optional<nano::store::db_val> entry_get (nano::store::transaction const &, wallet_handle const &, nano::store::db_val const & key) const override;
	void entry_put (nano::store::write_transaction const &, wallet_handle const &, nano::store::db_val const & key, nano::store::db_val const & value) override;
	bool entry_del (nano::store::write_transaction const &, wallet_handle const &, nano::store::db_val const & key) override;
	bool entry_exists (nano::store::transaction const &, wallet_handle const &, nano::store::db_val const & key) const override;

	nano::store::iterator entries_begin (nano::store::transaction const &, wallet_handle const &) const override;
	nano::store::iterator entries_begin (nano::store::transaction const &, wallet_handle const &, nano::store::db_val const & key) const override;
	nano::store::iterator entries_end (nano::store::transaction const &, wallet_handle const &) const override;

	uint64_t entry_count (nano::store::transaction const &, wallet_handle const &) const override;

	nano::store::iterator index_begin (nano::store::transaction const &) const override;
	nano::store::iterator index_begin (nano::store::transaction const &, nano::store::db_val const & key) const override;
	nano::store::iterator index_end (nano::store::transaction const &) const override;

	std::optional<nano::store::db_val> send_action_id_get (nano::store::transaction const &, nano::store::db_val const & id) const override;
	bool send_action_id_put (nano::store::write_transaction const &, nano::store::db_val const & id, nano::store::db_val const & value) override;
	void send_action_ids_clear (nano::store::write_transaction const &) override;

	std::filesystem::path database_path () const override;
	void backup (nano::logger &) const override;

private:
	static constexpr std::string_view send_action_ids_name{ "send_action_ids" };

	// LMDB's handle of a wallet's table, which must not be empty
	static MDB_dbi handle_for (wallet_handle const &);

	// Whether the store has the wallet's table, by its index and not by what LMDB has open, or throws the error for the status LMDB refused the lookup with
	bool table_exists (nano::store::transaction const &, std::string const & wallet_id_hex) const;
	// Opens the wallet's table with the flags for mdb_dbi_open, or throws the error for the status LMDB refused it with
	wallet_handle table_open (nano::store::write_transaction const &, std::string const & wallet_id_hex, unsigned flags);
	// Throws the error for a status LMDB refused a wallet's table with: one holding wallet_lmdb_max_dbs for a full list of tables, a plain std::runtime_error for any other
	[[noreturn]] static void throw_refused (int status, std::string const & wallet_id_hex);

	nano::store::lmdb::env environment;

	// LMDB's default DB, which doubles as the catalog of every named sub-DB in this env.
	// Entries appear/disappear implicitly via `mdb_dbi_open(MDB_CREATE)` / `mdb_drop(..., 1)`; we never write to it directly.
	MDB_dbi wallet_index_dbi{};
	MDB_dbi send_action_ids_dbi{};
};
}
