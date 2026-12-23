#include <nano/crypto_lib/random_pool.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/formatting.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/threading.hpp>
#include <nano/lib/tomlconfig.hpp>
#include <nano/lib/utility.hpp>
#include <nano/lib/walletconfig.hpp>
#include <nano/lib/work_version.hpp>
#include <nano/node/cementing_set.hpp>
#include <nano/node/election.hpp>
#include <nano/node/network.hpp>
#include <nano/node/node.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/transport/traffic_type.hpp>
#include <nano/node/wallet.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/secure/ledger_set_cemented.hpp>
#include <nano/store/ledger/pending.hpp>
#include <nano/store/typed_iterator_templ.hpp>
#include <nano/wallet/wallet_value.hpp>
#include <nano/wallet/wallets_backend.hpp>

#include <boost/format.hpp>
#include <boost/property_tree/json_parser.hpp>

#include <algorithm>
#include <exception>
#include <future>
#include <system_error>
#include <tuple>
#include <type_traits>

template class nano::store::typed_iterator<nano::account, nano::wallet::wallet_value>;

namespace nano::wallet
{
/*
 * wallet_cipher
 */

wallet_cipher::wallet_cipher (wallet_store const & issuer, nano::raw_key wallet_key) :
	issuer{ &issuer },
	wallet_key{ wallet_key }
{
}

nano::raw_key wallet_cipher::encrypt (nano::raw_key const & plaintext, nano::uint128_union const & iv) const
{
	nano::raw_key result;
	result.encrypt (plaintext, wallet_key, iv);
	return result;
}

nano::raw_key wallet_cipher::decrypt (nano::uint256_union const & ciphertext, nano::uint128_union const & iv) const
{
	nano::raw_key result;
	result.decrypt (ciphertext, wallet_key, iv);
	return result;
}

nano::raw_key wallet_cipher::reseal (nano::raw_key const & new_password_key, nano::uint128_union const & iv) const
{
	nano::raw_key result;
	result.encrypt (wallet_key, new_password_key, iv);
	return result;
}

/*
 * wallet_store
 */

// Wallet version number
nano::account const wallet_store::version_special{};
// Random number used to salt private key encryption
nano::account const wallet_store::salt_special (1);
// Key used to encrypt wallet keys, encrypted itself by the user password
nano::account const wallet_store::wallet_key_special (2);
// Check value used to see if password is valid
nano::account const wallet_store::check_special (3);
// Representative account to be used if we open a new account
nano::account const wallet_store::representative_special (4);
// Wallet seed for deterministic key generation
nano::account const wallet_store::seed_special (5);
// Current key index for deterministic keys
nano::account const wallet_store::deterministic_index_special (6);
int const wallet_store::special_count (7);
std::string const wallet_store::default_password{ "" };
std::size_t const wallet_store::check_iv_index (0);
std::size_t const wallet_store::seed_iv_index (1);

wallet_store::wallet_store (nano::kdf & kdf_a, nano::wallet::write_transaction & transaction_a, nano::wallet::wallets_backend & backend_a, unsigned fanout_a, std::string const & wallet_a, std::string const & json_a) :
	password (0, fanout_a),
	wallet_key_mem (0, fanout_a),
	kdf (kdf_a),
	backend{ backend_a },
	table{ nano::wallet::wallet_table::open_or_create (backend_a, transaction_a, wallet_a) }
{
	try
	{
		release_assert (!backend.entry_exists (transaction_a, handle (transaction_a), version_special), "wallet already exists before import");
		boost::property_tree::ptree wallet_l;
		std::stringstream istream (json_a);
		try
		{
			boost::property_tree::read_json (istream, wallet_l);
		}
		catch (boost::property_tree::json_parser_error const &)
		{
			throw std::system_error (make_error_code (nano::error_wallet::wallet_import_failed), "Failed to parse wallet JSON");
		}
		for (auto i (wallet_l.begin ()), n (wallet_l.end ()); i != n; ++i)
		{
			nano::account key;
			if (key.decode_hex (i->first))
			{
				throw std::system_error (make_error_code (nano::error_wallet::wallet_import_failed), "Failed to decode wallet key hex");
			}
			nano::raw_key value;
			if (value.decode_hex (wallet_l.get<std::string> (i->first)))
			{
				throw std::system_error (make_error_code (nano::error_wallet::wallet_import_failed), "Failed to decode wallet value hex");
			}
			entry_put_raw (transaction_a, key, nano::wallet::wallet_value (value, 0));
		}
		bool missing = false;
		missing |= !backend.entry_exists (transaction_a, handle (transaction_a), version_special);
		missing |= !backend.entry_exists (transaction_a, handle (transaction_a), wallet_key_special);
		missing |= !backend.entry_exists (transaction_a, handle (transaction_a), salt_special);
		missing |= !backend.entry_exists (transaction_a, handle (transaction_a), check_special);
		missing |= !backend.entry_exists (transaction_a, handle (transaction_a), representative_special);
		if (missing)
		{
			throw std::system_error (make_error_code (nano::error_wallet::wallet_import_failed), "Wallet is missing required entries");
		}
		nano::raw_key key;
		key.clear ();
		password.value_set (key);
		key = entry_get_raw (transaction_a, wallet_store::wallet_key_special).key;
		wallet_key_mem.value_set (key);
		// A wallet with a password of its own stays locked until that password is entered
		std::ignore = attempt_password (transaction_a, default_password);
	}
	catch (...)
	{
		destroy (transaction_a);
		throw;
	}
}

wallet_store::wallet_store (nano::kdf & kdf_a, nano::wallet::write_transaction & transaction_a, nano::wallet::wallets_backend & backend_a, nano::account representative_a, unsigned fanout_a, std::string const & wallet_a) :
	password (0, fanout_a),
	wallet_key_mem (0, fanout_a),
	kdf (kdf_a),
	backend{ backend_a },
	table{ nano::wallet::wallet_table::open_or_create (backend_a, transaction_a, wallet_a) }
{
	try
	{
		if (!backend.entry_exists (transaction_a, handle (transaction_a), version_special))
		{
			version_put (transaction_a, version_current);
			nano::raw_key salt_l;
			random_pool::generate_block (salt_l.bytes.data (), salt_l.bytes.size ());
			entry_put_raw (transaction_a, wallet_store::salt_special, nano::wallet::wallet_value (salt_l, 0));
			// Wallet key is a fixed random key that encrypts all entries
			nano::raw_key wallet_key;
			random_pool::generate_block (wallet_key.bytes.data (), sizeof (wallet_key.bytes));
			auto password_l = derive_key (transaction_a, default_password);
			password.value_set (password_l);
			// Wallet key is encrypted by the user's password
			nano::raw_key encrypted;
			encrypted.encrypt (wallet_key, password_l, salt_l.owords[0]);
			entry_put_raw (transaction_a, wallet_store::wallet_key_special, nano::wallet::wallet_value (encrypted, 0));
			nano::raw_key wallet_key_enc;
			wallet_key_enc = encrypted;
			wallet_key_mem.value_set (wallet_key_enc);
			nano::raw_key zero;
			zero.clear ();
			nano::raw_key check;
			check.encrypt (zero, wallet_key, salt_l.owords[check_iv_index]);
			entry_put_raw (transaction_a, wallet_store::check_special, nano::wallet::wallet_value (check, 0));
			nano::raw_key rep;
			rep.bytes = representative_a.bytes;
			entry_put_raw (transaction_a, wallet_store::representative_special, nano::wallet::wallet_value (rep, 0));
			nano::raw_key seed;
			random_pool::generate_block (seed.bytes.data (), seed.bytes.size ());
			// The freshly generated wallet key needs no unlock to be known valid
			seed_set (transaction_a, nano::wallet::wallet_cipher{ *this, wallet_key }, seed);
			entry_put_raw (transaction_a, wallet_store::deterministic_index_special, nano::wallet::wallet_value (0, 0));
		}
		nano::raw_key key;
		key = entry_get_raw (transaction_a, wallet_store::wallet_key_special).key;
		wallet_key_mem.value_set (key);
		// A wallet with a password of its own stays locked until that password is entered
		std::ignore = attempt_password (transaction_a, default_password);
	}
	catch (...)
	{
		destroy (transaction_a);
		throw;
	}
}

auto wallet_store::tx_begin_read () const -> result<nano::wallet::read_transaction>
{
	return table->tx_begin_read ();
}

auto wallet_store::tx_begin_write () -> result<nano::wallet::write_transaction>
{
	return table->tx_begin_write ();
}

auto wallet_store::tx_begin_write (wallet_store & other) -> result<nano::wallet::write_transaction>
{
	return nano::wallet::wallet_table::tx_begin_write (*table, *other.table);
}

std::vector<nano::account> wallet_store::accounts (nano::wallet::transaction const & transaction) const
{
	std::vector<nano::account> result;
	for (auto i (begin (transaction)), n (end (transaction)); i != n; ++i)
	{
		nano::account const & account (i->first);
		result.push_back (account);
	}
	return result;
}

uint64_t wallet_store::account_count (nano::wallet::transaction const & transaction) const
{
	// The special slots share the table with the accounts, and a wallet imported from an old export may lack some of them
	uint64_t specials = 0;
	for (auto key = 0; key < special_count; ++key)
	{
		if (backend.entry_exists (transaction, handle (transaction), nano::account (key)))
		{
			++specials;
		}
	}
	return backend.entry_count (transaction, handle (transaction)) - specials;
}

nano::wallet::wallet_handle const & wallet_store::handle (nano::wallet::transaction const & transaction) const
{
	return table->handle_for (transaction);
}

bool wallet_store::close ()
{
	return table->close ();
}

void wallet_store::wait_closed ()
{
	table->wait_closed ();
}

bool wallet_store::is_open () const
{
	return table->is_open ();
}

void wallet_store::destroy (nano::wallet::write_transaction const & transaction)
{
	table->drop (transaction);
}

bool wallet_store::is_representative (nano::wallet::transaction const & transaction) const
{
	return exists (transaction, representative (transaction));
}

void wallet_store::representative_set (nano::wallet::write_transaction const & transaction, nano::account const & rep)
{
	nano::raw_key key;
	key.bytes = rep.bytes;
	entry_put_raw (transaction, wallet_store::representative_special, nano::wallet::wallet_value (key, 0));
}

nano::account wallet_store::representative (nano::wallet::transaction const & transaction) const
{
	nano::wallet::wallet_value value (entry_get_raw (transaction, wallet_store::representative_special));
	return reinterpret_cast<nano::account const &> (value.key);
}

namespace
{
	wallet_value make_adhoc_entry (wallet_cipher const & cipher, nano::public_key const & pub, nano::raw_key const & prv)
	{
		return { cipher.encrypt (prv, pub.owords[0]), 0 };
	}

	wallet_value make_watch_entry ()
	{
		return wallet_value (nano::raw_key (0), 0);
	}

