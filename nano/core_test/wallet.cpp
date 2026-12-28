#include <nano/crypto_lib/random_pool.hpp>
#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/lmdbconfig.hpp>
#include <nano/lib/utility.hpp>
#include <nano/lib/work_version.hpp>
#include <nano/node/active_elections.hpp>
#include <nano/node/backlog_scan.hpp>
#include <nano/node/block_processor.hpp>
#include <nano/node/election.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/wallet.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/store/db_val_templ.hpp>
#include <nano/test_common/chains.hpp>
#include <nano/test_common/hooked_wallets_backend.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>
#include <nano/wallet/lmdb/wallets_backend_lmdb.hpp>
#include <nano/wallet/wallet_value.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <tuple>

using namespace std::chrono_literals;

namespace
{
// Table of a new wallet under the path, pending in the transaction
std::shared_ptr<nano::wallet::wallet_table> create_table (nano::kdf & kdf, nano::wallet::write_transaction & transaction, nano::wallet::wallets_backend & backend, std::string const & path)
{
	auto const entries = nano::wallet::wallet_store::generate (kdf, nano::dev::genesis_key.pub);
	return nano::wallet::wallet_table::create (backend, transaction, path, entries);
}
}

/*
 * fan
 */

TEST (fan, reconstitute)
{
	nano::raw_key value0 (0);
	nano::fan fan (value0, 1024);
	for (auto & i : fan.values)
	{
		ASSERT_NE (value0, *i);
	}
	nano::raw_key value1;
	fan.value (value1);
	ASSERT_EQ (value0, value1);
}

TEST (fan, change)
{
	nano::raw_key value0;
	value0 = 0;
	nano::raw_key value1;
	value1 = 1;
	ASSERT_NE (value0, value1);
	nano::fan fan (value0, 1024);
	ASSERT_EQ (1024, fan.values.size ());
	nano::raw_key value2;
	fan.value (value2);
	ASSERT_EQ (value0, value2);
	fan.value_set (value1);
	fan.value (value2);
	ASSERT_EQ (value1, value2);
}

/*
 * wallet_store
 */

TEST (wallet_store, no_special_keys_accounts)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	nano::keypair key1;
	ASSERT_FALSE (wallet.exists (transaction, key1.pub));
	wallet.insert_adhoc (transaction, wallet.unlock (transaction).value (), key1.prv);
	ASSERT_TRUE (wallet.exists (transaction, key1.pub));

	for (uint64_t account = 0; account < nano::wallet::wallet_store::special_count; account++)
	{
		nano::account account_l (account);
		ASSERT_FALSE (wallet.exists (transaction, account_l));
	}
}

TEST (wallet_store, no_key)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	nano::keypair key1;
	auto result = wallet.fetch (transaction, key1.pub);
	ASSERT_FALSE (result);
	ASSERT_EQ (result.error (), nano::error_wallet::account_not_found);
	ASSERT_TRUE (wallet.valid_password (transaction));
}

TEST (wallet_store, fetch_locked)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	ASSERT_TRUE (wallet.valid_password (transaction));
	nano::keypair key1;
	ASSERT_EQ (key1.pub, wallet.insert_adhoc (transaction, wallet.unlock (transaction).value (), key1.prv));
	auto key2 (wallet.insert_deterministic (transaction, wallet.unlock (transaction).value ()));
	ASSERT_FALSE (key2.is_zero ());
	nano::raw_key key3;
	key3 = 1;
	wallet.password.value_set (key3);
	ASSERT_FALSE (wallet.valid_password (transaction));
	auto result1 = wallet.fetch (transaction, key1.pub);
	ASSERT_FALSE (result1);
	ASSERT_EQ (result1.error (), nano::error_wallet::wallet_locked);
	auto result2 = wallet.fetch (transaction, key2);
	ASSERT_FALSE (result2);
	ASSERT_EQ (result2.error (), nano::error_wallet::wallet_locked);
}

TEST (wallet_store, retrieval)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	nano::keypair key1;
	ASSERT_TRUE (wallet.valid_password (transaction));
	wallet.insert_adhoc (transaction, wallet.unlock (transaction).value (), key1.prv);
	auto result1 = wallet.fetch (transaction, key1.pub);
	ASSERT_TRUE (result1);
	ASSERT_TRUE (wallet.valid_password (transaction));
	ASSERT_EQ (key1.prv, result1.value ());
	wallet.password.values[0]->bytes[16] ^= 1;
	auto result2 = wallet.fetch (transaction, key1.pub);
	ASSERT_FALSE (result2);
	ASSERT_EQ (result2.error (), nano::error_wallet::wallet_locked);
	ASSERT_FALSE (wallet.valid_password (transaction));
}

TEST (wallet_store, unlock_locked)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	// Fresh wallet unlocks under the default password
	auto cipher_unlocked = wallet.unlock (transaction);
	ASSERT_TRUE (cipher_unlocked);
	// Corrupt the live password fan to simulate a locked / wrong-password state
	nano::raw_key garbage;
	garbage = 1;
	wallet.password.value_set (garbage);
	auto cipher_locked = wallet.unlock (transaction);
	ASSERT_FALSE (cipher_locked);
}

TEST (wallet_store, cipher_round_trip)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	auto cipher = wallet.unlock (transaction);
	ASSERT_TRUE (cipher);
	// Random non-zero plaintext: covers the non-zero encrypt case
	nano::raw_key plaintext;
	nano::random_pool::generate_block (plaintext.bytes.data (), plaintext.bytes.size ());
	ASSERT_FALSE (plaintext.is_zero ());
	nano::uint128_union iv{ 42 };
	auto ciphertext = cipher.value ().encrypt (plaintext, iv);
	// Encryption should actually transform the data
	ASSERT_NE (plaintext, ciphertext);
	// Round-trip: decrypt with the same IV recovers the plaintext
	auto recovered = cipher.value ().decrypt (ciphertext, iv);
	ASSERT_EQ (plaintext, recovered);
	// Sanity: a different IV does not recover the plaintext
	nano::uint128_union iv_other{ 43 };
	ASSERT_NE (plaintext, cipher.value ().decrypt (ciphertext, iv_other));
	// Encrypting different plaintexts under the same IV produces different ciphertexts
	nano::raw_key plaintext_other;
	nano::random_pool::generate_block (plaintext_other.bytes.data (), plaintext_other.bytes.size ());
	auto ciphertext_other = cipher.value ().encrypt (plaintext_other, iv);
	ASSERT_NE (ciphertext, ciphertext_other);
}

TEST (wallet_store, empty_iteration)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	auto i (wallet.begin (transaction));
	auto j (wallet.end (transaction));
	ASSERT_EQ (i, j);
}

TEST (wallet_store, one_item_iteration)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	nano::keypair key1;
	wallet.insert_adhoc (transaction, wallet.unlock (transaction).value (), key1.prv);
	for (auto i (wallet.begin (transaction)), j (wallet.end (transaction)); i != j; ++i)
	{
		ASSERT_EQ (key1.pub, nano::uint256_union (i->first));
		auto cipher = wallet.unlock (transaction);
		ASSERT_TRUE (cipher);
		auto key = cipher.value ().decrypt (nano::wallet::wallet_value (i->second).key, (nano::uint256_union (i->first)).owords[0]);
		ASSERT_EQ (key1.prv, key);
	}
}

TEST (wallet_store, two_item_iteration)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::keypair key1;
	nano::keypair key2;
	ASSERT_NE (key1.pub, key2.pub);
	std::unordered_set<nano::public_key> pubs;
	std::unordered_set<nano::raw_key> prvs;
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	{
		nano::wallet::write_transaction transaction (backend);
		nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
		wallet.insert_adhoc (transaction, wallet.unlock (transaction).value (), key1.prv);
		wallet.insert_adhoc (transaction, wallet.unlock (transaction).value (), key2.prv);
		for (auto i (wallet.begin (transaction)), j (wallet.end (transaction)); i != j; ++i)
		{
			pubs.insert (i->first);
			auto cipher = wallet.unlock (transaction);
			ASSERT_TRUE (cipher);
			auto key = cipher.value ().decrypt (nano::wallet::wallet_value (i->second).key, (i->first).owords[0]);
			prvs.insert (key);
		}
	}
	ASSERT_EQ (2, pubs.size ());
	ASSERT_EQ (2, prvs.size ());
	ASSERT_NE (pubs.end (), pubs.find (key1.pub));
	ASSERT_NE (prvs.end (), prvs.find (key1.prv));
	ASSERT_NE (pubs.end (), pubs.find (key2.pub));
	ASSERT_NE (prvs.end (), prvs.find (key2.prv));
}

TEST (wallet_store, find_none)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	nano::account account (1000);
	ASSERT_EQ (wallet.end (transaction), wallet.find (transaction, account));
}

TEST (wallet_store, find_existing)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	nano::keypair key1;
	ASSERT_FALSE (wallet.exists (transaction, key1.pub));
	wallet.insert_adhoc (transaction, wallet.unlock (transaction).value (), key1.prv);
	ASSERT_TRUE (wallet.exists (transaction, key1.pub));
	auto existing (wallet.find (transaction, key1.pub));
	ASSERT_NE (wallet.end (transaction), existing);
	++existing;
	ASSERT_EQ (wallet.end (transaction), existing);
}

TEST (wallet_store, rekey)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	nano::raw_key password;
	wallet.password.value (password);
	auto default_password_key = wallet.derive_key (transaction, nano::wallet::wallet_store::default_password);
	ASSERT_EQ (default_password_key, password);
	nano::keypair key1;
	wallet.insert_adhoc (transaction, wallet.unlock (transaction).value (), key1.prv);
	auto result1 = wallet.fetch (transaction, key1.pub);
	ASSERT_TRUE (result1);
	ASSERT_EQ (key1.prv, result1.value ());
	auto password1 = wallet.derive_key (transaction, "1");
	ASSERT_TRUE (wallet.rekey (transaction, password1));
	wallet.password.value (password);
	ASSERT_EQ (password1, password);
	auto result2 = wallet.fetch (transaction, key1.pub);
	ASSERT_TRUE (result2);
	ASSERT_EQ (key1.prv, result2.value ());
	*wallet.password.values[0] = 2;
	ASSERT_EQ (nano::error_wallet::wallet_locked, wallet.rekey (transaction, wallet.derive_key (transaction, "2")).error ());
}

TEST (wallet_store, hash_password)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	auto hash1 = wallet.derive_key (transaction, "");
	auto hash2 = wallet.derive_key (transaction, "");
	ASSERT_EQ (hash1, hash2);
	auto hash3 = wallet.derive_key (transaction, "a");
	ASSERT_NE (hash1, hash3);
}

TEST (wallet_store, reopen_default_password)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	auto const table = create_table (kdf, transaction, backend, "0");
	{
		// A new wallet is unlocked with the default password
		nano::wallet::wallet_store wallet (kdf, transaction, backend, table, 1);
		ASSERT_TRUE (wallet.valid_password (transaction));
	}
	{
		// So it is when it is opened again
		nano::wallet::wallet_store wallet (kdf, transaction, backend, table, 1);
		ASSERT_TRUE (wallet.valid_password (transaction));
	}
	{
		// Rekey to a non-default password
		nano::wallet::wallet_store wallet (kdf, transaction, backend, table, 1);
		ASSERT_TRUE (wallet.rekey (transaction, wallet.derive_key (transaction, "secret")));
		ASSERT_TRUE (wallet.valid_password (transaction));
	}
	{
		// Default password no longer works after rekey
		nano::wallet::wallet_store wallet (kdf, transaction, backend, table, 1);
		ASSERT_FALSE (wallet.valid_password (transaction));
		ASSERT_EQ (nano::error_wallet::invalid_password, wallet.attempt_password (transaction, "").error ());
		ASSERT_FALSE (wallet.valid_password (transaction));
		ASSERT_TRUE (wallet.attempt_password (transaction, "secret"));
		ASSERT_TRUE (wallet.valid_password (transaction));
	}
}

TEST (wallet_store, representative)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	ASSERT_FALSE (wallet.is_representative (transaction));
	ASSERT_EQ (nano::dev::genesis_key.pub, wallet.representative (transaction));
	ASSERT_FALSE (wallet.is_representative (transaction));
	nano::keypair key;
	wallet.representative_set (transaction, key.pub);
	ASSERT_FALSE (wallet.is_representative (transaction));
	ASSERT_EQ (key.pub, wallet.representative (transaction));
	ASSERT_FALSE (wallet.is_representative (transaction));
	wallet.insert_adhoc (transaction, wallet.unlock (transaction).value (), key.prv);
	ASSERT_TRUE (wallet.is_representative (transaction));
}

TEST (wallet_store, serialize_json_empty)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet1 (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	std::string serialized;
	wallet1.serialize_json (transaction, serialized);
	nano::wallet::wallet_store wallet2 (kdf, transaction, backend, nano::wallet::wallet_table::create (backend, transaction, "1", nano::wallet::wallet_store::parse_json (serialized)), 1);
	auto cipher1 = wallet1.unlock (transaction);
	auto cipher2 = wallet2.unlock (transaction);
	ASSERT_TRUE (cipher1);
	ASSERT_TRUE (cipher2);
	nano::raw_key zero;
	zero.clear ();
	nano::uint128_union iv{ 0 };
	ASSERT_EQ (cipher1.value ().encrypt (zero, iv), cipher2.value ().encrypt (zero, iv));
	ASSERT_EQ (wallet1.salt_get (transaction), wallet2.salt_get (transaction));
	ASSERT_EQ (wallet1.check_value_get (transaction), wallet2.check_value_get (transaction));
	ASSERT_EQ (wallet1.representative (transaction), wallet2.representative (transaction));
	ASSERT_EQ (wallet1.end (transaction), wallet1.begin (transaction));
	ASSERT_EQ (wallet2.end (transaction), wallet2.begin (transaction));
}

TEST (wallet_store, serialize_json_one)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet1 (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	nano::keypair key;
	wallet1.insert_adhoc (transaction, wallet1.unlock (transaction).value (), key.prv);
	std::string serialized;
	wallet1.serialize_json (transaction, serialized);
	nano::wallet::wallet_store wallet2 (kdf, transaction, backend, nano::wallet::wallet_table::create (backend, transaction, "1", nano::wallet::wallet_store::parse_json (serialized)), 1);
	auto cipher1 = wallet1.unlock (transaction);
	auto cipher2 = wallet2.unlock (transaction);
	ASSERT_TRUE (cipher1);
	ASSERT_TRUE (cipher2);
	nano::raw_key zero;
	zero.clear ();
	nano::uint128_union iv{ 0 };
	ASSERT_EQ (cipher1.value ().encrypt (zero, iv), cipher2.value ().encrypt (zero, iv));
	ASSERT_EQ (wallet1.salt_get (transaction), wallet2.salt_get (transaction));
	ASSERT_EQ (wallet1.check_value_get (transaction), wallet2.check_value_get (transaction));
	ASSERT_EQ (wallet1.representative (transaction), wallet2.representative (transaction));
	ASSERT_TRUE (wallet2.exists (transaction, key.pub));
	auto prv_result = wallet2.fetch (transaction, key.pub);
	ASSERT_TRUE (prv_result);
	ASSERT_EQ (key.prv, prv_result.value ());
}

TEST (wallet_store, serialize_json_password)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet1 (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	nano::keypair key;
	ASSERT_TRUE (wallet1.rekey (transaction, wallet1.derive_key (transaction, "password")));
	wallet1.insert_adhoc (transaction, wallet1.unlock (transaction).value (), key.prv);
	std::string serialized;
	wallet1.serialize_json (transaction, serialized);
	nano::wallet::wallet_store wallet2 (kdf, transaction, backend, nano::wallet::wallet_table::create (backend, transaction, "1", nano::wallet::wallet_store::parse_json (serialized)), 1);
	ASSERT_FALSE (wallet2.valid_password (transaction));
	ASSERT_TRUE (wallet2.attempt_password (transaction, "password"));
	ASSERT_TRUE (wallet2.valid_password (transaction));
	auto cipher1 = wallet1.unlock (transaction);
	auto cipher2 = wallet2.unlock (transaction);
	ASSERT_TRUE (cipher1);
	ASSERT_TRUE (cipher2);
	nano::raw_key zero;
	zero.clear ();
	nano::uint128_union iv{ 0 };
	ASSERT_EQ (cipher1.value ().encrypt (zero, iv), cipher2.value ().encrypt (zero, iv));
	ASSERT_EQ (wallet1.salt_get (transaction), wallet2.salt_get (transaction));
	ASSERT_EQ (wallet1.check_value_get (transaction), wallet2.check_value_get (transaction));
	ASSERT_EQ (wallet1.representative (transaction), wallet2.representative (transaction));
	ASSERT_TRUE (wallet2.exists (transaction, key.pub));
	auto prv_result = wallet2.fetch (transaction, key.pub);
	ASSERT_TRUE (prv_result);
	ASSERT_EQ (key.prv, prv_result.value ());
}

TEST (wallet_store, move)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet1 (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	nano::keypair key1;
	wallet1.insert_adhoc (transaction, wallet1.unlock (transaction).value (), key1.prv);
	nano::wallet::wallet_store wallet2 (kdf, transaction, backend, create_table (kdf, transaction, backend, "1"), 1);
	nano::keypair key2;
	wallet2.insert_adhoc (transaction, wallet2.unlock (transaction).value (), key2.prv);
	ASSERT_FALSE (wallet1.exists (transaction, key2.pub));
	ASSERT_TRUE (wallet2.exists (transaction, key2.pub));
	std::vector<nano::public_key> keys;
	keys.push_back (key2.pub);
	ASSERT_TRUE (wallet1.move (transaction, wallet2, keys));
	ASSERT_TRUE (wallet1.exists (transaction, key2.pub));
	ASSERT_FALSE (wallet2.exists (transaction, key2.pub));
}

TEST (wallet_store, move_locked)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet1 (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	nano::keypair key1;
	wallet1.insert_adhoc (transaction, wallet1.unlock (transaction).value (), key1.prv);
	nano::wallet::wallet_store wallet2 (kdf, transaction, backend, create_table (kdf, transaction, backend, "1"), 1);
	nano::keypair key2;
	wallet2.insert_adhoc (transaction, wallet2.unlock (transaction).value (), key2.prv);
	std::vector<nano::public_key> keys;
	keys.push_back (key2.pub);

	// Lock destination wallet
	nano::raw_key bad_password;
	bad_password = 1;
	wallet1.password.value_set (bad_password);
	ASSERT_FALSE (wallet1.valid_password (transaction));

	ASSERT_EQ (wallet1.move (transaction, wallet2, keys).error (), nano::error_wallet::wallet_locked);
	// Key should not have been moved
	ASSERT_FALSE (wallet1.exists (transaction, key2.pub));
	ASSERT_TRUE (wallet2.exists (transaction, key2.pub));

	// Unlock destination, lock source
	ASSERT_TRUE (wallet1.attempt_password (transaction, ""));
	ASSERT_TRUE (wallet1.valid_password (transaction));
	wallet2.password.value_set (bad_password);
	ASSERT_FALSE (wallet2.valid_password (transaction));

	ASSERT_EQ (wallet1.move (transaction, wallet2, keys).error (), nano::error_wallet::wallet_locked);
	ASSERT_FALSE (wallet1.exists (transaction, key2.pub));
	ASSERT_TRUE (wallet2.exists (transaction, key2.pub));
}

