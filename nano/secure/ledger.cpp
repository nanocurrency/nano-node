#include <nano/crypto_lib/random_pool.hpp>
#include <nano/lib/block_type.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/bounded_dfs.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/formatting.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/utility.hpp>
#include <nano/lib/work.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_processor.hpp>
#include <nano/secure/ledger_rollback.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/secure/ledger_set_cemented.hpp>
#include <nano/secure/network_params.hpp>
#include <nano/secure/rep_weights.hpp>
#include <nano/store/ledger/account.hpp>
#include <nano/store/ledger/block.hpp>
#include <nano/store/ledger/confirmation_height.hpp>
#include <nano/store/ledger/extended/account_block_by_height.hpp>
#include <nano/store/ledger/extended/account_delegator_by_weight.hpp>
#include <nano/store/ledger/extended/account_receivable_by_amount.hpp>
#include <nano/store/ledger/extended/receive_block_by_send_block.hpp>
#include <nano/store/ledger/final_vote.hpp>
#include <nano/store/ledger/online_weight.hpp>
#include <nano/store/ledger/peer.hpp>
#include <nano/store/ledger/pending.hpp>
#include <nano/store/ledger/pruned.hpp>
#include <nano/store/ledger/rep_weight.hpp>
#include <nano/store/ledger/topology.hpp>
#include <nano/store/ledger/version.hpp>
#include <nano/store/ledger_store.hpp>

#include <algorithm>
#include <stack>

#include <cryptopp/words.h>

nano::ledger::ledger (nano::store::ledger_store & store_a, nano::network_params const & params_a, nano::stats & stats_a, nano::logger & logger_a, ledger_options options_a) :
	constants{ params_a.ledger },
	work{ params_a.work },
	store{ store_a },
	stats{ stats_a },
	logger{ logger_a },
	options{ options_a },
	rep_weights{ store_a.rep_weight, options_a.min_rep_weight },
	max_backlog_size{ options_a.max_backlog },
	any_impl{ std::make_unique<ledger_set_any> (*this) },
	cemented_impl{ std::make_unique<ledger_set_cemented> (*this) },
	any{ *any_impl },
	cemented{ *cemented_impl }
{
	initialize ();
}

nano::ledger::~ledger ()
{
}

auto nano::ledger::tx_begin_write (nano::store::writer guard_type) const -> secure::write_transaction
{
	auto guard = store.write_queue.wait (guard_type);
	auto txn = store.tx_begin_write ();
	return secure::write_transaction{ std::move (txn), std::move (guard) };
}

auto nano::ledger::tx_begin_read () const -> secure::read_transaction
{
	return secure::read_transaction{ store.tx_begin_read () };
}

void nano::ledger::seed_genesis (nano::store::ledger_store & store, nano::store::write_transaction const & txn, nano::ledger_constants const & constants, ledger_options const & options)
{
	release_assert (store.empty (txn), "attempt to seed a non-empty ledger store");
	release_assert (constants.genesis->has_sideband ());
	release_assert (!(options.enable_pruning && options.enable_topo_index), "pruning is incompatible with the topo index, initialize a pruned ledger with --disable_topo_index");

	store.block.put (txn, constants.genesis->hash (), *constants.genesis);

	store.confirmation_height.put (txn, constants.genesis->account (),
	nano::confirmation_height_info{ /* height */ 1, /* frontier */ constants.genesis->hash () });

	store.account.put (txn, constants.genesis->account (),
	nano::account_info{
	/* head */ constants.genesis->hash (),
	/* representative */ constants.genesis->account (),
	/* open_block */ constants.genesis->hash (),
	/* balance */ std::numeric_limits<nano::uint128_t>::max (),
	/* modified */ nano::seconds_since_epoch (),
	/* block_count */ 1,
	/* epoch */ nano::epoch::epoch_0 });

	store.rep_weight.put (txn, constants.genesis->account (), std::numeric_limits<nano::uint128_t>::max ());

	if (options.enable_pruning)
	{
		store.meta.put_flag (txn, nano::store::meta_key::pruning_enabled, true);
	}
	if (options.enable_topo_index)
	{
		store.topology.put (txn, { /* topo_height */ 1, /* hash */ constants.genesis->hash () });
		store.meta.put_flag (txn, nano::store::meta_key::topo_index_enabled, true);
	}

	store.meta.put_version (txn, nano::store::ledger_store::version_current);
}

