#pragma once

#include <nano/lib/config.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/signature_verification.hpp>
#include <nano/lib/timer.hpp>
#include <nano/secure/account_info.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/fwd.hpp>
#include <nano/secure/generate_cache_flags.hpp>
#include <nano/secure/network_params.hpp>
#include <nano/secure/pending_info.hpp>
#include <nano/secure/rep_weights.hpp>
#include <nano/secure/transaction.hpp>
#include <nano/store/ledger_store.hpp>
#include <nano/weights/bootstrap_weights.hpp>

#include <deque>
#include <map>
#include <memory>
#include <span>

namespace nano
{
class ledger;
class ledger_set_any;
class ledger_set_cemented;

class ledger_cache
{
	friend class ledger;

private:
	std::atomic<uint64_t> cemented_count{ 0 };
	std::atomic<uint64_t> block_count{ 0 };
	std::atomic<uint64_t> pruned_count{ 0 };
	std::atomic<uint64_t> account_count{ 0 };
};

/**
 * Ledger behavior requested by the caller at construction
 */
struct ledger_options
{
	nano::generate_cache_flags generate_cache{};
	nano::uint128_t min_rep_weight{ 0 };
	uint64_t max_backlog{ 0 };
	bool enable_pruning{ false };
	bool enable_topo_index{ true };
	bool enable_extended_ledger_index{ false };
};

/**
 * Persisted properties of the ledger data, loaded from the store and authoritative
 */
struct ledger_flags
{
	bool pruning{ false };
	bool topo_index{ false };
	bool account_delegator_by_weight_index{ false };
	bool account_receivable_by_amount_index{ false };
	bool receive_block_by_send_block_index{ false };
	bool account_block_by_height_index{ false };

	bool any_extended_ledger_index_enabled () const
	{
		return account_delegator_by_weight_index || account_receivable_by_amount_index || receive_block_by_send_block_index || account_block_by_height_index;
	}

	bool all_extended_ledger_indices_enabled () const
	{
		return account_delegator_by_weight_index && account_receivable_by_amount_index && receive_block_by_send_block_index && account_block_by_height_index;
	}
};

class ledger final
{
	template <typename T>
	friend class receivable_iterator;

public:
	ledger (nano::store::ledger_store &, nano::network_params const &, nano::stats &, nano::logger &, ledger_options = {});
	~ledger ();

	/** Start read-write transaction */
	secure::write_transaction tx_begin_write (nano::store::writer guard_type = nano::store::writer::generic) const;
	/** Start read-only transaction */
	secure::read_transaction tx_begin_read () const;

	/**
	 * Returns the vote weight of the given representative from the in-memory cache, without a database lookup.
	 * Returns 0 when the weight is below the cache minimum.
	 * Returns the preconfigured bootstrap weight until the bootstrap height is reached.
	 */
	nano::uint128_t weight (nano::account const &) const;
	/**
	 * Returns the vote weights of all given representatives from the in-memory cache as one consistent snapshot, without a database lookup.
	 * Every requested representative has an entry, 0 when its weight is below the cache minimum.
	 * Returns the preconfigured bootstrap weights until the bootstrap height is reached.
	 */
	nano::rep_weight_map weights (std::span<nano::account const>) const;
	/**
	 * Same snapshot without a map: writes the vote weight of `reps[i]` to `weights[i]`, which allocates nothing.
	 */
	void weights (std::span<nano::account const> reps, std::span<nano::uint128_t> weights) const;
	/**
	 * Returns the vote weights of all representatives with a cached weight as one consistent snapshot, without a database lookup.
	 * Returns the preconfigured bootstrap weights until the bootstrap height is reached.
	 */
	nano::rep_weight_map rep_weights_snapshot () const;
	/**
	 * Returns the vote weight of the given representative from the database, exact and unaffected by the cache minimum or bootstrap weights.
	 */
	nano::uint128_t weight_exact (secure::transaction const &, nano::account const &) const;