TEST (wallet_store, import_json)
{
	nano::test::system system (2);
	auto wallet1 (system.wallet (0));
	auto wallet2 (system.wallet (1));
	nano::keypair key1;
	wallet1->insert_adhoc (key1.prv);
	std::string json;
	wallet1->serialize_json (json);
	ASSERT_FALSE (wallet2->exists (key1.pub));
	ASSERT_TRUE (wallet2->import (json, ""));
	ASSERT_TRUE (wallet2->exists (key1.pub));
}

TEST (wallet_store, import_locked)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet1 (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	nano::wallet::wallet_store wallet2 (kdf, transaction, backend, create_table (kdf, transaction, backend, "1"), 1);
	nano::keypair key1;
	wallet2.insert_adhoc (transaction, wallet2.unlock (transaction).value (), key1.prv);

	// Lock destination wallet
	nano::raw_key bad_password;
	bad_password = 1;
	wallet1.password.value_set (bad_password);
	ASSERT_FALSE (wallet1.valid_password (transaction));

	ASSERT_EQ (wallet1.import (transaction, wallet2).error (), nano::error_wallet::wallet_locked);
	// Key should not have been moved
	ASSERT_FALSE (wallet1.exists (transaction, key1.pub));
	ASSERT_TRUE (wallet2.exists (transaction, key1.pub));

	// Unlock destination, lock source
	ASSERT_TRUE (wallet1.attempt_password (transaction, ""));
	ASSERT_TRUE (wallet1.valid_password (transaction));
	wallet2.password.value_set (bad_password);
	ASSERT_FALSE (wallet2.valid_password (transaction));

	ASSERT_EQ (wallet1.import (transaction, wallet2).error (), nano::error_wallet::wallet_locked);
	ASSERT_FALSE (wallet1.exists (transaction, key1.pub));
	ASSERT_TRUE (wallet2.exists (transaction, key1.pub));
}

TEST (wallet_store, fail_import_bad_password)
{
	nano::test::system system (2);
	auto wallet1 (system.wallet (0));
	auto wallet2 (system.wallet (1));
	nano::keypair key1;
	wallet1->insert_adhoc (key1.prv);
	std::string json;
	wallet1->serialize_json (json);
	ASSERT_FALSE (wallet2->exists (key1.pub));
	ASSERT_EQ (nano::error_wallet::invalid_password, wallet2->import (json, "1").error ());
}

TEST (wallet_store, fail_import_corrupt)
{
	nano::test::system system (2);
	auto wallet1 (system.wallet (1));
	std::string json;
	ASSERT_EQ (nano::error_wallet::wallet_import_failed, wallet1->import (json, "1").error ());
}

TEST (wallet_store, deterministic_keys)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	auto key1 = wallet.deterministic_key (transaction, wallet.unlock (transaction).value (), 0);
	auto key2 = wallet.deterministic_key (transaction, wallet.unlock (transaction).value (), 0);
	ASSERT_EQ (key1, key2);
	auto key3 = wallet.deterministic_key (transaction, wallet.unlock (transaction).value (), 1);
	ASSERT_NE (key1, key3);
	ASSERT_EQ (0, wallet.deterministic_index_get (transaction));
	wallet.deterministic_index_set (transaction, 1);
	ASSERT_EQ (1, wallet.deterministic_index_get (transaction));
	auto key4 (wallet.insert_deterministic (transaction, wallet.unlock (transaction).value ()));
	auto key5_result = wallet.fetch (transaction, key4);
	ASSERT_TRUE (key5_result);
	ASSERT_EQ (key3, key5_result.value ());
	ASSERT_EQ (2, wallet.deterministic_index_get (transaction));
	wallet.deterministic_index_set (transaction, 1);
	ASSERT_EQ (1, wallet.deterministic_index_get (transaction));
	ASSERT_TRUE (wallet.erase (transaction, key4));
	ASSERT_FALSE (wallet.exists (transaction, key4));
	auto key8 (wallet.insert_deterministic (transaction, wallet.unlock (transaction).value ()));
	ASSERT_EQ (key4, key8);
	auto key6 (wallet.insert_deterministic (transaction, wallet.unlock (transaction).value ()));
	auto key7_result = wallet.fetch (transaction, key6);
	ASSERT_TRUE (key7_result);
	ASSERT_NE (key5_result.value (), key7_result.value ());
	ASSERT_EQ (3, wallet.deterministic_index_get (transaction));
	nano::keypair key9;
	ASSERT_EQ (key9.pub, wallet.insert_adhoc (transaction, wallet.unlock (transaction).value (), key9.prv));
	ASSERT_TRUE (wallet.exists (transaction, key9.pub));
	wallet.deterministic_clear (transaction);
	ASSERT_EQ (0, wallet.deterministic_index_get (transaction));
	ASSERT_FALSE (wallet.exists (transaction, key4));
	ASSERT_FALSE (wallet.exists (transaction, key6));
	ASSERT_FALSE (wallet.exists (transaction, key8));
	ASSERT_TRUE (wallet.exists (transaction, key9.pub));
}

TEST (wallet_store, reseed)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	nano::raw_key seed1;
	seed1 = 1;
	nano::raw_key seed2;
	seed2 = 2;
	wallet.seed_set (transaction, wallet.unlock (transaction).value (), seed1);
	auto seed3 = wallet.seed (transaction, wallet.unlock (transaction).value ());
	ASSERT_EQ (seed1, seed3);
	auto key1 (wallet.insert_deterministic (transaction, wallet.unlock (transaction).value ()));
	ASSERT_EQ (1, wallet.deterministic_index_get (transaction));
	wallet.seed_set (transaction, wallet.unlock (transaction).value (), seed2);
	ASSERT_EQ (0, wallet.deterministic_index_get (transaction));
	auto seed4 = wallet.seed (transaction, wallet.unlock (transaction).value ());
	ASSERT_EQ (seed2, seed4);
	auto key2 (wallet.insert_deterministic (transaction, wallet.unlock (transaction).value ()));
	ASSERT_NE (key1, key2);
	wallet.seed_set (transaction, wallet.unlock (transaction).value (), seed1);
	auto seed5 = wallet.seed (transaction, wallet.unlock (transaction).value ());
	ASSERT_EQ (seed1, seed5);
	auto key3 (wallet.insert_deterministic (transaction, wallet.unlock (transaction).value ()));
	ASSERT_EQ (key1, key3);
}

/*
 * wallet
 */

TEST (wallet, insufficient_spend_one)
{
	nano::test::system system (1);
	nano::keypair key1;
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	auto block (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key1.pub, .amount = 500 }).value ());
	ASSERT_NE (nullptr, block);
	ASSERT_EQ (nano::error_wallet::insufficient_balance, system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key1.pub, .amount = nano::dev::constants.genesis_amount }).error ());
}

TEST (wallet, spend_all_one)
{
	nano::test::system system (1);
	auto & node1 (*system.nodes[0]);
	nano::block_hash latest1 (node1.latest (nano::dev::genesis_key.pub));
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key2;
	ASSERT_TRUE (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key2.pub, .amount = std::numeric_limits<nano::uint128_t>::max () }));
	auto transaction = node1.ledger.tx_begin_read ();
	auto info2 = node1.ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_NE (latest1, info2->head);
	auto block = node1.ledger.any.block_get (transaction, info2->head);
	ASSERT_NE (nullptr, block);
	ASSERT_EQ (latest1, block->previous ());
	ASSERT_TRUE (info2->balance.is_zero ());
	ASSERT_EQ (0, node1.balance (nano::dev::genesis_key.pub));
}

TEST (wallet, send_async)
{
	nano::test::system system (1);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key2;
	std::thread thread ([&system] () {
		ASSERT_TIMELY (10s, system.nodes[0]->balance (nano::dev::genesis_key.pub).is_zero ());
	});
	nano::test::shared_result<nano::wallet::wallet_result<nano::wallet::wallet::send_result>> result;
	system.wallet (0)->send_async ({ .source = nano::dev::genesis_key.pub, .destination = key2.pub, .amount = std::numeric_limits<nano::uint128_t>::max () }, [result] (auto const & sent) { result.set (sent); });
	thread.join ();
	ASSERT_TIMELY (5s, result.is_set ());
	auto const [sent] = result.get ();
	ASSERT_TRUE (sent);
	ASSERT_NE (nullptr, sent.value ().block);
}

TEST (wallet, spend)
{
	nano::test::system system (1);
	auto & node1 (*system.nodes[0]);
	nano::block_hash latest1 (node1.latest (nano::dev::genesis_key.pub));
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key2;
	// Sending from empty accounts should always be an error.  Accounts need to be opened with an open block, not a send block.
	ASSERT_EQ (nano::error_wallet::account_not_found, system.wallet (0)->send ({ .source = 0, .destination = key2.pub, .amount = 0 }).error ());
	ASSERT_TRUE (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key2.pub, .amount = std::numeric_limits<nano::uint128_t>::max () }));
	auto transaction = node1.ledger.tx_begin_read ();
	auto info2 = node1.ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
	ASSERT_TRUE (info2);
	ASSERT_NE (latest1, info2->head);
	auto block = node1.ledger.any.block_get (transaction, info2->head);
	ASSERT_NE (nullptr, block);
	ASSERT_EQ (latest1, block->previous ());
	ASSERT_TRUE (info2->balance.is_zero ());
	ASSERT_EQ (0, node1.balance (nano::dev::genesis_key.pub));
}

TEST (wallet, partial_spend)
{
	nano::test::system system (1);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key2;
	ASSERT_TRUE (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key2.pub, .amount = 500 }));
	ASSERT_EQ (std::numeric_limits<nano::uint128_t>::max () - 500, system.nodes[0]->balance (nano::dev::genesis_key.pub));
}

TEST (wallet, spend_no_previous)
{
	nano::test::system system (1);
	{
		system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
		auto transaction = system.nodes[0]->ledger.tx_begin_read ();
		auto info1 = system.nodes[0]->ledger.any.account_get (transaction, nano::dev::genesis_key.pub);
		ASSERT_TRUE (info1);
		for (auto i (0); i < 50; ++i)
		{
			nano::keypair key;
			system.wallet (0)->insert_adhoc (key.prv);
		}
	}
	nano::keypair key2;
	ASSERT_TRUE (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key2.pub, .amount = 500 }));
	ASSERT_EQ (std::numeric_limits<nano::uint128_t>::max () - 500, system.nodes[0]->balance (nano::dev::genesis_key.pub));
}

// Test work is precached when a key is inserted
TEST (wallet, work)
{
	nano::test::system system (1);
	auto wallet (system.wallet (0));
	wallet->insert_adhoc (nano::dev::genesis_key.prv);
	wallet->insert_adhoc (nano::dev::genesis_key.prv);
	auto done (false);
	system.deadline_set (20s);
	while (!done)
	{
		auto work_result = wallet->get_work (nano::dev::genesis_key.pub);
		if (work_result)
		{
			done = nano::dev::network_params.work.difficulty (nano::dev::genesis->work_version (), nano::dev::genesis->hash (), work_result.value ()) >= system.nodes[0]->default_difficulty (nano::dev::genesis->work_version ());
		}
		ASSERT_NO_ERROR (system.poll ());
	}
}

TEST (wallet, work_generate)
{
	nano::test::system system (1);
	auto & node1 (*system.nodes[0]);
	auto wallet (system.wallet (0));
	nano::uint128_t amount1 (node1.balance (nano::dev::genesis_key.pub));
	wallet->insert_adhoc (nano::dev::genesis_key.prv);
	nano::account account1 = system.wallet (0)->accounts ().front ();
	nano::keypair key;
	auto block (wallet->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = 100 }).value ());
	ASSERT_TIMELY (10s, node1.ledger.any.account_balance (node1.ledger.tx_begin_read (), nano::dev::genesis_key.pub) != amount1);
	system.deadline_set (10s);
	auto again = true;
	while (again)
	{
		ASSERT_NO_ERROR (system.poll ());
		auto block_transaction = node1.ledger.tx_begin_read ();
		auto work_result = wallet->get_work (account1);
		again = !work_result || nano::dev::network_params.work.difficulty (block->work_version (), node1.ledger.latest_root (block_transaction, account1), work_result.value ()) < node1.default_difficulty (block->work_version ());
	}
}

TEST (wallet, work_cache_delayed)
{
	nano::test::system system (1);
	auto & node1 (*system.nodes[0]);
	auto wallet (system.wallet (0));
	wallet->insert_adhoc (nano::dev::genesis_key.prv);
	nano::account account1 = system.wallet (0)->accounts ().front ();
	nano::keypair key;
	auto block1 (wallet->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = 100 }).value ());
	ASSERT_EQ (block1->hash (), node1.latest (nano::dev::genesis_key.pub));
	auto block2 (wallet->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = 100 }).value ());
	ASSERT_EQ (block2->hash (), node1.latest (nano::dev::genesis_key.pub));
	ASSERT_EQ (block2->hash (), node1.wallets.delayed_work->operator[] (nano::dev::genesis_key.pub).as_block_hash ());
	auto threshold (node1.default_difficulty (nano::work_version::work_1));
	nano::wallet::wallet_result<uint64_t> work_result = nano::error_wallet::account_not_found;
	system.deadline_set (10s);
	auto again = true;
	while (again)
	{
		ASSERT_NO_ERROR (system.poll ());
		work_result = wallet->get_work (account1);
		if (work_result)
		{
			again = nano::dev::network_params.work.difficulty (nano::work_version::work_1, block2->hash (), work_result.value ()) < threshold;
		}
	}
	ASSERT_TRUE (work_result);
	ASSERT_GE (nano::dev::network_params.work.difficulty (nano::work_version::work_1, block2->hash (), work_result.value ()), threshold);
}

TEST (wallet, insert_locked)
{
	nano::test::system system (1);
	auto wallet (system.wallet (0));
	{
		ASSERT_TRUE (wallet->rekey ("1"));
		ASSERT_FALSE (wallet->is_locked ());
		ASSERT_FALSE (wallet->enter_password (""));
	}
	ASSERT_TRUE (wallet->is_locked ());
	auto insert_result = wallet->insert_adhoc (nano::keypair ().prv);
	ASSERT_FALSE (insert_result);
	ASSERT_EQ (insert_result.error (), nano::error_wallet::wallet_locked);
}

TEST (wallet, insert_deterministic_locked)
{
	nano::test::system system (1);
	auto wallet (system.wallet (0));
	ASSERT_TRUE (wallet->rekey ("1"));
	ASSERT_FALSE (wallet->is_locked ());
	ASSERT_FALSE (wallet->enter_password (""));
	ASSERT_TRUE (wallet->is_locked ());
	auto insert_result = wallet->insert_deterministic ();
	ASSERT_FALSE (insert_result);
	ASSERT_EQ (insert_result.error (), nano::error_wallet::wallet_locked);
	ASSERT_EQ (wallet->insert_deterministic (uint32_t{ 1 }).error (), nano::error_wallet::wallet_locked);
}

/*
 * Hammers account insertion while another thread flips the wallet lock state.
 * A lock landing between an insert's password check and its use of the wallet key
 * must yield a clean wallet_locked error, never a crash
 */
TEST (wallet, insert_lock_race)
{
	nano::test::system system (1);
	auto wallet (system.wallet (0));
	std::atomic<bool> done{ false };
	std::thread locker ([&] () {
		while (!done)
		{
			wallet->lock ();
			std::ignore = wallet->enter_password ("");
		}
	});
	for (int i = 0; i < 100; ++i)
	{
		auto insert_result = wallet->insert_deterministic (nano::wallet::next_work::on_demand);
		ASSERT_TRUE (insert_result || insert_result.error () == nano::error_wallet::wallet_locked);
	}
	done = true;
	locker.join ();
}

/*
 * Hammers rekeying while another thread locks the wallet.
 * Once lock() returns the wallet must stay locked: a rekey serialized before the
 * clear is cleared with it, and one serialized after fails on the empty password
 */
TEST (wallet, lock_rekey_race)
{
	nano::test::system system (1);
	auto wallet (system.wallet (0));
	std::atomic<bool> done{ false };
	std::thread rekeyer ([&] () {
		while (!done)
		{
			// Rekey to the current password, succeeds only while the wallet is unlocked
			std::ignore = wallet->rekey ("");
		}
	});
	bool unlocked = true;
	bool stayed_locked = true;
	for (int i = 0; i < 100 && stayed_locked; ++i)
	{
		unlocked = wallet->enter_password ("").has_value () && unlocked;
		// Vary the timing so the lock samples every phase of the rekey cycle instead of phase-locking on the transaction handoff
		std::this_thread::sleep_for (std::chrono::microseconds ((i * 37) % 1009));
		wallet->lock ();
		stayed_locked = wallet->is_locked ();
	}
	done = true;
	rekeyer.join ();
	ASSERT_TRUE (unlocked);
	ASSERT_TRUE (stayed_locked);
}

TEST (wallet, move_accounts)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto wallet1 = node.wallets.create (nano::random_wallet_id ()).value ();
	auto wallet2 = node.wallets.create (nano::random_wallet_id ()).value ();
	nano::keypair key1, key2;
	wallet2->insert_adhoc (key1.prv);
	wallet2->insert_adhoc (key2.prv);
	ASSERT_FALSE (wallet1->exists (key1.pub));
	ASSERT_FALSE (wallet1->exists (key2.pub));
	ASSERT_TRUE (wallet2->exists (key1.pub));
	ASSERT_TRUE (wallet2->exists (key2.pub));
	ASSERT_TRUE (wallet1->move_accounts (*wallet2, { key1.pub, key2.pub }));
	ASSERT_TRUE (wallet1->exists (key1.pub));
	ASSERT_TRUE (wallet1->exists (key2.pub));
	ASSERT_FALSE (wallet2->exists (key1.pub));
	ASSERT_FALSE (wallet2->exists (key2.pub));
	// Verify keys are the same after move
	auto prv1 = wallet1->fetch_prv (key1.pub);
	ASSERT_TRUE (prv1);
	ASSERT_EQ (key1.prv, prv1.value ());
	auto prv2 = wallet1->fetch_prv (key2.pub);
	ASSERT_TRUE (prv2);
	ASSERT_EQ (key2.prv, prv2.value ());
}