void nano::ledger::initialize ()
{
	debug_assert (rep_weights.empty ());

	logger.info (nano::log::type::ledger, "Loading ledger, this may take a while...");

	bool is_initialized = false;
	{
		auto const transaction = store.tx_begin_read ();
		is_initialized = (store.account.begin (transaction) != store.account.end (transaction));
	}
	if (!is_initialized && store.get_mode () != nano::store::open_mode::read_only)
	{
		// Store was empty meaning we just created it, seed it with genesis state
		logger.info (nano::log::type::ledger, "Initializing ledger with genesis: {}", constants.genesis->hash ());

		auto transaction = store.tx_begin_write ();
		seed_genesis (store, transaction, constants, options);
	}

	// Load ledger flags
	{
		auto const transaction = store.tx_begin_read ();
		flags.pruning = store.meta.get_flag (transaction, nano::store::meta_key::pruning_enabled);
		flags.topo_index = store.meta.get_flag (transaction, nano::store::meta_key::topo_index_enabled);
		flags.account_delegator_by_weight_index = store.meta.get_flag (transaction, nano::store::meta_key::account_delegator_by_weight_index_enabled);
		flags.account_receivable_by_amount_index = store.meta.get_flag (transaction, nano::store::meta_key::account_receivable_by_amount_index_enabled);
		flags.receive_block_by_send_block_index = store.meta.get_flag (transaction, nano::store::meta_key::receive_block_by_send_block_index_enabled);
		flags.account_block_by_height_index = store.meta.get_flag (transaction, nano::store::meta_key::account_block_by_height_index_enabled);

		logger.debug (nano::log::type::ledger, "Ledger flags loaded: pruning={}, topo_index={}, account_delegator_by_weight={}, account_receivable_by_amount={}, receive_block_by_send_block={}, account_block_by_height={}",
		flags.pruning,
		flags.topo_index,
		flags.account_delegator_by_weight_index,
		flags.account_receivable_by_amount_index,
		flags.receive_block_by_send_block_index,
		flags.account_block_by_height_index);

		// Persisted flags must form a valid combination and every index flag needs its backing table
		// Skipped without the consistency check so the --drop_* recovery commands can still open such a store
		if (options.generate_cache.consistency_check)
		{
			release_assert (!(flags.pruning && flags.topo_index), "ledger has both pruning and the topology index enabled, run --drop_topo_index to recover");
			release_assert (!(flags.pruning && flags.any_extended_ledger_index_enabled ()), "ledger has both pruning and extended ledger indices enabled, run --drop_extended_ledger_indices to recover");
			release_assert (!flags.account_delegator_by_weight_index || store.extended.account_delegator_by_weight.present (), "delegator weight index flag is set but its table is absent, run --drop_extended_ledger_indices to recover");
			release_assert (!flags.account_receivable_by_amount_index || store.extended.account_receivable_by_amount.present (), "receivable amount index flag is set but its table is absent, run --drop_extended_ledger_indices to recover");
			release_assert (!flags.receive_block_by_send_block_index || store.extended.receive_block_by_send_block.present (), "receive block lookup index flag is set but its table is absent, run --drop_extended_ledger_indices to recover");
			release_assert (!flags.account_block_by_height_index || store.extended.account_block_by_height.present (), "account block height index flag is set but its table is absent, run --drop_extended_ledger_indices to recover");
		}
	}

	// Apply the requested one-way pruning transition, making the pruning flag authoritative from here on
	if (options.enable_pruning)
	{
		enable_pruning ();
	}

	auto const & generate_cache_flags = options.generate_cache;

	if (generate_cache_flags.account_count || generate_cache_flags.block_count)
	{
		logger.debug (nano::log::type::ledger, "Generating block count cache...");

		store.account.for_each_par (
		[this] (store::read_transaction const &, auto i, auto n) {
			uint64_t block_count_l{ 0 };
			uint64_t account_count_l{ 0 };
			for (; i != n; ++i)
			{
				nano::account_info const & info (i->second);
				block_count_l += info.block_count;
				++account_count_l;
			}
			this->cache.block_count += block_count_l;
			this->cache.account_count += account_count_l;
		});

		logger.debug (nano::log::type::ledger, "Block count cache generated");
	}

	if (generate_cache_flags.cemented_count)
	{
		logger.debug (nano::log::type::ledger, "Generating cemented count cache...");

		store.confirmation_height.for_each_par (
		[this] (store::read_transaction const &, auto i, auto n) {
			uint64_t cemented_count_l (0);
			for (; i != n; ++i)
			{
				cemented_count_l += i->second.height;
			}
			this->cache.cemented_count += cemented_count_l;
		});

		logger.debug (nano::log::type::ledger, "Cemented count cache generated");
	}

	{
		logger.debug (nano::log::type::ledger, "Generating pruned count cache...");

		auto transaction = store.tx_begin_read ();
		cache.pruned_count = store.pruned.count (transaction);

		logger.debug (nano::log::type::ledger, "Pruned count cache generated");

		// The persisted pruning flag is authoritative, pruned entries must never exist without it
		if (options.generate_cache.consistency_check)
		{
			release_assert (flags.pruning || cache.pruned_count == 0, "ledger contains pruned blocks but is not marked as pruned", std::to_string (cache.pruned_count));
		}
	}

	if (generate_cache_flags.reps)
	{
		logger.debug (nano::log::type::ledger, "Generating representative weights cache...");

		store.rep_weight.for_each_par (
		[this] (store::read_transaction const &, auto i, auto n) {
			nano::rep_weights rep_weights_l{ this->store.rep_weight };
			for (; i != n; ++i)
			{
				rep_weights_l.put (i->first, i->second.number ());
			}
			this->rep_weights.append_from (rep_weights_l);
		});

		store.pending.for_each_par (
		[this] (store::read_transaction const &, auto i, auto n) {
			nano::rep_weights rep_weights_l{ this->store.rep_weight };
			for (; i != n; ++i)
			{
				rep_weights_l.put_unused (i->second.amount.number ());
			}
			this->rep_weights.append_from (rep_weights_l);
		});

		logger.debug (nano::log::type::ledger, "Representative weights cache generated");
	}

	// Use larger precision types to detect potential overflow issues
	nano::uint256_t active_balance, pending_balance, burned_balance;

	if (generate_cache_flags.consistency_check)
	{
		logger.debug (nano::log::type::ledger, "Verifying ledger balance consistency...");

		// Verify sum of all account and pending balances
		nano::locked<nano::uint256_t> active_balance_s{ 0 };
		nano::locked<nano::uint256_t> pending_balance_s{ 0 };
		nano::locked<nano::uint256_t> burned_balance_s{ 0 };

		store.account.for_each_par (
		[&] (store::read_transaction const &, auto i, auto n) {
			nano::uint256_t balance_l{ 0 };
			nano::uint256_t burned_l{ 0 };
			for (; i != n; ++i)
			{
				nano::account_info const & info = i->second;
				if (i->first == constants.burn_account)
				{
					burned_l += info.balance.number ();
				}
				else
				{
					balance_l += info.balance.number ();
				}
			}
			(*active_balance_s.lock ()) += balance_l;
			release_assert (burned_l == 0); // The burn account should not have any active balance
		});

		store.pending.for_each_par (
		[&] (store::read_transaction const &, auto i, auto n) {
			nano::uint256_t balance_l{ 0 };
			nano::uint256_t burned_l{ 0 };
			for (; i != n; ++i)
			{
				nano::pending_key const & key = i->first;
				nano::pending_info const & info = i->second;
				if (key.account == constants.burn_account)
				{
					burned_l += info.amount.number ();
				}
				else
				{
					balance_l += info.amount.number ();
				}
			}
			(*pending_balance_s.lock ()) += balance_l;
			(*burned_balance_s.lock ()) += burned_l;
		});

		active_balance = *active_balance_s.lock ();
		pending_balance = *pending_balance_s.lock ();
		burned_balance = *burned_balance_s.lock ();

		release_assert (active_balance <= std::numeric_limits<nano::uint128_t>::max ());
		release_assert (pending_balance <= std::numeric_limits<nano::uint128_t>::max ());
		release_assert (burned_balance <= std::numeric_limits<nano::uint128_t>::max ());

		release_assert (active_balance + pending_balance + burned_balance == constants.genesis_amount, "ledger corruption detected: account and pending balances do not match genesis amount", to_string (active_balance) + " + " + to_string (pending_balance) + " + " + to_string (burned_balance) + " != " + to_string (constants.genesis_amount));
		release_assert (active_balance == rep_weights.get_weight_committed (), "ledger corruption detected: active balance does not match committed representative weights", to_string (active_balance) + " != " + to_string (rep_weights.get_weight_committed ()));
		release_assert (pending_balance + burned_balance == rep_weights.get_weight_unused (), "ledger corruption detected: pending balance does not match unused representative weights", to_string (pending_balance) + " != " + to_string (rep_weights.get_weight_unused ()));

		logger.debug (nano::log::type::ledger, "Ledger balance consistency verified");
	}
	else
	{
		logger.warn (nano::log::type::ledger, "Ledger consistency check skipped; ensure your environment provides data-integrity safeguards");
	}

	if (generate_cache_flags.reps && generate_cache_flags.consistency_check)
	{
		logger.debug (nano::log::type::ledger, "Verifying total weights consistency...");

		rep_weights.verify_consistency (static_cast<nano::uint128_t> (burned_balance));

		logger.debug (nano::log::type::ledger, "Total weights consistency verified");
	}

	logger.info (nano::log::type::ledger, "Block count:    {:>11}", cache.block_count.load ());
	logger.info (nano::log::type::ledger, "Cemented count: {:>11}", cache.cemented_count.load ());
	logger.info (nano::log::type::ledger, "Account count:  {:>11}", cache.account_count.load ());
	logger.info (nano::log::type::ledger, "Pruned count:   {:>11}", cache.pruned_count.load ());
	logger.info (nano::log::type::ledger, "Representative count: {:>5}", rep_weights.size ());
	logger.info (nano::log::type::ledger, "Active balance: {} | pending: {} | burned: {}",
	nano::log::as_nano (static_cast<nano::uint128_t> (active_balance)),
	nano::log::as_nano (static_cast<nano::uint128_t> (pending_balance)),
	nano::log::as_nano (static_cast<nano::uint128_t> (burned_balance)));
	logger.info (nano::log::type::ledger, "Weight committed: {} | unused: {}",
	nano::log::as_nano (rep_weights.get_weight_committed ()),
	nano::log::as_nano (rep_weights.get_weight_unused ()));

	initialize_extended_ledger_indices ();
}