	nano::uint128_t account_receivable (secure::transaction const &, nano::account const &, bool = false) const;
	std::shared_ptr<nano::block> forked_block (secure::transaction const &, nano::block const &);
	nano::root latest_root (secure::transaction const &, nano::account const &);
	nano::block_hash representative_block (secure::transaction const &, nano::block_hash const &);
	std::string block_text (char const *);
	std::string block_text (nano::block_hash const &);
	std::deque<std::shared_ptr<nano::block>> random_blocks (secure::transaction const &, size_t count) const;
	std::optional<nano::pending_info> pending_info (secure::transaction const &, nano::pending_key const & key) const;
	std::deque<std::shared_ptr<nano::block>> cement (secure::write_transaction &, nano::block_hash const & hash, size_t max_blocks = 1024 * 128);
	/// Processes a block into the ledger, reusing an upfront verdict when it covers exactly the signature the ledger would check
	nano::block_status process (secure::write_transaction const &, std::shared_ptr<nano::block> block, std::optional<nano::signature_verification> const & verification = std::nullopt);
	bool rollback (secure::write_transaction const &, nano::block_hash const &, std::deque<std::shared_ptr<nano::block>> & rollback_list, size_t depth = 0, size_t max_depth = nano::ledger_max_rollback_depth ());
	bool rollback (secure::write_transaction const &, nano::block_hash const &);
	void update_account (secure::write_transaction const &, nano::account const &, nano::account_info const &, nano::account_info const &);
	void put_block (nano::store::write_transaction const &, nano::block_hash const &, nano::block const &);
	void del_block (nano::store::write_transaction const &, nano::block_hash const &, nano::block const &);
	void put_pending (nano::store::write_transaction const &, nano::pending_key const &, nano::pending_info const &);
	void del_pending (nano::store::write_transaction const &, nano::pending_key const &, nano::pending_info const &);
	uint64_t pruning_action (secure::write_transaction &, nano::block_hash const &, uint64_t const);
	bool is_epoch_link (nano::link const &) const;
	std::optional<nano::block_hash> find_block_hash_by_height (secure::transaction const &, nano::account const &, uint64_t height) const;
	std::shared_ptr<nano::block> find_receive_block_by_send_hash (secure::transaction const &, nano::account const & destination, nano::block_hash const & send_block_hash);
	std::optional<nano::account> linked_account (secure::transaction const &, nano::block const &);
	/// Account that must have signed the block, nullopt when the ledger lacks the predecessor needed to tell
	std::optional<nano::account> block_signer (secure::transaction const &, nano::block const &) const;
	/// Whether the block could be an epoch block, judged by the block alone: a state block whose link reads like an epoch link, of an epoch this node knows or not
	static bool could_be_epoch (nano::block const &);
	/// Account that signs the epoch blocks carrying the link, which must be exactly the link of a released epoch, see is_epoch_link ()
	nano::account epoch_signer (nano::link const &) const;
	/// Link carried by the epoch blocks that upgrade accounts to the epoch, which must be a released one above epoch 0
	nano::link epoch_link (nano::epoch) const;
	bool bootstrap_height_reached () const;

	static nano::epoch version (nano::block const & block);
	nano::epoch version (secure::transaction const &, nano::block_hash const & hash) const;

	/**
	 * Finds a block by hash, falling back to root-based lookups
	 * Searches: (1) direct hash lookup, (2) successor of root, (3) open block of root-as-account
	 */
	std::shared_ptr<nano::block> block_find (secure::transaction const &, nano::block_hash const &, nano::root const &) const;

	/**
	 * Checks if a block exists in the ledger but has not yet been cemented
	 */
	bool block_uncemented (secure::transaction const &, nano::block_hash const &) const;

	/**
	 * Checks if all blocks that this block depends on are cemented (or pruned)
	 */
	bool dependencies_cemented (secure::transaction const &, nano::block const &) const;