TEST (wallet, move_accounts_locked)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto wallet1 = node.wallets.create (nano::random_wallet_id ()).value ();
	auto wallet2 = node.wallets.create (nano::random_wallet_id ()).value ();
	nano::keypair key1;
	wallet2->insert_adhoc (key1.prv);

	// Lock destination wallet
	ASSERT_TRUE (wallet1->rekey ("1"));
	ASSERT_FALSE (wallet1->enter_password (""));
	ASSERT_TRUE (wallet1->is_locked ());

	ASSERT_EQ (wallet1->move_accounts (*wallet2, { key1.pub }).error (), nano::error_wallet::wallet_locked);
	// Key should not have been moved
	ASSERT_FALSE (wallet1->exists (key1.pub));
	ASSERT_TRUE (wallet2->exists (key1.pub));
}

TEST (wallet, no_work)
{
	nano::test::system system (1);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv, nano::wallet::next_work::on_demand);
	nano::keypair key2;
	auto block (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key2.pub, .amount = std::numeric_limits<nano::uint128_t>::max (), .work = false }).value ());
	ASSERT_NE (nullptr, block);
	ASSERT_NE (0, block->block_work ());
	ASSERT_GE (nano::dev::network_params.work.difficulty (*block), nano::dev::network_params.work.threshold (block->work_version (), block->sideband ().details));
	auto cached_work_result = system.wallet (0)->get_work (nano::dev::genesis_key.pub);
	ASSERT_TRUE (cached_work_result);
	ASSERT_EQ (0, cached_work_result.value ());
}

TEST (wallet, send_race)
{
	nano::test::system system (1);
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);
	nano::keypair key2;
	for (auto i (1); i < 60; ++i)
	{
		ASSERT_TRUE (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key2.pub, .amount = nano::Knano_ratio }));
		ASSERT_EQ (nano::dev::constants.genesis_amount - nano::Knano_ratio * i, system.nodes[0]->balance (nano::dev::genesis_key.pub));
	}
}

TEST (wallet, password_race)
{
	nano::test::system system (1);
	auto wallet = system.wallet (0);
	std::thread thread ([&wallet] () {
		for (int i = 0; i < 100; i++)
		{
			std::ignore = wallet->rekey (std::to_string (i));
		}
	});
	for (int i = 0; i < 100; i++)
	{
		// Password should always be valid, the rekey operation should be atomic.
		bool ok = !wallet->is_locked ();
		EXPECT_TRUE (ok);
		if (!ok)
		{
			break;
		}
	}
	thread.join ();
	system.stop ();
}

TEST (wallet, password_race_corrupt_seed)
{
	// Rekeys take turns through the wallet write transaction and password attempts through a mutex of the wallet, more threads than this only add waiting
	auto const thread_groups = 10;

	nano::test::system system (1);
	auto wallet = system.wallet (0);
	nano::raw_key seed;
	{
		ASSERT_TRUE (wallet->rekey ("4567"));
		auto seed_result = wallet->get_seed ();
		ASSERT_TRUE (seed_result);
		seed = seed_result.value ();
		ASSERT_TRUE (wallet->enter_password ("4567"));
	}
	std::vector<std::thread> threads;
	for (int i = 0; i < thread_groups; i++)
	{
		threads.emplace_back ([&wallet] () {
			for (int i = 0; i < 10; i++)
			{
				std::ignore = wallet->rekey ("0000");
			}
		});
		threads.emplace_back ([&wallet] () {
			for (int i = 0; i < 10; i++)
			{
				std::ignore = wallet->rekey ("1234");
			}
		});
		threads.emplace_back ([&wallet] () {
			for (int i = 0; i < 10; i++)
			{
				std::ignore = wallet->enter_password ("1234");
			}
		});
	}
	for (auto & thread : threads)
	{
		thread.join ();
	}
	system.stop ();
	{
		if (wallet->enter_password ("1234"))
		{
			auto seed_now = wallet->get_seed ();
			ASSERT_TRUE (seed_now);
			ASSERT_EQ (seed_now.value (), seed);
		}
		else if (wallet->enter_password ("0000"))
		{
			auto seed_now = wallet->get_seed ();
			ASSERT_TRUE (seed_now);
			ASSERT_EQ (seed_now.value (), seed);
		}
		else if (wallet->enter_password ("4567"))
		{
			auto seed_now = wallet->get_seed ();
			ASSERT_TRUE (seed_now);
			ASSERT_EQ (seed_now.value (), seed);
		}
		else
		{
			ASSERT_FALSE (true);
		}
	}
}

TEST (wallet, change_seed)
{
	nano::test::system system (1);
	auto wallet (system.wallet (0));
	nano::raw_key seed1;
	seed1 = 1;
	nano::public_key pub;
	uint32_t index (4);
	auto prv = nano::deterministic_key (seed1, index);
	pub = nano::pub_key (prv);
	wallet->insert_adhoc (nano::dev::genesis_key.prv, nano::wallet::next_work::on_demand);
	auto block (wallet->send ({ .source = nano::dev::genesis_key.pub, .destination = pub, .amount = 100 }).value ());
	ASSERT_NE (nullptr, block);
	ASSERT_TIMELY (5s, nano::test::exists (*system.nodes[0], { block }));
	{
		wallet->change_seed (seed1);
		auto seed2 = wallet->get_seed ();
		ASSERT_TRUE (seed2);
		ASSERT_EQ (seed1, seed2.value ());
		ASSERT_EQ (index + 1, wallet->get_deterministic_index ());
	}
	ASSERT_TRUE (wallet->exists (pub));
}

TEST (wallet, deterministic_restore)
{
	nano::test::system system (1);
	auto wallet (system.wallet (0));
	nano::raw_key seed1;
	seed1 = 1;
	nano::public_key pub;
	uint32_t index (4);
	{
		wallet->change_seed (seed1);
		auto seed2 = wallet->get_seed ();
		ASSERT_TRUE (seed2);
		ASSERT_EQ (seed1, seed2.value ());
		ASSERT_EQ (1, wallet->get_deterministic_index ());
		auto prv = nano::deterministic_key (seed1, index);
		pub = nano::pub_key (prv);
	}
	wallet->insert_adhoc (nano::dev::genesis_key.prv, nano::wallet::next_work::on_demand);
	auto block (wallet->send ({ .source = nano::dev::genesis_key.pub, .destination = pub, .amount = 100 }).value ());
	ASSERT_NE (nullptr, block);
	ASSERT_TIMELY (5s, nano::test::exists (*system.nodes[0], { block }));
	{
		ASSERT_TRUE (wallet->deterministic_restore ());
		ASSERT_EQ (index + 1, wallet->get_deterministic_index ());
	}
	ASSERT_TRUE (wallet->exists (pub));
}

/*
 * A restore must pick up a payment to the account at the wallet's stored deterministic index, i.e. the next account to be handed out.
 * A scan that starts past the stored index misses exactly this account, leaving received funds invisible after a seed restore
 */
TEST (wallet, deterministic_restore_next)
{
	nano::test::system system (1);
	auto wallet (system.wallet (0));
	nano::raw_key seed1;
	seed1 = 1;
	wallet->change_seed (seed1);
	ASSERT_EQ (1, wallet->get_deterministic_index ());
	// The next deterministic account receives a block while the wallet only watches it
	auto prv = nano::deterministic_key (seed1, 1);
	auto pub = nano::pub_key (prv);
	ASSERT_TRUE (wallet->insert_watch (pub));
	wallet->insert_adhoc (nano::dev::genesis_key.prv, nano::wallet::next_work::on_demand);
	auto block (wallet->send ({ .source = nano::dev::genesis_key.pub, .destination = pub, .amount = 100 }).value ());
	ASSERT_NE (nullptr, block);
	ASSERT_TIMELY (5s, nano::test::exists (*system.nodes[0], { block }));
	ASSERT_TRUE (wallet->deterministic_restore ());
	ASSERT_EQ (2, wallet->get_deterministic_index ());
	ASSERT_TRUE (wallet->exists (pub));

	// The restore upgrades the watched entry to one that signs
	auto recovered = wallet->fetch_prv (pub);
	ASSERT_TRUE (recovered);
	ASSERT_EQ (prv, recovered.value ());

	// A repeated restore finds nothing further and leaves the index unchanged
	ASSERT_TRUE (wallet->deterministic_restore ());
	ASSERT_EQ (2, wallet->get_deterministic_index ());
}

TEST (wallet, epoch_2_validation)
{
	nano::test::system system (1);
	auto & node (*system.nodes[0]);
	auto & wallet (*system.wallet (0));

	// Upgrade the genesis account to epoch 2
	ASSERT_NE (nullptr, system.upgrade_genesis_epoch (node, nano::epoch::epoch_1));
	ASSERT_NE (nullptr, system.upgrade_genesis_epoch (node, nano::epoch::epoch_2));

	wallet.insert_adhoc (nano::dev::genesis_key.prv, nano::wallet::next_work::on_demand);

	// Test send and receive blocks
	// An epoch 2 receive block should be generated with lower difficulty with high probability
	auto tries = 0;
	auto max_tries = 20;
	auto amount = node.config.receive_minimum.number ();
	while (++tries < max_tries)
	{
		auto send = wallet.send ({ .source = nano::dev::genesis_key.pub, .destination = nano::dev::genesis_key.pub, .amount = amount, .work = 1 }).value ();
		ASSERT_NE (nullptr, send);
		ASSERT_EQ (nano::epoch::epoch_2, send->sideband ().details.epoch);
		ASSERT_EQ (nano::epoch::epoch_0, send->sideband ().source_epoch); // Not used for send state blocks

		auto receive = wallet.receive ({ .account = send->destination (), .send_hash = send->hash (), .amount = amount, .representative = nano::dev::genesis_key.pub, .work = 1 }).value ();
		ASSERT_NE (nullptr, receive);
		if (nano::dev::network_params.work.difficulty (*receive) < node.network_params.work.base)
		{
			ASSERT_GE (nano::dev::network_params.work.difficulty (*receive), node.network_params.work.epoch_2_receive);
			ASSERT_EQ (nano::epoch::epoch_2, receive->sideband ().details.epoch);
			ASSERT_EQ (nano::epoch::epoch_2, receive->sideband ().source_epoch);
			break;
		}
	}
	ASSERT_LT (tries, max_tries);

	// Test a change block
	ASSERT_TRUE (wallet.change ({ .account = nano::dev::genesis_key.pub, .representative = nano::keypair ().pub, .work = 1 }));
}

// Receiving from an upgraded account uses the lower threshold and upgrades the receiving account
TEST (wallet, epoch_2_receive_propagation)
{
	auto tries = 0;
	auto const max_tries = 20;
	while (++tries < max_tries)
	{
		nano::test::system system;
		nano::node_flags node_flags;
		node_flags.disable_request_loop = true;
		auto & node (*system.add_node (node_flags));
		auto & wallet (*system.wallet (0));

		// Upgrade the genesis account to epoch 1
		auto epoch1 = system.upgrade_genesis_epoch (node, nano::epoch::epoch_1);
		ASSERT_NE (nullptr, epoch1);

		nano::keypair key;
		nano::state_block_builder builder;

		// Send and open the account
		wallet.insert_adhoc (nano::dev::genesis_key.prv, nano::wallet::next_work::on_demand);
		wallet.insert_adhoc (key.prv, nano::wallet::next_work::on_demand);
		auto amount = node.config.receive_minimum.number ();
		auto send1 = wallet.send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = amount, .work = 1 }).value ();
		ASSERT_NE (nullptr, send1);
		ASSERT_TRUE (wallet.receive ({ .account = send1->destination (), .send_hash = send1->hash (), .amount = amount, .representative = nano::dev::genesis_key.pub, .work = 1 }));

		// Upgrade the genesis account to epoch 2
		auto epoch2 = system.upgrade_genesis_epoch (node, nano::epoch::epoch_2);
		ASSERT_NE (nullptr, epoch2);

		// Send a block
		auto send2 = wallet.send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = amount, .work = 1 }).value ();
		ASSERT_NE (nullptr, send2);

		auto receive2 = wallet.receive ({ .account = send2->destination (), .send_hash = send2->hash (), .amount = amount, .representative = key.pub, .work = 1 }).value ();
		ASSERT_NE (nullptr, receive2);
		if (nano::dev::network_params.work.difficulty (*receive2) < node.network_params.work.base)
		{
			ASSERT_GE (nano::dev::network_params.work.difficulty (*receive2), node.network_params.work.epoch_2_receive);
			ASSERT_EQ (nano::epoch::epoch_2, node.ledger.version (*receive2));
			ASSERT_EQ (nano::epoch::epoch_2, receive2->sideband ().source_epoch);
			break;
		}
	}
	ASSERT_LT (tries, max_tries);
}

// Opening an upgraded account uses the lower threshold
TEST (wallet, epoch_2_receive_unopened)
{
	// Ensure the lower receive work is used when receiving
	auto tries = 0;
	auto const max_tries = 20;
	while (++tries < max_tries)
	{
		nano::test::system system;
		nano::node_flags node_flags;
		node_flags.disable_request_loop = true;
		auto & node (*system.add_node (node_flags));
		auto & wallet (*system.wallet (0));

		// Upgrade the genesis account to epoch 1
		auto epoch1 = system.upgrade_genesis_epoch (node, nano::epoch::epoch_1);
		ASSERT_NE (nullptr, epoch1);

		nano::keypair key;
		nano::state_block_builder builder;

		// Send
		wallet.insert_adhoc (nano::dev::genesis_key.prv, nano::wallet::next_work::on_demand);
		auto amount = node.config.receive_minimum.number ();
		auto send1 = wallet.send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = amount, .work = 1 }).value ();

		// Upgrade unopened account to epoch_2
		auto epoch2_unopened = builder
							   .account (key.pub)
							   .previous (0)
							   .representative (0)
							   .balance (0)
							   .link (node.network_params.ledger.epochs.link (nano::epoch::epoch_2))
							   .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
							   .work (*system.work.generate (key.pub, node.network_params.work.epoch_2))
							   .build ();
		ASSERT_EQ (nano::block_status::progress, node.process (epoch2_unopened));

		wallet.insert_adhoc (key.prv, nano::wallet::next_work::on_demand);

		auto receive1 = wallet.receive ({ .account = send1->destination (), .send_hash = send1->hash (), .amount = amount, .representative = key.pub, .work = 1 }).value ();
		ASSERT_NE (nullptr, receive1);
		if (nano::dev::network_params.work.difficulty (*receive1) < node.network_params.work.base)
		{
			ASSERT_GE (nano::dev::network_params.work.difficulty (*receive1), node.network_params.work.epoch_2_receive);
			ASSERT_EQ (nano::epoch::epoch_2, node.ledger.version (*receive1));
			ASSERT_EQ (nano::epoch::epoch_1, receive1->sideband ().source_epoch);
			break;
		}
	}
	ASSERT_LT (tries, max_tries);
}

TEST (wallet, search_receivable)
{
	nano::test::system system;
	nano::node_config config = system.default_config ();
	config.enable_voting = false;
	config.backlog_scan->enable = false;
	nano::node_flags flags;
	flags.disable_search_pending = true;
	auto & node (*system.add_node (config, flags));
	auto & wallet (*system.wallet (0));

	wallet.insert_adhoc (nano::dev::genesis_key.prv);
	nano::block_builder builder;
	auto send = builder.state ()
				.account (nano::dev::genesis_key.pub)
				.previous (nano::dev::genesis->hash ())
				.representative (nano::dev::genesis_key.pub)
				.balance (nano::dev::constants.genesis_amount - node.config.receive_minimum.number ())
				.link (nano::dev::genesis_key.pub)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();
	ASSERT_EQ (nano::block_status::progress, node.process (send));

	// Pending search should start an election
	ASSERT_TRUE (node.active.empty ());
	ASSERT_TRUE (wallet.search_receivable ());
	std::shared_ptr<nano::election> election;
	ASSERT_TIMELY (5s, election = node.active.election (send->qualified_root ()));

	// Erase the key so the confirmation does not trigger an automatic receive
	ASSERT_TRUE (wallet.remove_account (nano::dev::genesis_key.pub));

	// Now confirm the election
	election->force_confirm ();

	ASSERT_TIMELY (5s, node.block_confirmed (send->hash ()) && node.active.empty ());

	// Re-insert the key
	wallet.insert_adhoc (nano::dev::genesis_key.prv);

	// Pending search should create the receive block
	ASSERT_EQ (2, node.ledger.block_count ());
	ASSERT_TRUE (wallet.search_receivable ());
	ASSERT_TIMELY_EQ (5s, node.balance (nano::dev::genesis_key.pub), nano::dev::constants.genesis_amount);
	auto receive_hash = node.ledger.any.account_head (node.ledger.tx_begin_read (), nano::dev::genesis_key.pub);
	auto receive = node.block (receive_hash);
	ASSERT_NE (nullptr, receive);
	ASSERT_EQ (receive->sideband ().height, 3);
	ASSERT_EQ (send->hash (), receive->source ());
}

TEST (wallet, receive_pruned)
{
	nano::test::system system;
	nano::node_flags node_flags;
	node_flags.disable_request_loop = true;
	auto & node1 = *system.add_node (node_flags);
	node_flags.enable_pruning = true;
	node_flags.disable_topo_index = true; // Topo index is incompatible with pruning
	nano::node_config config = system.default_config ();
	config.enable_voting = false; // Remove after allowing pruned voting
	auto & node2 = *system.add_node (config, node_flags);

	auto & wallet1 = *system.wallet (0);
	auto & wallet2 = *system.wallet (1);

	nano::keypair key;
	nano::state_block_builder builder;

	// Send
	wallet1.insert_adhoc (nano::dev::genesis_key.prv, nano::wallet::next_work::on_demand);
	auto amount = node2.config.receive_minimum.number ();
	auto send1 = wallet1.send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = amount, .work = 1 }).value ();
	auto send2 = wallet1.send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = 1, .work = 1 }).value ();

	// Pruning
	ASSERT_TIMELY_EQ (5s, node2.ledger.cemented_count (), 3);
	{
		auto transaction = node2.ledger.tx_begin_write ();
		ASSERT_EQ (1, node2.ledger.pruning_action (transaction, send1->hash (), 2));
	}
	ASSERT_EQ (1, node2.ledger.pruned_count ());
	ASSERT_TRUE (node2.block_or_pruned_exists (send1->hash ()));
	ASSERT_FALSE (node2.ledger.any.block_exists (node2.ledger.tx_begin_read (), send1->hash ()));

	wallet2.insert_adhoc (key.prv, nano::wallet::next_work::on_demand);

	auto open1 = wallet2.receive ({ .account = send1->destination (), .send_hash = send1->hash (), .amount = amount, .representative = key.pub, .work = 1 }).value ();
	ASSERT_NE (nullptr, open1);
	ASSERT_EQ (amount, node2.ledger.any.block_balance (node2.ledger.tx_begin_read (), open1->hash ()));
	ASSERT_TIMELY_EQ (5s, node2.ledger.cemented_count (), 4);
}

/*
 * Checking for the empty password reads the lock state instead of attempting the password:
 * it neither unlocks a locked wallet nor locks one unlocked with its own password
 */