void nano::ledger::verify_consistency (secure::transaction const & transaction) const
{
	rep_weights.verify_consistency (0); // It's impractical to recompute burned weight, so we skip it here
}

bool nano::ledger::block_uncemented (secure::transaction const & transaction, nano::block_hash const & hash) const
{
	auto block = any.block_get (transaction, hash);
	if (block)
	{
		return !cemented.block_exists (transaction, *block);
	}
	return false; // Block doesn't exist
}

nano::uint128_t nano::ledger::account_receivable (secure::transaction const & transaction_a, nano::account const & account_a, bool only_confirmed_a) const
{
	nano::uint128_t result (0);
	nano::account end (account_a.number () + 1);
	for (auto i (store.pending.begin (transaction_a, nano::pending_key (account_a, 0))), n (store.pending.begin (transaction_a, nano::pending_key (end, 0))); i != n; ++i)
	{
		nano::pending_info const & info (i->second);
		if (only_confirmed_a)
		{
			if (cemented.block_exists_or_pruned (transaction_a, i->first.hash))
			{
				result += info.amount.number ();
			}
		}
		else
		{
			result += info.amount.number ();
		}
	}
	return result;
}

// Both stack and result set are bounded to limit maximum memory usage
// Due to the max_blocks limit, the target block may not be cemented in a single call. Callers should call this function multiple times until the target is cemented.
std::deque<std::shared_ptr<nano::block>> nano::ledger::cement (secure::write_transaction & transaction, nano::block_hash const & target_hash, size_t max_blocks)
{
	std::deque<std::shared_ptr<nano::block>> result;

	auto start_block = any.block_get (transaction, target_hash);
	release_assert (start_block, "attempting to cement a non-existent block", target_hash.to_string ());

	auto is_resolved = [&] (std::shared_ptr<nano::block> const & block) {
		if (block)
		{
			return cemented.block_exists (transaction, *block);
		}
		return true; // Pruned, must have been cemented
	};

	auto get_dependencies = [&] (std::shared_ptr<nano::block> const & block) {
		auto dep_hashes = block->dependencies ();
		std::array<std::shared_ptr<nano::block>, dep_hashes.size ()> deps{};
		for (size_t i = 0; i < dep_hashes.size (); ++i)
		{
			auto const & dep_hash = dep_hashes[i];
			if (!dep_hash.is_zero ())
			{
				auto dep_block = any.block_get (transaction, dep_hash);
				if (dep_block)
				{
					deps[i] = dep_block;
				}
				else
				{
					// If the block doesn't exist, it must be pruned
					debug_assert (any.block_pruned (transaction, dep_hash), "missing dependency block", dep_hash.to_string ());
				}
				// nullptr will be filtered by is_resolved
			}
		}
		return deps;
	};

	auto resolve = [&] (std::shared_ptr<nano::block> const & block) -> bool {
		// We must only cement blocks that have their dependencies cemented
		debug_assert (dependencies_cemented (transaction, *block));
		cement_one (transaction, *block);

		result.push_back (block);

		// Refresh the transaction to avoid long-running transactions
		// Ensure that the block wasn't rolled back during the refresh
		bool refreshed = transaction.refresh_if_needed ();
		if (refreshed)
		{
			if (!any.block_exists (transaction, target_hash))
			{
				return false; // Block was rolled back during cementing
			}
		}

		// Early return might leave parts of the dependency tree uncemented
		return result.size () < max_blocks;
	};

	// Walk the dependency tree depth-first, cementing blocks bottom-up, newly cemented blocks are collected in result
	auto dfs_result = nano::bounded_dfs (start_block, max_blocks, is_resolved, get_dependencies, resolve);
	debug_assert (dfs_result.resolved == result.size ());

	stats.inc (nano::stat::type::ledger, dfs_result.overflow ? nano::stat::detail::cementing_overflow : nano::stat::detail::cementing);
	stats.add (nano::stat::type::ledger, nano::stat::detail::cemented, dfs_result.resolved);

	return result;
}