	/**
	 * Computes the priority balance and timestamp for bucket-based prioritization
	 */
	using block_priority_result = std::pair<nano::amount, nano::priority_timestamp>;
	block_priority_result block_priority (secure::transaction const &, nano::block const &) const;

	void verify_consistency (secure::transaction const &) const;

	uint64_t cemented_count () const;
	uint64_t block_count () const;
	uint64_t account_count () const;
	uint64_t pruned_count () const;
	uint64_t backlog_size () const;
	uint64_t max_backlog () const;

	nano::container_info container_info () const;

public: // Index management
	/**
	 * Permanently mark the ledger as pruned; one-way, idempotent.
	 * Requires the topology index and all extended ledger indices to be disabled.
	 */
	void enable_pruning ();

	/**
	 * Walk every block in the ledger, compute and persist its topology height, then enable the topology index flag
	 * Intended as a one-time offline upgrade for ledgers initialized before the topology index existed
	 */
	void populate_topo_index ();

	/**
	 * Drop the topology index table and disable the topology index flag.
	 * Intended for users who need to enable pruning, which is incompatible with the topology index.
	 */
	void drop_topo_index ();

	/**
	 * Populate any missing extended ledger index tables, then enable each rebuilt index flag.
	 * Intended as a one-time offline upgrade for ledgers initialized before one or more extended indices existed.
	 */
	void populate_extended_ledger_indices ();

	/**
	 * Walk every account in the ledger, index delegators by representative, balance, and account, then enable the delegator weight index flag.
	 * Intended as part of the extended ledger index upgrade for ledgers initialized before the delegator weight index existed.
	 */
	void populate_account_delegator_by_weight_index ();

	/**
	 * Walk every pending entry in the ledger, index receivables by destination account, amount, and block hash, then enable the receivable amount index flag.
	 * Intended as part of the extended ledger index upgrade for ledgers initialized before the receivable amount index existed.
	 */
	void populate_account_receivable_by_amount_index ();

	/**
	 * Walk every receive block in the ledger, map its source send hash to the receive block hash, then enable the receive block lookup index flag.
	 * Intended as part of the extended ledger index upgrade for ledgers initialized before the receive block lookup index existed.
	 */
	void populate_receive_block_by_send_block_index ();

	/**
	 * Walk every account chain in account and height order, map account and block height to block hash, then enable the account block height index flag.
	 * Intended as part of the extended ledger index upgrade for ledgers initialized before the account block height index existed.
	 */
	void populate_account_block_by_height_index ();

	/**
	 * Drop all extended ledger index tables and disable their index flags.
	 * Intended for users who need to enable pruning, which is incompatible with extended ledger indices.
	 */
	void drop_extended_ledger_indices ();

public:
	static nano::uint128_t const unit;

	nano::ledger_constants const & constants;
	nano::work_thresholds const & work;
	nano::store::ledger_store & store;
	nano::stats & stats;
	nano::logger & logger;

public:
	nano::ledger_options const options;
	nano::ledger_flags flags;
	nano::ledger_cache cache;
	nano::rep_weights rep_weights;

public:
	uint64_t const max_backlog_size{ 0 };

	nano::bootstrap_weights bootstrap_weights{};

public:
	/**
	 * Seed a fresh ledger store with genesis state. Aborts if the store is not empty.
	 */
	static void seed_genesis (nano::store::ledger_store &, nano::store::write_transaction const &, nano::ledger_constants const &, ledger_options const & = {});

private:
	void initialize ();
	void initialize_extended_ledger_indices ();

	void cement_one (secure::write_transaction &, nano::block const & block);

	std::unique_ptr<ledger_set_any> any_impl;
	std::unique_ptr<ledger_set_cemented> cemented_impl;

public:
	ledger_set_any & any;
	ledger_set_cemented & cemented;
};
}