TEST (wallet, unlocked_with_empty_password)
{
	nano::test::system system (1);
	auto wallet (system.wallet (0));

	// A new wallet is unlocked with the empty password
	ASSERT_TRUE (wallet->unlocked_with_empty_password ());

	// A locked wallet fails the check and stays locked
	wallet->lock ();
	ASSERT_FALSE (wallet->unlocked_with_empty_password ());
	ASSERT_TRUE (wallet->is_locked ());

	// Entering the empty password passes it again
	ASSERT_TRUE (wallet->enter_password (""));
	ASSERT_TRUE (wallet->unlocked_with_empty_password ());

	// A wallet unlocked with its own password fails the check
	ASSERT_TRUE (wallet->rekey ("password"));
	ASSERT_FALSE (wallet->unlocked_with_empty_password ());
	ASSERT_FALSE (wallet->is_locked ());

	// A failed attempt with the empty password leaves its key as the live password, yet the wallet is locked
	ASSERT_FALSE (wallet->enter_password (""));
	ASSERT_FALSE (wallet->unlocked_with_empty_password ());

	// Unlocked with its own password again, the check leaves it unlocked
	ASSERT_TRUE (wallet->enter_password ("password"));
	ASSERT_FALSE (wallet->unlocked_with_empty_password ());
	ASSERT_FALSE (wallet->is_locked ());
}

/*
 * Inserting a key whose account has a confirmed pending send into a wallet receives it, and both nodes end up with the same balances
 */
TEST (wallet, send_with_receive)
{
	nano::test::system system (2);
	auto & node1 = *system.nodes[0];
	auto & node2 = *system.nodes[1];
	auto const amount = node1.config.receive_minimum.number ();
	nano::keypair key;
	// Genesis in the first wallet votes, which confirms the send so that it can be received
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);

	// A send of the receive minimum from genesis, processed on both nodes so neither waits for the other
	nano::block_builder builder;
	auto send = builder
				.send ()
				.previous (nano::dev::genesis->hash ())
				.destination (key.pub)
				.balance (nano::dev::constants.genesis_amount - amount)
				.sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
				.work (*system.work.generate (nano::dev::genesis->hash ()))
				.build ();
	node1.process_active (send);
	ASSERT_TIMELY (5s, nano::test::exists (node1, { send }));
	// Its own copy, two block processors must not share one block object
	node2.process_active (std::make_shared<nano::send_block> (*send));
	ASSERT_TIMELY (5s, nano::test::exists (node2, { send }));

	// Sent but not received, genesis is down by the amount and the destination still holds nothing
	ASSERT_EQ (nano::dev::constants.genesis_amount - amount, node1.balance (nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - amount, node2.balance (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, node1.balance (key.pub));
	ASSERT_EQ (0, node2.balance (key.pub));

	// Inserting the key into the second node's wallet receives the send, and the receive reaches the first node
	system.wallet (1)->insert_adhoc (key.prv);
	ASSERT_TIMELY_EQ (10s, amount, node1.balance (key.pub));
	ASSERT_TIMELY_EQ (10s, amount, node2.balance (key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - amount, node1.balance (nano::dev::genesis_key.pub));
	ASSERT_EQ (nano::dev::constants.genesis_amount - amount, node2.balance (nano::dev::genesis_key.pub));
}

/*
 * An account received into a wallet opens with the wallet's representative, which gains the amount as voting weight on every node
 */
TEST (wallet, receive_weight_change)
{
	nano::test::system system (2);
	auto & node1 = *system.nodes[0];
	auto & node2 = *system.nodes[1];
	auto const amount = node1.config.receive_minimum.number ();
	system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv);

	// The receiving wallet represents its accounts by the key itself
	nano::keypair key;
	system.wallet (1)->insert_adhoc (key.prv);
	ASSERT_TRUE (system.wallet (1)->set_representative (key.pub));

	// Sending the receive minimum to the key opens its account and the weight lands on its representative
	ASSERT_TRUE (system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = amount }));
	ASSERT_TIMELY_EQ (10s, amount, node1.weight (key.pub));
	ASSERT_TIMELY_EQ (10s, amount, node2.weight (key.pub));
}

/*
 * A watch-only account has no key to sign with
 * Sends and representative changes from it report the account as watch-only and leave it unchanged
 */
TEST (wallet, watch_only_cannot_sign)
{
	nano::test::system system (1);
	auto wallet = system.wallet (0);

	// The wallet only watches the genesis account
	auto const & source = nano::dev::genesis_key.pub;
	ASSERT_TRUE (wallet->insert_watch (source));
	EXPECT_EQ (nano::wallet::key_type::watch, wallet->key_type (source));

	// Both actions are refused and the account keeps its head
	auto const sent = wallet->send ({ .source = source, .destination = nano::account{}, .amount = 1 });
	ASSERT_FALSE (sent);
	EXPECT_EQ (nano::error_wallet::account_watch_only, sent.error ());
	auto const changed = wallet->change ({ .account = source, .representative = nano::account{} });
	ASSERT_FALSE (changed);
	EXPECT_EQ (nano::error_wallet::account_watch_only, changed.error ());
	EXPECT_EQ (nano::dev::genesis->hash (), system.nodes[0]->latest (source));
}

/*
 * Synchronous receives and representative changes use the work cached for the account
 * The node generates no work itself, so each block can only carry the cached value
 */
TEST (wallet, synchronous_actions_use_cached_work)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.work_threads = 0;
	config.enable_voting = false;
	config.receive_minimum = 1;
	auto & node = *system.add_node (config);
	ASSERT_FALSE (node.work_generation_enabled ());
	auto wallet = system.wallet (0);
	auto const & genesis = nano::dev::genesis_key;
	ASSERT_TRUE (wallet->insert_adhoc (genesis.prv, nano::wallet::next_work::on_demand));

	// Genesis sends to itself with work generated by the test
	auto send = wallet->send ({ .source = genesis.pub, .destination = genesis.pub, .amount = 1, .work = system.work.generate (nano::dev::genesis->hash ()).value () }, nano::wallet::next_work::on_demand).value ();
	ASSERT_NE (nullptr, send);

	// The receive carries the work cached for it
	auto receive_work = system.work.generate (send->hash ()).value ();
	ASSERT_TRUE (wallet->set_work (genesis.pub, receive_work));
	EXPECT_TRUE (wallet->receive ({ .account = send->destination (), .send_hash = send->hash (), .amount = 1, .representative = genesis.pub }));
	EXPECT_EQ (receive_work, node.block (node.latest (genesis.pub))->block_work ());
	EXPECT_EQ (nano::dev::constants.genesis_amount, node.balance (genesis.pub));

	// The representative change carries the work cached for it
	nano::keypair representative;
	auto change_work = system.work.generate (node.latest (genesis.pub)).value ();
	ASSERT_TRUE (wallet->set_work (genesis.pub, change_work));
	EXPECT_TRUE (wallet->change ({ .account = genesis.pub, .representative = representative.pub }));
	auto change = node.block (node.latest (genesis.pub));
	EXPECT_EQ (change_work, change->block_work ());
	EXPECT_EQ (representative.pub, change->representative_field ());
}

/*
 * Importing a backup restores its watch-only accounts as watch-only entries and its signing keys as signing keys
 * An account the destination already owns keeps the destination's key, and a key whose plaintext is zero still imports
 */
TEST (wallet_store, import_json_watch_only)
{
	nano::test::system system (1);
	auto source = system.wallet (0);
	auto destination = system.nodes[0]->wallets.create (nano::random_wallet_id ()).value ();

	// The source watches two accounts, and the destination already owns the second one
	nano::keypair watched, already_owned;
	ASSERT_TRUE (source->insert_watch (watched.pub));
	ASSERT_TRUE (source->insert_watch (already_owned.pub));
	ASSERT_TRUE (destination->insert_adhoc (already_owned.prv, nano::wallet::next_work::on_demand));

	// This signing key has zero plaintext but a nonzero encrypted entry in the backup
	nano::raw_key zero{ 0 };
	auto owned = source->insert_adhoc (zero, nano::wallet::next_work::on_demand);
	ASSERT_TRUE (owned);
	std::string json;
	source->serialize_json (json);

	// The import succeeds and the watched account arrives without a key
	EXPECT_TRUE (destination->import (json, ""));
	EXPECT_TRUE (destination->exists (watched.pub));
	EXPECT_FALSE (destination->fetch_prv (watched.pub));

	// The destination keeps its own key for the account the backup only watches
	auto retained = destination->fetch_prv (already_owned.pub);
	ASSERT_TRUE (retained);
	EXPECT_EQ (already_owned.prv, retained.value ());

	// The zero plaintext key arrives as a signing key
	auto imported = destination->fetch_prv (owned.value ());
	ASSERT_TRUE (imported);
	EXPECT_EQ (zero, imported.value ());
}

/*
 * Restoring a seed up to an index gives every account in that range its signing key back
 * Watch-only entries of seed accounts are upgraded, an imported copy of one keeps its type, and the next allocation follows the range
 */
TEST (wallet, restore_watched_seed_accounts)
{
	nano::test::system system (1);
	auto wallet = system.wallet (0);

	// The first three seed accounts are already in the wallet: two watched, the middle one imported
	nano::raw_key seed{ 1 };
	auto first = nano::deterministic_key (seed, 0);
	auto second = nano::deterministic_key (seed, 1);
	auto third = nano::deterministic_key (seed, 2);
	ASSERT_TRUE (wallet->insert_watch (nano::pub_key (first)));
	ASSERT_TRUE (wallet->insert_adhoc (second, nano::wallet::next_work::on_demand));
	ASSERT_TRUE (wallet->insert_watch (nano::pub_key (third)));

	// Restoring indexes 0..2 ends at the third account and continues allocation after it
	auto restored = wallet->change_seed (seed, 2);
	ASSERT_TRUE (restored);
	EXPECT_EQ (nano::pub_key (third), restored.value ().account);
	EXPECT_EQ (3, restored.value ().count);
	EXPECT_EQ (3, wallet->get_deterministic_index ());
	EXPECT_FALSE (wallet->exists (nano::pub_key (nano::deterministic_key (seed, 3))));

	// The imported copy stays imported and every account in the range signs with its seed key
	EXPECT_EQ (nano::wallet::key_type::adhoc, wallet->key_type (nano::pub_key (second)));
	for (auto const & key : { first, second, third })
	{
		auto recovered = wallet->fetch_prv (nano::pub_key (key));
		ASSERT_TRUE (recovered);
		EXPECT_EQ (key, recovered.value ());
	}
}

/*
 * A move checks every account before it changes either wallet
 * One missing or watch-only account leaves both wallets as they were, and a valid batch moves every signing key once
 */
TEST (wallet, move_accounts_batch)
{
	nano::test::system system (1);
	auto source = system.wallet (0);
	auto destination = system.nodes[0]->wallets.create (nano::random_wallet_id ()).value ();

	// The source owns two keys and watches a third account
	nano::keypair first, last, watched, missing;
	ASSERT_TRUE (source->insert_adhoc (first.prv, nano::wallet::next_work::on_demand));
	ASSERT_TRUE (source->insert_adhoc (last.prv, nano::wallet::next_work::on_demand));
	ASSERT_TRUE (source->insert_watch (watched.pub));

	// A watch-only destination entry must also survive a rejected move
	ASSERT_TRUE (destination->insert_watch (last.pub));

	// An unavailable account in the middle of the batch rejects the whole move with the reason it is unavailable
	std::vector<std::pair<nano::public_key, nano::error_wallet>> const unavailable_accounts{ { missing.pub, nano::error_wallet::account_not_found }, { watched.pub, nano::error_wallet::account_watch_only } };
	for (auto const & [unavailable, reason] : unavailable_accounts)
	{
		EXPECT_EQ (destination->move_accounts (*source, { first.pub, unavailable, last.pub }).error (), reason);
		EXPECT_TRUE (source->exists (first.pub));
		EXPECT_TRUE (source->exists (last.pub));
		EXPECT_TRUE (source->exists (watched.pub));
		EXPECT_FALSE (destination->exists (first.pub));
		EXPECT_FALSE (destination->fetch_prv (last.pub));
	}

	// A batch of signing keys moves, a repeated account included, and leaves the watched account behind
	EXPECT_TRUE (destination->move_accounts (*source, { first.pub, last.pub, first.pub }));
	EXPECT_FALSE (source->exists (first.pub));
	EXPECT_FALSE (source->exists (last.pub));
	EXPECT_TRUE (source->exists (watched.pub));
	EXPECT_TRUE (destination->fetch_prv (first.pub));
	EXPECT_TRUE (destination->fetch_prv (last.pub));
}

/*
 * Seed accounts that are already open on the ledger get work precached for their current frontier, not for an open block
 * Covers the first account of a new seed, the next sequential account and one inserted at an explicit index
 */
TEST (wallet, precache_opened_deterministic_accounts)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto wallet = system.wallet (0);

	// Opens the seed account at an index on the ledger before the wallet knows it
	nano::raw_key seed{ 1 };
	auto open = [&] (uint32_t index) {
		nano::keypair account{ nano::deterministic_key (seed, index) };
		return nano::test::setup_new_account (system, node, 1, nano::dev::genesis_key, account, account.pub, true).second;
	};

	// Each account joins the wallet after its open block is in the ledger
	auto first = open (0);
	ASSERT_EQ (first->account (), wallet->change_seed (seed).value ().account);
	auto second = open (1);
	auto third = open (2);
	ASSERT_EQ (second->account (), wallet->insert_deterministic (nano::wallet::next_work::precache).value ());
	ASSERT_EQ (third->account (), wallet->insert_deterministic (2u).value ());

	// The cached work of each account is valid for a block after its open block
	for (auto const & block : { first, second, third })
	{
		auto cached = [&] {
			auto work = wallet->get_work (block->account ());
			return work && work.value () != 0 && node.network_params.work.difficulty (block->work_version (), block->hash (), work.value ()) >= node.default_difficulty (block->work_version ());
		};
		EXPECT_TIMELY (5s, cached ());
	}
}

/*
 * Moving an account into a wallet that can already sign for it keeps the destination's entry with its seed index and cached work
 * A destination entry that only watches the account gets the moved signing key
 */
TEST (wallet, move_preserves_destination_seed_account)
{
	nano::test::system system (1);
	auto destination = system.wallet (0);
	auto source = system.nodes[0]->wallets.create (nano::random_wallet_id ()).value ();

	// The destination holds a seed account with cached work, and the source holds the same key as an imported one
	auto account = destination->insert_deterministic (nano::wallet::next_work::on_demand);
	ASSERT_TRUE (account);
	auto prv = destination->fetch_prv (account.value ());
	ASSERT_TRUE (prv);
	ASSERT_TRUE (source->insert_adhoc (prv.value (), nano::wallet::next_work::on_demand));
	auto work = system.work.generate (account.value ());
	ASSERT_TRUE (work);
	ASSERT_TRUE (destination->set_work (account.value (), work.value ()));

	// The destination only watches a second account whose key the source holds
	nano::keypair watched;
	ASSERT_TRUE (destination->insert_watch (watched.pub));
	ASSERT_TRUE (source->insert_adhoc (watched.prv, nano::wallet::next_work::on_demand));

	// Both accounts leave the source
	ASSERT_TRUE (destination->move_accounts (*source, { account.value (), watched.pub }));
	EXPECT_TRUE (source->accounts ().empty ());

	// The seed account keeps its type and work, and the watched account can now sign
	EXPECT_EQ (nano::wallet::key_type::deterministic, destination->key_type (account.value ()));
	auto retained_work = destination->get_work (account.value ());
	ASSERT_TRUE (retained_work);
	EXPECT_EQ (work.value (), retained_work.value ());
	auto upgraded = destination->fetch_prv (watched.pub);
	ASSERT_TRUE (upgraded);
	EXPECT_EQ (watched.prv, upgraded.value ());

	// Replacing the seed removes its old accounts and retains imported signing keys
	ASSERT_TRUE (destination->change_seed (nano::raw_key{ 1 }, 1));
	EXPECT_FALSE (destination->exists (account.value ()));
	EXPECT_TRUE (destination->exists (watched.pub));
}

/*
 * Restoring a seed index writes its seed entry unless the wallet can already sign for that account
 * A watch-only entry and key data that cannot sign are replaced, an entry that signs keeps its type and cached work
 */
TEST (wallet_store, deterministic_restore_existing_entries)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	auto cipher = wallet.unlock (transaction).value ();
	nano::raw_key seed{ 1 };
	wallet.seed_set (transaction, cipher, seed);

	// Private keys and accounts of seed indexes 0..5
	std::vector<nano::raw_key> prv;
	std::vector<nano::public_key> pub;
	for (uint32_t index = 0; index < 6; ++index)
	{
		prv.push_back (nano::deterministic_key (seed, index));
		pub.push_back (nano::pub_key (prv.back ()));
	}

	// Index 0 is watched, indexes 1..3 hold key data that cannot sign: an encrypted key of another account, a seed entry for another index and a value of no known type
	ASSERT_TRUE (wallet.insert_watch (transaction, pub[0]));
	wallet.entry_put_raw (transaction, pub[1], nano::wallet::wallet_value (nano::raw_key{ nano::uint256_t{ 1 } << 200 }, 9));
	wallet.entry_put_raw (transaction, pub[2], nano::wallet::wallet_value ((uint64_t{ 1 } << 32) | 7, 9));
	wallet.entry_put_raw (transaction, pub[3], nano::wallet::wallet_value (uint64_t{ 2 } << 32, 9));
	ASSERT_EQ (wallet.fetch (transaction, cipher, pub[0]).error (), nano::error_wallet::account_watch_only);
	ASSERT_EQ (wallet.fetch (transaction, cipher, pub[1]).error (), nano::error_wallet::bad_private_key);
	ASSERT_EQ (wallet.fetch (transaction, cipher, pub[2]).error (), nano::error_wallet::bad_private_key);
	ASSERT_EQ (wallet.fetch (transaction, cipher, pub[3]).error (), nano::error_wallet::bad_private_key);

	// Indexes 4 and 5 already sign, as an imported copy and as a seed entry, and both hold cached work
	ASSERT_EQ (pub[4], wallet.insert_adhoc (transaction, cipher, prv[4]));
	ASSERT_EQ (pub[5], wallet.insert_deterministic (transaction, cipher, 5u).account);
	ASSERT_TRUE (wallet.work_put (transaction, pub[4], 9));
	ASSERT_TRUE (wallet.work_put (transaction, pub[5], 9));

	// Restoring each index returns its account and leaves the cursor after the last one
	for (uint32_t index = 0; index < 6; ++index)
	{
		ASSERT_EQ (pub[index], wallet.deterministic_restore (transaction, cipher, index));
	}
	ASSERT_EQ (6, wallet.deterministic_index_get (transaction));

	// Every account now signs with its seed key
	for (uint32_t index = 0; index < 6; ++index)
	{
		auto fetched = wallet.fetch (transaction, cipher, pub[index]);
		ASSERT_TRUE (fetched);
		ASSERT_EQ (prv[index], fetched.value ());
	}

	// The watched and unusable entries became fresh seed entries
	for (uint32_t index = 0; index < 4; ++index)
	{
		ASSERT_EQ (nano::wallet::key_type::deterministic, wallet.key_type (wallet.entry_get_raw (transaction, pub[index])));
		ASSERT_EQ (0, wallet.work_get (transaction, pub[index]).value ());
	}

	// The entries that already signed kept their type and cached work
	ASSERT_EQ (nano::wallet::key_type::adhoc, wallet.key_type (wallet.entry_get_raw (transaction, pub[4])));
	ASSERT_EQ (nano::wallet::key_type::deterministic, wallet.key_type (wallet.entry_get_raw (transaction, pub[5])));
	ASSERT_EQ (9, wallet.work_get (transaction, pub[4]).value ());
	ASSERT_EQ (9, wallet.work_get (transaction, pub[5]).value ());
}

