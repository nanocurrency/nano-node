#pragma once

#include <nano/lib/fan.hpp>
#include <nano/lib/kdf.hpp>
#include <nano/lib/locks.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/numbers_templ.hpp>
#include <nano/lib/thread_pool.hpp>
#include <nano/lib/work.hpp>
#include <nano/node/fwd.hpp>
#include <nano/node/openclwork.hpp>
#include <nano/secure/common.hpp>
#include <nano/store/typed_iterator.hpp>
#include <nano/wallet/transaction.hpp>
#include <nano/wallet/wallet_result.hpp>
#include <nano/wallet/wallet_table.hpp>
#include <nano/wallet/wallet_value.hpp>
#include <nano/wallet/wallets_backend.hpp>

#include <array>
#include <atomic>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace nano::wallet
{
enum class key_type
{
	unknown, // Stored data of no known form
	watch, // No key, also what an account missing from the wallet reads as
	adhoc, // Encrypted private key
	deterministic // Seed index
};

class wallet_store;

/**
 * Validated handle for wallet-key crypto. The only way to obtain one is via wallet_store::unlock(), which has therefore already validated the password.
 * The cipher exposes encrypt/decrypt but never the underlying wallet key, so it is impossible to encrypt or decrypt with an unvalidated key.
 */
class wallet_cipher final
{
public:
	nano::raw_key encrypt (nano::raw_key const & plaintext, nano::uint128_union const & iv) const;
	nano::raw_key decrypt (nano::uint256_union const & ciphertext, nano::uint128_union const & iv) const;

	// Re-encrypt the wallet key under a new password key. Used by rekey.
	nano::raw_key reseal (nano::raw_key const & new_password_key, nano::uint128_union const & iv) const;

private:
	friend class wallet_store;
	wallet_cipher (wallet_store const & issuer, nano::raw_key wallet_key);

	// Issuing store, a cipher must never be used with a different wallet
	wallet_store const * issuer;
	nano::raw_key wallet_key;
};

class wallet_store final
{
public:
	// Outcome of a store operation: its value, void when it has none, or the reason it failed
	template <typename T>
	using result = nano::wallet::wallet_result<T>;

	// What the store holds for an account or a special slot
	using value = nano::wallet::wallet_value;

	// An account or a special slot together with what the store holds for it
	using entry = nano::wallet::wallet_entry;

	// Steps through the store's entries in account order
	using iterator = store::typed_iterator<nano::account, value>;

	// What writing a signing entry did to the account's entry
	enum class put_outcome
	{
		written, // The account had no usable entry and now holds the new one
		kept, // The wallet could already sign for the account and its entry is untouched
	};

	// Result of creating the account at a seed index
	struct insert_deterministic_result
	{
		nano::public_key account;
		put_outcome outcome; // Whether its entry was written or kept
	};

public:
	// Opens the wallet in the table, which it only reads, or throws a std::runtime_error when the table lacks one of required_specials
	wallet_store (nano::kdf &, nano::wallet::transaction const &, nano::wallet::wallets_backend &, std::shared_ptr<nano::wallet::wallet_table>, unsigned fanout);

	// Entries a new wallet starts out with: a random seed under a random wallet key, which the empty password unlocks
	static auto generate (nano::kdf &, nano::account const & representative) -> std::deque<entry>;
	// Entries of a wallet's JSON export, or throws a std::system_error holding wallet_import_failed when the text cannot be read as a wallet
	static auto parse_json (std::string const & json) -> std::deque<entry>;

	// Begins a transaction on the wallet, refused with wallet_not_found once the store is closed
	[[nodiscard]] auto tx_begin_read () const -> result<nano::wallet::read_transaction>;
	[[nodiscard]] auto tx_begin_write () -> result<nano::wallet::write_transaction>;
	// Begins one write transaction on this wallet and another, refused when either is closed. The two may be the same wallet
	[[nodiscard]] auto tx_begin_write (wallet_store & other) -> result<nano::wallet::write_transaction>;

	// Returns a cipher if the password decrypts the wallet key correctly.
	// The cipher is the only way to encrypt/decrypt account data.
	std::optional<nano::wallet::wallet_cipher> unlock (nano::wallet::transaction const &) const;

	// Accounts the wallet holds, the watch-only ones included
	std::vector<nano::account> accounts (nano::wallet::transaction const &) const;
	// Number of those accounts, counted without reading them
	uint64_t account_count (nano::wallet::transaction const &) const;

	// Changes the password of an unlocked wallet to the one new_password_key was derived from, the wallet stays unlocked with it
	[[nodiscard]] result<void> rekey (nano::wallet::write_transaction const &, nano::raw_key const & new_password_key);
	// Whether the wallet is unlocked
	bool valid_password (nano::wallet::transaction const &) const;
	// Whether the key can be an account, which the keys of the wallet's own entries cannot
	bool valid_public_key (nano::public_key const &) const;
	// Makes candidate the password the wallet is tried with and reports whether it unlocks the wallet
	[[nodiscard]] result<void> attempt_password (nano::wallet::transaction const &, std::string const & candidate);
	// The same for a key already derived from the password and the wallet's salt
	[[nodiscard]] result<void> attempt_password (nano::wallet::transaction const &, nano::raw_key const & password_key);
	// Whether the wallet is unlocked with password, without attempting it
	bool unlocked_with (nano::wallet::transaction const &, std::string const & password) const;
	// The same for a key already derived from the password and the wallet's salt
	bool unlocked_with (nano::wallet::transaction const &, nano::raw_key const & password_key) const;
	// Atomically clears the password, locking the wallet; serialized against rekey and attempt_password
	void password_clear ();
	nano::raw_key seed (nano::wallet::transaction const &, nano::wallet::wallet_cipher const &) const;
	void seed_set (nano::wallet::write_transaction const &, nano::wallet::wallet_cipher const &, nano::raw_key const & seed);
	nano::wallet::key_type key_type (value const &) const;
	// Allocates the next account: inserts at the stored index and advances it, skipping indexes whose accounts the wallet can already sign for
	nano::public_key insert_deterministic (nano::wallet::write_transaction const &, nano::wallet::wallet_cipher const &);
	// Creates the account at an explicit index unless the wallet can already sign for it, leaving the stored index alone so sequential allocation still fills the indexes below it
	insert_deterministic_result insert_deterministic (nano::wallet::write_transaction const &, nano::wallet::wallet_cipher const &, uint32_t index);
	// Restores the exact seed index, keeping an entry the wallet can already sign with
	nano::public_key deterministic_restore (nano::wallet::write_transaction const &, nano::wallet::wallet_cipher const &, uint32_t index);
	nano::raw_key deterministic_key (nano::wallet::transaction const &, nano::wallet::wallet_cipher const &, uint32_t index) const;
	uint32_t deterministic_index_get (nano::wallet::transaction const &) const;
	void deterministic_index_set (nano::wallet::write_transaction const &, uint32_t index);
	void deterministic_clear (nano::wallet::write_transaction const &);
	nano::uint256_union salt_get (nano::wallet::transaction const &) const;
	nano::uint256_union check_value_get (nano::wallet::transaction const &) const;
	bool is_representative (nano::wallet::transaction const &) const;
	nano::account representative (nano::wallet::transaction const &) const;
	void representative_set (nano::wallet::write_transaction const &, nano::account const & rep);

	// Stores a private key encrypted under its account, replacing any entry the account had, and returns the account
	nano::public_key insert_adhoc (nano::wallet::write_transaction const &, nano::wallet::wallet_cipher const &, nano::raw_key const & prv);
	// Adds a watch-only entry for the account unless the wallet holds one already, refusing a key that is no account
	[[nodiscard]] result<void> insert_watch (nano::wallet::write_transaction const &, nano::account const & pub);
	// Erases the account's entry, refusing an account the wallet does not hold
	[[nodiscard]] result<void> erase (nano::wallet::write_transaction const &, nano::account const & pub);
	// Stored entry of an account or a special slot, a zero entry when there is none
	value entry_get_raw (nano::wallet::transaction const &, nano::account const & pub) const;
	// Stores an entry as it is, for an account or a special slot
	void entry_put_raw (nano::wallet::write_transaction const &, nano::account const & pub, value const & entry);
	// Private key of the account, or the reason there is none: a locked wallet, an account it only watches or does not hold, or key data that does not yield the account's key
	result<nano::raw_key> fetch (nano::wallet::transaction const &, nano::account const & pub) const;
	// The same for a wallet that was unlocked earlier
	result<nano::raw_key> fetch (nano::wallet::transaction const &, nano::wallet::wallet_cipher const &, nano::account const & pub) const;
	// Whether the wallet holds an entry for the account, with a key or watch-only
	bool exists (nano::wallet::transaction const &, nano::account const & pub) const;

	// Refuses transactions from here on while those already open go on, returns false when the store was closed before
	bool close ();
	// Returns once the transactions that were open when the store was closed have ended. The calling thread must have no wallet transaction open
	void wait_closed ();
	// Whether transactions can begin, which may change right after the call
	bool is_open () const;
	// Drops the wallet's table, after which the store must not be used. The store has to be closed and no longer in use, unless the transaction created the wallet
	void destroy (nano::wallet::write_transaction const &);

	// Entry of the account, end when the wallet holds none
	iterator find (nano::wallet::transaction const &, nano::account const & key) const;
	// Entries from key onwards, which includes special slots when key is one
	iterator begin (nano::wallet::transaction const &, nano::account const & key) const;
	// Entries of the wallet's accounts, its special slots are skipped
	iterator begin (nano::wallet::transaction const &) const;
	// Past the wallet's last entry
	iterator end (nano::wallet::transaction const &) const;

	// Every entry of the wallet, the special ones included
	std::deque<entry> entries (nano::wallet::transaction const &) const;

	// Derives the password key with the wallet's salt, read through the transaction
	nano::raw_key derive_key (nano::wallet::transaction const &, std::string const & password) const;
	// Derives the password key from a salt read earlier, so that the slow derivation needs no transaction
	nano::raw_key derive_key (nano::uint256_union const & salt, std::string const & password) const;

	// Sets json to the wallet's export: every entry, the special ones included, with its key data as stored
	void serialize_json (nano::wallet::transaction const &, std::string & json) const;
	// Sets json to the export of entries read earlier, so that the slow formatting needs no transaction
	static void serialize_json (std::deque<entry> const & entries, std::string & json);
	// Writes an export to a file it asks to be readable by its owner only, a file that cannot be opened is skipped silently
	static void write_backup (std::string const & json, std::filesystem::path const & path);

	// Moves the signing keys of all the accounts out of source, or none of them and the reason one is unavailable
	[[nodiscard]] result<void> move (nano::wallet::write_transaction const &, wallet_store & source, std::vector<nano::public_key> const & keys);
	// Takes over every entry of source it can read, returns the reason one could not be read
	[[nodiscard]] result<void> import (nano::wallet::write_transaction const &, wallet_store & source);

	// Work cached for an account the wallet holds, which is zero when none was cached, refusing an account it does not hold
	result<uint64_t> work_get (nano::wallet::transaction const &, nano::public_key const & pub) const;
	// Caches work for an account the wallet holds a key for, refusing one it only watches or does not hold
	[[nodiscard]] result<void> work_put (nano::wallet::write_transaction const &, nano::public_key const & pub, uint64_t work);

	// Version of the format the wallet is stored in
	unsigned version (nano::wallet::transaction const &) const;
	// Records the version of the format the wallet is stored in
	void version_put (nano::wallet::write_transaction const &, unsigned version);

public:
	nano::fan password;
	nano::fan wallet_key_mem;
	nano::kdf & kdf;

private:
	// Serializes compound password/wallet-key operations; the fans are individually synchronized already
	mutable std::recursive_mutex mutex;

private:
	/*
	 * Decrypts the wallet key using whatever the live password fan currently is.
	 * Used only by unlock() and during construction; callers outside wallet_store must go through unlock() so that the password is validated first.
	 */
	nano::raw_key wallet_key_decrypt (nano::wallet::transaction const &) const;
	/*
	 * Decrypts the wallet seed using an already-unlocked cipher.
	 * Centralises the seed_special / seed_iv_index plumbing so callers can't drift.
	 */
	nano::raw_key seed_decrypt (nano::wallet::transaction const &, nano::wallet::wallet_cipher const &) const;

	// Entry of an account the wallet holds, with a key or watch-only, refusing an account it does not hold
	result<value> entry_get (nano::wallet::transaction const &, nano::account const & pub) const;
	// Writes a signing entry unless the wallet can already sign for the account, in which case its entry is kept
	put_outcome entry_put_signing (nano::wallet::write_transaction const &, nano::wallet::wallet_cipher const &, nano::account const & pub, value const & entry);

private:
	// Handle of the wallet's table, which only a transaction that holds the wallet gets
	nano::wallet::wallet_handle const & handle (nano::wallet::transaction const &) const;

private:
	nano::wallet::wallets_backend & backend;

	// The wallet's table in the store, shared with the transactions that hold the wallet
	std::shared_ptr<nano::wallet::wallet_table> const table;

public:
	static unsigned const version_1 = 1; // Earlier version of the stored format, no longer supported
	static unsigned const version_2 = 2; // Earlier version of the stored format, no longer supported
	static unsigned const version_3 = 3; // Earlier version of the stored format, no longer supported
	static unsigned const version_4 = 4; // Current version of the stored format
	static unsigned constexpr version_current = version_4; // Version new wallets are stored in, the only one that is supported
	static nano::account const version_special; // Slot that holds the version of the format the wallet is stored in
	static nano::account const wallet_key_special; // Slot that holds the wallet key, which encrypts the account keys and the seed and is itself encrypted by the password
	static nano::account const salt_special; // Slot that holds the random salt the password key is derived with, which also gives the initialization vectors of the wallet key, the check value and the seed
	static nano::account const check_special; // Slot that holds the check value, zero encrypted by the wallet key, which tells whether a password is the right one
	static nano::account const representative_special; // Slot that holds the representative the wallet opens new accounts with
	static nano::account const seed_special; // Slot that holds the seed the deterministic accounts are derived from, encrypted by the wallet key
	static nano::account const deterministic_index_special; // Slot that holds the seed index the wallet creates its next account at
	static std::size_t const check_iv_index; // Half of the salt that is the initialization vector of the check value
	static std::size_t const seed_iv_index; // Half of the salt that is the initialization vector of the seed
	static int const special_count; // Number of special slots, whose keys are the numbers below it and so no accounts
	static std::array<nano::account, 5> const required_specials; // Special slots a table or an export has to hold to be a wallet
	static std::string const default_password; // Password a new wallet is made with, the empty one

	friend class wallets;
};

// When the work for an account's next block is generated
enum class next_work
{
	precache, // Ahead of the block, unless the node has precaching turned off
	on_demand // When the block is made, if it comes without work of its own
};

// A send of the amount from source to destination, for the wallet's block actions
struct send_params
{
	nano::account source;
	nano::account destination;
	nano::uint128_t amount{ 0 };
	uint64_t work{ 0 }; // Work for the block, zero takes the work cached for the account or generates it
};

// A receive of the send into the account, for the wallet's block actions
struct receive_params
{
	nano::account account;
	nano::block_hash send_hash;
	nano::uint128_t amount{ 0 }; // Amount of the send: one below the receive minimum is not received, and queued receives run largest first
	nano::account representative; // Representative of an account the receive opens
	uint64_t work{ 0 }; // Work for the block, zero takes the work cached for the account or generates it
};

// A change of the account's representative, for the wallet's block actions
struct change_params
{
	nano::account account;
	nano::account representative;
	uint64_t work{ 0 }; // Work for the block, zero takes the work cached for the account or generates it
};

/**
 * A wallet is a set of account keys encrypted by a common encryption key
 * It may be destroyed while it is still held. Its operations then leave the store alone and fail, with wallet_not_found where they return a result or an error code, or read as empty
 */
class wallet final : public std::enable_shared_from_this<wallet>
{
public:
	// Outcome of a wallet operation: its value, void when it has none, or the reason it failed
	template <typename T>
	using result = nano::wallet::wallet_result<T>;

	// What a send made
	struct send_result
	{
		nano::block_hash hash; // Hash of the send
		std::shared_ptr<nano::block> block; // The send, empty when it was made earlier under the same id and has been pruned since
	};

	// What changing the seed restored
	struct change_seed_result
	{
		nano::public_key account; // Last account restored from the seed
		uint32_t count; // Accounts restored from the seed, as counted by the transaction that restored them
	};

	// Called with the block a queued action made, or the reason it made none
	using block_callback = std::function<void (result<std::shared_ptr<nano::block>> const &)>;
	// Called with the send a queued send made, or the reason it made none
	using send_callback = std::function<void (result<send_result> const &)>;

public:
	// Opens the wallet in the table, which it only reads, or throws what its store throws for a table that holds no wallet
	wallet (nano::wallet::transaction const &, wallets &, std::shared_ptr<nano::wallet::wallet_table>);

	// Password and lock management
	// Unlocks a wallet that still has the empty password it was created with
	void enter_initial_password ();
	// Unlocks the wallet with the password, a wrong one leaves it locked
	[[nodiscard]] result<void> enter_password (std::string const & password);
	// Changes the password of an unlocked wallet, which stays unlocked with the new one
	[[nodiscard]] result<void> rekey (std::string const & password);
	// Whether the wallet is locked, which a destroyed wallet reads as too
	bool is_locked () const;
	// Locks the wallet by forgetting its password
	void lock ();
	// Whether the wallet is unlocked with the empty password
	bool unlocked_with_empty_password () const;

	// Account management
	// Imports a private key and returns its account, replacing any entry the wallet had for it
	result<nano::public_key> insert_adhoc (nano::raw_key const & prv, next_work next = next_work::precache);
	// Creates the account at a seed index unless the wallet can already sign for it, and returns the account either way
	result<nano::public_key> insert_deterministic (uint32_t index, next_work next = next_work::precache);
	// Creates the wallet's next seed account, skipping indexes whose accounts it can already sign for
	result<nano::public_key> insert_deterministic (next_work next = next_work::precache);
	// Adds a watch-only entry for the account unless the wallet holds one already, refusing a key that is no account
	[[nodiscard]] result<void> insert_watch (nano::public_key const & pub);
	// Adds watch-only entries for all the accounts, or for none of them and the reason: a locked wallet or a key that is no account
	[[nodiscard]] result<void> insert_watch_accounts (std::vector<nano::account> const & accounts);
	// Removes the account from the wallet, refusing it while the wallet is locked or when the wallet does not hold it
	[[nodiscard]] result<void> remove_account (nano::account const & account);
	// Accounts the wallet holds, the watch-only ones included
	std::vector<nano::account> accounts () const;
	// Copies every entry out of the store, the special ones included, wallet_not_found once the wallet is destroyed
	[[nodiscard]] auto entries () const -> result<std::deque<nano::wallet::wallet_store::entry>>;
	// Whether the wallet holds the account, with a key or watch-only
	bool exists (nano::public_key const & pub);
	// Moves the signing keys of all the accounts out of source, or none of them and the reason one is unavailable
	[[nodiscard]] result<void> move_accounts (wallet & source, std::vector<nano::public_key> const & accounts);
	// How the wallet holds the account, watch-only also for one it does not hold
	nano::wallet::key_type key_type (nano::account const & account) const;

	// Seed management
	// Seed the wallet derives its accounts from, which a locked wallet does not give out
	result<nano::raw_key> get_seed () const;
	// Replaces the seed and restores accounts 0..count from it, or up to the highest account in use when count is 0
	result<change_seed_result> change_seed (nano::raw_key const & seed, uint32_t count = 0);
	// Inserts accounts up to the highest one with ledger activity, which a locked wallet refuses
	[[nodiscard]] result<void> deterministic_restore ();
	// Scans accounts from index, returns the highest index with ledger activity, if any
	std::optional<uint32_t> deterministic_check (uint32_t index);
	// Seed index the wallet creates its next account at
	uint32_t get_deterministic_index () const;

	// Representative management
	// Sets the representative the wallet opens new accounts with
	[[nodiscard]] result<void> set_representative (nano::account const & rep);
	// Representative the wallet opens new accounts with, zero for a destroyed wallet
	nano::account get_representative () const;

	// Local wallet representatives
	std::unordered_set<nano::account> reps () const;

	// Key retrieval
	// Private key of the account, or the reason there is none: a locked wallet, an account it only watches or does not hold, or key data that does not yield the account's key
	result<nano::raw_key> fetch_prv (nano::account const & pub) const;

	// Block actions
	// As change_async, but waits for the outcome and returns it
	auto change (change_params, next_work next = next_work::precache) -> result<std::shared_ptr<nano::block>>;
	// Queues a change of the account's representative and calls callback with the block, or with the reason there is none: at once when the wallet cannot sign for the account, action_cancelled when the change never ran
	void change_async (change_params, block_callback callback, next_work next = next_work::precache);
	// As receive_async, but waits for the outcome and returns it
	auto receive (receive_params, next_work next = next_work::precache) -> result<std::shared_ptr<nano::block>>;
	// Queues a receive of the send into the account and calls callback with the block, or with the reason there is none: at once when the wallet cannot sign for the account, action_cancelled when the receive never ran
	void receive_async (receive_params, block_callback callback, next_work next = next_work::precache);
	// As send_async without an id, but waits for the outcome and returns the send
	auto send (send_params, next_work next = next_work::precache) -> result<std::shared_ptr<nano::block>>;
	// Queues a send and calls callback with it, or with the send already made under the id, or with the reason there is none: at once when the wallet cannot sign for the source, action_cancelled when the send never ran
	void send_async (send_params, send_callback callback, next_work next = next_work::precache, std::optional<std::string> id = {});

	// Work cache
	// Generates work for root and caches it for the account, if root is still its frontier and the wallet holds its key by then
	void work_cache_blocking (nano::account const & account, nano::root const & root);
	// Schedules that work generation for after the precache delay, a later call for the account replaces an earlier one
	void work_ensure (nano::account const & account, nano::root const & root);
	// Work cached for an account the wallet holds, which is zero when none was cached, refusing an account it does not hold
	result<uint64_t> get_work (nano::public_key const & pub) const;
	// Caches work for an account the wallet holds a key for, refusing one it only watches or does not hold
	[[nodiscard]] result<void> set_work (nano::public_key const & pub, uint64_t work);

	// Receivable
	// Receives confirmed receivables above the receive minimum and starts elections for unconfirmed ones, which a locked wallet refuses
	[[nodiscard]] result<void> search_receivable ();

	// Import/export
	// Takes over the entries of a wallet exported as JSON, which password has to unlock, and needs room in the store to open the export as one more wallet
	[[nodiscard]] result<void> import (std::string const & json, std::string const & password);
	// Sets json to the wallet's export, a destroyed wallet leaves it as it is
	void serialize_json (std::string & json);
	// Writes that export to a file, a destroyed wallet writes none
	void write_backup (std::filesystem::path const & path);

public:
	// Told the outcome of every password attempt, in the order of the attempts: whether the wallet is locked, and whether the password was empty
	// Runs within the attempt, so it must not enter a password or lock the wallet itself
	std::function<void (bool, bool)> lock_observer;
	nano::wallet::wallet_store store;
	nano::wallet::wallets & wallets;
	nano::logger & logger;

public: // Internal, exposed for tests
	// Changes the account's representative in the caller's thread, outside the action queue: makes the block, has the node process it and returns it, or the reason there is none
	auto change_action (change_params, next_work next = next_work::precache) -> result<std::shared_ptr<nano::block>>;
	// Receives a send into the account in the caller's thread, outside the action queue: makes the block, has the node process it and returns it, or the reason there is none
	auto receive_action (receive_params, next_work next = next_work::precache) -> result<std::shared_ptr<nano::block>>;
	// Sends the amount from source to destination in the caller's thread, outside the action queue: makes the block, has the node process it and returns it, or the send already made under the id, or the reason there is none
	auto send_action (send_params, next_work next = next_work::precache, std::optional<std::string> const & id = std::nullopt) -> result<send_result>;
	// Gives the block valid work, has the node process it and returns it, or the reason the node did not take it, and schedules work for the account's next block
	auto submit_block (std::shared_ptr<nano::block> const & block, nano::account const & account, next_work next, nano::block_details const & details) -> result<std::shared_ptr<nano::block>>;

private: // Transactions
	// Begins a transaction on the wallet, refused with wallet_not_found once the wallet is destroyed
	auto tx_begin_read () const -> result<nano::wallet::read_transaction>;
	auto tx_begin_write () -> result<nano::wallet::write_transaction>;

private: // Internal implementation methods (accept transactions for batching scenarios)
	// Work for the account's next block: the work given, or the work cached for the account when that is zero, which is zero too when none was cached
	uint64_t work_or_cached (nano::wallet::transaction const &, nano::account const & account, uint64_t work) const;
	// Queues run for an account the wallet can sign for, or calls fail with the reason: at once when it cannot, action_cancelled when run never happens
	void queue_action (nano::account const & account, nano::uint128_t const & priority, std::function<void (wallet &)> run, std::function<void (nano::error_wallet)> fail);
	// Derives the key of a password for this wallet with no transaction open, as that is slow and one derivation waits for another
	result<nano::raw_key> derive_key (std::string const & password) const;
	// Attempts to unlock with the password and queues a receivable search on success
	result<void> enter_password_impl (std::string const & password);
	// Inserts the account at the stored deterministic index and advances it
	nano::public_key insert_deterministic_impl (nano::wallet::write_transaction const &, nano::wallet::wallet_cipher const &, next_work next = next_work::precache);
	// Inserts the account at an explicit index unless the wallet can already sign for it, leaving the stored index untouched
	nano::public_key insert_deterministic_impl (nano::wallet::write_transaction const &, nano::wallet::wallet_cipher const &, uint32_t index, next_work next = next_work::precache);
	// Adds a newly inserted account to the local representatives and refreshes the key cache when it has voting weight, returns true if it did
	bool register_representative (nano::account const &);
	// Schedule work for an inserted account using its current ledger frontier
	void work_ensure (nano::account const & account);
	// Caches work for an account, discarding it if the root is no longer the account frontier or the wallet holds no key for the account
	void work_update_impl (nano::wallet::write_transaction const &, nano::account const & account, nano::root const & root, uint64_t work);
	// Scans the accounts of seed from index, returns the highest index with ledger activity, if any
	std::optional<uint32_t> deterministic_check_impl (nano::raw_key const & seed, uint32_t index) const;
	// Inserts accounts until every index up to and including last exists, returns the last account inserted
	std::optional<nano::public_key> insert_deterministic_up_to_impl (nano::wallet::write_transaction const &, nano::wallet::wallet_cipher const &, uint32_t last);
	// Replaces the seed and inserts accounts 0..last, or only the first one without a last, returns the last account inserted
	nano::public_key change_seed_impl (nano::wallet::write_transaction const &, nano::wallet::wallet_cipher const &, nano::raw_key const & seed, std::optional<uint32_t> last);
	// Inserts accounts up to the highest one with ledger activity
	void deterministic_restore_impl (nano::wallet::write_transaction const &, nano::wallet::wallet_cipher const &);

private:
	nano::locked<std::unordered_set<nano::account>> representatives;

	// Held by a password attempt until it has reported its outcome, and by a lock: the last report is about the last attempt, and no attempt undoes a lock asked for after it
	nano::mutex password_mutex;

public:
	// Consecutive unused accounts scanned past the last used one before a seed scan gives up
	static uint32_t constexpr deterministic_check_gap{ 64 };

	friend class wallets;
};

class wallet_representatives
{
public:
	uint64_t voting{ 0 }; // Number of representatives with at least the configured minimum voting weight
	bool half_principal{ false }; // has representatives with at least 50% of principal representative requirements
	std::unordered_set<nano::account> accounts; // Representatives with at least the configured minimum voting weight
	bool have_half_rep () const
	{
		return half_principal;
	}
	bool exists (nano::account const & rep_a) const
	{
		return accounts.count (rep_a) > 0;
	}
	void clear ()
	{
		voting = 0;
		half_principal = false;
		accounts.clear ();
	}
};

// Local representatives as one completed refresh counted them
struct representative_counts
{
	std::size_t total{ 0 }; // Accounts in the wallets with at least the minimum voting weight, watch-only ones included
	std::size_t unlocked{ 0 }; // Those whose keys the node holds unlocked, so it votes for them
};

// Counts across the node's wallets, for status logging
struct wallets_summary
{
	std::size_t wallets{ 0 }; // Wallets the node holds
	std::size_t locked{ 0 }; // Wallets that cannot sign until they are unlocked
	uint64_t accounts{ 0 }; // Accounts across the wallets, watch-only ones included
	std::optional<representative_counts> representatives; // As the last completed refresh counted them, none before the first one or with voting disabled
};

class wallets_config final
{
public:
	explicit wallets_config (nano::network_constants const &);

	nano::error deserialize (nano::tomlconfig &);
	nano::error serialize (nano::tomlconfig &) const;

public:
	bool work_precache{ true }; // Generate work ahead of a wallet account's next block
	std::chrono::seconds work_precache_delay{ 10 }; // How long a block must stay its account's frontier before work for the next block is generated
};

/**
 * The wallets set is all the wallets a node controls.
 * A node may contain multiple wallets independently encrypted and operated.
 */
class wallets final
{
public:
	// Outcome of an operation on the wallets: its value, void when it has none, or the reason it failed
	template <typename T>
	using result = nano::wallet::wallet_result<T>;

public:
	wallets (
	nano::node &,
	nano::wallet::wallets_backend &,
	nano::ledger &,
	nano::node_config const &,
	nano::network_params const &,
	nano::online_reps &,
	nano::network &,
	nano::stats &,
	nano::logger &);

	~wallets ();

	void start ();
	void stop ();

	// Wallet management
	// Wallet with the id, null when there is none
	std::shared_ptr<wallet> open (nano::wallet_id const &);
	// Creates an empty wallet, or returns the reason: an id that is taken, also by a wallet still being destroyed, or a store that did not take the wallet
	[[nodiscard]] auto create (nano::wallet_id const &) -> result<std::shared_ptr<wallet>>;
	// Creates a wallet from its JSON export, or returns the reason: one of those of create (), or an export that cannot be read
	[[nodiscard]] auto create_from_json (nano::wallet_id const &, std::string const & json) -> result<std::shared_ptr<wallet>>;
	// Destroys the wallet with the id and everything it holds, refusing an id no wallet has
	[[nodiscard]] result<void> destroy (nano::wallet_id const &);
	// Opens the wallets added to the store and closes those removed from it since they were loaded
	void reload ();
	// Forgets the ids that sends were made under, so that a repeated id sends again
	void clear_send_ids ();

	// Wallet queries, each returns a consistent snapshot of the wallets that are open: neither one being created nor one being destroyed
	std::unordered_map<nano::wallet_id, std::shared_ptr<wallet>> all_wallets () const;
	std::vector<nano::wallet_id> wallet_ids () const;
	std::size_t wallet_count () const;

	// Counts across the wallets for status logging, the representatives as the last completed refresh counted them
	wallets_summary summary () const;

	// Account lookup
	bool exists (nano::account const &);
	bool exists_any (nano::account const &, nano::account const &);

	// Receivable
	// Searches the wallet with the id for receivables, refusing an id no wallet has and a locked wallet
	[[nodiscard]] result<void> search_receivable (nano::wallet_id const &);
	// Searches every wallet that is unlocked
	void search_receivable_all ();
	// Receives a cemented send into every local wallet that holds its destination
	void receive_cemented_send (nano::block_hash const & send_hash, nano::account const & destination);
	// Receive minimum, the smallest amount the wallets receive on their own
	nano::amount get_receive_minimum () const;
	// Changes the receive minimum until the node restarts, leaving the configured one as it is
	void set_receive_minimum (nano::amount const & amount);

	// Wallet actions queue
	// Runs the queued actions on the calling thread until the wallets stop
	void do_wallet_actions ();
	// Queues an action for the wallet, run one at a time and highest priority first, or calls cancel when it will not run because the wallets stop or the wallet is destroyed
	void queue_action (nano::uint128_t const & priority, std::shared_ptr<wallet> const &, std::function<void (wallet &)> action, std::function<void ()> cancel = {});

	// Representatives
	void foreach_representative (std::function<void (nano::public_key const &, nano::raw_key const &)> const & action);
	bool check_rep (nano::account const &);
	void refresh_reps ();
	wallet_representatives reps () const;
	// Cached check whether any local wallet representative has voting weight
	bool have_voting_reps () const;

	/// Returns a signer that iterates over all representatives in the wallet
	using signer_t = std::function<void (std::function<void (nano::public_key const &, nano::raw_key const &)> const &)>;
	signer_t signer ();

	nano::container_info container_info () const;

public: // Dependencies
	nano::node & node;
	nano::wallet::wallets_backend & backend;
	nano::ledger & ledger;
	nano::node_config const & config;
	nano::network_params const & network_params;
	nano::online_reps & online_reps;
	nano::network & network;
	nano::stats & stats;
	nano::logger & logger;

public:
	std::function<void (bool)> observer;

	struct queued_action
	{
		std::shared_ptr<wallet> target;
		std::function<void (wallet &)> run;
		std::function<void ()> cancel;
	};
	std::multimap<nano::uint128_t, queued_action, std::greater<nano::uint128_t>> actions;
	nano::locked<std::unordered_map<nano::account, nano::root>> delayed_work;

	nano::kdf kdf;

	// Guards actions, taken last: nothing is locked or begun while it is held
	mutable nano::mutex action_mutex;

	// Held by the scan threads from checking stopped until they wait, so that stop () does not slip in between
	nano::mutex scan_mutex;

	nano::condition_variable condition;
	nano::condition_variable reps_condition;
	nano::condition_variable receivable_condition;
	std::atomic<bool> stopped{ false };
	std::thread thread;
	std::thread reps_thread;
	std::thread receivable_thread;

	nano::thread_pool workers;

	static nano::uint128_t const generate_priority;
	static nano::uint128_t const high_priority;

private:
	// Adds the wallet that construct makes, or returns the reason: an id that is taken, or what construct threw
	auto create_impl (nano::wallet_id const &, std::function<std::shared_ptr<wallet> (nano::wallet::write_transaction &)> const & construct) -> result<std::shared_ptr<wallet>>;
	// Whether the store has a table for the wallet, which it can have without the wallet being loaded
	bool is_stored (nano::wallet::transaction const &, nano::wallet_id const &) const;

	// One transaction and the open wallets it holds
	struct open_wallets
	{
		nano::wallet::read_transaction txn;
		std::unordered_map<nano::wallet_id, std::shared_ptr<wallet>> wallets;
	};

	// Begins one read transaction on every wallet that is open, for a lookup or a scan that sees them all as of the same moment
	auto tx_begin_read_all () const -> open_wallets;

	// Rescans the local representatives periodically, logging the ones the first scan finds
	void run_reps_scan ();
	// Logs the local representatives found so far
	void log_reps () const;

	void run_receivable_scan ();
	bool check_rep_impl (wallet_representatives &, nano::account const &, nano::uint128_t const & half_principal_weight);
	// Rebuilds the local representatives from the accounts in the wallets, returns the accounts it found
	std::unordered_set<nano::account> refresh_rep_index ();
	// Rebuilds the keys of the local representatives the node holds unlocked, returns the accounts whose keys it holds
	std::unordered_set<nano::account> refresh_rep_keys_cache ();
	// Whether wallets generate work ahead of an account's next block, as configured unless the node flag turns it off
	bool work_precache_enabled () const;

private:
	// All loaded wallets, nothing else is locked or begun while the list is locked. Changed only inside a wallet write transaction, so that whoever has one open finds a wallet here for every table in the store
	nano::locked<std::unordered_map<nano::wallet_id, std::shared_ptr<wallet>>> items;

	mutable nano::locked<wallet_representatives> representatives;
	std::atomic<bool> have_voting_reps_m{ false }; // True if any local representative has voting weight
	nano::locked<std::vector<std::pair<nano::public_key, std::unique_ptr<nano::fan>>>> rep_keys_cache;

	// Local representatives as the last completed refresh counted them, none before the first one or with voting disabled
	nano::locked<std::optional<representative_counts>> rep_counts;

	// Receive minimum in effect, which starts out as the configured one
	nano::locked<nano::amount> receive_minimum;

	// Lets one full refresh of the local representatives run at a time, so that the counts published last are the newest, taken before rep_keys_refresh_mutex
	nano::mutex reps_refresh_mutex;

	// Lets one refresh of rep_keys_cache run at a time, so that the keys installed last are the newest
	nano::mutex rep_keys_refresh_mutex;

	friend class wallet;
};

/** Opens the wallet \p config points at and points \p config at one of its accounts, falling back to an existing wallet or account and creating one when there is none */
wallet_result<std::shared_ptr<wallet>> open_configured_wallet (wallets &, nano::wallet_config & config);

// Reason the wallet reports for a block that made no progress, block_rejected only when the node dropped it for good
nano::error_wallet to_error_wallet (nano::block_status);
}