	wallet_value make_deterministic_entry (uint32_t index)
	{
		// A deterministic entry is tagged by a marker carrying its account index in the low 32 bits
		uint64_t const marker = (uint64_t{ 1 } << 32) | index;
		return wallet_value (marker, 0);
	}
}

nano::public_key wallet_store::insert_adhoc (nano::wallet::write_transaction const & transaction, nano::wallet::wallet_cipher const & cipher, nano::raw_key const & prv)
{
	release_assert (cipher.issuer == this);
	nano::public_key pub (nano::pub_key (prv));
	entry_put_raw (transaction, pub, make_adhoc_entry (cipher, pub, prv));
	return pub;
}

auto wallet_store::insert_watch (nano::wallet::write_transaction const & transaction, nano::account const & pub) -> result<void>
{
	// Special entries hold wallet settings, not accounts
	if (!valid_public_key (pub))
	{
		return nano::error_wallet::bad_public_key;
	}

	// An entry the wallet already holds for the account, with a key or without, stays as it is
	if (!backend.entry_exists (transaction, handle (transaction), pub))
	{
		entry_put_raw (transaction, pub, make_watch_entry ());
	}
	return {};
}

auto wallet_store::erase (nano::wallet::write_transaction const & transaction, nano::account const & pub) -> result<void>
{
	// Special entries hold wallet settings, not accounts
	if (!valid_public_key (pub))
	{
		return nano::error_wallet::account_not_found;
	}

	auto const erased = backend.entry_del (transaction, handle (transaction), pub);
	if (erased)
	{
		// The wallet held the account
		return {};
	}
	else
	{
		// There was no entry to erase
		return nano::error_wallet::account_not_found;
	}
}

nano::wallet::wallet_value wallet_store::entry_get_raw (nano::wallet::transaction const & transaction, nano::account const & pub) const
{
	auto value = backend.entry_get (transaction, handle (transaction), pub);
	if (value)
	{
		return nano::wallet::wallet_value{ *value };
	}
	nano::wallet::wallet_value result;
	result.key.clear ();
	result.work = 0;
	return result;
}

void wallet_store::entry_put_raw (nano::wallet::write_transaction const & transaction, nano::account const & pub, nano::wallet::wallet_value const & entry)
{
	backend.entry_put (transaction, handle (transaction), pub, entry);
}

auto wallet_store::entry_get (nano::wallet::transaction const & transaction, nano::account const & pub) const -> result<value>
{
	// Special entries hold wallet settings, not accounts
	if (!valid_public_key (pub))
	{
		return nano::error_wallet::account_not_found;
	}

	auto const stored = backend.entry_get (transaction, handle (transaction), pub);
	if (!stored)
	{
		return nano::error_wallet::account_not_found;
	}
	return value{ stored.value () };
}

auto wallet_store::entry_put_signing (nano::wallet::write_transaction const & transaction, nano::wallet::wallet_cipher const & cipher, nano::account const & pub, nano::wallet::wallet_value const & entry) -> put_outcome
{
	auto const existing = fetch (transaction, cipher, pub);
	if (existing)
	{
		// An entry that already signs keeps its derivation type and cached work
		return put_outcome::kept;
	}
	else
	{
		// A missing, watch-only or unusable entry is replaced
		entry_put_raw (transaction, pub, entry);
		return put_outcome::written;
	}
}

nano::wallet::key_type wallet_store::key_type (nano::wallet::wallet_value const & entry) const
{
	auto number (entry.key.number ());
	nano::wallet::key_type result;
	if (number == 0)
	{
		result = key_type::watch;
	}
	else if (number > std::numeric_limits<uint64_t>::max ())
	{
		result = key_type::adhoc;
	}
	else
	{
		if ((number >> 32).convert_to<uint32_t> () == 1)
		{
			result = key_type::deterministic;
		}
		else
		{
			result = key_type::unknown;
		}
	}
	return result;
}

auto wallet_store::fetch (nano::wallet::transaction const & transaction, nano::account const & pub) const -> result<nano::raw_key>
{
	auto cipher = unlock (transaction);
	if (!cipher)
	{
		return nano::error_wallet::wallet_locked;
	}
	return fetch (transaction, cipher.value (), pub);
}

auto wallet_store::fetch (nano::wallet::transaction const & transaction, nano::wallet::wallet_cipher const & cipher, nano::account const & pub) const -> result<nano::raw_key>
{
	release_assert (cipher.issuer == this);
	auto const held = entry_get (transaction, pub);
	if (!held)
	{
		return held.error ();
	}
	auto const & entry = held.value ();

	nano::raw_key prv;
	switch (key_type (entry))
	{
		case key_type::watch:
		{
			return nano::error_wallet::account_watch_only;
		}
		case key_type::deterministic:
		{
			// A seed entry holds the index its key is derived at
			auto seed_l = seed_decrypt (transaction, cipher);
			auto index = static_cast<uint32_t> (entry.key.number () & static_cast<uint32_t> (-1));
			prv = nano::deterministic_key (seed_l, index);
			break;
		}
		case key_type::adhoc:
		{
			// An imported key is stored encrypted under the wallet key
			prv = cipher.decrypt (entry.key, pub.owords[0]);
			break;
		}
		default:
		{
			// Key data of no known type
			return nano::error_wallet::bad_private_key;
		}
	}

	// Verify the key
	nano::public_key compare = nano::pub_key (prv);
	if (pub != compare)
	{
		return nano::error_wallet::bad_private_key;
	}

	return prv;
}

bool wallet_store::valid_public_key (nano::public_key const & pub) const
{
	return pub.number () >= special_count;
}

bool wallet_store::exists (nano::wallet::transaction const & transaction, nano::account const & pub) const
{
	return valid_public_key (pub) && find (transaction, pub) != end (transaction);
}

void wallet_store::serialize_json (nano::wallet::transaction const & transaction, std::string & json) const
{
	serialize_json (entries (transaction), json);
}

void wallet_store::serialize_json (std::deque<entry> const & entries, std::string & json)
{
	boost::property_tree::ptree tree;

	for (auto const & [account, stored] : entries)
	{
		tree.put (account.to_string (), stored.key.to_string ());
	}

	std::stringstream ostream;
	boost::property_tree::write_json (ostream, tree);
	json = ostream.str ();
}

void wallet_store::write_backup (std::string const & json, std::filesystem::path const & path)
{
	std::ofstream backup_file;
	backup_file.open (path.string ());
	if (!backup_file.fail ())
	{
		// Set permissions to 600
		boost::system::error_code ec;
		nano::set_secure_perm_file (path, ec);

		backup_file << json;
	}
}

auto wallet_store::move (nano::wallet::write_transaction const & transaction, wallet_store & other, std::vector<nano::public_key> const & keys) -> result<void>
{
	// Unlock both stores once so a concurrent password change cannot interrupt the transfer midway
	auto cipher = unlock (transaction);
	auto other_cipher = other.unlock (transaction);
	if (!cipher || !other_cipher)
	{
		return nano::error_wallet::wallet_locked;
	}

	bool const same_wallet = handle (transaction) == other.handle (transaction);
	// Prepare the encrypted destination entries before changing either wallet
	std::unordered_map<nano::public_key, wallet_value> entries;
	for (auto const & account : keys)
	{
		auto prv = other.fetch (transaction, other_cipher.value (), account);
		if (!prv)
		{
			return prv.error ();
		}
		if (!same_wallet)
		{
			entries.emplace (account, make_adhoc_entry (cipher.value (), account, prv.value ()));
		}
	}
	for (auto const & [account, entry] : entries)
	{
		entry_put_signing (transaction, cipher.value (), account, entry);
		// The source entry was read in this transaction, so it is there to erase
		[[maybe_unused]] auto const erased = other.erase (transaction, account);
		debug_assert (erased);
	}
	return {};
}

auto wallet_store::import (nano::wallet::write_transaction const & transaction, wallet_store & other) -> result<void>
{
	// Unlock both stores once so a concurrent password change cannot interrupt the transfer midway
	auto cipher = unlock (transaction);
	auto other_cipher = other.unlock (transaction);
	if (!cipher || !other_cipher)
	{
		return nano::error_wallet::wallet_locked;
	}

	// Stays a success unless an entry cannot be read
	result<void> imported;
	for (auto i (other.begin (transaction)), n (other.end (transaction)); i != n; ++i)
	{
		auto const & [account, entry] = *i;
		if (key_type (entry) == key_type::watch)
		{
			// The account is one of the source's accounts, so it is no special entry
			[[maybe_unused]] auto const watched = insert_watch (transaction, account);
			debug_assert (watched);
		}
		else if (auto prv = other.fetch (transaction, other_cipher.value (), account))
		{
			entry_put_signing (transaction, cipher.value (), account, make_adhoc_entry (cipher.value (), account, prv.value ()));
		}
		else
		{
			imported = prv.error ();
			continue;
		}

		// The source entry was read in this transaction, so it is there to erase
		[[maybe_unused]] auto const erased = other.erase (transaction, account);
		debug_assert (erased);
	}
	return imported;
}

auto wallet_store::work_get (nano::wallet::transaction const & transaction, nano::public_key const & pub) const -> result<uint64_t>
{
	auto const held = entry_get (transaction, pub);
	if (!held)
	{
		return held.error ();
	}
	return held.value ().work;
}

auto wallet_store::work_put (nano::wallet::write_transaction const & transaction, nano::public_key const & pub, uint64_t work) -> result<void>
{
	auto const held = entry_get (transaction, pub);
	if (!held)
	{
		return held.error ();
	}

	// Work is cached for the account's next block, which a watch-only account cannot sign
	auto entry = held.value ();
	if (key_type (entry) == key_type::watch)
	{
		return nano::error_wallet::account_watch_only;
	}

	entry.work = work;
	entry_put_raw (transaction, pub, entry);
	return {};
}

unsigned wallet_store::version (nano::wallet::transaction const & transaction) const
{
	nano::wallet::wallet_value value (entry_get_raw (transaction, wallet_store::version_special));
	auto entry (value.key);
	auto result (static_cast<unsigned> (entry.bytes[31]));
	return result;
}

void wallet_store::version_put (nano::wallet::write_transaction const & transaction, unsigned version)
{
	nano::raw_key entry (version);
	entry_put_raw (transaction, wallet_store::version_special, nano::wallet::wallet_value (entry, 0));
}

nano::uint256_union wallet_store::check_value_get (nano::wallet::transaction const & transaction) const
{
	auto value = entry_get_raw (transaction, wallet_store::check_special);
	return value.key;
}

nano::uint256_union wallet_store::salt_get (nano::wallet::transaction const & transaction) const
{
	auto value = entry_get_raw (transaction, wallet_store::salt_special);
	return value.key;
}

std::optional<wallet_cipher> wallet_store::unlock (nano::wallet::transaction const & transaction) const
{
	// The live password decrypts the wallet key, a wrong one gives a wrong key
	auto const wallet_key_l = wallet_key_decrypt (transaction);
	// Only the right wallet key encrypts zero to the stored check value
	nano::raw_key zero{};
	zero.clear ();
	nano::uint256_union check_l{};
	check_l.encrypt (zero, wallet_key_l, salt_get (transaction).owords[check_iv_index]);
	if (check_value_get (transaction) != check_l)
	{
		return std::nullopt;
	}
	return wallet_cipher{ *this, wallet_key_l };
}

nano::raw_key wallet_store::wallet_key_decrypt (nano::wallet::transaction const & transaction) const
{
	nano::lock_guard<std::recursive_mutex> lock{ mutex };
	nano::raw_key wallet_l;
	wallet_key_mem.value (wallet_l);
	nano::raw_key password_l;
	password.value (password_l);
	nano::raw_key result;
	result.decrypt (wallet_l, password_l, salt_get (transaction).owords[0]);
	return result;
}

nano::raw_key wallet_store::seed (nano::wallet::transaction const & transaction, nano::wallet::wallet_cipher const & cipher) const
{
	release_assert (cipher.issuer == this);
	return seed_decrypt (transaction, cipher);
}

nano::raw_key wallet_store::seed_decrypt (nano::wallet::transaction const & transaction, nano::wallet::wallet_cipher const & cipher) const
{
	auto encrypted_seed = entry_get_raw (transaction, wallet_store::seed_special).key;
	return cipher.decrypt (encrypted_seed, salt_get (transaction).owords[seed_iv_index]);
}

void wallet_store::seed_set (nano::wallet::write_transaction const & transaction, nano::wallet::wallet_cipher const & cipher, nano::raw_key const & seed)
{
	release_assert (cipher.issuer == this);
	auto ciphertext = cipher.encrypt (seed, salt_get (transaction).owords[seed_iv_index]);
	entry_put_raw (transaction, wallet_store::seed_special, nano::wallet::wallet_value (ciphertext, 0));
	deterministic_clear (transaction);
}

nano::public_key wallet_store::insert_deterministic (nano::wallet::write_transaction const & transaction, nano::wallet::wallet_cipher const & cipher)
{
	release_assert (cipher.issuer == this);
	auto index (deterministic_index_get (transaction));
	// Accounts at or above the cursor that already sign are skipped, a watch-only or unusable entry gets its seed key instead
	auto inserted = insert_deterministic (transaction, cipher, index);
	while (inserted.outcome == put_outcome::kept)
	{
		++index;
		inserted = insert_deterministic (transaction, cipher, index);
	}
	deterministic_index_set (transaction, index + 1);
	return inserted.account;
}

// Random access counterpart of the allocating overload above: the cursor stays put, otherwise inserting a high index would strand every account below it
auto wallet_store::insert_deterministic (nano::wallet::write_transaction const & transaction, nano::wallet::wallet_cipher const & cipher, uint32_t const index) -> insert_deterministic_result
{
	release_assert (cipher.issuer == this);
	auto const account = nano::pub_key (deterministic_key (transaction, cipher, index));
	auto const entry_outcome = entry_put_signing (transaction, cipher, account, make_deterministic_entry (index));
	return { account, entry_outcome };
}

nano::public_key wallet_store::deterministic_restore (nano::wallet::write_transaction const & transaction, nano::wallet::wallet_cipher const & cipher, uint32_t index)
{
	auto const inserted = insert_deterministic (transaction, cipher, index);
	deterministic_index_set (transaction, index + 1);
	return inserted.account;
}

nano::raw_key wallet_store::deterministic_key (nano::wallet::transaction const & transaction, nano::wallet::wallet_cipher const & cipher, uint32_t index) const
{
	release_assert (cipher.issuer == this);
	auto wallet_seed = seed_decrypt (transaction, cipher);
	return nano::deterministic_key (wallet_seed, index);
}

uint32_t wallet_store::deterministic_index_get (nano::wallet::transaction const & transaction) const
{
	nano::wallet::wallet_value value (entry_get_raw (transaction, wallet_store::deterministic_index_special));
	return static_cast<uint32_t> (value.key.number () & static_cast<uint32_t> (-1));
}

void wallet_store::deterministic_index_set (nano::wallet::write_transaction const & transaction, uint32_t index)
{
	nano::raw_key index_l (index);
	nano::wallet::wallet_value value (index_l, 0);
	entry_put_raw (transaction, wallet_store::deterministic_index_special, value);
}

void wallet_store::deterministic_clear (nano::wallet::write_transaction const & transaction)
{
	for (auto i (begin (transaction)), n (end (transaction)); i != n;)
	{
		switch (key_type (nano::wallet::wallet_value (i->second)))
		{
			case key_type::deterministic:
			{
				auto const & key (i->first);
				// The entry was read from the wallet just now, so it is there to erase
				[[maybe_unused]] auto const erased = erase (transaction, key);
				debug_assert (erased);
				i = begin (transaction, key);
				break;
			}
			default:
			{
				++i;
				break;
			}
		}
	}
	deterministic_index_set (transaction, 0);
}

bool wallet_store::valid_password (nano::wallet::transaction const & transaction) const
{
	return unlock (transaction).has_value ();
}

auto wallet_store::attempt_password (nano::wallet::transaction const & transaction, std::string const & candidate) -> result<void>
{
	return attempt_password (transaction, derive_key (transaction, candidate));
}

auto wallet_store::attempt_password (nano::wallet::transaction const & transaction, nano::raw_key const & password_key) -> result<void>
{
	bool unlocked = false;
	{
		nano::lock_guard<std::recursive_mutex> lock{ mutex };
		password.value_set (password_key);
		unlocked = valid_password (transaction);
	}
	if (unlocked)
	{
		// Only the current wallet format is supported
		switch (version (transaction))
		{
			case version_4:
				break;
			default:
				debug_assert (false);
		}
		return {};
	}
	else
	{
		// The wrong password stays the one the wallet is tried with, which keeps it locked
		return nano::error_wallet::invalid_password;
	}
}

bool wallet_store::unlocked_with (nano::wallet::transaction const & transaction, std::string const & password) const
{
	// Derived before taking the mutex, the kdf is slow
	auto const password_key = derive_key (transaction, password);
	return unlocked_with (transaction, password_key);
}

bool wallet_store::unlocked_with (nano::wallet::transaction const & transaction, nano::raw_key const & password_key) const
{
	nano::lock_guard<std::recursive_mutex> lock{ mutex };
	nano::raw_key live;
	password.value (live);
	// A failed attempt leaves its key as the live password, so a match alone does not mean unlocked
	return live == password_key && valid_password (transaction);
}

void wallet_store::password_clear ()
{
	// Take the store mutex so the clear cannot be overwritten by an in-flight rekey or attempt_password
	nano::lock_guard<std::recursive_mutex> lock{ mutex };
	nano::raw_key empty;
	empty.clear ();
	password.value_set (empty);
}

auto wallet_store::rekey (nano::wallet::write_transaction const & transaction, nano::raw_key const & new_password_key) -> result<void>
{
	nano::lock_guard<std::recursive_mutex> lock{ mutex };
	auto cipher = unlock (transaction);
	if (!cipher)
	{
		return nano::error_wallet::wallet_locked;
	}
	// The entries stay encrypted under the same wallet key, only its sealed copy changes
	auto encrypted = cipher.value ().reseal (new_password_key, salt_get (transaction).owords[0]);
	// The wallet stays unlocked, now with the new password
	password.value_set (new_password_key);
	wallet_key_mem.value_set (encrypted);
	entry_put_raw (transaction, wallet_store::wallet_key_special, nano::wallet::wallet_value (encrypted, 0));
	return {};
}

nano::raw_key wallet_store::derive_key (nano::wallet::transaction const & transaction, std::string const & password) const
{
	return derive_key (salt_get (transaction), password);
}

nano::raw_key wallet_store::derive_key (nano::uint256_union const & salt, std::string const & password) const
{
	nano::raw_key result;
	kdf.phs (result, password, salt);
	return result;
}

auto wallet_store::begin (nano::wallet::transaction const & txn) const -> iterator
{
	return iterator{ backend.entries_begin (txn, handle (txn), nano::account{ special_count }) };
}

auto wallet_store::begin (nano::wallet::transaction const & txn, nano::account const & key) const -> iterator
{
	return iterator{ backend.entries_begin (txn, handle (txn), key) };
}

auto wallet_store::end (nano::wallet::transaction const & txn) const -> iterator
{
	return iterator{ backend.entries_end (txn, handle (txn)) };
}

auto wallet_store::find (nano::wallet::transaction const & txn, nano::account const & key) const -> iterator
{
	auto it = begin (txn, key);
	auto end_it = end (txn);
	if (it == end_it)
	{
		return end_it;
	}
	if (it->first == key)
	{
		return it;
	}
	return end_it;
}

auto wallet_store::entries (nano::wallet::transaction const & transaction) const -> std::deque<entry>
{
	std::deque<entry> copied;

	// Iterates from account 0, so that the special entries are copied too
	for (iterator i{ backend.entries_begin (transaction, handle (transaction)) }, n{ backend.entries_end (transaction, handle (transaction)) }; i != n; ++i)
	{
		copied.emplace_back (i->first, i->second);
	}

	return copied;
}

/*
 * wallet
 */

wallet::wallet (nano::wallet::write_transaction & transaction_a, nano::wallet::wallets & wallets_a, std::string const & wallet_a) :
	lock_observer ([] (bool, bool) {}),
	store (wallets_a.kdf, transaction_a, wallets_a.backend, wallets_a.config.random_representative (), wallets_a.config.password_fanout, wallet_a),
	wallets (wallets_a),
	logger (wallets_a.logger)
{
}

wallet::wallet (nano::wallet::write_transaction & transaction_a, nano::wallet::wallets & wallets_a, std::string const & wallet_a, std::string const & json) :
	lock_observer ([] (bool, bool) {}),
	store (wallets_a.kdf, transaction_a, wallets_a.backend, wallets_a.config.password_fanout, wallet_a, json),
	wallets (wallets_a),
	logger (wallets_a.logger)
{
}

auto wallet::tx_begin_read () const -> result<nano::wallet::read_transaction>
{
	return store.tx_begin_read ();
}

auto wallet::tx_begin_write () -> result<nano::wallet::write_transaction>
{
	return store.tx_begin_write ();
}

void wallet::enter_initial_password ()
{
	nano::raw_key password_l;
	store.password.value (password_l);
	if (password_l.is_zero ())
	{
		std::ignore = enter_password_impl (wallet_store::default_password);
	}
}

auto wallet::enter_password (std::string const & password) -> result<void>
{
	auto const entered = enter_password_impl (password);
	// Refresh even on failure: a failed attempt overwrites the password and locks the wallet, so cached rep keys must not outlive it
	wallets.refresh_rep_keys_cache ();
	return entered;
}

auto wallet::derive_key (std::string const & password) const -> result<nano::raw_key>
{
	nano::uint256_union salt;
	{
		auto const wallet_txn = tx_begin_read ();
		if (!wallet_txn)
		{
			return wallet_txn.error ();
		}
		salt = store.salt_get (wallet_txn.value ());
	}
	// The salt of a wallet never changes
	return store.derive_key (salt, password);
}

auto wallet::enter_password_impl (std::string const & password) -> result<void>
{
	nano::lock_guard<nano::mutex> password_lock{ password_mutex };

	auto const password_key = derive_key (password);
	if (!password_key)
	{
		return password_key.error ();
	}

	result<void> entered;
	{
		// The password the wallet is tried with is only kept in memory, so this needs no write transaction
		auto const wallet_txn = tx_begin_read ();
		if (!wallet_txn)
		{
			return wallet_txn.error ();
		}
		entered = store.attempt_password (wallet_txn.value (), password_key.value ());
	}

	if (entered)
	{
		logger.info (nano::log::type::wallet, "Wallet unlocked");

		auto this_l = shared_from_this ();
		wallets.queue_action (wallets::high_priority, this_l, [this_l] (wallet & wallet) {
			// Wallets must survive node lifetime
			// The search is refused if the wallet is locked again by then
			std::ignore = this_l->search_receivable ();
		});
	}
	else
	{
		logger.warn (nano::log::type::wallet, "Invalid password, wallet locked");
	}
	lock_observer (!entered, password.empty ());
	return entered;
}

nano::public_key wallet::insert_deterministic_impl (nano::wallet::write_transaction const & transaction, nano::wallet::wallet_cipher const & cipher, next_work next)
{
	auto key = store.insert_deterministic (transaction, cipher);

	logger.info (nano::log::type::wallet, "Deterministically inserted new account: {}", key.to_account ());

	if (next == next_work::precache)
	{
		work_ensure (key);
	}

	return key;
}

nano::public_key wallet::insert_deterministic_impl (nano::wallet::write_transaction const & transaction, nano::wallet::wallet_cipher const & cipher, uint32_t index, next_work next)
{
	auto const inserted = store.insert_deterministic (transaction, cipher, index);

	if (inserted.outcome == wallet_store::put_outcome::written)
	{
		logger.info (nano::log::type::wallet, "Deterministically inserted new account: {} with index: {}", inserted.account.to_account (), index);
	}
	else
	{
		logger.info (nano::log::type::wallet, "Account already in wallet: {} with index: {}", inserted.account.to_account (), index);
	}

	if (next == next_work::precache)
	{
		work_ensure (inserted.account);
	}

	return inserted.account;
}

bool wallet::register_representative (nano::account const & account)
{
	// Runs after the insert committed, a reps scan snapshot taken before the commit would otherwise rebuild the index without the account
	if (wallets.check_rep (account))
	{
		logger.info (nano::log::type::wallet, "Account qualifies as a representative: {}", account.to_account ());

		// Adds the account to this wallet's representative set, which the key cache rebuild walks to fetch keys
		representatives.lock ()->insert (account);

		// The signer votes from the key cache, not the representatives set, so the refresh lets the account vote before the next reps scan
		wallets.refresh_rep_keys_cache ();

		return true; // New representative registered
	}
	return false; // Not a representative
}

auto wallet::insert_deterministic (uint32_t index, next_work next) -> result<nano::public_key>
{
	auto wallet_txn = tx_begin_write ();
	if (!wallet_txn)
	{
		return wallet_txn.error ();
	}

	auto cipher = store.unlock (wallet_txn.value ());
	if (!cipher)
	{
		return nano::error_wallet::wallet_locked;
	}

	auto account = insert_deterministic_impl (wallet_txn.value (), cipher.value (), index, next);

	// Makes sure that the representatives container will be in sync with any added keys
	wallet_txn.value ().commit ();

	// Registers the account as a local representative if it has voting weight
	register_representative (account);

	return account;
}

auto wallet::insert_deterministic (next_work next) -> result<nano::public_key>
{
	auto wallet_txn = tx_begin_write ();
	if (!wallet_txn)
	{
		return wallet_txn.error ();
	}

	auto cipher = store.unlock (wallet_txn.value ());
	if (!cipher)
	{
		return nano::error_wallet::wallet_locked;
	}

	auto account = insert_deterministic_impl (wallet_txn.value (), cipher.value (), next);

	// Makes sure that the representatives container will be in sync with any added keys
	wallet_txn.value ().commit ();

	// Registers the account as a local representative if it has voting weight
	register_representative (account);

	return account;
}

auto wallet::insert_adhoc (nano::raw_key const & prv, next_work next) -> result<nano::public_key>
{
	auto wallet_txn = tx_begin_write ();
	if (!wallet_txn)
	{
		return wallet_txn.error ();
	}

	auto cipher = store.unlock (wallet_txn.value ());
	if (!cipher)
	{
		return nano::error_wallet::wallet_locked;
	}

	auto key = store.insert_adhoc (wallet_txn.value (), cipher.value (), prv);

	logger.info (nano::log::type::wallet, "Ad-hoc inserted new account: {}", key.to_account ());

	if (next == next_work::precache)
	{
		work_ensure (key);
	}

	// Makes sure that the representatives container will be in sync with any added keys
	wallet_txn.value ().commit ();

	// Registers the account as a local representative if it has voting weight
	register_representative (key);

	return key;
}

auto wallet::insert_watch (nano::public_key const & pub) -> result<void>
{
	auto const wallet_txn = tx_begin_write ();
	if (!wallet_txn)
	{
		return wallet_txn.error ();
	}
	return store.insert_watch (wallet_txn.value (), pub);
}

auto wallet::insert_watch_accounts (std::vector<nano::account> const & accounts) -> result<void>
{
	auto const wallet_txn = tx_begin_write ();
	if (!wallet_txn)
	{
		return wallet_txn.error ();
	}

	if (!store.valid_password (wallet_txn.value ()))
	{
		return nano::error_wallet::wallet_locked;
	}
	// Checked for the whole batch first, so that either every account is added or none
	if (std::any_of (accounts.begin (), accounts.end (), [this] (auto const & account) { return !store.valid_public_key (account); }))
	{
		return nano::error_wallet::bad_public_key;
	}
	for (auto const & account : accounts)
	{
		[[maybe_unused]] auto const watched = store.insert_watch (wallet_txn.value (), account);
		debug_assert (watched);
	}
	return {};
}

bool wallet::exists (nano::public_key const & pub)
{
	auto const wallet_txn = tx_begin_read ();
	if (!wallet_txn)
	{
		return false;
	}
	return store.exists (wallet_txn.value (), pub);
}

auto wallet::import (std::string const & json, std::string const & password) -> result<void>
{
	auto wallet_txn = tx_begin_write ();
	if (!wallet_txn)
	{
		return wallet_txn.error ();
	}

	nano::uint256_union id;
	random_pool::generate_block (id.bytes.data (), id.bytes.size ());
	auto reason = nano::error_wallet::wallet_import_failed;
	try
	{
		// The export is opened as a wallet of its own for as long as its entries are taken over
		auto temp = std::make_unique<wallet_store> (wallets.kdf, wallet_txn.value (), wallets.backend, 1, id.to_string (), json);
		auto imported = temp->attempt_password (wallet_txn.value (), password);
		if (imported)
		{
			imported = store.import (wallet_txn.value (), *temp);
		}
		temp->destroy (wallet_txn.value ());
		return imported;
	}
	catch (std::exception const & ex)
	{
		logger.error (nano::log::type::wallet, "Failed to import wallet: {}", ex.what ());
		reason = to_error_wallet (ex, reason);
	}
	return reason;
}

void wallet::serialize_json (std::string & json)
{
	// Formatted from a copy, so that a large wallet does not keep its read transaction open for as long as that takes
	auto const exported = entries ();
	if (exported)
	{
		wallet_store::serialize_json (exported.value (), json);
	}
}

void wallet::write_backup (std::filesystem::path const & path)
{
	// Formatted and written from a copy, so that a large wallet does not keep its read transaction open for as long as that takes
	auto const exported = entries ();
	if (exported)
	{
		std::string json;
		wallet_store::serialize_json (exported.value (), json);
		wallet_store::write_backup (json, path);
	}
}

auto wallet::receive_action (receive_params params, next_work next) -> result<std::shared_ptr<nano::block>>
{
	std::shared_ptr<nano::block> block;
	nano::block_details details;
	details.is_receive = true;
	{
		auto const wallet_txn = tx_begin_read ();
		if (!wallet_txn)
		{
			return wallet_txn.error ();
		}

		if (params.amount < wallets.get_receive_minimum ().number ())
		{
			// Someone sent us something below the threshold of receiving
			logger.warn (nano::log::type::wallet, "Not receiving block: {} due to minimum receive threshold", params.send_hash);
			return nano::error_wallet::amount_below_minimum;
		}

		auto ledger_txn = wallets.ledger.tx_begin_read ();

		// The key the block is signed with, which a locked wallet does not give out
		auto prv_result = store.fetch (wallet_txn.value (), params.account);
		if (!prv_result)
		{
			logger.warn (nano::log::type::wallet, "Unable to receive block: {} to account: {} ({})",
			params.send_hash,
			params.account,
			make_error_code (prv_result.error ()).message ());
			return prv_result.error ();
		}

		if (!wallets.ledger.any.block_exists_or_pruned (ledger_txn, params.send_hash))
		{
			// Ledger doesn't have this block anymore
			logger.warn (nano::log::type::wallet, "Not receiving block: {}, block no longer exists or pruned", params.send_hash);
			return nano::error_wallet::block_not_found;
		}

		auto pending_info = wallets.ledger.any.pending_get (ledger_txn, nano::pending_key (params.account, params.send_hash));
		if (!pending_info)
		{
			// Ledger doesn't have this marked as available to receive anymore
			logger.warn (nano::log::type::wallet, "Not receiving block: {}, block already received", params.send_hash);
			return nano::error_wallet::block_not_receivable;
		}

		logger.info (nano::log::type::wallet, "Receiving block: {} from account: {}, amount: {} raw",
		params.send_hash,
		params.account,
		nano::log::as_raw_nano (pending_info->amount));

		auto const work = work_or_cached (wallet_txn.value (), params.account, params.work);
		auto info = wallets.ledger.any.account_get (ledger_txn, params.account);
		if (info)
		{
			// The receive goes on the account's frontier and keeps its representative
			block = std::make_shared<nano::state_block> (params.account, info->head, info->representative, info->balance.number () + pending_info->amount.number (), params.send_hash, prv_result.value (), params.account, work);
			details.epoch = std::max (info->epoch (), pending_info->epoch);
		}
		else
		{
			// The receive opens the account, with the representative given for new accounts
			block = std::make_shared<nano::state_block> (params.account, 0, params.representative, pending_info->amount, reinterpret_cast<nano::link const &> (params.send_hash), prv_result.value (), params.account, work);
			details.epoch = pending_info->epoch;
		}
	}

	return submit_block (block, params.account, next, details);
}

auto wallet::change_action (change_params params, next_work next) -> result<std::shared_ptr<nano::block>>
{
	std::shared_ptr<nano::block> block;
	nano::block_details details;
	{
		auto const wallet_txn = tx_begin_read ();
		if (!wallet_txn)
		{
			return wallet_txn.error ();
		}

		auto ledger_txn = wallets.ledger.tx_begin_read ();

		// The key the block is signed with, which a locked wallet does not give out
		auto prv_result = store.fetch (wallet_txn.value (), params.account);
		if (!prv_result)
		{
			logger.warn (nano::log::type::wallet, "Changing representative for account: {} failed ({})", params.account, make_error_code (prv_result.error ()).message ());
			return prv_result.error ();
		}

		// The block goes on the account's frontier, which an account without blocks does not have
		auto info = wallets.ledger.any.account_get (ledger_txn, params.account);
		if (!info)
		{
			logger.warn (nano::log::type::wallet, "Changing representative for account: {} failed, account has no blocks", params.account);
			return nano::error_wallet::account_not_opened;
		}

		logger.info (nano::log::type::wallet, "Changing representative for account: {} to: {}",
		params.account,
		params.representative);

		auto const work = work_or_cached (wallet_txn.value (), params.account, params.work);
		// The change keeps the balance and only replaces the representative
		block = std::make_shared<nano::state_block> (params.account, info->head, params.representative, info->balance, 0, prv_result.value (), params.account, work);
		details.epoch = info->epoch ();
	}

	return submit_block (block, params.account, next, details);
}

auto wallet::send_action (send_params params, next_work next, std::optional<std::string> const & id) -> result<send_result>
{
	// What there is to complete: a new block, or nothing when the send was made earlier under the same id
	struct prepared_send
	{
		std::shared_ptr<nano::block> block; // The new block, or the earlier one unless it has been pruned
		nano::block_hash earlier{ 0 }; // Hash of the send made earlier, zero for a new block
		nano::block_details details;
	};

	auto prepare_send = [this, &wallets = this->wallets, &store = this->store, &params, &id] (auto const & wallet_txn) -> result<prepared_send> {
		auto ledger_txn = wallets.ledger.tx_begin_read ();
		nano::block_details details;
		details.is_send = true;

		// The key the block is signed with, which a locked wallet does not give out
		auto prv_result = store.fetch (wallet_txn, params.source);
		if (!prv_result)
		{
			logger.warn (nano::log::type::wallet, "Unable to send from account: {} ({})", params.source, make_error_code (prv_result.error ()).message ());
			return prv_result.error ();
		}

		// The block goes on the account's frontier, which an account without blocks does not have
		auto balance (wallets.ledger.any.account_balance (ledger_txn, params.source));
		if (!balance)
		{
			logger.warn (nano::log::type::wallet, "Insufficient balance for send from: {}, required: {} raw, available: unknown",
			params.source,
			nano::log::as_raw_nano (params.amount));
			return nano::error_wallet::account_not_opened;
		}

		// The send already made under the id is returned instead of a new one, unless the ledger has lost its block
		if (id)
		{
			auto existing_value = wallets.backend.send_action_id_get (wallet_txn, *id);
			if (existing_value)
			{
				auto existing_hash = static_cast<nano::block_hash> (*existing_value);
				auto existing = wallets.ledger.any.block_get (ledger_txn, existing_hash);
				if (existing != nullptr)
				{
					logger.warn (nano::log::type::wallet, "Block already exists for send action with id: {}, existing hash: {}",
					id.value (),
					existing_hash);

					wallets.network.flood_block (existing, nano::transport::traffic_type::block_broadcast_initial);
					return prepared_send{ existing, existing_hash, details };
				}
				else if (wallets.ledger.any.block_pruned (ledger_txn, existing_hash))
				{
					return prepared_send{ nullptr, existing_hash, details };
				}
				else
				{
					logger.warn (nano::log::type::wallet, "Block was not found in ledger for send action with id: {}, hash: {}",
					id.value (),
					existing_hash);
				}
			}
		}

		// Checked after the id, a send made earlier stands whatever the account holds now
		if (balance.value ().number () < params.amount)
		{
			logger.warn (nano::log::type::wallet, "Insufficient balance for send from: {}, required: {} raw, available: {} raw",
			params.source,
			nano::log::as_raw_nano (params.amount),
			nano::log::as_raw_nano (balance.value ()));
			return nano::error_wallet::insufficient_balance;
		}

		logger.info (nano::log::type::wallet, "Sending from account: {} to: {}, amount: {} raw",
		params.source,
		params.destination,
		nano::log::as_raw_nano (params.amount));

		auto info = wallets.ledger.any.account_get (ledger_txn, params.source);
		release_assert (info, "could not find account info for account in wallet send_action", params.source.to_account ());
		auto const work = work_or_cached (wallet_txn, params.source, params.work);
		std::shared_ptr<nano::block> block = std::make_shared<nano::state_block> (params.source, info->head, info->representative, balance.value ().number () - params.amount, params.destination, prv_result.value (), params.source, work);
		details.epoch = info->epoch ();
		if (id)
		{
			// `id` being set implies the caller passed a write transaction (see below)
			// `if constexpr` keeps the put out of the read-txn instantiation of this lambda
			if constexpr (std::is_same_v<std::decay_t<decltype (wallet_txn)>, nano::wallet::write_transaction>)
			{
				if (!wallets.backend.send_action_id_put (wallet_txn, *id, block->hash ()))
				{
					return nano::error_wallet::send_id_rejected;
				}
			}
			else
			{
				release_assert (false, "send_action with id requires a write transaction");
			}
		}
		return prepared_send{ block, nano::block_hash{ 0 }, details };
	};

	result<prepared_send> prepared;
	{
		if (id)
		{
			// Recording the id is a write
			auto const wallet_txn = tx_begin_write ();
			if (!wallet_txn)
			{
				return wallet_txn.error ();
			}

			prepared = prepare_send (wallet_txn.value ());
		}
		else
		{
			auto const wallet_txn = tx_begin_read ();
			if (!wallet_txn)
			{
				return wallet_txn.error ();
			}

			prepared = prepare_send (wallet_txn.value ());
		}
	}
	if (!prepared)
	{
		return prepared.error ();
	}
	auto const & [block, earlier, details] = prepared.value ();

	// The send made earlier under the id needs nothing more
	if (!earlier.is_zero ())
	{
		return send_result{ earlier, block };
	}

	auto const submitted = submit_block (block, params.source, next, details);
	if (!submitted)
	{
		return submitted.error ();
	}
	return send_result{ block->hash (), block };
}

auto wallet::submit_block (std::shared_ptr<nano::block> const & block, nano::account const & account, next_work next, nano::block_details const & details) -> result<std::shared_ptr<nano::block>>
{
	debug_assert (block != nullptr);

	// Unschedule any work caching for this account
	wallets.delayed_work->erase (account);

	auto required_difficulty{ wallets.network_params.work.threshold (block->work_version (), details) };
	if (wallets.network_params.work.difficulty (*block) < required_difficulty)
	{
		logger.info (nano::log::type::wallet, "Cached or provided work for block: {}, account {}: is invalid, regenerating...",
		block->hash (),
		account);

		debug_assert (required_difficulty <= wallets.node.max_work_generate_difficulty (block->work_version ()));
		if (!wallets.node.work_generate_blocking (*block, required_difficulty).has_value ())
		{
			return nano::error_wallet::work_generation_failed;
		}
	}

	auto const processed = wallets.node.process_local (block);
	if (!processed)
	{
		// A stopping or busy node drops the block, or only its result once the block is committed
		return nano::error_wallet::block_outcome_unknown;
	}
	if (processed.value () != nano::block_status::progress)
	{
		return to_error_wallet (processed.value ());
	}
	debug_assert (block->sideband ().details == details);

	if (next == next_work::precache)
	{
		// Pregenerate work for next block based on the block just created
		work_ensure (account, block->hash ());
	}
	return block;
}

uint64_t wallet::work_or_cached (nano::wallet::transaction const & wallet_txn, nano::account const & account, uint64_t work) const
{
	if (work != 0)
	{
		return work;
	}
	auto const cached = store.work_get (wallet_txn, account);
	return cached ? cached.value () : 0;
}

auto wallet::change (change_params params, next_work next) -> result<std::shared_ptr<nano::block>>
{
	std::promise<result<std::shared_ptr<nano::block>>> promise;
	auto future = promise.get_future ();
	change_async (
	params, [&promise] (auto const & changed) {
		promise.set_value (changed);
	},
	next);
	return future.get ();
}

void wallet::change_async (change_params params, block_callback callback, next_work next)
{
	auto run = [params, callback, next] (wallet & wallet) {
		callback (wallet.change_action (params, next));
	};
	queue_action (params.account, wallets::high_priority, std::move (run), std::move (callback));
}

auto wallet::receive (receive_params params, next_work next) -> result<std::shared_ptr<nano::block>>
{
	std::promise<result<std::shared_ptr<nano::block>>> promise;
	auto future = promise.get_future ();
	receive_async (
	params, [&promise] (auto const & received) {
		promise.set_value (received);
	},
	next);
	return future.get ();
}

void wallet::receive_async (receive_params params, block_callback callback, next_work next)
{
	auto run = [params, callback, next] (wallet & wallet) {
		callback (wallet.receive_action (params, next));
	};
	queue_action (params.account, params.amount, std::move (run), std::move (callback));
}

auto wallet::send (send_params params, next_work next) -> result<std::shared_ptr<nano::block>>
{
	std::promise<result<std::shared_ptr<nano::block>>> promise;
	auto future = promise.get_future ();
	send_async (
	params, [&promise] (auto const & sent) {
		// A send without an id always comes with its block
		if (sent)
		{
			promise.set_value (sent.value ().block);
		}
		else
		{
			promise.set_value (sent.error ());
		}
	},
	next);
	return future.get ();
}

void wallet::send_async (send_params params, send_callback callback, next_work next, std::optional<std::string> id)
{
	auto run = [params, callback, next, id = std::move (id)] (wallet & wallet) {
		callback (wallet.send_action (params, next, id));
	};
	queue_action (params.source, wallets::high_priority, std::move (run), std::move (callback));
}

void wallet::queue_action (nano::account const & account, nano::uint128_t const & priority, std::function<void (wallet &)> run, std::function<void (nano::error_wallet)> fail)
{
	// Checked here as well as when the action runs, so that a request made while the wallet is locked does not run once it is unlocked
	auto const key = fetch_prv (account);
	if (!key)
	{
		fail (key.error ());
		return;
	}
	wallets.queue_action (priority, shared_from_this (), std::move (run), [fail = std::move (fail)] {
		fail (nano::error_wallet::action_cancelled);
	});
}

void wallet::work_update_impl (nano::wallet::write_transaction const & transaction, nano::account const & account, nano::root const & root, uint64_t work)
{
	debug_assert (!wallets.network_params.work.validate_entry (nano::work_version::work_1, root, work));
	auto ledger_txn = wallets.ledger.tx_begin_read ();
	auto latest (wallets.ledger.latest_root (ledger_txn, account));
	if (latest == root)
	{
		// The account may have left the wallet or turned watch-only while the work was generated
		auto const cached = store.work_put (transaction, account, work);
		if (!cached)
		{
			logger.debug (nano::log::type::wallet, "Discarding work generated for account: {} ({})", account, make_error_code (cached.error ()).message ());
		}
	}
	else
	{
		logger.warn (nano::log::type::wallet, "Cached work no longer valid, discarding");
	}
}

void wallet::work_ensure (nano::account const & account)
{
	work_ensure (account, wallets.ledger.latest_root (wallets.ledger.tx_begin_read (), account));
}

void wallet::work_ensure (nano::account const & account, nano::root const & root)
{
	if (!wallets.work_precache_enabled ())
	{
		return;
	}

	// A later call for the account replaces the root it waits to generate for
	wallets.delayed_work->operator[] (account) = root;

	wallets.workers.post_delayed (wallets.config.wallets->work_precache_delay, [this_l = shared_from_this (), account, root] {
		if (this_l->wallets.stopped)
		{
			return;
		}
		auto delayed_work = this_l->wallets.delayed_work.lock ();
		auto existing (delayed_work->find (account));
		// Generates only if the account still waits for this root
		if (existing != delayed_work->end () && existing->second == root)
		{
			delayed_work->erase (existing);
			this_l->wallets.queue_action (wallets::generate_priority, this_l, [account, root] (wallet & wallet) {
				wallet.work_cache_blocking (account, root);
			});
		}
	});
}

auto wallet::search_receivable () -> result<void>
{
	// Snapshot what to search, so that the ledger walk below holds no wallet transaction
	nano::account representative;
	std::vector<nano::account> accounts;
	{
		auto const wallet_txn = tx_begin_read ();
		if (!wallet_txn)
		{
			return wallet_txn.error ();
		}

		if (!store.valid_password (wallet_txn.value ()))
		{
			logger.warn (nano::log::type::wallet, "Unable to search receivable blocks, wallet is locked. Blocks won't be auto-received until the wallet is unlocked");
			return nano::error_wallet::wallet_locked;
		}

		representative = store.representative (wallet_txn.value ());
		for (auto i = store.begin (wallet_txn.value ()), n = store.end (wallet_txn.value ()); i != n; ++i)
		{
			// Don't search pending for watch-only accounts
			if (store.key_type (i->second) != key_type::watch)
			{
				accounts.push_back (i->first);
			}
		}
	}

	logger.debug (nano::log::type::wallet, "Beginning receivable block search");

	auto ledger_txn = wallets.ledger.tx_begin_read ();
	for (auto const & account : accounts)
	{
		// Replaces a transaction that has grown old, between accounts no iterator into it is open
		ledger_txn.refresh_if_needed ();

		for (auto j (wallets.ledger.store.pending.begin (ledger_txn, nano::pending_key (account, 0))), k (wallets.ledger.store.pending.end (ledger_txn)); j != k && nano::pending_key (j->first).account == account; ++j)
		{
			nano::pending_key key (j->first);
			auto hash (key.hash);
			nano::pending_info pending (j->second);
			auto amount (pending.amount.number ());
			if (wallets.get_receive_minimum ().number () <= amount)
			{
				bool const confirmed = wallets.ledger.cemented.block_exists_or_pruned (ledger_txn, hash);

				logger.info (nano::log::type::wallet, "Found a receivable block: {} ({}) for account: {} from: {}",
				hash,
				confirmed ? "confirmed" : "unconfirmed",
				key.account,
				pending.source);

				if (confirmed)
				{
					// Receive confirmed block
					receive_async ({ .account = account, .send_hash = hash, .amount = amount, .representative = representative }, [] (auto const &) {});
				}
				else if (!wallets.node.cementing_set.contains (hash))
				{
					auto block = wallets.ledger.any.block_get (ledger_txn, hash);
					if (block)
					{
						// Request confirmation for block which is not being processed yet
						wallets.node.start_election (block);
					}
				}
			}
		}
	}

	logger.debug (nano::log::type::wallet, "Receivable block search phase complete");

	return {};
}

std::optional<uint32_t> wallet::deterministic_check (uint32_t index)
{
	// The scan needs nothing of the wallet but its seed, which a locked or destroyed one does not give out
	auto const seed = get_seed ();
	if (!seed)
	{
		return std::nullopt;
	}
	return deterministic_check_impl (seed.value (), index);
}

std::optional<uint32_t> wallet::deterministic_check_impl (nano::raw_key const & seed, uint32_t index) const
{
	auto ledger_txn = wallets.ledger.tx_begin_read ();
	std::optional<uint32_t> result;
	for (uint32_t i (index), n (index + deterministic_check_gap); i < n; ++i)
	{
		// Replaces a transaction that has grown old, the scan goes on for as long as it finds accounts in use
		ledger_txn.refresh_if_needed ();

		auto prv = nano::deterministic_key (seed, i);
		auto const pub = nano::pub_key (prv);
		// Check if account received at least 1 block
		auto latest (wallets.ledger.any.account_head (ledger_txn, pub));
		if (!latest.is_zero ())
		{
			result = i;
			// Scan a full gap beyond the hit, plus i/gap extra for large wallets
			n = i + 1 + deterministic_check_gap + (i / deterministic_check_gap);
		}
		else
		{
			// Check if there are pending blocks for account
			auto current = wallets.ledger.any.receivable_upper_bound (ledger_txn, pub, 0);
			if (current != wallets.ledger.any.receivable_end ())
			{
				result = i;
				n = i + 1 + deterministic_check_gap + (i / deterministic_check_gap);
			}
		}
	}
	return result;
}

auto wallet::change_seed (nano::raw_key const & seed, uint32_t count) -> result<change_seed_result>
{
	// A locked wallet is refused before the scan, and again below in case it is locked meanwhile
	{
		auto const wallet_txn = tx_begin_read ();
		if (!wallet_txn)
		{
			return wallet_txn.error ();
		}
		if (!store.valid_password (wallet_txn.value ()))
		{
			return nano::error_wallet::wallet_locked;
		}
	}

	logger.info (nano::log::type::wallet, "Changing wallet seed");

	// An explicit count requests accounts 0..count inclusive, otherwise the ledger scan finds the highest account in use
	std::optional<uint32_t> last;
	if (count == 0)
	{
		// The scan can take long and needs only the new seed, so it runs ahead of the write transaction. It starts at the second account, the first is restored in any case
		last = deterministic_check_impl (seed, /* index */ 1);
		if (last)
		{
			logger.info (nano::log::type::wallet, "Auto-detected used accounts up to index {} to restore from seed", last.value ());
		}
	}
	else
	{
		last = count;
	}

	change_seed_result restored;
	{
		auto const wallet_txn = tx_begin_write ();
		if (!wallet_txn)
		{
			return wallet_txn.error ();
		}

		auto cipher = store.unlock (wallet_txn.value ());
		if (!cipher)
		{
			return nano::error_wallet::wallet_locked;
		}
		restored.account = change_seed_impl (wallet_txn.value (), cipher.value (), seed, last);
		restored.count = store.deterministic_index_get (wallet_txn.value ());
	}

	logger.info (nano::log::type::wallet, "Completed changing wallet seed and generating accounts");

	// The accounts were inserted inside the transaction, a full refresh registers the representatives among them now that it has committed
	wallets.refresh_reps ();
	return restored;
}

std::optional<nano::public_key> wallet::insert_deterministic_up_to_impl (nano::wallet::write_transaction const & transaction, nano::wallet::wallet_cipher const & cipher, uint32_t last)
{
	std::optional<nano::public_key> account;
	for (uint64_t index = store.deterministic_index_get (transaction); index <= last; ++index)
	{
		account = store.deterministic_restore (transaction, cipher, static_cast<uint32_t> (index));
	}
	return account;
}

nano::public_key wallet::change_seed_impl (nano::wallet::write_transaction const & transaction, nano::wallet::wallet_cipher const & cipher, nano::raw_key const & seed, std::optional<uint32_t> last)
{
	store.seed_set (transaction, cipher, seed);
	// The wallet contains at least the first seed account
	auto account = store.deterministic_restore (transaction, cipher, 0);
	work_ensure (account);
	if (last)
	{
		if (auto inserted = insert_deterministic_up_to_impl (transaction, cipher, *last))
		{
			account = *inserted;
		}
	}
	return account;
}

auto wallet::deterministic_restore () -> result<void>
{
	{
		auto const wallet_txn = tx_begin_write ();
		if (!wallet_txn)
		{
			return wallet_txn.error ();
		}

		auto cipher = store.unlock (wallet_txn.value ());
		if (!cipher)
		{
			return nano::error_wallet::wallet_locked;
		}
		deterministic_restore_impl (wallet_txn.value (), cipher.value ());
	}
	// The accounts were inserted inside the transaction, a full refresh registers the representatives among them now that it has committed
	wallets.refresh_reps ();
	return {};
}

void wallet::deterministic_restore_impl (nano::wallet::write_transaction const & transaction, nano::wallet::wallet_cipher const & cipher)
{
	// Scan the ledger for used accounts beyond those already inserted
	if (auto last = deterministic_check_impl (store.seed (transaction, cipher), store.deterministic_index_get (transaction)))
	{
		insert_deterministic_up_to_impl (transaction, cipher, *last);
	}
}

auto wallet::rekey (std::string const & password) -> result<void>
{
	// A locked wallet is refused before the slow derivation, and again by the change itself in case it is locked meanwhile
	{
		auto const wallet_txn = tx_begin_read ();
		if (!wallet_txn)
		{
			return wallet_txn.error ();
		}
		if (!store.valid_password (wallet_txn.value ()))
		{
			return nano::error_wallet::wallet_locked;
		}
	}

	auto const password_key = derive_key (password);
	if (!password_key)
	{
		return password_key.error ();
	}

	result<void> rekeyed;
	{
		auto const wallet_txn = tx_begin_write ();
		if (!wallet_txn)
		{
			return wallet_txn.error ();
		}
		rekeyed = store.rekey (wallet_txn.value (), password_key.value ());
	}
	if (rekeyed)
	{
		wallets.refresh_rep_keys_cache ();
	}
	return rekeyed;
}

bool wallet::is_locked () const
{
	auto const wallet_txn = tx_begin_read ();
	if (!wallet_txn)
	{
		return true;
	}
	return !store.valid_password (wallet_txn.value ());
}

void wallet::lock ()
{
	logger.info (nano::log::type::wallet, "Wallet locked");
	{
		// Waits for a password attempt that is under way, which would unlock the wallet again
		nano::lock_guard<nano::mutex> password_lock{ password_mutex };
		store.password_clear ();
	}
	wallets.refresh_rep_keys_cache ();
}

bool wallet::unlocked_with_empty_password () const
{
	auto const password_key = derive_key (wallet_store::default_password);
	if (!password_key)
	{
		return false;
	}

	auto const wallet_txn = tx_begin_read ();
	if (!wallet_txn)
	{
		return false;
	}
	return store.unlocked_with (wallet_txn.value (), password_key.value ());
}

auto wallet::remove_account (nano::account const & account) -> result<void>
{
	result<void> erased;
	{
		auto const wallet_txn = tx_begin_write ();
		if (!wallet_txn)
		{
			return wallet_txn.error ();
		}
		if (!store.valid_password (wallet_txn.value ()))
		{
			return nano::error_wallet::wallet_locked;
		}
		erased = store.erase (wallet_txn.value (), account);
	}
	if (erased)
	{
		// The node must stop voting with a removed representative key
		wallets.refresh_rep_keys_cache ();
	}
	return erased;
}

std::vector<nano::account> wallet::accounts () const
{
	auto const wallet_txn = tx_begin_read ();
	if (!wallet_txn)
	{
		return {};
	}
	return store.accounts (wallet_txn.value ());
}

auto wallet::entries () const -> result<std::deque<wallet_store::entry>>
{
	auto const wallet_txn = tx_begin_read ();
	if (!wallet_txn)
	{
		return wallet_txn.error ();
	}
	return store.entries (wallet_txn.value ());
}

auto wallet::move_accounts (wallet & source, std::vector<nano::public_key> const & accounts) -> result<void>
{
	result<void> moved;
	{
		// The one write transaction holds both wallets
		auto const wallet_txn = store.tx_begin_write (source.store);
		if (!wallet_txn)
		{
			return wallet_txn.error ();
		}

		moved = store.move (wallet_txn.value (), source.store, accounts);
	}
	wallets.refresh_rep_keys_cache ();
	return moved;
}

key_type wallet::key_type (nano::account const & account) const
{
	auto const wallet_txn = tx_begin_read ();
	if (!wallet_txn)
	{
		return key_type::watch;
	}
	auto value = store.entry_get_raw (wallet_txn.value (), account);
	return store.key_type (value);
}

auto wallet::set_representative (nano::account const & rep) -> result<void>
{
	auto const wallet_txn = tx_begin_write ();
	if (!wallet_txn)
	{
		return wallet_txn.error ();
	}
	store.representative_set (wallet_txn.value (), rep);
	return {};
}

nano::account wallet::get_representative () const
{
	auto const wallet_txn = tx_begin_read ();
	if (!wallet_txn)
	{
		return {};
	}
	return store.representative (wallet_txn.value ());
}

auto wallet::get_seed () const -> result<nano::raw_key>
{
	auto const wallet_txn = tx_begin_read ();
	if (!wallet_txn)
	{
		return wallet_txn.error ();
	}

	auto cipher = store.unlock (wallet_txn.value ());
	if (!cipher)
	{
		return nano::error_wallet::wallet_locked;
	}
	return store.seed (wallet_txn.value (), cipher.value ());
}

uint32_t wallet::get_deterministic_index () const
{
	auto const wallet_txn = tx_begin_read ();
	if (!wallet_txn)
	{
		return 0;
	}
	return store.deterministic_index_get (wallet_txn.value ());
}

auto wallet::get_work (nano::public_key const & pub) const -> result<uint64_t>
{
	auto const wallet_txn = tx_begin_read ();
	if (!wallet_txn)
	{
		return wallet_txn.error ();
	}
	return store.work_get (wallet_txn.value (), pub);
}

auto wallet::set_work (nano::public_key const & pub, uint64_t work) -> result<void>
{
	auto const wallet_txn = tx_begin_write ();
	if (!wallet_txn)
	{
		return wallet_txn.error ();
	}
	return store.work_put (wallet_txn.value (), pub, work);
}

auto wallet::fetch_prv (nano::account const & pub) const -> result<nano::raw_key>
{
	auto const wallet_txn = tx_begin_read ();
	if (!wallet_txn)
	{
		return wallet_txn.error ();
	}
	return store.fetch (wallet_txn.value (), pub);
}

std::unordered_set<nano::account> wallet::reps () const
{
	return *representatives.lock ();
}

void wallet::work_cache_blocking (nano::account const & account, nano::root const & root)
{
	if (wallets.node.work_generation_enabled ())
	{
		auto difficulty (wallets.node.default_difficulty (nano::work_version::work_1));
		auto opt_work_l (wallets.node.work_generate_blocking (nano::work_version::work_1, root, difficulty, account));
		if (opt_work_l.has_value ())
		{
			auto const wallet_txn = tx_begin_write ();
			// The wallet may have been destroyed while the work was generated
			if (!wallet_txn)
			{
				return;
			}

			work_update_impl (wallet_txn.value (), account, root, opt_work_l.value ());
		}
		else if (!wallets.node.stopped)
		{
			logger.warn (nano::log::type::wallet, "Could not precache work for root: {} due to work generation failure", root);
		}
	}
}

/*
 * wallets
 */

/*
 * wallets_config
 */

wallets_config::wallets_config (nano::network_constants const & network)
{
	if (network.is_dev_network ())
	{
		work_precache_delay = std::chrono::seconds{ 1 };
	}
}

nano::error wallets_config::serialize (nano::tomlconfig & toml) const
{
	toml.put ("work_precache", work_precache, "Generate work ahead of a wallet account's next block, after the account is added and after each of its blocks. The --disable_work_precache flag turns this off for a run.\ntype:bool");
	toml.put ("work_precache_delay", work_precache_delay.count (), "How long a block must stay its account's frontier before work for the next block is generated, a newer block restarts the wait.\ntype:seconds");

	return toml.get_error ();
}

nano::error wallets_config::deserialize (nano::tomlconfig & toml)
{
	toml.get ("work_precache", work_precache);
	toml.get_duration ("work_precache_delay", work_precache_delay);

	return toml.get_error ();
}

nano::uint128_t const wallets::generate_priority = std::numeric_limits<nano::uint128_t>::max ();
nano::uint128_t const wallets::high_priority = std::numeric_limits<nano::uint128_t>::max () - 1;

wallets::wallets (
nano::node & node_a,
nano::wallet::wallets_backend & backend_a,
nano::ledger & ledger_a,
nano::node_config const & config_a,
nano::network_params const & network_params_a,
nano::online_reps & online_reps_a,
nano::network & network_a,
nano::stats & stats_a,
nano::logger & logger_a) :
	node{ node_a },
	backend{ backend_a },
	ledger{ ledger_a },
	config{ config_a },
	network_params{ network_params_a },
	online_reps{ online_reps_a },
	network{ network_a },
	stats{ stats_a },
	logger{ logger_a },
	observer{ [] (bool) {} },
	kdf{ network_params.kdf_work },
	workers{ config.wallet_threads, nano::thread_role::name::wallet_worker },
	receive_minimum{ config.receive_minimum }
{
	logger.info (nano::log::type::wallet, "Loading wallets from: {}", backend.database_path ().string ());

	{
		nano::wallet::write_transaction transaction{ backend };
		for (auto it = backend.index_begin (transaction), end = backend.index_end (transaction); it != end; ++it)
		{
			// The wallet index range may also include entries for non-wallet sub-tables (e.g. `send_action_ids` on LMDB);
			// skip anything that doesn't parse as a hex wallet id.
			auto id = try_parse_wallet_id (bytes_to_string (it->first));
			if (!id)
			{
				continue;
			}
			auto text = id->to_string ();
			release_assert (items.find (*id) == items.end ());
			try
			{
				auto wallet_l = std::make_shared<wallet> (transaction, *this, text);
				items[*id] = wallet_l;
			}
			catch (std::exception const & ex)
			{
				logger.error (nano::log::type::wallet, "Failed to open wallet {}: {}", text, ex.what ());
			}
		}
	}

	logger.info (nano::log::type::wallet, "Found {} wallet(s)", items.size ());
	for (auto const & [id, wallet] : items)
	{
		if (auto const wallet_txn = wallet->tx_begin_read ())
		{
			logger.info (nano::log::type::wallet, "Wallet: {} (accounts: {})", id, wallet->store.account_count (wallet_txn.value ()));
		}
	}

	// Backup before upgrade wallets
	bool backup_required (false);
	if (config.backup_before_upgrade)
	{
		for (auto const & [id, wallet] : items)
		{
			auto const wallet_txn = wallet->tx_begin_read ();
			if (wallet_txn && wallet->store.version (wallet_txn.value ()) != wallet_store::version_current)
			{
				backup_required = true;
				break;
			}
		}
	}
	if (backup_required)
	{
		backend.backup (logger);
	}
	for (auto & item : items)
	{
		item.second->enter_initial_password ();
	}
}

wallets::~wallets ()
{
	stop ();
}

void wallets::start ()
{
	workers.start ();

	thread = std::thread{ [this] () {
		nano::thread_role::set (nano::thread_role::name::wallet_actions);
		do_wallet_actions ();
	} };

	if (config.enable_voting)
	{
		reps_thread = std::thread{ [this] () {
			nano::thread_role::set (nano::thread_role::name::wallet_reps);
			run_reps_scan ();
		} };
	}

	if (!node.flags.disable_search_pending)
	{
		receivable_thread = std::thread{ [this] () {
			nano::thread_role::set (nano::thread_role::name::wallet_receivable);
			run_receivable_scan ();
		} };
	}
}

void wallets::stop ()
{
	{
		// The scan threads check stopped under mutex right before they wait, setting it under the same mutex keeps the notify below from being lost
		nano::lock_guard<nano::mutex> lock{ mutex };
		stopped = true;
	}
	decltype (actions) pending;
	{
		// The action thread checks stopped under action_mutex right before it waits, so taking that mutex once the flag is set does the same for it
		nano::lock_guard<nano::mutex> action_lock{ action_mutex };
		pending.swap (actions);
	}
	condition.notify_all ();
	reps_condition.notify_all ();
	receivable_condition.notify_all ();

	for (auto & [priority, action] : pending)
	{
		if (action.cancel)
		{
			action.cancel ();
		}
	}

	if (thread.joinable ())
	{
		thread.join ();
	}
	if (reps_thread.joinable ())
	{
		reps_thread.join ();
	}
	if (receivable_thread.joinable ())
	{
		receivable_thread.join ();
	}

	workers.stop ();
}

std::shared_ptr<wallet> wallets::open (nano::wallet_id const & id)
{
	nano::lock_guard<nano::mutex> lock{ mutex };
	auto const existing = items.find (id);
	// One that is being created or destroyed is not there for anyone else
	if (existing == items.end () || !existing->second->store.is_open ())
	{
		return nullptr;
	}
	return existing->second;
}

auto wallets::create (nano::wallet_id const & id) -> result<std::shared_ptr<wallet>>
{
	return create_impl (id, [this, &id] (nano::wallet::write_transaction & transaction) {
		auto created = std::make_shared<wallet> (transaction, *this, id.to_string ());
		debug_assert (created->store.valid_password (transaction));
		return created;
	});
}

auto wallets::create_from_json (nano::wallet_id const & id, std::string const & json) -> result<std::shared_ptr<wallet>>
{
	return create_impl (id, [this, &id, &json] (nano::wallet::write_transaction & transaction) {
		return std::make_shared<wallet> (transaction, *this, id.to_string (), json);
	});
}

auto wallets::create_impl (nano::wallet_id const & id, std::function<std::shared_ptr<wallet> (nano::wallet::write_transaction &)> const & construct) -> result<std::shared_ptr<wallet>>
{
	nano::wallet::write_transaction transaction{ backend };

	// A new wallet would open a table that is there already, of a wallet being destroyed or of one another process has created
	auto listed = false;
	{
		nano::lock_guard<nano::mutex> lock{ mutex };
		listed = items.contains (id);
	}
	auto const stored = is_stored (transaction, id);
	if (listed || stored)
	{
		logger.error (nano::log::type::wallet, "Failed to create wallet {}: the id is taken", id);
		return nano::error_wallet::wallet_already_exists;
	}

	auto reason = nano::error_wallet::wallet_create_failed;
	try
	{
		auto const created = construct (transaction);

		// Listed ahead of the commit on return, or a reload in between would open the new table as another wallet. Nobody can use the wallet until then
		nano::lock_guard<nano::mutex> lock{ mutex };
		debug_assert (items.find (id) == items.end ());
		items[id] = created;
		return created;
	}
	catch (std::exception const & ex)
	{
		logger.error (nano::log::type::wallet, "Failed to create wallet {}: {}", id, ex.what ());
		reason = to_error_wallet (ex, reason);
	}
	return reason;
}

bool wallets::is_stored (nano::wallet::transaction const & transaction, nano::wallet_id const & id) const
{
	auto const name = id.to_string ();
	auto const found = backend.index_begin (transaction, name);
	return found != backend.index_end (transaction) && bytes_to_string (found->first) == name;
}

auto wallets::search_receivable (nano::wallet_id const & id) -> result<void>
{
	auto const wallet = open (id);
	if (wallet == nullptr)
	{
		return nano::error_wallet::wallet_not_found;
	}
	return wallet->search_receivable ();
}

void wallets::search_receivable_all ()
{
	auto wallets_l = all_wallets ();
	for (auto const & [id, wallet] : wallets_l)
	{
		// A locked wallet is left out, it searches when it is unlocked
		std::ignore = wallet->search_receivable ();
	}
}

auto wallets::destroy (nano::wallet_id const & id) -> result<void>
{
	auto const wallet = open (id);
	if (wallet == nullptr)
	{
		return nano::error_wallet::wallet_not_found;
	}

	// Lets no more operations into the wallet and waits for those inside, so that nothing uses its table when that goes
	if (!wallet->store.close ())
	{
		// Another call is destroying the wallet already
		return nano::error_wallet::wallet_not_found;
	}
	wallet->store.wait_closed ();

	nano::wallet::write_transaction transaction{ backend };
	nano::lock_guard<nano::mutex> lock{ mutex };

	// There is no table left to drop if another process has removed the wallet, whether or not a reload has noticed that
	auto const listed = std::erase_if (items, [&wallet] (auto const & item) { return item.second == wallet; });
	auto const stored = is_stored (transaction, id);
	if (listed == 0 || !stored)
	{
		return nano::error_wallet::wallet_not_found;
	}
	wallet->store.destroy (transaction);
	return {};
}

void wallets::reload ()
{
	nano::wallet::write_transaction transaction{ backend };
	auto const loaded = [this] (nano::wallet_id const & id) {
		nano::lock_guard<nano::mutex> lock{ mutex };
		return items.contains (id);
	};
	std::unordered_set<nano::uint256_union> stored_items;
	for (auto it = backend.index_begin (transaction), end = backend.index_end (transaction); it != end; ++it)
	{
		// The wallet index range may also include entries for non-wallet sub-tables (e.g. `send_action_ids` on LMDB);
		// skip anything that doesn't parse as a hex wallet id.
		auto id = try_parse_wallet_id (bytes_to_string (it->first));
		if (!id)
		{
			continue;
		}
		auto text = id->to_string ();
		// New wallet
		if (!loaded (*id))
		{
			try
			{
				auto wallet_l = std::make_shared<wallet> (transaction, *this, text);
				nano::lock_guard<nano::mutex> lock{ mutex };
				items[*id] = wallet_l;
			}
			catch (std::exception const & ex)
			{
				logger.error (nano::log::type::wallet, "Failed to open wallet {}: {}", text, ex.what ());
			}
		}
		// List of wallets on disk
		stored_items.insert (*id);
	}

	// Delete non existing wallets from memory
	nano::lock_guard<nano::mutex> lock{ mutex };
	std::erase_if (items, [&stored_items] (auto const & item) {
		auto const & [id, wallet] = item;
		if (stored_items.contains (id))
		{
			return false;
		}
		// Its table is gone, whoever still holds the wallet must not use it
		wallet->store.close ();
		return true;
	});
}

void wallets::queue_action (nano::uint128_t const & priority, std::shared_ptr<wallet> const & target, std::function<void (wallet &)> action, std::function<void ()> cancel)
{
	{
		nano::lock_guard<nano::mutex> action_lock{ action_mutex };
		if (!stopped && target->store.is_open ())
		{
			actions.emplace (priority, queued_action{ target, std::move (action), std::move (cancel) });
			condition.notify_all ();
			return;
		}
	}
	// A stopped node or a destroyed wallet cancels the action instead, outside the lock
	if (cancel)
	{
		cancel ();
	}
}

auto wallets::tx_begin_read_all () const -> open_wallets
{
	auto wallets = all_wallets ();
	std::vector<std::shared_ptr<nano::wallet::wallet_table>> tables;
	tables.reserve (wallets.size ());
	for (auto const & [id, wallet] : wallets)
	{
		tables.push_back (wallet->store.table);
	}

	auto txn = nano::wallet::wallet_table::tx_begin_read (backend, tables);

	// The transaction leaves out wallets whose destruction has begun meanwhile
	std::erase_if (wallets, [&txn] (auto const & item) {
		return !txn.holds (*item.second->store.table);
	});
	return { std::move (txn), std::move (wallets) };
}

bool wallets::exists (nano::account const & account)
{
	auto const [txn, wallets] = tx_begin_read_all ();
	return std::ranges::any_of (wallets, [&] (auto const & item) {
		return item.second->store.exists (txn, account);
	});
}

bool wallets::exists_any (nano::account const & account1, nano::account const & account2)
{
	auto const [txn, wallets] = tx_begin_read_all ();
	return std::ranges::any_of (wallets, [&] (auto const & item) {
		return item.second->store.exists (txn, account1) || item.second->store.exists (txn, account2);
	});
}

void wallets::clear_send_ids ()
{
	nano::wallet::write_transaction transaction{ backend };
	backend.send_action_ids_clear (transaction);
}

wallet_representatives wallets::reps () const
{
	return *representatives.lock ();
}

bool wallets::work_precache_enabled () const
{
	// The node flag turns precaching off for a run whatever the config says
	if (node.flags.disable_work_precache)
	{
		return false;
	}
	return config.wallets->work_precache;
}

bool wallets::have_voting_reps () const
{
	return have_voting_reps_m.load (std::memory_order_relaxed);
}

auto wallets::signer () -> signer_t
{
	return [this] (auto const & callback) { foreach_representative (callback); };
}

bool wallets::check_rep (nano::account const & account)
{
	auto half_principal_weight = node.minimum_principal_weight () / 2;
	auto representatives_locked = representatives.lock ();
	auto result = check_rep_impl (*representatives_locked, account, half_principal_weight);
	have_voting_reps_m.store (representatives_locked->voting > 0, std::memory_order_relaxed);
	return result;
}

bool wallets::check_rep_impl (wallet_representatives & reps, nano::account const & account, nano::uint128_t const & half_principal_weight)
{
	auto weight = ledger.weight (account);
	if (weight < config.vote_minimum.number ())
	{
		return false; // account not a representative
	}

	if (weight >= half_principal_weight)
	{
		reps.half_principal = true;
	}

	// Count the representative once globally, but index it in every wallet that holds the account
	reps.accounts.insert (account);
	reps.voting = reps.accounts.size ();
	return true;
}

void wallets::refresh_reps ()
{
	// A refresh that started earlier could otherwise publish its counts over those of one that started later
	nano::lock_guard<nano::mutex> refresh_lock{ reps_refresh_mutex };

	auto const indexed = refresh_rep_index ();
	auto const cached = refresh_rep_keys_cache ();

	// A representative registered between the two rebuilds can have its key cached before the index has it, it counts from the next refresh
	auto const unlocked = std::ranges::count_if (cached, [&indexed] (nano::account const & account) {
		return indexed.contains (account);
	});

	// Without voting no keys are cached, so there is no unlocked count worth publishing
	if (!config.enable_voting)
	{
		return;
	}

	// Published once the whole refresh is done, so that a summary never pairs a rebuilt index with the key cache from before it
	*rep_counts.lock () = representative_counts{ .total = indexed.size (), .unlocked = static_cast<std::size_t> (unlocked) };
}

std::unordered_set<nano::account> wallets::refresh_rep_index ()
{
	// Held until every wallet is scanned, so that a representative registered meanwhile is added to the new index rather than lost with the old one
	auto reps_locked = representatives.lock ();
	reps_locked->clear ();

	auto const half_principal_weight = node.minimum_principal_weight () / 2;

	auto const [txn, wallets] = tx_begin_read_all ();
	for (auto const & [id, wallet] : wallets)
	{
		std::unordered_set<nano::account> new_representatives;
		for (auto i = wallet->store.begin (txn), n = wallet->store.end (txn); i != n; ++i)
		{
			auto account = i->first;
			if (check_rep_impl (*reps_locked, account, half_principal_weight))
			{
				new_representatives.insert (account);
			}
		}
		wallet->representatives.lock ()->swap (new_representatives);
	}

	have_voting_reps_m.store (reps_locked->voting > 0, std::memory_order_relaxed);
	return reps_locked->accounts;
}

void wallets::foreach_representative (std::function<void (nano::public_key const & pub, nano::raw_key const & prv)> const & action)
{
	if (config.enable_voting)
	{
		// Cache lock is held during callbacks, recursive calls are not allowed
		auto locked = rep_keys_cache.lock ();
		for (auto const & [pub, fan_ptr] : *locked)
		{
			nano::raw_key prv;
			fan_ptr->value (prv);
			action (pub, prv);
		}
	}
}

std::unordered_set<nano::account> wallets::refresh_rep_keys_cache ()
{
	if (!config.enable_voting)
	{
		return {};
	}

	std::vector<std::pair<nano::public_key, std::unique_ptr<nano::fan>>> new_cache;
	std::unordered_set<nano::account> cached_accounts;

	// Held from the first read to the swap, so that a refresh never installs keys older than those of the refresh before it
	nano::lock_guard<nano::mutex> refresh_lock{ rep_keys_refresh_mutex };

	{
		auto const [txn, wallets] = tx_begin_read_all ();
		for (auto const & [id, wallet] : wallets)
		{
			auto reps_locked = wallet->representatives.lock ();
			for (auto const & account : *reps_locked)
			{
				if (!cached_accounts.contains (account) && wallet->store.exists (txn, account))
				{
					// A single fetch reports the locked state too, so the password check and the fetch cannot disagree under a concurrent rekey
					// A watch-only account can hold representative weight but has no private key to fetch; it cannot vote and is left out of the cache
					auto prv_result = wallet->store.fetch (txn, account);
					if (prv_result)
					{
						// Store private key spread across multiple heap allocations via fan to avoid plaintext keys in memory at rest
						new_cache.emplace_back (account, std::make_unique<nano::fan> (prv_result.value (), config.password_fanout));
						cached_accounts.insert (account);
					}
					else if (prv_result.error () == nano::error_wallet::wallet_locked)
					{
						logger.paced (1min, id).warn (nano::log::type::wallet, "Representative locked inside wallet: {}", id);
					}
				}
			}
		}
	}

	// Waits for the cache without holding the wallets, as it stays locked while votes are signed with its keys
	rep_keys_cache.lock ()->swap (new_cache);
	return cached_accounts;
}

void wallets::run_reps_scan ()
{
	auto delay = [this] () {
		// Representation drifts quickly on the test network but very slowly on the live network
		return network_params.network.is_dev_network ()
		? 100ms
		: (network_params.network.is_test_network ()
		? std::chrono::milliseconds (nano::test_scan_wallet_reps_delay ())
		: std::chrono::minutes (15));
	};

	nano::unique_lock<nano::mutex> lock{ mutex };
	bool first_scan = true;
	while (!stopped)
	{
		lock.unlock ();

		stats.inc (nano::stat::type::wallet, nano::stat::detail::loop_reps);

		// Recompute local wallet representatives and refresh cached keys
		refresh_reps ();

		// Only the first scan knows the representatives the wallets held when the node started
		if (first_scan)
		{
			log_reps ();
			first_scan = false;
		}

		lock.lock ();

		reps_condition.wait_for (lock, delay (), [this] () {
			return stopped.load ();
		});
	}
}

void wallets::log_reps () const
{
	auto const local_reps = reps ();

	logger.info (nano::log::type::wallet, "Found {} local representatives in wallets", local_reps.accounts.size ());
	for (auto const & account : local_reps.accounts)
	{
		logger.info (nano::log::type::wallet, "Local representative: {}", account);
	}

	// Only the representatives whose keys are unlocked vote, not the watch-only ones or those in locked wallets
	auto const counts = *rep_counts.lock ();
	if (counts && counts->unlocked > 1)
	{
		logger.warn (nano::log::type::wallet, "Voting with more than one representative can limit performance");
	}
}

void wallets::run_receivable_scan ()
{
	nano::unique_lock<nano::mutex> lock{ mutex };
	while (!stopped)
	{
		lock.unlock ();

		stats.inc (nano::stat::type::wallet, nano::stat::detail::loop_receivable);

		// Reload wallets from disk
		reload ();

		// Search pending
		search_receivable_all ();

		lock.lock ();

		receivable_condition.wait_for (lock, network_params.node.search_pending_interval, [this] () {
			return stopped.load ();
		});
	}
}

void wallets::receive_cemented_send (nano::block_hash const & send_hash, nano::account const & destination)
{
	// Wallets that hold the destination, each with the representative it opens accounts with
	std::vector<std::pair<std::shared_ptr<wallet>, nano::account>> holders;
	{
		auto const [txn, wallets] = tx_begin_read_all ();
		for (auto const & [id, wallet] : wallets)
		{
			if (wallet->store.exists (txn, destination))
			{
				holders.emplace_back (wallet, wallet->store.representative (txn));
			}
		}
	}

	for (auto const & [wallet, representative] : holders)
	{
		auto pending = ledger.any.pending_get (ledger.tx_begin_read (), nano::pending_key (destination, send_hash));
		if (pending)
		{
			// A send below the receive minimum is left alone, as the receivable search leaves it
			auto const amount = pending->amount.number ();
			if (get_receive_minimum ().number () <= amount)
			{
				wallet->receive_async ({ .account = destination, .send_hash = send_hash, .amount = amount, .representative = representative }, [] (auto const &) {});
			}
		}
		else
		{
			if (!ledger.cemented.block_exists_or_pruned (ledger.tx_begin_read (), send_hash))
			{
				logger.warn (nano::log::type::wallet, "Confirmed block is missing: {}", send_hash);
				debug_assert (false, "confirmed block is missing");
			}
			else
			{
				logger.warn (nano::log::type::wallet, "Block has already been received: {}", send_hash);
			}
		}
	}
}

nano::amount wallets::get_receive_minimum () const
{
	return *receive_minimum.lock ();
}

void wallets::set_receive_minimum (nano::amount const & amount)
{
	*receive_minimum.lock () = amount;
}

std::unordered_map<nano::wallet_id, std::shared_ptr<wallet>> wallets::all_wallets () const
{
	nano::lock_guard<nano::mutex> lock{ mutex };
	auto result = items;
	std::erase_if (result, [] (auto const & item) { return !item.second->store.is_open (); });
	return result;
}

std::vector<nano::wallet_id> wallets::wallet_ids () const
{
	std::vector<nano::wallet_id> result;
	for (auto const & [id, wallet] : all_wallets ())
	{
		result.push_back (id);
	}
	return result;
}

std::size_t wallets::wallet_count () const
{
	return all_wallets ().size ();
}

wallets_summary wallets::summary () const
{
	wallets_summary result;
	result.representatives = *rep_counts.lock ();

	auto const [txn, wallets] = tx_begin_read_all ();
	result.wallets = wallets.size ();
	for (auto const & [id, wallet] : wallets)
	{
		if (!wallet->store.valid_password (txn))
		{
			++result.locked;
		}
		result.accounts += wallet->store.account_count (txn);
	}
	return result;
}

void wallets::do_wallet_actions ()
{
	nano::unique_lock<nano::mutex> action_lock{ action_mutex };
	while (!stopped)
	{
		if (!actions.empty ())
		{
			auto first (actions.begin ());
			auto current = std::move (first->second);
			actions.erase (first);
			// Skips a wallet destroyed by now, one destroyed later is found out by the operations of the action itself
			auto const live = current.target->store.is_open ();
			action_lock.unlock ();
			if (live)
			{
				observer (true);
				current.run (*current.target);
				observer (false);
			}
			else if (current.cancel)
			{
				current.cancel ();
			}
			action_lock.lock ();
		}
		else
		{
			condition.wait (action_lock);
		}
	}
}

nano::container_info wallets::container_info () const
{
	nano::container_info info;
	{
		nano::lock_guard<nano::mutex> guard{ mutex };
		info.put ("items", items.size ());
	}
	{
		nano::lock_guard<nano::mutex> action_guard{ action_mutex };
		info.put ("actions", actions.size ());
	}
	info.put ("rep_keys_cache", rep_keys_cache.lock ()->size ());
	return info;
}

wallet_result<std::shared_ptr<wallet>> open_configured_wallet (wallets & wallets, nano::wallet_config & config)
{
	auto wallet = wallets.open (config.wallet);
	if (wallet == nullptr)
	{
		// Unknown id, as on a fresh install or after the config was lost: prefer an existing wallet over creating one
		auto existing = wallets.all_wallets ();
		if (!existing.empty ())
		{
			// all_wallets is unordered, so with several wallets this is an arbitrary one
			wallets.logger.warn (nano::log::type::wallet, "Wallet {} not found, opening wallet {} instead", config.wallet, existing.begin ()->first);
			wallet = existing.begin ()->second;
			config.wallet = existing.begin ()->first;
		}
		else
		{
			auto const created = wallets.create (config.wallet);
			if (!created)
			{
				return created.error ();
			}
			wallet = created.value ();
			wallets.logger.info (nano::log::type::wallet, "Created wallet {}", config.wallet);
		}
	}
	// A zero account means the config named none, one missing from the wallet is stale
	if (config.account.is_zero () || !wallet->exists (config.account))
	{
		auto accounts = wallet->accounts ();
		if (!accounts.empty ())
		{
			if (!config.account.is_zero ())
			{
				wallets.logger.warn (nano::log::type::wallet, "Account {} not found in wallet {}, opening account {} instead", config.account, config.wallet, accounts.front ());
			}
			config.account = accounts.front ();
		}
		else
		{
			// Creating an account needs the seed, so this fails on a locked wallet
			auto inserted = wallet->insert_deterministic ();
			if (!inserted)
			{
				return inserted.error ();
			}
			config.account = inserted.value ();
		}
	}
	debug_assert (wallet->exists (config.account));
	wallets.logger.info (nano::log::type::wallet, "Opened wallet {} with account {}", config.wallet, config.account);
	return wallet;
}

/*
 *
 */

nano::error_wallet to_error_wallet (nano::block_status status)
{
	switch (status)
	{
		// The block is in the ledger already or can still get there
		case nano::block_status::fork:
			return nano::error_wallet::block_fork;
		case nano::block_status::gap_previous:
			return nano::error_wallet::block_gap_previous;
		case nano::block_status::gap_source:
			return nano::error_wallet::block_gap_source;
		case nano::block_status::old:
			return nano::error_wallet::block_old;
		// The block is dropped for good
		case nano::block_status::bad_signature:
		case nano::block_status::balance_mismatch:
		case nano::block_status::block_position:
		case nano::block_status::insufficient_work:
		case nano::block_status::negative_spend:
		case nano::block_status::opened_burn_account:
		case nano::block_status::representative_mismatch:
		case nano::block_status::unreceivable:
			return nano::error_wallet::block_rejected;
		// Not failures
		case nano::block_status::invalid:
		case nano::block_status::progress:
			break;
	}
	debug_assert (false);
	return nano::error_wallet::generic;
}
}