void nano::ledger::cement_one (secure::write_transaction & transaction, nano::block const & block)
{
	debug_assert ((!store.confirmation_height.get (transaction, block.account ()) && block.sideband ().height == 1) || store.confirmation_height.get (transaction, block.account ()).value ().height + 1 == block.sideband ().height);
	confirmation_height_info info{ block.sideband ().height, block.hash () };
	store.confirmation_height.put (transaction, block.account (), info);
	++cache.cemented_count;

	stats.inc (nano::stat::type::confirmation_height, nano::stat::detail::blocks_cemented);
}

nano::block_status nano::ledger::process (secure::write_transaction const & transaction, std::shared_ptr<nano::block> block, std::optional<nano::signature_verification> const & verification)
{
	debug_assert (!work.validate_entry (*block) || constants.genesis == nano::dev::genesis);

	ledger_processor processor (transaction, *this, verification);
	block->visit (processor);
	auto const result = processor.result;

	if (result == nano::block_status::progress)
	{
		++cache.block_count;
	}

	stats.inc (nano::stat::type::ledger, to_stat_detail (result));

	return result;
}

namespace
{
class representative_block_visitor final : public nano::block_visitor
{
public:
	representative_block_visitor (nano::secure::transaction const & transaction, nano::ledger & ledger) :
		transaction{ transaction },
		ledger{ ledger }
	{
	}

	void compute (nano::block_hash const & hash)
	{
		current = hash;
		while (result.is_zero ())
		{
			auto block = ledger.any.block_get (transaction, current);
			release_assert (block != nullptr);
			block->visit (*this);
		}
	}

	void send_block (nano::send_block const & block) override
	{
		current = block.previous ();
	}
	void receive_block (nano::receive_block const & block) override
	{
		current = block.previous ();
	}
	void open_block (nano::open_block const & block) override
	{
		result = block.hash ();
	}
	void change_block (nano::change_block const & block) override
	{
		result = block.hash ();
	}
	void state_block (nano::state_block const & block) override
	{
		result = block.hash ();
	}

	nano::secure::transaction const & transaction;
	nano::ledger & ledger;

	nano::block_hash current{ 0 };
	nano::block_hash result{ 0 };
};
}

nano::block_hash nano::ledger::representative_block (secure::transaction const & transaction, nano::block_hash const & hash)
{
	representative_block_visitor visitor{ transaction, *this };
	visitor.compute (hash);
	auto result = visitor.result;
	debug_assert (result.is_zero () || any.block_exists (transaction, result));
	return result;
}