/*
 * Allocating the next seed account skips the indexes the wallet can already sign for and no others
 * A watch-only entry or key data that cannot sign at the next index gets the seed key, and that account is handed out
 */
TEST (wallet_store, insert_deterministic_existing_entries)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	auto cipher = wallet.unlock (transaction).value ();
	nano::raw_key seed{ 1 };
	wallet.seed_set (transaction, cipher, seed);

	// Private keys and accounts of seed indexes 0..6
	std::vector<nano::raw_key> prv;
	std::vector<nano::public_key> pub;
	for (uint32_t index = 0; index < 7; ++index)
	{
		prv.push_back (nano::deterministic_key (seed, index));
		pub.push_back (nano::pub_key (prv.back ()));
	}

	// Index 0 is watched, index 1 an imported copy that signs, index 2 holds key data that cannot sign and indexes 4 and 5 were inserted by index
	ASSERT_TRUE (wallet.insert_watch (transaction, pub[0]));
	ASSERT_EQ (pub[1], wallet.insert_adhoc (transaction, cipher, prv[1]));
	wallet.entry_put_raw (transaction, pub[2], nano::wallet::wallet_value (nano::raw_key{ nano::uint256_t{ 1 } << 200 }, 9));
	ASSERT_EQ (pub[4], wallet.insert_deterministic (transaction, cipher, 4u).account);
	ASSERT_EQ (pub[5], wallet.insert_deterministic (transaction, cipher, 5u).account);
	ASSERT_EQ (0, wallet.deterministic_index_get (transaction));

	// The watched account at the next index gets its seed key and is handed out
	ASSERT_EQ (pub[0], wallet.insert_deterministic (transaction, cipher));
	ASSERT_EQ (1, wallet.deterministic_index_get (transaction));
	ASSERT_EQ (nano::wallet::key_type::deterministic, wallet.key_type (wallet.entry_get_raw (transaction, pub[0])));
	ASSERT_EQ (prv[0], wallet.fetch (transaction, cipher, pub[0]).value ());

	// The imported copy is skipped and stays imported, the unusable entry after it is replaced and handed out
	ASSERT_EQ (pub[2], wallet.insert_deterministic (transaction, cipher));
	ASSERT_EQ (3, wallet.deterministic_index_get (transaction));
	ASSERT_EQ (nano::wallet::key_type::adhoc, wallet.key_type (wallet.entry_get_raw (transaction, pub[1])));
	ASSERT_EQ (nano::wallet::key_type::deterministic, wallet.key_type (wallet.entry_get_raw (transaction, pub[2])));
	ASSERT_EQ (prv[2], wallet.fetch (transaction, cipher, pub[2]).value ());

	// A free index is allocated next, then both seed accounts inserted by index are skipped
	ASSERT_EQ (pub[3], wallet.insert_deterministic (transaction, cipher));
	ASSERT_EQ (4, wallet.deterministic_index_get (transaction));
	ASSERT_EQ (pub[6], wallet.insert_deterministic (transaction, cipher));
	ASSERT_EQ (7, wallet.deterministic_index_get (transaction));
}

/*
 * Importing a signing key replaces whatever the destination holds for the account unless the destination can already sign for it
 * A source entry that cannot be read is reported and left behind, and the rest of the source is still imported
 */
TEST (wallet_store, import_existing_entries)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store destination (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	nano::wallet::wallet_store source (kdf, transaction, backend, create_table (kdf, transaction, backend, "1"), 1);
	auto cipher = destination.unlock (transaction).value ();
	auto source_cipher = source.unlock (transaction).value ();
	nano::wallet::wallet_value const unusable_entry (nano::raw_key{ nano::uint256_t{ 1 } << 200 }, 9);

	// The destination watches one account, cannot sign with what it holds for a second, and has none for a third
	nano::keypair watched, unusable, absent;
	ASSERT_TRUE (destination.insert_watch (transaction, watched.pub));
	destination.entry_put_raw (transaction, unusable.pub, unusable_entry);
	ASSERT_EQ (destination.fetch (transaction, cipher, unusable.pub).error (), nano::error_wallet::bad_private_key);

	// It already signs for two more, as a seed account and as an imported key, both with cached work
	auto seeded = destination.insert_deterministic (transaction, cipher);
	auto seeded_prv = destination.fetch (transaction, cipher, seeded).value ();
	nano::keypair imported;
	ASSERT_EQ (imported.pub, destination.insert_adhoc (transaction, cipher, imported.prv));
	ASSERT_TRUE (destination.work_put (transaction, seeded, 9));
	ASSERT_TRUE (destination.work_put (transaction, imported.pub, 9));

	// The source holds the key of all five accounts, and one entry that cannot be read
	for (auto const & prv : { watched.prv, unusable.prv, absent.prv, seeded_prv, imported.prv })
	{
		source.insert_adhoc (transaction, source_cipher, prv);
	}
	nano::keypair damaged;
	source.entry_put_raw (transaction, damaged.pub, unusable_entry);

	// The import reports the unreadable entry and leaves it in the source, which is otherwise emptied
	ASSERT_EQ (destination.import (transaction, source).error (), nano::error_wallet::bad_private_key);
	ASSERT_FALSE (destination.exists (transaction, damaged.pub));
	ASSERT_EQ (std::vector<nano::account>{ damaged.pub }, source.accounts (transaction));

	// The watched, the unusable and the missing account arrived as imported keys
	for (auto const & key : { watched, unusable, absent })
	{
		ASSERT_EQ (nano::wallet::key_type::adhoc, destination.key_type (destination.entry_get_raw (transaction, key.pub)));
		ASSERT_EQ (key.prv, destination.fetch (transaction, cipher, key.pub).value ());
		ASSERT_EQ (0, destination.work_get (transaction, key.pub).value ());
	}

	// The accounts the destination already signed for kept their type and cached work
	ASSERT_EQ (nano::wallet::key_type::deterministic, destination.key_type (destination.entry_get_raw (transaction, seeded)));
	ASSERT_EQ (nano::wallet::key_type::adhoc, destination.key_type (destination.entry_get_raw (transaction, imported.pub)));
	ASSERT_EQ (seeded_prv, destination.fetch (transaction, cipher, seeded).value ());
	ASSERT_EQ (imported.prv, destination.fetch (transaction, cipher, imported.pub).value ());
	ASSERT_EQ (9, destination.work_get (transaction, seeded).value ());
	ASSERT_EQ (9, destination.work_get (transaction, imported.pub).value ());
}

/*
 * Moving a signing key replaces whatever the destination holds for the account unless the destination can already sign for it
 * A source entry that cannot be read refuses the whole batch and leaves both wallets as they were
 */
TEST (wallet_store, move_existing_entries)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store destination (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	nano::wallet::wallet_store source (kdf, transaction, backend, create_table (kdf, transaction, backend, "1"), 1);
	auto cipher = destination.unlock (transaction).value ();
	auto source_cipher = source.unlock (transaction).value ();
	nano::wallet::wallet_value const unusable_entry (nano::raw_key{ nano::uint256_t{ 1 } << 200 }, 9);

	// The destination watches one account, cannot sign with what it holds for a second, and has none for a third
	nano::keypair watched, unusable, absent;
	ASSERT_TRUE (destination.insert_watch (transaction, watched.pub));
	destination.entry_put_raw (transaction, unusable.pub, unusable_entry);
	ASSERT_EQ (destination.fetch (transaction, cipher, unusable.pub).error (), nano::error_wallet::bad_private_key);

	// It already signs for two more, as a seed account and as an imported key, both with cached work
	auto seeded = destination.insert_deterministic (transaction, cipher);
	auto seeded_prv = destination.fetch (transaction, cipher, seeded).value ();
	nano::keypair imported;
	ASSERT_EQ (imported.pub, destination.insert_adhoc (transaction, cipher, imported.prv));
	ASSERT_TRUE (destination.work_put (transaction, seeded, 9));
	ASSERT_TRUE (destination.work_put (transaction, imported.pub, 9));

	// The source holds the key of all five accounts, and one entry that cannot be read
	for (auto const & prv : { watched.prv, unusable.prv, absent.prv, seeded_prv, imported.prv })
	{
		source.insert_adhoc (transaction, source_cipher, prv);
	}
	nano::keypair damaged;
	source.entry_put_raw (transaction, damaged.pub, unusable_entry);

	// A batch that includes the unreadable entry is refused before anything moves
	ASSERT_EQ (destination.move (transaction, source, { absent.pub, damaged.pub, watched.pub }).error (), nano::error_wallet::bad_private_key);
	ASSERT_FALSE (destination.exists (transaction, absent.pub));
	ASSERT_FALSE (destination.fetch (transaction, cipher, watched.pub));
	ASSERT_EQ (6, source.accounts (transaction).size ());

	// The five readable accounts move and leave only the unreadable entry in the source
	ASSERT_TRUE (destination.move (transaction, source, { watched.pub, unusable.pub, absent.pub, seeded, imported.pub }));
	ASSERT_EQ (std::vector<nano::account>{ damaged.pub }, source.accounts (transaction));

	// The watched, the unusable and the missing account arrived as imported keys
	for (auto const & key : { watched, unusable, absent })
	{
		ASSERT_EQ (nano::wallet::key_type::adhoc, destination.key_type (destination.entry_get_raw (transaction, key.pub)));
		ASSERT_EQ (key.prv, destination.fetch (transaction, cipher, key.pub).value ());
		ASSERT_EQ (0, destination.work_get (transaction, key.pub).value ());
	}

	// The accounts the destination already signed for kept their type and cached work
	ASSERT_EQ (nano::wallet::key_type::deterministic, destination.key_type (destination.entry_get_raw (transaction, seeded)));
	ASSERT_EQ (nano::wallet::key_type::adhoc, destination.key_type (destination.entry_get_raw (transaction, imported.pub)));
	ASSERT_EQ (seeded_prv, destination.fetch (transaction, cipher, seeded).value ());
	ASSERT_EQ (imported.prv, destination.fetch (transaction, cipher, imported.pub).value ());
	ASSERT_EQ (9, destination.work_get (transaction, seeded).value ());
	ASSERT_EQ (9, destination.work_get (transaction, imported.pub).value ());
}

/*
 * A batch of watched accounts is added whole or not at all
 * An account number in the range of the wallet's own entries and a locked wallet each refuse every account of the batch
 */
TEST (wallet, insert_watch_accounts)
{
	nano::test::system system (1);
	auto wallet = system.wallet (0);
	nano::keypair first, last;

	// A reserved account number in the middle of the batch refuses the accounts around it
	ASSERT_EQ (wallet->insert_watch_accounts ({ first.pub, nano::account{ 1 }, last.pub }).error (), nano::error_wallet::bad_public_key);
	ASSERT_FALSE (wallet->exists (first.pub));
	ASSERT_FALSE (wallet->exists (last.pub));

	// A locked wallet refuses a valid batch
	ASSERT_TRUE (wallet->rekey ("password"));
	wallet->lock ();
	ASSERT_EQ (wallet->insert_watch_accounts ({ first.pub, last.pub }).error (), nano::error_wallet::wallet_locked);
	ASSERT_FALSE (wallet->exists (first.pub));
	ASSERT_FALSE (wallet->exists (last.pub));

	// Unlocked, the same batch adds both accounts without a key
	ASSERT_TRUE (wallet->enter_password ("password"));
	ASSERT_TRUE (wallet->insert_watch_accounts ({ first.pub, last.pub }));
	ASSERT_EQ (wallet->fetch_prv (first.pub).error (), nano::error_wallet::account_watch_only);
	ASSERT_EQ (wallet->fetch_prv (last.pub).error (), nano::error_wallet::account_watch_only);
	ASSERT_TRUE (wallet->exists (first.pub));
	ASSERT_TRUE (wallet->exists (last.pub));
}

/*
 * Creating the account at an explicit seed index writes its seed entry unless the wallet can already sign for that account, and reports which it did
 * An imported key and a seed entry keep their type and cached work, the cursor stays put, and a later seed change leaves the imported key in place
 */
TEST (wallet_store, insert_deterministic_index_existing_entries)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	auto cipher = wallet.unlock (transaction).value ();
	nano::raw_key seed{ 1 };
	wallet.seed_set (transaction, cipher, seed);
	using put_outcome = nano::wallet::wallet_store::put_outcome;

	// Private keys and accounts of seed indexes 0..6
	std::vector<nano::raw_key> prv;
	std::vector<nano::public_key> pub;
	for (uint32_t index = 0; index < 7; ++index)
	{
		prv.push_back (nano::deterministic_key (seed, index));
		pub.push_back (nano::pub_key (prv.back ()));
	}

	// Index 0 has no entry and index 1 is watched
	ASSERT_TRUE (wallet.insert_watch (transaction, pub[1]));

	// Indexes 2..4 hold key data that cannot sign: an encrypted key of another account, a seed entry for another index and a value of no known type
	wallet.entry_put_raw (transaction, pub[2], nano::wallet::wallet_value (nano::raw_key{ nano::uint256_t{ 1 } << 200 }, 9));
	wallet.entry_put_raw (transaction, pub[3], nano::wallet::wallet_value ((uint64_t{ 1 } << 32) | 7, 9));
	wallet.entry_put_raw (transaction, pub[4], nano::wallet::wallet_value (uint64_t{ 2 } << 32, 9));
	for (uint32_t index = 2; index < 5; ++index)
	{
		ASSERT_EQ (wallet.fetch (transaction, cipher, pub[index]).error (), nano::error_wallet::bad_private_key);
	}

	// Index 5 is an imported key and a first call at index 6 writes its seed entry, then both get cached work
	ASSERT_EQ (pub[5], wallet.insert_adhoc (transaction, cipher, prv[5]));
	auto const first = wallet.insert_deterministic (transaction, cipher, 6u);
	ASSERT_EQ (pub[6], first.account);
	ASSERT_EQ (put_outcome::written, first.outcome);
	ASSERT_TRUE (wallet.work_put (transaction, pub[5], 9));
	ASSERT_TRUE (wallet.work_put (transaction, pub[6], 9));

	// Creating each account by its index returns it, writing the entries of indexes 0..4 and keeping those of 5 and 6
	std::vector<put_outcome> const expected{ put_outcome::written, put_outcome::written, put_outcome::written, put_outcome::written, put_outcome::written, put_outcome::kept, put_outcome::kept };
	for (uint32_t index = 0; index < 7; ++index)
	{
		auto const inserted = wallet.insert_deterministic (transaction, cipher, index);
		ASSERT_EQ (pub[index], inserted.account) << index;
		ASSERT_EQ (expected[index], inserted.outcome) << index;
	}

	// The cursor stays at 0
	ASSERT_EQ (0, wallet.deterministic_index_get (transaction));

	// Every account signs with its seed key
	for (uint32_t index = 0; index < 7; ++index)
	{
		ASSERT_EQ (prv[index], wallet.fetch (transaction, cipher, pub[index]).value ());
	}

	// The written entries are fresh seed entries, the kept ones keep their type and cached work
	for (uint32_t index = 0; index < 5; ++index)
	{
		ASSERT_EQ (nano::wallet::key_type::deterministic, wallet.key_type (wallet.entry_get_raw (transaction, pub[index])));
		ASSERT_EQ (0, wallet.work_get (transaction, pub[index]).value ());
	}
	ASSERT_EQ (nano::wallet::key_type::adhoc, wallet.key_type (wallet.entry_get_raw (transaction, pub[5])));
	ASSERT_EQ (nano::wallet::key_type::deterministic, wallet.key_type (wallet.entry_get_raw (transaction, pub[6])));
	ASSERT_EQ (9, wallet.work_get (transaction, pub[5]).value ());
	ASSERT_EQ (9, wallet.work_get (transaction, pub[6]).value ());

	// A seed change removes the seed entries and leaves the imported key with its work
	wallet.seed_set (transaction, cipher, nano::raw_key{ 2 });
	for (auto const index : { 0, 1, 2, 3, 4, 6 })
	{
		ASSERT_FALSE (wallet.exists (transaction, pub[index]));
	}
	ASSERT_EQ (nano::wallet::key_type::adhoc, wallet.key_type (wallet.entry_get_raw (transaction, pub[5])));
	ASSERT_EQ (prv[5], wallet.fetch (transaction, cipher, pub[5]).value ());
	ASSERT_EQ (9, wallet.work_get (transaction, pub[5]).value ());
}

/*
 * With work precaching disabled a wallet generates work only for the block that needs it
 * Neither inserting an account nor creating a block schedules work for the account's next block
 */
