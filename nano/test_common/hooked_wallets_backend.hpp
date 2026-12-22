#pragma once

#include <nano/wallet/wallets_backend.hpp>

#include <functional>

namespace nano::test
{
/*
 * Wallets backend that forwards to another one and runs a callback right before every read of a wallet's entries, so a test can observe or hold a reader at exactly that moment.
 * A second callback runs when a read transaction is over, which is where a reader has finished with the store.
 * A third one runs before a wallet's table is opened or made, which a test makes fail by throwing.
 * Everything else is forwarded unchanged, so wallets can be built on it like on the wrapped backend.
 */
class hooked_wallets_backend final : public nano::wallet::wallets_backend
{
public:
	explicit hooked_wallets_backend (nano::wallet::wallets_backend & inner);

	// Runs on the calling thread before entry_get, entry_exists, entries_begin, entries_end and entry_count reach the wrapped backend
	std::function<void ()> before_read;
	// Runs on the thread that lets go of a read transaction begun here, right after the transaction has ended
	std::function<void ()> after_read_transaction;
	// Runs on the calling thread before wallet_open_or_create reaches the wrapped backend, which it does not when this throws
	std::function<void ()> before_open;

public: // nano::wallet::wallets_backend
	nano::store::read_transaction tx_begin_read () const override;
	nano::store::write_transaction tx_begin_write () override;
	nano::wallet::wallet_handle wallet_open_or_create (nano::store::write_transaction const &, std::string const & wallet_id_hex) override;
	void wallet_drop (nano::store::write_transaction const &, nano::wallet::wallet_handle &) override;
	std::optional<nano::store::db_val> entry_get (nano::store::transaction const &, nano::wallet::wallet_handle const &, nano::store::db_val const & key) const override;
	void entry_put (nano::store::write_transaction const &, nano::wallet::wallet_handle const &, nano::store::db_val const & key, nano::store::db_val const & value) override;
	bool entry_del (nano::store::write_transaction const &, nano::wallet::wallet_handle const &, nano::store::db_val const & key) override;
	bool entry_exists (nano::store::transaction const &, nano::wallet::wallet_handle const &, nano::store::db_val const & key) const override;
	nano::store::iterator entries_begin (nano::store::transaction const &, nano::wallet::wallet_handle const &) const override;
	nano::store::iterator entries_begin (nano::store::transaction const &, nano::wallet::wallet_handle const &, nano::store::db_val const & key) const override;
	nano::store::iterator entries_end (nano::store::transaction const &, nano::wallet::wallet_handle const &) const override;
	uint64_t entry_count (nano::store::transaction const &, nano::wallet::wallet_handle const &) const override;
	nano::store::iterator index_begin (nano::store::transaction const &) const override;
	nano::store::iterator index_begin (nano::store::transaction const &, nano::store::db_val const & key) const override;
	nano::store::iterator index_end (nano::store::transaction const &) const override;
	std::optional<nano::store::db_val> send_action_id_get (nano::store::transaction const &, nano::store::db_val const & id) const override;
	bool send_action_id_put (nano::store::write_transaction const &, nano::store::db_val const & id, nano::store::db_val const & value) override;
	void send_action_ids_clear (nano::store::write_transaction const &) override;
	std::filesystem::path database_path () const override;
	void backup (nano::logger &) const override;

private:
	void notify () const;

	nano::wallet::wallets_backend & inner;
};
}