std::string nano::ledger::block_text (char const * hash_a)
{
	return block_text (nano::block_hash (hash_a));
}

std::string nano::ledger::block_text (nano::block_hash const & hash_a)
{
	std::string result;
	auto transaction = tx_begin_read ();
	auto block_l = any.block_get (transaction, hash_a);
	if (block_l != nullptr)
	{
		block_l->serialize_json (result);
	}
	return result;
}

std::deque<std::shared_ptr<nano::block>> nano::ledger::random_blocks (secure::transaction const & transaction, size_t count) const
{
	std::deque<std::shared_ptr<nano::block>> result;

	auto const starting_hash = nano::random_pool::generate<nano::block_hash> ();

	// It is more efficient to choose a random starting point and pick a few sequential blocks from there
	auto it = store.block.begin (transaction, starting_hash);
	auto const end = store.block.end (transaction);
	while (result.size () < count)
	{
		if (it != end)
		{
			result.push_back (it->second.block);
		}
		++it; // Store iterators wrap around when reaching the end
	}

	return result;
}

bool nano::ledger::bootstrap_height_reached () const
{
	return cache.block_count >= bootstrap_weights.max_blocks;
}

nano::rep_weight_map nano::ledger::rep_weights_snapshot () const
{
	if (!bootstrap_height_reached ())
	{
		nano::rep_weight_map result;
		result.reserve (bootstrap_weights.representatives.size ());
		result.insert (bootstrap_weights.representatives.begin (), bootstrap_weights.representatives.end ());
		return result;
	}
	else
	{
		return rep_weights.get_all ();
	}
}

nano::uint128_t nano::ledger::weight (nano::account const & account) const
{
	if (!bootstrap_height_reached ())
	{
		auto weight = bootstrap_weights.representatives.find (account);
		if (weight != bootstrap_weights.representatives.end ())
		{
			return weight->second;
		}
		return 0;
	}
	else
	{
		return rep_weights.get (account);
	}
}

nano::rep_weight_map nano::ledger::weights (std::span<nano::account const> reps) const
{
	if (!bootstrap_height_reached ())
	{
		nano::rep_weight_map result;
		result.reserve (reps.size ());
		for (auto const & rep : reps)
		{
			auto weight = bootstrap_weights.representatives.find (rep);
			result[rep] = weight != bootstrap_weights.representatives.end () ? weight->second : 0;
		}
		return result;
	}
	else
	{
		return rep_weights.get (reps);
	}
}

void nano::ledger::weights (std::span<nano::account const> reps, std::span<nano::uint128_t> weights) const
{
	release_assert (reps.size () == weights.size ());

	if (!bootstrap_height_reached ())
	{
		for (size_t index = 0; index < reps.size (); ++index)
		{
			auto const weight = bootstrap_weights.representatives.find (reps[index]);
			weights[index] = weight != bootstrap_weights.representatives.end () ? weight->second : 0;
		}
	}
	else
	{
		rep_weights.get (reps, weights);
	}
}

nano::uint128_t nano::ledger::weight_exact (secure::transaction const & txn_a, nano::account const & representative_a) const
{
	return store.rep_weight.get (txn_a, representative_a);
}

// Rollback blocks until `block_a' doesn't exist or it tries to penetrate the confirmation height
// TODO: Refactor rollback operation to use non-recursive algorithm
bool nano::ledger::rollback (secure::write_transaction const & transaction_a, nano::block_hash const & block_a, std::deque<std::shared_ptr<nano::block>> & list_a, size_t depth, size_t const max_depth)
{
	if (depth > max_depth)
	{
		logger.critical (nano::log::type::ledger, "Rollback depth exceeded: {} (max depth: {})", depth, max_depth);
		return true; // Error
	}

	debug_assert (any.block_exists (transaction_a, block_a));
	auto account_l = any.block_account (transaction_a, block_a).value ();
	auto block_account_height (any.block_height (transaction_a, block_a));
	ledger_rollback rollback (transaction_a, *this, list_a, depth, max_depth);
	auto error (false);
	while (!error && any.block_exists (transaction_a, block_a))
	{
		auto const confirmation_height_info = store.confirmation_height.get (transaction_a, account_l).value_or (nano::confirmation_height_info{});
		if (block_account_height > confirmation_height_info.height)
		{
			auto info = any.account_get (transaction_a, account_l);
			release_assert (info);
			auto block_l = any.block_get (transaction_a, info->head);
			release_assert (block_l != nullptr);
			block_l->visit (rollback);
			error = rollback.error;
			if (!error)
			{
				list_a.push_back (block_l);
				--cache.block_count;
			}
		}
		else
		{
			error = true;
		}
	}

	// Dependents are rolled back by nested calls, only the outermost call counts the rollback
	if (depth == 0)
	{
		stats.inc (nano::stat::type::ledger, error ? nano::stat::detail::rollback_failed : nano::stat::detail::rollback);
	}

	return error;
}

bool nano::ledger::rollback (secure::write_transaction const & transaction_a, nano::block_hash const & block_a)
{
	std::deque<std::shared_ptr<nano::block>> rollback_list;
	return rollback (transaction_a, block_a, rollback_list);
}