TEST (wallet, work_precache_disabled)
{
	nano::test::system system;
	nano::node_flags flags;
	flags.disable_work_precache = true;
	auto & node = *system.add_node (flags);
	auto wallet = system.wallet (0);

	// Inserting the genesis key schedules no precache
	ASSERT_TRUE (wallet->insert_adhoc (nano::dev::genesis_key.prv));
	ASSERT_EQ (0, node.wallets.delayed_work->count (nano::dev::genesis_key.pub));

	// A send generates its own work and schedules none for the next block
	nano::keypair destination;
	auto send = wallet->send ({ .source = nano::dev::genesis_key.pub, .destination = destination.pub, .amount = 1 }).value ();
	ASSERT_NE (nullptr, send);
	ASSERT_EQ (send->hash (), node.latest (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, node.wallets.delayed_work->count (nano::dev::genesis_key.pub));
	ASSERT_EQ (0, wallet->get_work (nano::dev::genesis_key.pub).value ());
}

/*
 * The node config decides whether and when wallets precache work for an account's next block
 * Disabling it schedules nothing, a delay longer than the test holds the precache back and a zero delay runs it right away
 */
TEST (wallet, work_precache_config)
{
	nano::test::system system;

	// One node with precaching disabled, one with a delay longer than the test and one without a delay
	auto disabled_config = system.default_config ();
	disabled_config.wallets->work_precache = false;
	auto & disabled = *system.add_node (disabled_config);
	auto delayed_config = system.default_config ();
	delayed_config.wallets->work_precache_delay = std::chrono::seconds{ 60 };
	auto & delayed = *system.add_node (delayed_config);
	auto immediate_config = system.default_config ();
	immediate_config.wallets->work_precache_delay = std::chrono::seconds{ 0 };
	auto & immediate = *system.add_node (immediate_config);

	// Each node's wallet adds its own fresh key, asking for its work to be precached
	nano::keypair disabled_key, delayed_key, immediate_key;
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (disabled_key.prv));
	ASSERT_TRUE (system.wallet (1)->insert_adhoc (delayed_key.prv));
	ASSERT_TRUE (system.wallet (2)->insert_adhoc (immediate_key.prv));

	// With precaching disabled nothing is scheduled
	ASSERT_EQ (0, disabled.wallets.delayed_work->count (disabled_key.pub));

	// Without a delay work for the unopened account's frontier, the account itself, is cached right away
	ASSERT_TIMELY (5s, system.wallet (2)->get_work (immediate_key.pub).value () != 0);
	auto const cached = system.wallet (2)->get_work (immediate_key.pub).value ();
	ASSERT_GE (immediate.network_params.work.difficulty (nano::work_version::work_1, immediate_key.pub, cached), immediate.default_difficulty (nano::work_version::work_1));

	// The long delay keeps the precache scheduled and the work uncached, past the dev network's default of one second
	WAIT (2s);
	ASSERT_EQ (1, delayed.wallets.delayed_work->count (delayed_key.pub));
	ASSERT_EQ (0, system.wallet (1)->get_work (delayed_key.pub).value ());
	ASSERT_EQ (0, disabled.wallets.delayed_work->count (disabled_key.pub));
	ASSERT_EQ (0, system.wallet (0)->get_work (disabled_key.pub).value ());
}

/*
 * The initial password attempt tries the empty password on a wallet whose password is cleared: a wallet without
 * a password of its own is unlocked by it, one that has a password stays locked
 */
TEST (wallet, enter_initial_password_after_lock)
{
	nano::test::system system (1);
	auto wallet = system.wallet (0);

	// Locking clears the password, the attempt of the empty one unlocks the wallet again
	wallet->lock ();
	ASSERT_TRUE (wallet->is_locked ());
	wallet->enter_initial_password ();
	ASSERT_FALSE (wallet->is_locked ());

	// With a password of its own the wallet stays locked
	ASSERT_TRUE (wallet->rekey ("password"));
	wallet->lock ();
	wallet->enter_initial_password ();
	ASSERT_TRUE (wallet->is_locked ());
}

/*
 * Work generated for an account that has left the wallet in the meantime is dropped, the wallet does not take the account back
 */
TEST (wallet, work_cache_blocking_removed_account)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto wallet = system.wallet (0);
	nano::keypair key;

	// The account is gone from the wallet by the time work for it is generated and about to be stored
	ASSERT_TRUE (wallet->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));
	ASSERT_TRUE (wallet->remove_account (key.pub));
	wallet->work_cache_blocking (key.pub, node.ledger.latest_root (node.ledger.tx_begin_read (), key.pub));

	// Nothing was stored for it
	ASSERT_FALSE (wallet->exists (key.pub));
	ASSERT_EQ (nano::error_wallet::account_not_found, wallet->get_work (key.pub).error ());
}

/*
 * The check whether a wallet is unlocked with the empty password waits for no wallet writer: it reads the salt,
 * derives the key and compares, and begins no write transaction for any of it
 */
TEST (wallet, unlocked_with_empty_password_during_write)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto wallet = system.wallet (0);

	// A writer holds the wallet write transaction for as long as the check runs
	auto write_txn = node.wallets_backend.tx_begin_write ();
	auto check = std::async (std::launch::async, [wallet] () {
		return wallet->unlocked_with_empty_password ();
	});

	// The check answers while the writer is still there
	EXPECT_EQ (std::future_status::ready, check.wait_for (5s));
	write_txn.commit ();
	ASSERT_TRUE (check.get ());
}

/*
 * Removing an account reports whether the wallet held it. A second removal of an account and the removal of one
 * the wallet never held report it as not found, and neither touches the accounts that are there
 */
TEST (wallet, remove_account_missing)
{
	nano::test::system system (1);
	auto wallet = system.wallet (0);
	nano::keypair kept;
	nano::keypair removed;
	ASSERT_TRUE (wallet->insert_adhoc (kept.prv, nano::wallet::next_work::on_demand));
	ASSERT_TRUE (wallet->insert_adhoc (removed.prv, nano::wallet::next_work::on_demand));

	// The first removal takes the account out
	ASSERT_TRUE (wallet->remove_account (removed.pub));
	ASSERT_FALSE (wallet->exists (removed.pub));

	// Removing it again and removing an account the wallet never held find nothing and leave the wallet as it is
	ASSERT_EQ (nano::error_wallet::account_not_found, wallet->remove_account (removed.pub).error ());
	nano::keypair unknown;
	ASSERT_EQ (nano::error_wallet::account_not_found, wallet->remove_account (unknown.pub).error ());
	ASSERT_FALSE (wallet->exists (removed.pub));
	ASSERT_FALSE (wallet->exists (unknown.pub));
	ASSERT_EQ (kept.prv, wallet->fetch_prv (kept.pub).value ());
}

/*
 * Work is cached only for accounts the wallet holds a key for. An account it only watches is refused as watch-only,
 * one it does not hold and one of its own special entries as not found, and none of the three is changed
 */
TEST (wallet_store, work_put)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	auto cipher = wallet.unlock (transaction).value ();

	// The wallet holds an imported key and a seed account, and watches a third account
	nano::keypair imported;
	nano::keypair watched;
	nano::keypair absent;
	ASSERT_EQ (imported.pub, wallet.insert_adhoc (transaction, cipher, imported.prv));
	auto const seeded = wallet.insert_deterministic (transaction, cipher);
	ASSERT_TRUE (wallet.insert_watch (transaction, watched.pub));

	// The accounts with a key take the work
	ASSERT_TRUE (wallet.work_put (transaction, imported.pub, 9));
	ASSERT_TRUE (wallet.work_put (transaction, seeded, 9));
	ASSERT_EQ (9, wallet.work_get (transaction, imported.pub).value ());
	ASSERT_EQ (9, wallet.work_get (transaction, seeded).value ());

	// The watched account is refused and stays a watch-only entry without work
	ASSERT_EQ (nano::error_wallet::account_watch_only, wallet.work_put (transaction, watched.pub, 9).error ());
	ASSERT_EQ (nano::wallet::key_type::watch, wallet.key_type (wallet.entry_get_raw (transaction, watched.pub)));
	ASSERT_EQ (0, wallet.entry_get_raw (transaction, watched.pub).work);

	// An account the wallet does not hold is refused and not added
	ASSERT_EQ (nano::error_wallet::account_not_found, wallet.work_put (transaction, absent.pub, 9).error ());
	ASSERT_FALSE (wallet.exists (transaction, absent.pub));

	// A special entry is no account, it is refused and keeps what it stores
	auto const salt = wallet.entry_get_raw (transaction, nano::wallet::wallet_store::salt_special);
	ASSERT_EQ (nano::error_wallet::account_not_found, wallet.work_put (transaction, nano::wallet::wallet_store::salt_special, 9).error ());
	ASSERT_EQ (salt.key, wallet.entry_get_raw (transaction, nano::wallet::wallet_store::salt_special).key);
	ASSERT_EQ (salt.work, wallet.entry_get_raw (transaction, nano::wallet::wallet_store::salt_special).work);
}

/*
 * Work generated for an account that the wallet only watches by then is dropped, the account stays a watch-only
 * entry without work
 */
TEST (wallet, work_cache_blocking_watch_only)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto wallet = system.wallet (0);

	// The wallet only watches the genesis account when work for its frontier is generated and about to be stored
	ASSERT_TRUE (wallet->insert_watch (nano::dev::genesis_key.pub));
	wallet->work_cache_blocking (nano::dev::genesis_key.pub, node.latest (nano::dev::genesis_key.pub));

	// Nothing was stored for it
	ASSERT_EQ (nano::wallet::key_type::watch, wallet->key_type (nano::dev::genesis_key.pub));
	auto const transaction = wallet->store.tx_begin_read ();
	ASSERT_TRUE (transaction);
	ASSERT_EQ (0, wallet->store.entry_get_raw (transaction.value (), nano::dev::genesis_key.pub).work);
}

/*
 * Erasing an account reports whether the wallet held it. An entry with a key and a watch-only one are erased, an
 * account the wallet does not hold is reported as not found, and so is a special entry, which stays in place
 */
TEST (wallet_store, erase)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	auto cipher = wallet.unlock (transaction).value ();

	// The wallet holds an imported key and watches a second account
	nano::keypair imported;
	nano::keypair watched;
	nano::keypair absent;
	ASSERT_EQ (imported.pub, wallet.insert_adhoc (transaction, cipher, imported.prv));
	ASSERT_TRUE (wallet.insert_watch (transaction, watched.pub));

	// Both entries are erased
	ASSERT_TRUE (wallet.erase (transaction, imported.pub));
	ASSERT_TRUE (wallet.erase (transaction, watched.pub));
	ASSERT_FALSE (wallet.exists (transaction, imported.pub));
	ASSERT_FALSE (wallet.exists (transaction, watched.pub));

	// An account that is gone already and one the wallet never held are reported as not found
	ASSERT_EQ (nano::error_wallet::account_not_found, wallet.erase (transaction, imported.pub).error ());
	ASSERT_EQ (nano::error_wallet::account_not_found, wallet.erase (transaction, absent.pub).error ());

	// A special entry is no account, it is reported as not found and keeps what it stores
	auto const salt = wallet.entry_get_raw (transaction, nano::wallet::wallet_store::salt_special);
	ASSERT_FALSE (salt.key.is_zero ());
	ASSERT_EQ (nano::error_wallet::account_not_found, wallet.erase (transaction, nano::wallet::wallet_store::salt_special).error ());
	ASSERT_EQ (salt.key, wallet.entry_get_raw (transaction, nano::wallet::wallet_store::salt_special).key);
}

/*
 * Watching an account adds an entry without a key unless the wallet holds one for the account already. A key in
 * the range of the wallet's own entries is no account and is refused
 */
TEST (wallet_store, insert_watch)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	auto cipher = wallet.unlock (transaction).value ();

	// An account the wallet does not hold gets a watch-only entry
	nano::keypair watched;
	ASSERT_TRUE (wallet.insert_watch (transaction, watched.pub));
	ASSERT_TRUE (wallet.exists (transaction, watched.pub));
	ASSERT_EQ (nano::wallet::key_type::watch, wallet.key_type (wallet.entry_get_raw (transaction, watched.pub)));

	// An account the wallet holds a key for keeps that key
	nano::keypair imported;
	ASSERT_EQ (imported.pub, wallet.insert_adhoc (transaction, cipher, imported.prv));
	ASSERT_TRUE (wallet.insert_watch (transaction, imported.pub));
	ASSERT_EQ (imported.prv, wallet.fetch (transaction, cipher, imported.pub).value ());

	// A special entry is no account and is refused
	ASSERT_EQ (nano::error_wallet::bad_public_key, wallet.insert_watch (transaction, nano::wallet::wallet_store::salt_special).error ());
}

/*
 * Cached work is read for every account the wallet holds and is zero until some is cached, which for an account it
 * only watches is never. An account the wallet does not hold and one of its own special entries are reported as
 * not found
 */
TEST (wallet_store, work_get)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	auto cipher = wallet.unlock (transaction).value ();

	// The wallet holds an imported key and a seed account, and watches a third account
	nano::keypair imported;
	nano::keypair watched;
	nano::keypair absent;
	ASSERT_EQ (imported.pub, wallet.insert_adhoc (transaction, cipher, imported.prv));
	auto const seeded = wallet.insert_deterministic (transaction, cipher);
	ASSERT_TRUE (wallet.insert_watch (transaction, watched.pub));

	// The accounts with a key read as zero until work is cached for them
	ASSERT_EQ (0, wallet.work_get (transaction, imported.pub).value ());
	ASSERT_EQ (0, wallet.work_get (transaction, seeded).value ());
	ASSERT_TRUE (wallet.work_put (transaction, imported.pub, 7));
	ASSERT_TRUE (wallet.work_put (transaction, seeded, 9));
	ASSERT_EQ (7, wallet.work_get (transaction, imported.pub).value ());
	ASSERT_EQ (9, wallet.work_get (transaction, seeded).value ());

	// The watched account takes no work, so it reads as zero
	ASSERT_EQ (nano::error_wallet::account_watch_only, wallet.work_put (transaction, watched.pub, 9).error ());
	ASSERT_EQ (0, wallet.work_get (transaction, watched.pub).value ());

	// The read does not look at the kind of entry, work that an earlier version left in a watch-only one is returned
	wallet.entry_put_raw (transaction, watched.pub, nano::wallet::wallet_value (uint64_t{ 0 }, 5));
	ASSERT_EQ (nano::wallet::key_type::watch, wallet.key_type (wallet.entry_get_raw (transaction, watched.pub)));
	ASSERT_EQ (5, wallet.work_get (transaction, watched.pub).value ());

	// An account the wallet does not hold has no work to read
	ASSERT_EQ (nano::error_wallet::account_not_found, wallet.work_get (transaction, absent.pub).error ());

	// A special entry is no account
	ASSERT_EQ (nano::error_wallet::account_not_found, wallet.work_get (transaction, nano::wallet::wallet_store::salt_special).error ());
}

/*
 * Fetching a key gives the reason an account has none. An account the wallet only watches is reported as
 * watch-only, one it does not hold and each of its own special entries as not found
 */
TEST (wallet_store, fetch_unavailable)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	auto cipher = wallet.unlock (transaction).value ();

	// The wallet holds a key for one account and watches another
	nano::keypair imported;
	nano::keypair watched;
	nano::keypair absent;
	ASSERT_EQ (imported.pub, wallet.insert_adhoc (transaction, cipher, imported.prv));
	ASSERT_TRUE (wallet.insert_watch (transaction, watched.pub));
	ASSERT_EQ (imported.prv, wallet.fetch (transaction, imported.pub).value ());

	// The watched account has no key
	ASSERT_EQ (nano::error_wallet::account_watch_only, wallet.fetch (transaction, watched.pub).error ());
	ASSERT_EQ (nano::error_wallet::account_watch_only, wallet.fetch (transaction, cipher, watched.pub).error ());

	// An account the wallet does not hold is not found
	ASSERT_EQ (nano::error_wallet::account_not_found, wallet.fetch (transaction, absent.pub).error ());

	// A special entry is no account, whatever it stores
	for (uint64_t special = 0; special < nano::wallet::wallet_store::special_count; ++special)
	{
		ASSERT_EQ (nano::error_wallet::account_not_found, wallet.fetch (transaction, nano::account{ special }).error ()) << special;
	}
}

/*
 * A locked wallet refuses to search for receivables and names the lock as the reason
 */
TEST (wallet, search_receivable_locked)
{
	nano::test::system system (1);
	auto wallet = system.wallet (0);

	// Unlocked, the wallet searches
	ASSERT_TRUE (wallet->search_receivable ());

	// Locked, it does not
	wallet->lock ();
	ASSERT_EQ (nano::error_wallet::wallet_locked, wallet->search_receivable ().error ());
}

/*
 * A locked wallet restores no accounts from its seed and names the lock as the reason
 */
TEST (wallet, deterministic_restore_locked)
{
	nano::test::system system (1);
	auto wallet = system.wallet (0);
	auto const index = wallet->get_deterministic_index ();

	// Unlocked, the restore runs, and finds no account in use to add
	ASSERT_TRUE (wallet->deterministic_restore ());
	ASSERT_EQ (index, wallet->get_deterministic_index ());

	// Locked, it is refused
	wallet->lock ();
	ASSERT_EQ (nano::error_wallet::wallet_locked, wallet->deterministic_restore ().error ());
	ASSERT_EQ (index, wallet->get_deterministic_index ());
}

/*
 * The entries of a wallet are everything its store holds: the wallet's own entries first, then every account it
 * lists, whatever kind of account it is, each with the key data and work the store keeps for it
 */
TEST (wallet, entries)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto wallet = system.wallet (0);

	// An account of each kind: one with a key of its own and work cached for it, one from the seed and one that is only watched
	nano::keypair adhoc;
	ASSERT_TRUE (wallet->insert_adhoc (adhoc.prv, nano::wallet::next_work::on_demand));
	ASSERT_TRUE (wallet->set_work (adhoc.pub, /* work */ 42));
	ASSERT_TRUE (wallet->insert_deterministic (nano::wallet::next_work::on_demand));
	nano::keypair watched;
	ASSERT_TRUE (wallet->insert_watch (watched.pub));
	auto const entries = wallet->entries ();
	ASSERT_TRUE (entries);

	// The wallet's own entries come first, then the accounts the wallet lists, in the same order
	uint64_t const special_count = nano::wallet::wallet_store::special_count;
	ASSERT_EQ (special_count + 3, entries.value ().size ());
	std::vector<nano::account> listed;
	for (uint64_t i = 0; i < entries.value ().size (); ++i)
	{
		auto const & account = entries.value ()[i].first;
		if (i < special_count)
		{
			EXPECT_EQ (nano::account{ i }, account);
		}
		else
		{
			listed.push_back (account);
		}
	}
	EXPECT_EQ (wallet->accounts (), listed);

	// Every entry holds what the store keeps for its account
	auto const transaction = wallet->store.tx_begin_read ();
	ASSERT_TRUE (transaction);
	for (auto const & [account, stored] : entries.value ())
	{
		auto const kept = wallet->store.entry_get_raw (transaction.value (), account);
		EXPECT_EQ (kept.key, stored.key);
		EXPECT_EQ (kept.work, stored.work);
	}
}

/*
 * A wallet's account count covers the accounts it holds a key for and the watch-only ones, follows inserts and erases, and leaves out the special slots,
 * also when some of them are missing, as they can be in a wallet imported from an old export
 */
TEST (wallet_store, account_count)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	auto cipher = wallet.unlock (transaction).value ();

	// A new wallet holds only its special slots
	ASSERT_EQ (0, wallet.account_count (transaction));

	// A seed account, an imported key and a watched account all count, the same as the accounts listed
	wallet.insert_deterministic (transaction, cipher);
	nano::keypair imported;
	nano::keypair watched;
	ASSERT_EQ (imported.pub, wallet.insert_adhoc (transaction, cipher, imported.prv));
	ASSERT_TRUE (wallet.insert_watch (transaction, watched.pub));
	ASSERT_EQ (3, wallet.account_count (transaction));
	ASSERT_EQ (wallet.accounts (transaction).size (), wallet.account_count (transaction));

	// An erased account no longer counts
	ASSERT_TRUE (wallet.erase (transaction, watched.pub));
	ASSERT_EQ (2, wallet.account_count (transaction));

	// Without its seed and seed index slots the wallet still counts the same accounts
	auto const handle = backend.wallet_open (transaction, "0");
	ASSERT_TRUE (backend.entry_del (transaction, handle, nano::wallet::wallet_store::seed_special));
	ASSERT_TRUE (backend.entry_del (transaction, handle, nano::wallet::wallet_store::deterministic_index_special));
	ASSERT_EQ (2, wallet.account_count (transaction));
}