// Return latest root for account, account number if there are no blocks for this account.
nano::root nano::ledger::latest_root (secure::transaction const & transaction_a, nano::account const & account_a)
{
	auto info = any.account_get (transaction_a, account_a);
	if (!info)
	{
		return account_a;
	}
	else
	{
		return info->head;
	}
}

bool nano::ledger::dependencies_cemented (secure::transaction const & transaction, nano::block const & block) const
{
	release_assert (block.has_sideband ());
	auto dependencies = block.dependencies ();
	return std::all_of (dependencies.begin (), dependencies.end (), [this, &transaction] (nano::block_hash const & hash) {
		return hash.is_zero () || cemented.block_exists_or_pruned (transaction, hash);
	});
}

bool nano::ledger::is_epoch_link (nano::link const & link_a) const
{
	return constants.epochs.is_epoch_link (link_a);
}

std::optional<nano::block_hash> nano::ledger::find_block_hash_by_height (secure::transaction const & transaction, nano::account const & account, uint64_t height) const
{
	if (height == 0)
	{
		return std::nullopt;
	}

	if (flags.account_block_by_height_index)
	{
		if (auto indexed_hash = store.extended.account_block_by_height.get (transaction, { account, height }))
		{
			return indexed_hash;
		}
		else
		{
			return std::nullopt;
		}
	}

	auto info = any.account_get (transaction, account);
	if (!info || height > info->block_count)
	{
		return std::nullopt;
	}

	if (height - 1 <= info->block_count - height)
	{
		auto hash = info->open_block;
		while (!hash.is_zero ())
		{
			auto block = any.block_get (transaction, hash);
			if (!block)
			{
				return std::nullopt;
			}
			auto const block_height = block->sideband ().height;
			if (block_height == height)
			{
				return hash;
			}
			if (block_height > height)
			{
				break;
			}
			hash = any.block_successor (transaction, hash).value_or (0);
		}
	}
	else
	{
		auto hash = info->head;
		while (!hash.is_zero ())
		{
			auto block = any.block_get (transaction, hash);
			if (!block)
			{
				return std::nullopt;
			}
			auto const block_height = block->sideband ().height;
			if (block_height == height)
			{
				return hash;
			}
			if (block_height < height)
			{
				break;
			}
			hash = block->previous ();
		}
	}
	return std::nullopt;
}

/** Given the block hash of a send block, find the associated receive block that receives that send.
 *  The send block hash is not checked in any way, it is assumed to be correct.
 * @return Return the receive block on success and null on failure
 */
std::shared_ptr<nano::block> nano::ledger::find_receive_block_by_send_hash (secure::transaction const & transaction, nano::account const & destination, nano::block_hash const & send_block_hash)
{
	std::shared_ptr<nano::block> result;
	debug_assert (send_block_hash != 0);

	if (flags.receive_block_by_send_block_index)
	{
		if (auto receive_block_hash = store.extended.receive_block_by_send_block.get (transaction, send_block_hash))
		{
			return cemented.block_get (transaction, receive_block_hash.value ());
		}
		return nullptr;
	}

	// get the cemented frontier
	auto const info = store.confirmation_height.get (transaction, destination);
	if (!info)
	{
		return nullptr;
	}
	auto possible_receive_block = any.block_get (transaction, info.value ().frontier);

	// walk down the chain until the source field of a receive block matches the send block hash
	while (possible_receive_block != nullptr)
	{
		if (possible_receive_block->is_receive () && send_block_hash == possible_receive_block->source ())
		{
			// we have a match
			result = possible_receive_block;
			break;
		}

		possible_receive_block = any.block_get (transaction, possible_receive_block->previous ());
	}

	return result;
}

std::shared_ptr<nano::block> nano::ledger::block_find (secure::transaction const & transaction, nano::block_hash const & hash, nano::root const & root) const
{
	// First try lookup by hash
	if (auto block = any.block_get (transaction, hash))
	{
		return block;
	}
	// If hash is not found, try lookup by root
	if (!root.is_zero ())
	{
		// Search for successor of root
		if (auto successor = any.block_successor (transaction, root.as_block_hash ()))
		{
			return any.block_get (transaction, successor.value ());
		}
		// If that fails treat root as account
		if (auto info = any.account_get (transaction, root.as_account ()))
		{
			return any.block_get (transaction, info->open_block);
		}
	}
	return nullptr;
}

std::optional<nano::account> nano::ledger::linked_account (secure::transaction const & transaction, nano::block const & block)
{
	if (block.is_send ())
	{
		return block.destination ();
	}
	if (block.is_receive ())
	{
		return any.block_account (transaction, block.source ());
	}
	return std::nullopt;
}

nano::account nano::ledger::epoch_signer (nano::link const & link) const
{
	return constants.epochs.signer (constants.epochs.epoch (link));
}

std::optional<nano::account> nano::ledger::block_signer (secure::transaction const & transaction, nano::block const & block) const
{
	switch (block.type ())
	{
		case nano::block_type::open:
		{
			return block.account_field ().value ();
		}
		case nano::block_type::state:
		{
			auto const account = block.account_field ().value ();
			auto const link = block.link_field ().value ();
			if (!is_epoch_link (link))
			{
				return account;
			}
			else
			{
				// An epoch block keeps its predecessor's balance and carries the epoch signer's signature, any other block with an epoch link is a send signed by the account
				nano::amount previous_balance{ 0 };
				if (!block.previous ().is_zero ())
				{
					auto const balance = any.block_balance (transaction, block.previous ());
					if (!balance)
					{
						return std::nullopt;
					}
					previous_balance = balance.value ();
				}
				return block.balance_field ().value () == previous_balance ? epoch_signer (link) : account;
			}
		}
		case nano::block_type::send:
		case nano::block_type::receive:
		case nano::block_type::change:
		{
			// Legacy blocks are signed by the account that owns their predecessor
			return any.block_account (transaction, block.previous ());
		}
		default:
		{
			release_assert (false, "unexpected block type");
		}
	}
}

bool nano::ledger::could_be_epoch (nano::block const & block)
{
	// Epoch blocks are always state blocks
	if (block.type () != nano::block_type::state)
	{
		return false;
	}
	return nano::epochs::could_be_epoch_link (block.link_field ().value ());
}

nano::link nano::ledger::epoch_link (nano::epoch epoch) const
{
	return constants.epochs.link (epoch);
}

void nano::ledger::update_account (secure::write_transaction const & transaction_a, nano::account const & account_a, nano::account_info const & old_a, nano::account_info const & new_a)
{
	if (!new_a.head.is_zero ())
	{
		// Blocks that change neither representative nor balance, e.g. epoch blocks, keep the existing delegator index entry valid
		bool const delegator_key_changed = old_a.head.is_zero () || old_a.representative != new_a.representative || old_a.balance != new_a.balance;
		if (flags.account_delegator_by_weight_index && delegator_key_changed && !old_a.head.is_zero ())
		{
			store.extended.account_delegator_by_weight.del (transaction_a, { old_a.representative, old_a.balance, account_a });
		}
		if (old_a.head.is_zero () && new_a.open_block == new_a.head)
		{
			++cache.account_count;
		}
		if (!old_a.head.is_zero () && old_a.epoch () != new_a.epoch ())
		{
			// store.account.put won't erase existing entries if they're in different tables
			store.account.del (transaction_a, account_a);
		}
		store.account.put (transaction_a, account_a, new_a);
		if (flags.account_delegator_by_weight_index && delegator_key_changed)
		{
			store.extended.account_delegator_by_weight.put (transaction_a, { new_a.representative, new_a.balance, account_a });
		}
	}
	else
	{
		debug_assert (!store.confirmation_height.exists (transaction_a, account_a));
		store.account.del (transaction_a, account_a);
		if (flags.account_delegator_by_weight_index && !old_a.head.is_zero ())
		{
			store.extended.account_delegator_by_weight.del (transaction_a, { old_a.representative, old_a.balance, account_a });
		}
		release_assert (cache.account_count > 0);
		--cache.account_count;
	}
}

void nano::ledger::put_block (nano::store::write_transaction const & transaction_a, nano::block_hash const & hash_a, nano::block const & block_a)
{
	release_assert (block_a.hash () == hash_a);
	store.block.put (transaction_a, hash_a, block_a);
	if (flags.account_block_by_height_index)
	{
		store.extended.account_block_by_height.put (transaction_a, { block_a.account (), block_a.sideband ().height }, hash_a);
	}
	if (flags.receive_block_by_send_block_index && block_a.is_receive ())
	{
		store.extended.receive_block_by_send_block.put (transaction_a, block_a.source (), hash_a);
	}
}

void nano::ledger::del_block (nano::store::write_transaction const & transaction_a, nano::block_hash const & hash_a, nano::block const & block_a)
{
	release_assert (block_a.hash () == hash_a);
	if (flags.account_block_by_height_index)
	{
		store.extended.account_block_by_height.del (transaction_a, { block_a.account (), block_a.sideband ().height });
	}
	if (flags.receive_block_by_send_block_index && block_a.is_receive ())
	{
		store.extended.receive_block_by_send_block.del (transaction_a, block_a.source ());
	}
	store.block.del (transaction_a, hash_a);
}

void nano::ledger::put_pending (nano::store::write_transaction const & transaction_a, nano::pending_key const & key_a, nano::pending_info const & info_a)
{
	// A pending entry must never be overwritten, each send block creates its pending entry exactly once
	debug_assert (!store.pending.exists (transaction_a, key_a), "pending entry already exists", key_a.hash.to_string ());
	store.pending.put (transaction_a, key_a, info_a);
	if (flags.account_receivable_by_amount_index)
	{
		store.extended.account_receivable_by_amount.put (transaction_a, { key_a.account, info_a.amount, key_a.hash }, { info_a.source, info_a.epoch });
	}
}

void nano::ledger::del_pending (nano::store::write_transaction const & transaction_a, nano::pending_key const & key_a, nano::pending_info const & info_a)
{
	// The receivable index key is derived from the stored amount, so info_a must be the ledger's own entry
	debug_assert (store.pending.get (transaction_a, key_a) == info_a, "pending entry to be deleted differs from the ledger", key_a.hash.to_string ());
	if (flags.account_receivable_by_amount_index)
	{
		store.extended.account_receivable_by_amount.del (transaction_a, { key_a.account, info_a.amount, key_a.hash });
	}
	store.pending.del (transaction_a, key_a);
}