/*
 * Submitting a block gives it valid work and has the node process it.
 * It names the reason when either fails: no work could be generated, the node did not take the block, or the node did not report what became of it.
 * A block that is in the ledger already and a fork are not reported as rejected.
 */
TEST (wallet, submit_block)
{
	// A node that generates no work itself
	nano::test::system system;
	auto config = system.default_config ();
	config.work_threads = 0;
	config.enable_voting = false;
	auto & node = *system.add_node (config);
	ASSERT_FALSE (node.work_generation_enabled ());
	auto wallet = system.wallet (0);
	auto const & genesis = nano::dev::genesis_key;
	auto const root = nano::dev::genesis->hash ();
	nano::block_details const details{ nano::epoch::epoch_0, /* is send */ true, /* is receive */ false, /* is epoch */ false };

	// A send off the genesis frontier, the amount tells one from another
	nano::block_builder builder;
	auto const make_send = [&] (nano::uint128_t const & amount, uint64_t work) {
		return builder.state ()
		.account (genesis.pub)
		.previous (root)
		.representative (genesis.pub)
		.balance (nano::dev::constants.genesis_amount - amount)
		.link (genesis.pub)
		.sign (genesis.prv, genesis.pub)
		.work (work)
		.build ();
	};

	// Work that is not valid for the send, and work that is
	uint64_t invalid_work = 0;
	while (nano::dev::network_params.work.difficulty (nano::work_version::work_1, root, invalid_work) >= nano::dev::network_params.work.threshold (nano::work_version::work_1, details))
	{
		++invalid_work;
	}
	auto const valid_work = system.work.generate (root).value ();

	// A block without valid work stays out of the ledger when none can be generated
	ASSERT_EQ (nano::error_wallet::work_generation_failed, wallet->submit_block (make_send (1, invalid_work), genesis.pub, nano::wallet::next_work::on_demand, details).error ());
	ASSERT_EQ (root, node.latest (genesis.pub));

	// With valid work the node takes the block
	auto const send = make_send (1, valid_work);
	ASSERT_TRUE (wallet->submit_block (send, genesis.pub, nano::wallet::next_work::on_demand, details));
	ASSERT_EQ (send->hash (), node.latest (genesis.pub));

	// The same send made once more is in the ledger already
	ASSERT_EQ (nano::error_wallet::block_old, wallet->submit_block (make_send (1, valid_work), genesis.pub, nano::wallet::next_work::on_demand, details).error ());
	ASSERT_EQ (send->hash (), node.latest (genesis.pub));

	// Another send off the same frontier is a fork, which leaves the first in place until an election decides
	ASSERT_EQ (nano::error_wallet::block_fork, wallet->submit_block (make_send (2, valid_work), genesis.pub, nano::wallet::next_work::on_demand, details).error ());
	ASSERT_EQ (send->hash (), node.latest (genesis.pub));

	// A send with a bad signature is rejected
	auto const tampered = make_send (3, valid_work);
	tampered->signature.bytes[0] ^= 1;
	ASSERT_EQ (nano::error_wallet::block_rejected, wallet->submit_block (tampered, genesis.pub, nano::wallet::next_work::on_demand, details).error ());
	ASSERT_EQ (send->hash (), node.latest (genesis.pub));

	// With the block processor stopped the node reports no outcome, not even for a block it would reject
	node.block_processor.stop ();
	ASSERT_EQ (nano::error_wallet::block_outcome_unknown, wallet->submit_block (tampered, genesis.pub, nano::wallet::next_work::on_demand, details).error ());
	ASSERT_EQ (send->hash (), node.latest (genesis.pub));
}

/*
 * Changing an account's representative returns the block it made, or the reason it made none: a locked wallet, an
 * account the wallet does not hold or only watches, an account without a block to build on, or work that could
 * not be generated
 */
TEST (wallet, change_action_reasons)
{
	// A node that generates no work itself
	nano::test::system system;
	auto config = system.default_config ();
	config.work_threads = 0;
	config.enable_voting = false;
	auto & node = *system.add_node (config);
	ASSERT_FALSE (node.work_generation_enabled ());
	auto wallet = system.wallet (0);
	auto const & genesis = nano::dev::genesis_key;
	auto const root = nano::dev::genesis->hash ();
	nano::keypair representative;
	ASSERT_TRUE (wallet->insert_adhoc (genesis.prv, nano::wallet::next_work::on_demand));

	// An account the wallet does not hold
	nano::keypair absent;
	ASSERT_EQ (nano::error_wallet::account_not_found, wallet->change_action ({ .account = absent.pub, .representative = representative.pub }).error ());

	// An account it only watches
	nano::keypair watched;
	ASSERT_TRUE (wallet->insert_watch (watched.pub));
	ASSERT_EQ (nano::error_wallet::account_watch_only, wallet->change_action ({ .account = watched.pub, .representative = representative.pub }).error ());

	// An account it holds the key of, which has no block yet
	nano::keypair unopened;
	ASSERT_TRUE (wallet->insert_adhoc (unopened.prv, nano::wallet::next_work::on_demand));
	ASSERT_EQ (nano::error_wallet::account_not_opened, wallet->change_action ({ .account = unopened.pub, .representative = representative.pub }).error ());

	// Work that is not valid for a block on the genesis frontier, where none can be generated in its place
	uint64_t invalid_work = 1;
	while (nano::dev::network_params.work.difficulty (nano::work_version::work_1, root, invalid_work) >= nano::dev::network_params.work.threshold (nano::work_version::work_1, nano::block_details{}))
	{
		++invalid_work;
	}
	ASSERT_EQ (nano::error_wallet::work_generation_failed, wallet->change_action ({ .account = genesis.pub, .representative = representative.pub, .work = invalid_work }).error ());
	ASSERT_EQ (root, node.latest (genesis.pub));

	// A locked wallet refuses whatever the account
	wallet->lock ();
	ASSERT_EQ (nano::error_wallet::wallet_locked, wallet->change_action ({ .account = genesis.pub, .representative = representative.pub }).error ());
	ASSERT_EQ (nano::error_wallet::wallet_locked, wallet->change_action ({ .account = absent.pub, .representative = representative.pub }).error ());

	// Unlocked and with valid work, the change is made and returned
	ASSERT_TRUE (wallet->enter_password (""));
	auto const changed = wallet->change_action ({ .account = genesis.pub, .representative = representative.pub, .work = system.work.generate (root).value () }, nano::wallet::next_work::on_demand);
	ASSERT_TRUE (changed);
	ASSERT_EQ (changed.value ()->hash (), node.latest (genesis.pub));
	ASSERT_EQ (representative.pub, changed.value ()->representative_field ().value ());
}

/*
 * Receiving a send returns the block it made, or the reason it made none: an amount below the receive minimum, a
 * locked wallet, an account the wallet does not hold or only watches, a block the ledger does not have, a block
 * with nothing for the account to receive, or work that could not be generated
 */
TEST (wallet, receive_action_reasons)
{
	// A node that generates no work itself
	nano::test::system system;
	auto config = system.default_config ();
	config.work_threads = 0;
	config.enable_voting = false;
	auto & node = *system.add_node (config);
	ASSERT_FALSE (node.work_generation_enabled ());
	auto wallet = system.wallet (0);
	auto const & genesis = nano::dev::genesis_key;
	nano::keypair key;
	ASSERT_TRUE (wallet->insert_adhoc (genesis.prv, nano::wallet::next_work::on_demand));
	ASSERT_TRUE (wallet->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));

	// Genesis sends to the other account of the wallet, with work generated by the test
	auto const amount = node.config.receive_minimum.number ();
	auto const send = wallet->send ({ .source = genesis.pub, .destination = key.pub, .amount = amount, .work = system.work.generate (nano::dev::genesis->hash ()).value () }, nano::wallet::next_work::on_demand).value ();
	ASSERT_NE (nullptr, send);

	// An amount below what the wallet receives
	ASSERT_EQ (nano::error_wallet::amount_below_minimum, wallet->receive_action ({ .account = key.pub, .send_hash = send->hash (), .amount = amount - 1, .representative = genesis.pub }).error ());

	// An account the wallet does not hold, and one it only watches
	nano::keypair absent;
	nano::keypair watched;
	ASSERT_TRUE (wallet->insert_watch (watched.pub));
	ASSERT_EQ (nano::error_wallet::account_not_found, wallet->receive_action ({ .account = absent.pub, .send_hash = send->hash (), .amount = amount, .representative = genesis.pub }).error ());
	ASSERT_EQ (nano::error_wallet::account_watch_only, wallet->receive_action ({ .account = watched.pub, .send_hash = send->hash (), .amount = amount, .representative = genesis.pub }).error ());

	// A block the ledger does not have
	ASSERT_EQ (nano::error_wallet::block_not_found, wallet->receive_action ({ .account = key.pub, .send_hash = nano::block_hash{ 1 }, .amount = amount, .representative = genesis.pub }).error ());

	// A block with nothing for the account, the send went to the other one
	ASSERT_EQ (nano::error_wallet::block_not_receivable, wallet->receive_action ({ .account = genesis.pub, .send_hash = send->hash (), .amount = amount, .representative = genesis.pub }).error ());

	// Work that is not valid for the block that opens the account, where none can be generated in its place
	nano::block_details const details{ nano::epoch::epoch_0, /* is send */ false, /* is receive */ true, /* is epoch */ false };
	uint64_t invalid_work = 1;
	while (nano::dev::network_params.work.difficulty (nano::work_version::work_1, key.pub, invalid_work) >= nano::dev::network_params.work.threshold (nano::work_version::work_1, details))
	{
		++invalid_work;
	}
	ASSERT_EQ (nano::error_wallet::work_generation_failed, wallet->receive_action ({ .account = key.pub, .send_hash = send->hash (), .amount = amount, .representative = genesis.pub, .work = invalid_work }).error ());
	ASSERT_TRUE (node.latest (key.pub).is_zero ());

	// A locked wallet refuses whatever the account
	wallet->lock ();
	ASSERT_EQ (nano::error_wallet::wallet_locked, wallet->receive_action ({ .account = key.pub, .send_hash = send->hash (), .amount = amount, .representative = genesis.pub }).error ());
	ASSERT_EQ (nano::error_wallet::wallet_locked, wallet->receive_action ({ .account = absent.pub, .send_hash = send->hash (), .amount = amount, .representative = genesis.pub }).error ());

	// Unlocked and with valid work, the receive is made and returned
	ASSERT_TRUE (wallet->enter_password (""));
	auto const received = wallet->receive_action ({ .account = key.pub, .send_hash = send->hash (), .amount = amount, .representative = genesis.pub, .work = system.work.generate (key.pub).value () }, nano::wallet::next_work::on_demand);
	ASSERT_TRUE (received);
	ASSERT_EQ (received.value ()->hash (), node.latest (key.pub));
	ASSERT_EQ (amount, node.balance (key.pub));

	// Which leaves nothing to receive a second time
	ASSERT_EQ (nano::error_wallet::block_not_receivable, wallet->receive_action ({ .account = key.pub, .send_hash = send->hash (), .amount = amount, .representative = genesis.pub }).error ());
}

/*
 * Sending returns the block it made, or the reason it made none: a locked wallet, an account the wallet does not
 * hold or only watches, an account that has no block yet, a balance below the amount, or work that could not be
 * generated
 */
TEST (wallet, send_action_reasons)
{
	// A node that generates no work itself
	nano::test::system system;
	auto config = system.default_config ();
	config.work_threads = 0;
	config.enable_voting = false;
	auto & node = *system.add_node (config);
	ASSERT_FALSE (node.work_generation_enabled ());
	auto wallet = system.wallet (0);
	auto const & genesis = nano::dev::genesis_key;
	nano::keypair destination;
	ASSERT_TRUE (wallet->insert_adhoc (genesis.prv, nano::wallet::next_work::on_demand));

	// An account the wallet does not hold, and one it only watches
	nano::keypair absent;
	nano::keypair watched;
	ASSERT_TRUE (wallet->insert_watch (watched.pub));
	ASSERT_EQ (nano::error_wallet::account_not_found, wallet->send_action ({ .source = absent.pub, .destination = destination.pub, .amount = 1 }).error ());
	ASSERT_EQ (nano::error_wallet::account_watch_only, wallet->send_action ({ .source = watched.pub, .destination = destination.pub, .amount = 1 }).error ());

	// An account it holds the key of, which has no block yet
	nano::keypair unopened;
	ASSERT_TRUE (wallet->insert_adhoc (unopened.prv, nano::wallet::next_work::on_demand));
	ASSERT_EQ (nano::error_wallet::account_not_opened, wallet->send_action ({ .source = unopened.pub, .destination = destination.pub, .amount = 1 }).error ());

	// With valid work the send is made and returned
	auto const sent = wallet->send_action ({ .source = genesis.pub, .destination = destination.pub, .amount = 1, .work = system.work.generate (nano::dev::genesis->hash ()).value () }, nano::wallet::next_work::on_demand);
	ASSERT_TRUE (sent);
	auto const frontier = sent.value ().hash;
	ASSERT_EQ (frontier, node.latest (genesis.pub));

	// More than the account holds now
	ASSERT_EQ (nano::error_wallet::insufficient_balance, wallet->send_action ({ .source = genesis.pub, .destination = destination.pub, .amount = nano::dev::constants.genesis_amount }).error ());

	// Work that is not valid for a block on the new frontier, where none can be generated in its place
	nano::block_details const details{ nano::epoch::epoch_0, /* is send */ true, /* is receive */ false, /* is epoch */ false };
	uint64_t invalid_work = 1;
	while (nano::dev::network_params.work.difficulty (nano::work_version::work_1, frontier, invalid_work) >= nano::dev::network_params.work.threshold (nano::work_version::work_1, details))
	{
		++invalid_work;
	}
	ASSERT_EQ (nano::error_wallet::work_generation_failed, wallet->send_action ({ .source = genesis.pub, .destination = destination.pub, .amount = 1, .work = invalid_work }).error ());

	// A locked wallet refuses whatever the account
	wallet->lock ();
	ASSERT_EQ (nano::error_wallet::wallet_locked, wallet->send_action ({ .source = genesis.pub, .destination = destination.pub, .amount = 1 }).error ());
	ASSERT_EQ (nano::error_wallet::wallet_locked, wallet->send_action ({ .source = absent.pub, .destination = destination.pub, .amount = 1 }).error ());
	ASSERT_EQ (frontier, node.latest (genesis.pub));
}

/*
 * A send whose block the node never took leaves its id recorded. A retry under the same id finds no such block
 * in the ledger and sends anew, and the id then stands for that send
 */
TEST (wallet, send_async_id_retry)
{
	// A node that generates no work itself
	nano::test::system system;
	auto config = system.default_config ();
	config.work_threads = 0;
	config.enable_voting = false;
	auto & node = *system.add_node (config);
	ASSERT_FALSE (node.work_generation_enabled ());
	auto wallet = system.wallet (0);
	auto const & genesis = nano::dev::genesis_key;
	auto const root = nano::dev::genesis->hash ();
	nano::keypair destination;
	ASSERT_TRUE (wallet->insert_adhoc (genesis.prv, nano::wallet::next_work::on_demand));

	// Sends under the one id and waits for the outcome
	auto const send = [&] (uint64_t work) {
		nano::test::shared_result<nano::wallet::wallet_result<nano::wallet::wallet::send_result>> sent;
		wallet->send_async (
		{ .source = genesis.pub, .destination = destination.pub, .amount = 1, .work = work }, [sent] (auto const & result) {
			sent.set (result);
		},
		nano::wallet::next_work::on_demand, std::string{ "id" });
		EXPECT_TIMELY (5s, sent.is_set ());
		return std::get<0> (sent.get ());
	};

	// Work that is not valid for a block on the genesis frontier, and work that is
	nano::block_details const details{ nano::epoch::epoch_0, /* is send */ true, /* is receive */ false, /* is epoch */ false };
	uint64_t invalid_work = 1;
	while (nano::dev::network_params.work.difficulty (nano::work_version::work_1, root, invalid_work) >= nano::dev::network_params.work.threshold (nano::work_version::work_1, details))
	{
		++invalid_work;
	}
	auto const valid_work = system.work.generate (root).value ();

	// The hash the wallet store holds for the id, zero when it holds none
	auto const recorded = [&] () {
		auto transaction = node.wallets_backend.tx_begin_read ();
		auto const value = node.wallets_backend.send_action_id_get (transaction, std::string{ "id" });
		return value ? static_cast<nano::block_hash> (*value) : nano::block_hash{ 0 };
	};

	// The first attempt records the id and then fails for want of work
	ASSERT_EQ (nano::error_wallet::work_generation_failed, send (invalid_work).error ());
	ASSERT_EQ (root, node.latest (genesis.pub));
	auto const stale = recorded ();
	ASSERT_FALSE (stale.is_zero ());

	// Another send moves the frontier, so that the block of a retry differs from the one that failed
	auto const other = wallet->send ({ .source = genesis.pub, .destination = destination.pub, .amount = 2, .work = valid_work }, nano::wallet::next_work::on_demand).value ();
	ASSERT_EQ (other->hash (), node.latest (genesis.pub));

	// The retry finds no block for the id in the ledger, sends anew and records that send in its place
	auto const retried = send (system.work.generate (other->hash ()).value ());
	ASSERT_TRUE (retried);
	ASSERT_NE (nullptr, retried.value ().block);
	ASSERT_NE (stale, retried.value ().hash);
	ASSERT_EQ (retried.value ().hash, node.latest (genesis.pub));
	ASSERT_EQ (retried.value ().hash, recorded ());

	// Asked once more, the wallet returns that send and makes no other
	auto const repeated = send (/* work */ 0);
	ASSERT_TRUE (repeated);
	ASSERT_EQ (retried.value ().hash, repeated.value ().hash);
	ASSERT_EQ (retried.value ().hash, node.latest (genesis.pub));
}

/*
 * The synchronous block actions return the block the wallet made, which is the account's head after each of them
 */