std::shared_ptr<nano::block> nano::ledger::forked_block (secure::transaction const & transaction_a, nano::block const & block_a)
{
	debug_assert (!any.block_exists (transaction_a, block_a.hash ()));
	auto root (block_a.root ());
	debug_assert (any.block_exists (transaction_a, root.as_block_hash ()) || store.account.exists (transaction_a, root.as_account ()));
	std::shared_ptr<nano::block> result;
	auto successor_l = any.block_successor (transaction_a, root.as_block_hash ());
	if (successor_l)
	{
		result = any.block_get (transaction_a, successor_l.value ());
	}
	if (result == nullptr)
	{
		auto info = any.account_get (transaction_a, root.as_account ());
		release_assert (info);
		result = any.block_get (transaction_a, info->open_block);
		release_assert (result != nullptr);
	}
	return result;
}

void nano::ledger::enable_pruning ()
{
	if (flags.pruning)
	{
		return;
	}

	release_assert (store.get_mode () != nano::store::open_mode::read_only, "pruning cannot be enabled while the backend is opened in read-only mode");
	release_assert (!flags.topo_index, "pruning is incompatible with the topology index, run --drop_topo_index first");
	release_assert (!flags.any_extended_ledger_index_enabled (), "pruning is incompatible with extended ledger indices, run --drop_extended_ledger_indices first");

	{
		auto txn = tx_begin_write ();
		store.meta.put_flag (txn, nano::store::meta_key::pruning_enabled, true);
	}
	flags.pruning = true;

	logger.info (nano::log::type::ledger, "Ledger permanently marked as pruned");
}

uint64_t nano::ledger::pruning_action (secure::write_transaction & transaction_a, nano::block_hash const & hash_a, uint64_t const batch_size_a)
{
	debug_assert (flags.pruning);

	uint64_t pruned_count (0);
	nano::block_hash hash (hash_a);
	while (!hash.is_zero () && hash != constants.genesis->hash ())
	{
		auto block_l = any.block_get (transaction_a, hash);
		if (block_l != nullptr)
		{
			release_assert (cemented.block_exists (transaction_a, hash));

			del_block (transaction_a, hash, *block_l);
			store.pruned.put (transaction_a, hash);

			hash = block_l->previous ();
			++pruned_count;
			++cache.pruned_count;

			if (pruned_count % batch_size_a == 0)
			{
				transaction_a.commit ();
				transaction_a.renew ();
			}
		}
		else if (store.pruned.exists (transaction_a, hash))
		{
			hash = 0;
		}
		else
		{
			hash = 0;
			release_assert (false, "error finding block for pruning");
		}
	}
	return pruned_count;
}

// Balance uses the maximum of current and previous block balance to avoid deprioritizing full sends
// Timestamp uses the previous block's timestamp for least-recently-used ordering within a bucket,
// falling back to the current block's sideband timestamp when there is no previous block (e.g. open blocks)
auto nano::ledger::block_priority (nano::secure::transaction const & transaction, nano::block const & block) const -> block_priority_result
{
	auto const balance = block.balance ();
	auto const previous_block = !block.previous ().is_zero () ? any.block_get (transaction, block.previous ()) : nullptr;
	auto const previous_balance = previous_block ? previous_block->balance () : 0;

	// Handle full send case nicely where the balance would otherwise be 0
	auto const priority_balance = std::max (balance, block.is_send () ? previous_balance : 0);

	// Use previous block timestamp as priority timestamp for least recently used prioritization within the same bucket
	// Account info timestamp is not used here because it will get out of sync when rollbacks happen
	auto const priority_timestamp = previous_block ? previous_block->sideband ().timestamp : block.sideband ().timestamp;
	return { priority_balance, priority_timestamp };
}

nano::epoch nano::ledger::version (nano::block const & block)
{
	if (block.type () == nano::block_type::state)
	{
		return block.sideband ().details.epoch;
	}
	return nano::epoch::epoch_0;
}

nano::epoch nano::ledger::version (secure::transaction const & transaction, nano::block_hash const & hash) const
{
	auto block_l = any.block_get (transaction, hash);
	if (block_l == nullptr)
	{
		return nano::epoch::epoch_0;
	}
	return version (*block_l);
}

uint64_t nano::ledger::cemented_count () const
{
	return cache.cemented_count;
}

uint64_t nano::ledger::block_count () const
{
	return cache.block_count;
}

uint64_t nano::ledger::account_count () const
{
	return cache.account_count;
}

uint64_t nano::ledger::pruned_count () const
{
	return cache.pruned_count;
}

uint64_t nano::ledger::backlog_size () const
{
	auto blocks = cache.block_count.load ();
	auto cemented = cache.cemented_count.load ();
	return (blocks > cemented) ? blocks - cemented : 0;
}

uint64_t nano::ledger::max_backlog () const
{
	auto const count = cemented_count ();
	auto const max_bootstrap_count = bootstrap_weights.max_blocks;

	if (max_backlog_size == 0)
	{
		return 0; // Unlimited backlog
	}

	// Use cemented block count to determine the switch point for backlog
	if (count >= max_bootstrap_count)
	{
		return max_backlog_size;
	}
	else
	{
		// If the bootstrap weight hasn't been reached, we allow a backlog of up to bootstrap_weights.max_blocks
		// This should avoid having to rollback too many blocks once the bootstrap weight is reached
		auto const allowed_backlog = max_bootstrap_count - count;
		return std::max (allowed_backlog, max_backlog_size);
	}
}

nano::container_info nano::ledger::container_info () const
{
	nano::container_info info;
	info.put ("bootstrap_weights", bootstrap_weights.representatives);
	info.add ("rep_weights", rep_weights.container_info ());
	return info;
}