TEST (wallet, sync_actions_return_block)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.enable_voting = false; // Leaves the send unconfirmed, so that only the test receives it
	auto & node = *system.add_node (config);
	auto wallet = system.wallet (0);
	auto const & genesis = nano::dev::genesis_key;
	auto const amount = node.config.receive_minimum.number ();
	ASSERT_TRUE (wallet->insert_adhoc (genesis.prv));

	// A send to itself
	auto const sent = wallet->send ({ .source = genesis.pub, .destination = genesis.pub, .amount = amount });
	ASSERT_TRUE (sent);
	ASSERT_NE (nullptr, sent.value ());
	EXPECT_EQ (nano::dev::constants.genesis_amount - amount, node.balance (genesis.pub));
	EXPECT_EQ (sent.value ()->hash (), node.latest (genesis.pub));

	// The receive of that send
	auto const received = wallet->receive ({ .account = sent.value ()->destination (), .send_hash = sent.value ()->hash (), .amount = amount, .representative = genesis.pub });
	ASSERT_TRUE (received);
	ASSERT_NE (nullptr, received.value ());
	EXPECT_EQ (nano::dev::constants.genesis_amount, node.balance (genesis.pub));
	EXPECT_EQ (received.value ()->hash (), node.latest (genesis.pub));

	// A change to another representative
	nano::keypair representative;
	auto const changed = wallet->change ({ .account = genesis.pub, .representative = representative.pub });
	ASSERT_TRUE (changed);
	ASSERT_NE (nullptr, changed.value ());
	EXPECT_EQ (representative.pub, changed.value ()->representative_field ());
	EXPECT_EQ (changed.value ()->hash (), node.latest (genesis.pub));
}

/*
 * A locked wallet keeps its accounts: removing one is refused, with the lock reported ahead of an account the wallet does not hold
 * Once the wallet is unlocked the account is removed
 */
TEST (wallet, remove_account_locked)
{
	nano::test::system system (1);
	auto wallet = system.wallet (0);
	nano::keypair key;
	ASSERT_TRUE (wallet->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));
	nano::keypair absent;

	// Locked, the wallet refuses to remove the account it holds and reports the lock for one it does not hold
	wallet->lock ();
	ASSERT_EQ (nano::error_wallet::wallet_locked, wallet->remove_account (key.pub).error ());
	ASSERT_EQ (nano::error_wallet::wallet_locked, wallet->remove_account (absent.pub).error ());
	ASSERT_TRUE (wallet->exists (key.pub));

	// Unlocked, the account is removed
	ASSERT_TRUE (wallet->enter_password (""));
	ASSERT_TRUE (wallet->remove_account (key.pub));
	ASSERT_FALSE (wallet->exists (key.pub));
}

/*
 * An export that cannot be read as a wallet is refused as wallet_import_failed, by an error that also names what is wrong with it
 * It is refused when its entries are read, which is before a table is made for them. The entries of an export that can be read make a wallet
 */
TEST (wallet_store, unreadable_json)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::wallet::wallet_store wallet (kdf, transaction, backend, create_table (kdf, transaction, backend, "0"), 1);
	auto const entries = wallet.entries (transaction);

	struct unreadable_export
	{
		std::string json;
		std::string detail; // What the error says is wrong with it
	};
	std::vector<unreadable_export> exports{
		{ "not a wallet", "Failed to parse wallet JSON" },
		{ R"({ "not hex": "00" })", "Failed to decode wallet key hex" },
		{ R"({ "00": "not hex" })", "Failed to decode wallet value hex" },
	};

	// An export of the wallet above without one of the entries a wallet cannot do without, for each of them
	for (auto const & required : { nano::wallet::wallet_store::version_special, nano::wallet::wallet_store::salt_special, nano::wallet::wallet_store::wallet_key_special, nano::wallet::wallet_store::check_special, nano::wallet::wallet_store::representative_special })
	{
		auto incomplete = entries;
		ASSERT_EQ (1, std::erase_if (incomplete, [&required] (auto const & entry) { return entry.first == required; }));
		std::string json;
		nano::wallet::wallet_store::serialize_json (incomplete, json);
		exports.push_back ({ json, "Wallet is missing required entries" });
	}

	// Each of them is refused with the reason, and the error names what is wrong
	for (auto const & unreadable : exports)
	{
		try
		{
			nano::wallet::wallet_store::parse_json (unreadable.json);
			FAIL () << "read as a wallet: " << unreadable.json;
		}
		catch (std::system_error const & error)
		{
			ASSERT_EQ (nano::error_wallet::wallet_import_failed, error.code ());
			ASSERT_NE (std::string::npos, std::string{ error.what () }.find (unreadable.detail)) << error.what ();
		}
	}

	// The complete export gives the wallet's entries, which make a wallet that the same password unlocks
	std::string json;
	nano::wallet::wallet_store::serialize_json (entries, json);
	auto const parsed = nano::wallet::wallet_store::parse_json (json);
	ASSERT_EQ (entries.size (), parsed.size ());
	nano::wallet::wallet_store imported (kdf, transaction, backend, nano::wallet::wallet_table::create (backend, transaction, "1", parsed), 1);
	ASSERT_EQ (entries.size (), imported.entries (transaction).size ());
	ASSERT_TRUE (imported.valid_password (transaction));
}

/*
 * An import opens the export as one more wallet, so a store that has no room for one refuses it with that reason and the wallet stays as it was
 * Once there is room the same export is taken over
 */
TEST (wallet, import_table_limit)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];

	// A store of its own with two wallets, which leave no room next to the backend's own table
	nano::wallet::lmdb::wallets_backend_lmdb backend{ nano::unique_path () / "wallets.ldb", nano::lmdb_config{ .max_databases = 3 } };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto const exported_id = nano::random_wallet_id ();
	auto const exported = wallets.create (exported_id).value ();
	auto const wallet = wallets.create (nano::random_wallet_id ()).value ();

	// The export of one of them, which holds a key
	nano::keypair const key;
	ASSERT_TRUE (exported->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));
	std::string json;
	exported->serialize_json (json);

	// The other one cannot import it, which says nothing about the export
	ASSERT_EQ (nano::error_wallet::wallet_lmdb_max_dbs, wallet->import (json, "").error ());
	ASSERT_FALSE (wallet->exists (key.pub));

	// It can once the exported wallet is gone
	ASSERT_TRUE (wallets.destroy (exported_id));
	ASSERT_TRUE (wallet->import (json, ""));
	ASSERT_TRUE (wallet->exists (key.pub));
}

/*
 * An import that fails for a reason without a value of its own is reported as wallet_import_failed, and the wallet stays as it was
 */
TEST (wallet, import_failed)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Wallets on a backend that can be made to fail, and the export of one that holds a key
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	auto const exported = wallets.create (nano::random_wallet_id ()).value ();
	auto const wallet = wallets.create (nano::random_wallet_id ()).value ();
	nano::keypair const key;
	ASSERT_TRUE (exported->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));
	std::string json;
	exported->serialize_json (json);

	// The backend does not open the export
	backend.before_open = [] () {
		throw std::runtime_error ("no code");
	};
	ASSERT_EQ (nano::error_wallet::wallet_import_failed, wallet->import (json, "").error ());
	ASSERT_FALSE (wallet->exists (key.pub));

	// It does once the backend works again
	backend.before_open = nullptr;
	ASSERT_TRUE (wallet->import (json, ""));
	ASSERT_TRUE (wallet->exists (key.pub));
}

/*
 * A block that waits for a missing one is not reported as rejected.
 * The node keeps it, and it lands without being submitted again once the missing block arrives.
 */
TEST (wallet, submit_block_gap)
{
	nano::test::system system;
	auto config = system.default_config ();
	config.enable_voting = false;
	auto & node = *system.add_node (config);
	auto wallet = system.wallet (0);
	auto const & genesis = nano::dev::genesis_key;
	auto const root = nano::dev::genesis->hash ();
	nano::keypair key;
	nano::block_details const send_details{ nano::epoch::epoch_0, /* is send */ true, /* is receive */ false, /* is epoch */ false };
	nano::block_details const receive_details{ nano::epoch::epoch_0, /* is send */ false, /* is receive */ true, /* is epoch */ false };

	// A send the node does not have yet
	nano::block_builder builder;
	auto const missing = builder.state ()
						 .account (genesis.pub)
						 .previous (root)
						 .representative (genesis.pub)
						 .balance (nano::dev::constants.genesis_amount - 1)
						 .link (key.pub)
						 .sign (genesis.prv, genesis.pub)
						 .work (system.work.generate (root).value ())
						 .build ();

	// The send that follows it on the same account
	auto const next = builder.state ()
					  .account (genesis.pub)
					  .previous (missing->hash ())
					  .representative (genesis.pub)
					  .balance (nano::dev::constants.genesis_amount - 2)
					  .link (key.pub)
					  .sign (genesis.prv, genesis.pub)
					  .work (system.work.generate (missing->hash ()).value ())
					  .build ();

	// The receive that opens the destination with it
	auto const open = builder.state ()
					  .account (key.pub)
					  .previous (0)
					  .representative (key.pub)
					  .balance (1)
					  .link (missing->hash ())
					  .sign (key.prv, key.pub)
					  .work (system.work.generate (key.pub).value ())
					  .build ();

	// Each reports what it is missing and stays out of the ledger for now
	ASSERT_EQ (nano::error_wallet::block_gap_previous, wallet->submit_block (next, genesis.pub, nano::wallet::next_work::on_demand, send_details).error ());
	ASSERT_EQ (nano::error_wallet::block_gap_source, wallet->submit_block (open, key.pub, nano::wallet::next_work::on_demand, receive_details).error ());
	ASSERT_EQ (root, node.latest (genesis.pub));
	ASSERT_TRUE (node.latest (key.pub).is_zero ());

	// The arrival of the missing send lands both
	ASSERT_TRUE (wallet->submit_block (missing, genesis.pub, nano::wallet::next_work::on_demand, send_details));
	ASSERT_TIMELY_EQ (5s, next->hash (), node.latest (genesis.pub));
	ASSERT_TIMELY_EQ (5s, open->hash (), node.latest (key.pub));
}

/*
 * Only a block the node dropped for good reads as rejected.
 * One that is in the ledger already, or can still get there, has a reason of its own, so that it is not taken for a failure and made again.
 */
TEST (wallet, to_error_wallet)
{
	// In the ledger already
	ASSERT_EQ (nano::error_wallet::block_old, nano::wallet::to_error_wallet (nano::block_status::old));

	// Can still get there
	ASSERT_EQ (nano::error_wallet::block_fork, nano::wallet::to_error_wallet (nano::block_status::fork));
	ASSERT_EQ (nano::error_wallet::block_gap_previous, nano::wallet::to_error_wallet (nano::block_status::gap_previous));
	ASSERT_EQ (nano::error_wallet::block_gap_source, nano::wallet::to_error_wallet (nano::block_status::gap_source));

	// Dropped for good
	ASSERT_EQ (nano::error_wallet::block_rejected, nano::wallet::to_error_wallet (nano::block_status::bad_signature));
	ASSERT_EQ (nano::error_wallet::block_rejected, nano::wallet::to_error_wallet (nano::block_status::balance_mismatch));
	ASSERT_EQ (nano::error_wallet::block_rejected, nano::wallet::to_error_wallet (nano::block_status::block_position));
	ASSERT_EQ (nano::error_wallet::block_rejected, nano::wallet::to_error_wallet (nano::block_status::insufficient_work));
	ASSERT_EQ (nano::error_wallet::block_rejected, nano::wallet::to_error_wallet (nano::block_status::negative_spend));
	ASSERT_EQ (nano::error_wallet::block_rejected, nano::wallet::to_error_wallet (nano::block_status::opened_burn_account));
	ASSERT_EQ (nano::error_wallet::block_rejected, nano::wallet::to_error_wallet (nano::block_status::representative_mismatch));
	ASSERT_EQ (nano::error_wallet::block_rejected, nano::wallet::to_error_wallet (nano::block_status::unreceivable));
}

/*
 * A password is tried without waiting for a wallet writer, since that writes nothing: a wrong one locks the wallet and the right one unlocks it while a writer is busy
 * A locked wallet refuses a new password and a new seed without waiting for it either
 */
TEST (wallet, enter_password_during_write)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	auto wallet = system.wallet (0);

	// A writer holds the wallet write transaction for as long as the attempts run
	auto write_txn = node.wallets_backend.tx_begin_write ();
	auto attempts = std::async (std::launch::async, [wallet] () {
		// The wrong password locks the wallet, which then refuses both changes
		EXPECT_EQ (nano::error_wallet::invalid_password, wallet->enter_password ("wrong").error ());
		EXPECT_TRUE (wallet->is_locked ());
		EXPECT_EQ (nano::error_wallet::wallet_locked, wallet->rekey ("password").error ());
		EXPECT_EQ (nano::error_wallet::wallet_locked, wallet->change_seed (nano::raw_key{ 1 }).error ());

		// The empty one it was created with unlocks it
		EXPECT_TRUE (wallet->enter_password (""));
		EXPECT_FALSE (wallet->is_locked ());
	});

	// All of it is done while the writer is still there
	EXPECT_EQ (std::future_status::ready, attempts.wait_for (5s));
	write_txn.commit ();
	attempts.get ();
}

/*
 * The entries a new wallet starts out with are its seven special slots and nothing else
 * Stored, they are a wallet that the empty password unlocks, with the representative given, the current version and no account yet. No two wallets get the same secrets
 */
TEST (wallet_store, generate)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	nano::keypair representative;

	// One entry for each special slot
	auto const entries = nano::wallet::wallet_store::generate (kdf, representative.pub);
	ASSERT_EQ (nano::wallet::wallet_store::special_count, entries.size ());
	for (auto slot = 0; slot < nano::wallet::wallet_store::special_count; ++slot)
	{
		ASSERT_EQ (1, std::ranges::count_if (entries, [slot] (auto const & entry) { return entry.first == nano::account (slot); }));
	}

	// Stored, they open as an unlocked wallet without accounts
	nano::wallet::wallet_store wallet (kdf, transaction, backend, nano::wallet::wallet_table::create (backend, transaction, "0", entries), 1);
	ASSERT_TRUE (wallet.valid_password (transaction));
	ASSERT_TRUE (wallet.unlocked_with (transaction, nano::wallet::wallet_store::default_password));
	ASSERT_EQ (representative.pub, wallet.representative (transaction));
	ASSERT_EQ (nano::wallet::wallet_store::version_current, wallet.version (transaction));
	ASSERT_EQ (0, wallet.deterministic_index_get (transaction));
	ASSERT_EQ (0, wallet.account_count (transaction));

	// Another new wallet has a salt, a seed and a wallet key of its own. The key does not leave the cipher, so it shows in what that makes of the same text
	nano::wallet::wallet_store other (kdf, transaction, backend, create_table (kdf, transaction, backend, "1"), 1);
	auto const cipher = wallet.unlock (transaction).value ();
	auto const other_cipher = other.unlock (transaction).value ();
	nano::raw_key const text{ 1 };
	nano::uint128_union const iv{ 0 };
	ASSERT_NE (wallet.salt_get (transaction), other.salt_get (transaction));
	ASSERT_NE (wallet.seed (transaction, cipher), other.seed (transaction, other_cipher));
	ASSERT_NE (cipher.encrypt (text, iv), other_cipher.encrypt (text, iv));
}

/*
 * A table that lacks one of the entries no wallet does without is not opened as a wallet, whichever of them it is, and stays as it is
 * The seed and its index are not among them, as an old export can lack both
 */
TEST (wallet_store, open_incomplete)
{
	nano::wallet::lmdb::wallets_backend_lmdb backend (nano::unique_path () / "wallet.ldb");
	nano::wallet::write_transaction transaction (backend);
	nano::kdf kdf{ nano::dev::network_params.kdf_work };
	auto const complete = nano::wallet::wallet_store::generate (kdf, nano::dev::genesis_key.pub);

	auto path = 0;
	for (auto const & required : nano::wallet::wallet_store::required_specials)
	{
		// A table with every entry of a new wallet but one
		auto incomplete = complete;
		ASSERT_EQ (1, std::erase_if (incomplete, [&required] (auto const & entry) { return entry.first == required; }));
		auto const table = nano::wallet::wallet_table::create (backend, transaction, std::to_string (path++), incomplete);

		// It is refused
		ASSERT_THROW (nano::wallet::wallet_store (kdf, transaction, backend, table, 1), std::runtime_error);

		// And holds what it held
		ASSERT_EQ (incomplete.size (), backend.entry_count (transaction, table->handle_for (transaction)));
		ASSERT_FALSE (backend.entry_exists (transaction, table->handle_for (transaction), required));
	}

	// Without its seed and seed index a table still opens
	auto without_seed = complete;
	ASSERT_EQ (2, std::erase_if (without_seed, [] (auto const & entry) { return entry.first == nano::wallet::wallet_store::seed_special || entry.first == nano::wallet::wallet_store::deterministic_index_special; }));
	nano::wallet::wallet_store wallet (kdf, transaction, backend, nano::wallet::wallet_table::create (backend, transaction, "complete", without_seed), 1);
	ASSERT_TRUE (wallet.valid_password (transaction));
}

/*
 * An import that fails partway, as when a read of the store throws, leaves nothing of the wallet its export was stored as
 * Wherever it fails, the store has the tables it had before and no other, so a reload finds no wallet that was not there
 */
TEST (wallet, import_fails_partway)
{
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	node.wallets.stop (); // Stop node wallets to avoid race condition with local wallets sharing same LMDB environment

	// Wallets on a backend that can be made to throw, and the export of a wallet that holds a key
	nano::test::hooked_wallets_backend backend{ node.wallets_backend };
	nano::wallet::wallets wallets{ node, backend, node.ledger, node.config, node.network_params, node.online_reps, node.network, node.stats, node.logger };
	std::string json;
	{
		auto const exported_id = nano::random_wallet_id ();
		auto const exported = wallets.create (exported_id).value ();
		ASSERT_TRUE (exported->insert_adhoc (nano::keypair{}.prv, nano::wallet::next_work::on_demand));
		exported->serialize_json (json);
		ASSERT_TRUE (wallets.destroy (exported_id));
	}

	// An import that goes through reads the store this many times
	auto const reads = std::make_shared<std::atomic<int>> (0);
	auto const complete = wallets.create (nano::random_wallet_id ()).value ();
	backend.before_read = [reads] () { ++*reads; };
	ASSERT_TRUE (complete->import (json, ""));
	auto const total = reads->load ();
	ASSERT_LT (0, total);

	// Names of the tables in the store
	auto const stored_tables = [&backend] () {
		std::vector<std::string> names;
		auto const transaction = backend.tx_begin_read ();
		for (auto it = backend.index_begin (transaction), end = backend.index_end (transaction); it != end; ++it)
		{
			names.push_back (nano::bytes_to_string (it->first));
		}
		return names;
	};

	for (auto failing = 1; failing <= total; ++failing)
	{
		// The import fails at one of those reads
		auto const wallet = wallets.create (nano::random_wallet_id ()).value ();
		auto const tables = stored_tables ();
		*reads = 0;
		backend.before_read = [reads, failing] () {
			if (++*reads == failing)
			{
				throw std::runtime_error ("read failed");
			}
		};
		ASSERT_EQ (nano::error_wallet::wallet_import_failed, wallet->import (json, "").error ()) << failing;
		backend.before_read = nullptr;

		// The store has the same tables as before
		ASSERT_EQ (tables, stored_tables ()) << failing;
	}
}
