#include <nano/lib/blocks.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/utility.hpp>
#include <nano/lib/work.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_processor.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/secure/network_params.hpp>
#include <nano/secure/rep_weights.hpp>
#include <nano/store/ledger/account.hpp>
#include <nano/store/ledger/block.hpp>
#include <nano/store/ledger/pending.hpp>
#include <nano/store/ledger/pruned.hpp>
#include <nano/store/ledger/topology.hpp>
#include <nano/store/ledger_store.hpp>

nano::ledger_processor::ledger_processor (nano::secure::write_transaction const & transaction_a, nano::ledger & ledger_a, std::optional<nano::signature_verification> const & verification_a) :
	transaction (transaction_a),
	ledger (ledger_a),
	verification (verification_a)
{
}

bool nano::ledger_processor::validate_signature (nano::account const & signer, nano::block_hash const & hash, nano::signature const & signature) const
{
	nano::signed_message const message{ .signer = signer, .message = hash, .signature = signature };
	if (verification)
	{
		// A verdict handed in with a block must be about that block, anything else is a caller bug
		release_assert (verification->subject ().message == hash && verification->subject ().signature == signature);

		// The signer the verdict names may legitimately differ from the one checked here, so a mismatch means verifying ourselves rather than failing.
		// The expected signer of a state block with an epoch link depends on its predecessor: an epoch block keeps the predecessor's balance and is signed by the epoch signer, any other balance makes it a send signed by the account.
		// The verdict was made from a read snapshot taken before the ledger writer was acquired, and the predecessor can be rolled back in between, by a forced block earlier in the same batch or by the bounded backlog.
		// The block then takes the gap path of validate_epoch_block, which asks about the account first and the epoch signer second, and at most one of those can match the verdict.
		if (verification->covers (message))
		{
			return !verification->valid ();
		}
	}
	return !nano::signature_verification::verify (message).valid ();
}

void nano::ledger_processor::send_block (nano::send_block & block_a)
{
	auto hash = block_a.hash ();
	auto existing = ledger.any.block_exists_or_pruned (transaction, hash);
	result = existing ? nano::block_status::old : nano::block_status::progress; // Have we seen this block before? (Harmless)
	if (result == nano::block_status::progress)
	{
		auto previous = ledger.store.block.get (transaction, block_a.hashables.previous);
		result = previous != nullptr ? nano::block_status::progress : nano::block_status::gap_previous; // Have we seen the previous block already? (Harmless)
		if (result == nano::block_status::progress)
		{
			result = block_a.valid_predecessor (*previous) ? nano::block_status::progress : nano::block_status::block_position;
			if (result == nano::block_status::progress)
			{
				auto account = previous->account ();
				auto info = ledger.any.account_get (transaction, account);
				release_assert (info);
				result = validate_signature (account, hash, block_a.signature) ? nano::block_status::bad_signature : nano::block_status::progress; // Is this block signed correctly (Malformed)
				if (result == nano::block_status::progress)
				{
					result = info->head != block_a.hashables.previous ? nano::block_status::fork : nano::block_status::progress; // A signed block that does not follow the head is a fork (Malicious)
					if (result == nano::block_status::progress)
					{
						nano::block_details block_details (nano::epoch::epoch_0, false /* unused */, false /* unused */, false /* unused */);
						result = ledger.work.difficulty (block_a) >= ledger.work.threshold (block_a.work_version (), block_details) ? nano::block_status::progress : nano::block_status::insufficient_work; // Does this block have sufficient work? (Malformed)
						if (result == nano::block_status::progress)
						{
							debug_assert (!validate_message (account, hash, block_a.signature));
							release_assert (info->head == block_a.hashables.previous);
							result = info->balance.number () >= block_a.hashables.balance.number () ? nano::block_status::progress : nano::block_status::negative_spend; // Is this trying to spend a negative amount (Malicious)
							if (result == nano::block_status::progress)
							{
								auto amount = info->balance.number () - block_a.hashables.balance.number ();
								ledger.rep_weights.sub (transaction, info->representative, amount);
								auto const topo = topology_height (previous);
								block_a.sideband_set (nano::block_sideband{
								/* account */ account,
								/* balance */ block_a.hashables.balance,
								/* height */ info->block_count + 1,
								/* timestamp */ nano::seconds_since_epoch (),
								/* details */ block_details,
								/* source_epoch */ nano::epoch::epoch_0,
								/* topo_height */ topo });
								ledger.put_block (transaction, hash, block_a);
								if (topo != 0)
								{
									ledger.store.topology.put (transaction, { topo, hash });
								}
								nano::account_info new_info (hash, info->representative, info->open_block, block_a.hashables.balance, nano::seconds_since_epoch (), info->block_count + 1, nano::epoch::epoch_0);
								ledger.update_account (transaction, account, *info, new_info);
								ledger.put_pending (transaction, nano::pending_key (block_a.hashables.destination, hash), { account, amount, nano::epoch::epoch_0 });
								ledger.stats.inc (nano::stat::type::ledger, nano::stat::detail::send);
							}
						}
					}
				}
			}
		}
	}
}

void nano::ledger_processor::receive_block (nano::receive_block & block_a)
{
	auto hash = block_a.hash ();
	auto existing = ledger.any.block_exists_or_pruned (transaction, hash);
	result = existing ? nano::block_status::old : nano::block_status::progress; // Have we seen this block already?  (Harmless)
	if (result == nano::block_status::progress)
	{
		auto previous = ledger.store.block.get (transaction, block_a.hashables.previous);
		result = previous != nullptr ? nano::block_status::progress : nano::block_status::gap_previous;
		if (result == nano::block_status::progress)
		{
			result = block_a.valid_predecessor (*previous) ? nano::block_status::progress : nano::block_status::block_position;
			if (result == nano::block_status::progress)
			{
				auto account = previous->account ();
				auto info = ledger.any.account_get (transaction, account);
				release_assert (info);
				result = validate_signature (account, hash, block_a.signature) ? nano::block_status::bad_signature : nano::block_status::progress; // Is the signature valid (Malformed)
				if (result == nano::block_status::progress)
				{
					result = info->head != block_a.hashables.previous ? nano::block_status::fork : nano::block_status::progress; // A signed block that does not follow the head is a fork (Malicious)
					if (result == nano::block_status::progress)
					{
						debug_assert (!validate_message (account, hash, block_a.signature));
						result = ledger.any.block_exists_or_pruned (transaction, block_a.hashables.source) ? nano::block_status::progress : nano::block_status::gap_source; // Have we seen the source block already? (Harmless)
						if (result == nano::block_status::progress)
						{
							result = info->head == block_a.hashables.previous ? nano::block_status::progress : nano::block_status::gap_previous; // Block doesn't immediately follow latest block (Harmless)
							if (result == nano::block_status::progress)
							{
								nano::pending_key key (account, block_a.hashables.source);
								auto pending = ledger.store.pending.get (transaction, key);
								result = !pending ? nano::block_status::unreceivable : nano::block_status::progress; // Has this source already been received (Malformed)
								if (result == nano::block_status::progress)
								{
									result = pending.value ().epoch == nano::epoch::epoch_0 ? nano::block_status::progress : nano::block_status::unreceivable; // Are we receiving a state-only send? (Malformed)
									if (result == nano::block_status::progress)
									{
										nano::block_details block_details (nano::epoch::epoch_0, false /* unused */, false /* unused */, false /* unused */);
										result = ledger.work.difficulty (block_a) >= ledger.work.threshold (block_a.work_version (), block_details) ? nano::block_status::progress : nano::block_status::insufficient_work; // Does this block have sufficient work? (Malformed)
										if (result == nano::block_status::progress)
										{
											auto new_balance = info->balance.number () + pending.value ().amount.number ();
											ledger.del_pending (transaction, key, pending.value ());
											std::shared_ptr<nano::block> source;
											if (ledger.flags.topo_index)
											{
												source = ledger.store.block.get (transaction, block_a.hashables.source);
												release_assert (source); // topo_index is incompatible with pruning; deps must be present
											}
											auto const topo = topology_height (previous, source);
											block_a.sideband_set (nano::block_sideband{
											/* account */ account,
											/* balance */ new_balance,
											/* height */ info->block_count + 1,
											/* timestamp */ nano::seconds_since_epoch (),
											/* details */ block_details,
											/* source_epoch */ nano::epoch::epoch_0,
											/* topo_height */ topo });
											ledger.put_block (transaction, hash, block_a);
											if (topo != 0)
											{
												ledger.store.topology.put (transaction, { topo, hash });
											}
											nano::account_info new_info (hash, info->representative, info->open_block, new_balance, nano::seconds_since_epoch (), info->block_count + 1, nano::epoch::epoch_0);
											ledger.update_account (transaction, account, *info, new_info);
											ledger.rep_weights.add (transaction, info->representative, pending.value ().amount);
											ledger.stats.inc (nano::stat::type::ledger, nano::stat::detail::receive);
										}
									}
								}
							}
						}
					}
				}
			}
		}
	}
}

void nano::ledger_processor::open_block (nano::open_block & block_a)
{
	auto hash = block_a.hash ();
	auto existing = ledger.any.block_exists_or_pruned (transaction, hash);
	result = existing ? nano::block_status::old : nano::block_status::progress; // Have we seen this block already? (Harmless)
	if (result == nano::block_status::progress)
	{
		result = validate_signature (block_a.hashables.account, hash, block_a.signature) ? nano::block_status::bad_signature : nano::block_status::progress; // Is the signature valid (Malformed)
		if (result == nano::block_status::progress)
		{
			debug_assert (!validate_message (block_a.hashables.account, hash, block_a.signature));
			result = ledger.any.block_exists_or_pruned (transaction, block_a.hashables.source) ? nano::block_status::progress : nano::block_status::gap_source; // Have we seen the source block? (Harmless)
			if (result == nano::block_status::progress)
			{
				result = ledger.store.account.get (transaction, block_a.hashables.account) ? nano::block_status::fork : nano::block_status::progress; // Has this account already been opened? (Malicious)
				if (result == nano::block_status::progress)
				{
					nano::pending_key key (block_a.hashables.account, block_a.hashables.source);
					auto pending = ledger.store.pending.get (transaction, key);
					result = !pending ? nano::block_status::unreceivable : nano::block_status::progress; // Has this source already been received (Malformed)
					if (result == nano::block_status::progress)
					{
						result = block_a.hashables.account == ledger.constants.burn_account ? nano::block_status::opened_burn_account : nano::block_status::progress; // Is it burning 0 account? (Malicious)
						if (result == nano::block_status::progress)
						{
							result = pending.value ().epoch == nano::epoch::epoch_0 ? nano::block_status::progress : nano::block_status::unreceivable; // Are we receiving a state-only send? (Malformed)
							if (result == nano::block_status::progress)
							{
								nano::block_details block_details (nano::epoch::epoch_0, false /* unused */, false /* unused */, false /* unused */);
								result = ledger.work.difficulty (block_a) >= ledger.work.threshold (block_a.work_version (), block_details) ? nano::block_status::progress : nano::block_status::insufficient_work; // Does this block have sufficient work? (Malformed)
								if (result == nano::block_status::progress)
								{
									ledger.del_pending (transaction, key, pending.value ());
									std::shared_ptr<nano::block> source;
									if (ledger.flags.topo_index)
									{
										source = ledger.store.block.get (transaction, block_a.hashables.source);
										release_assert (source); // topo_index is incompatible with pruning; deps must be present
									}
									auto const topo = topology_height (source);
									block_a.sideband_set (nano::block_sideband{
									/* account */ block_a.hashables.account,
									/* balance */ pending.value ().amount,
									/* height */ uint64_t{ 1 },
									/* timestamp */ nano::seconds_since_epoch (),
									/* details */ block_details,
									/* source_epoch */ nano::epoch::epoch_0,
									/* topo_height */ topo });
									ledger.put_block (transaction, hash, block_a);
									if (topo != 0)
									{
										ledger.store.topology.put (transaction, { topo, hash });
									}
									nano::account_info new_info (hash, block_a.representative_field ().value (), hash, pending.value ().amount.number (), nano::seconds_since_epoch (), 1, nano::epoch::epoch_0);
									ledger.update_account (transaction, block_a.hashables.account, nano::account_info{}, new_info);
									ledger.rep_weights.add (transaction, block_a.representative_field ().value (), pending.value ().amount);
									ledger.stats.inc (nano::stat::type::ledger, nano::stat::detail::open);
								}
							}
						}
					}
				}
			}
		}
	}
}

void nano::ledger_processor::change_block (nano::change_block & block_a)
{
	auto hash = block_a.hash ();
	auto existing = ledger.any.block_exists_or_pruned (transaction, hash);
	result = existing ? nano::block_status::old : nano::block_status::progress; // Have we seen this block before? (Harmless)
	if (result == nano::block_status::progress)
	{
		auto previous = ledger.store.block.get (transaction, block_a.hashables.previous);
		result = previous != nullptr ? nano::block_status::progress : nano::block_status::gap_previous; // Have we seen the previous block already? (Harmless)
		if (result == nano::block_status::progress)
		{
			result = block_a.valid_predecessor (*previous) ? nano::block_status::progress : nano::block_status::block_position;
			if (result == nano::block_status::progress)
			{
				auto account = previous->account ();
				auto info = ledger.any.account_get (transaction, account);
				release_assert (info);
				result = validate_signature (account, hash, block_a.signature) ? nano::block_status::bad_signature : nano::block_status::progress; // Is this block signed correctly (Malformed)
				if (result == nano::block_status::progress)
				{
					result = info->head != block_a.hashables.previous ? nano::block_status::fork : nano::block_status::progress; // A signed block that does not follow the head is a fork (Malicious)
					if (result == nano::block_status::progress)
					{
						release_assert (info->head == block_a.hashables.previous);
						nano::block_details block_details (nano::epoch::epoch_0, false /* unused */, false /* unused */, false /* unused */);
						result = ledger.work.difficulty (block_a) >= ledger.work.threshold (block_a.work_version (), block_details) ? nano::block_status::progress : nano::block_status::insufficient_work; // Does this block have sufficient work? (Malformed)
						if (result == nano::block_status::progress)
						{
							debug_assert (!validate_message (account, hash, block_a.signature));
							auto const topo = topology_height (previous);
							block_a.sideband_set (nano::block_sideband{
							/* account */ account,
							/* balance */ info->balance,
							/* height */ info->block_count + 1,
							/* timestamp */ nano::seconds_since_epoch (),
							/* details */ block_details,
							/* source_epoch */ nano::epoch::epoch_0,
							/* topo_height */ topo });
							ledger.put_block (transaction, hash, block_a);
							if (topo != 0)
							{
								ledger.store.topology.put (transaction, { topo, hash });
							}
							auto balance = previous->balance ();
							ledger.rep_weights.move (transaction, info->representative, block_a.hashables.representative, balance);
							nano::account_info new_info (hash, block_a.hashables.representative, info->open_block, info->balance, nano::seconds_since_epoch (), info->block_count + 1, nano::epoch::epoch_0);
							ledger.update_account (transaction, account, *info, new_info);
							ledger.stats.inc (nano::stat::type::ledger, nano::stat::detail::change);
						}
					}
				}
			}
		}
	}
}

void nano::ledger_processor::state_block (nano::state_block & block_a)
{
	result = nano::block_status::progress;
	auto is_epoch_block = false;
	if (ledger.is_epoch_link (block_a.hashables.link))
	{
		// This function also modifies the result variable if epoch is mal-formed
		is_epoch_block = validate_epoch_block (block_a);
	}

	if (result == nano::block_status::progress)
	{
		if (is_epoch_block)
		{
			epoch_block_impl (block_a);
		}
		else
		{
			state_block_impl (block_a);
		}
	}
}

void nano::ledger_processor::state_block_impl (nano::state_block & block_a)
{
	auto hash = block_a.hash ();
	auto existing = ledger.any.block_exists_or_pruned (transaction, hash);
	result = existing ? nano::block_status::old : nano::block_status::progress; // Have we seen this block before? (Unambiguous)
	if (result == nano::block_status::progress)
	{
		result = validate_signature (block_a.hashables.account, hash, block_a.signature) ? nano::block_status::bad_signature : nano::block_status::progress; // Is this block signed correctly (Unambiguous)
		if (result == nano::block_status::progress)
		{
			debug_assert (!validate_message (block_a.hashables.account, hash, block_a.signature));
			result = block_a.hashables.account.is_zero () ? nano::block_status::opened_burn_account : nano::block_status::progress; // Is this for the burn account? (Unambiguous)
			if (result == nano::block_status::progress)
			{
				nano::epoch epoch = nano::epoch::epoch_0;
				nano::epoch source_epoch = nano::epoch::epoch_0;
				nano::amount previous_balance = 0;
				nano::amount amount = block_a.hashables.balance;
				bool is_send = false;
				bool is_receive = false;
				bool follows_head = true;
				std::optional<nano::pending_info> pending;
				auto const stored_info = ledger.store.account.get (transaction, block_a.hashables.account);
				auto const info = stored_info.value_or (nano::account_info{}); // An account that is not open yet starts from empty info
				if (stored_info)
				{
					// Account already exists, the block starts from the balance and epoch its predecessor left, or from an unopened account without one
					follows_head = block_a.hashables.previous == info.head; // Is the previous block the account's head block? (Ambiguous)
					if (follows_head)
					{
						result = ledger.store.block.exists (transaction, block_a.hashables.previous) ? nano::block_status::progress : nano::block_status::gap_previous; // Does the previous block exist in the ledger? (Unambiguous)
						epoch = info.epoch ();
						previous_balance = info.balance;
					}
					else if (!block_a.hashables.previous.is_zero ())
					{
						// The head belongs to a competing block, so the predecessor itself tells how it left the account
						auto const previous = ledger.store.block.get (transaction, block_a.hashables.previous);
						result = previous != nullptr ? nano::block_status::progress : nano::block_status::gap_previous; // Does the previous block exist in the ledger? (Unambiguous)
						if (result == nano::block_status::progress)
						{
							result = previous->account () == block_a.hashables.account ? nano::block_status::progress : nano::block_status::block_position; // Is the previous block one of this account's blocks? (Malformed)
							if (result == nano::block_status::progress)
							{
								epoch = previous->sideband ().details.epoch;
								previous_balance = previous->balance ();
							}
						}
					}
					if (result == nano::block_status::progress)
					{
						is_send = block_a.hashables.balance < previous_balance;
						is_receive = !is_send && !block_a.hashables.link.is_zero ();
						amount = is_send ? (previous_balance.number () - amount.number ()) : (amount.number () - previous_balance.number ());
					}
				}
				else
				{
					// Account does not yet exists
					result = block_a.previous ().is_zero () ? nano::block_status::progress : nano::block_status::gap_previous; // Does the first block in an account yield 0 for previous() ? (Unambiguous)
					if (result == nano::block_status::gap_previous)
					{
						// An unopened account has no blocks yet, so a previous block that is in the ledger belongs to another account
						result = ledger.store.block.exists (transaction, block_a.hashables.previous) ? nano::block_status::block_position : nano::block_status::gap_previous; // Is the previous block another account's block? (Malformed)
					}
					if (result == nano::block_status::progress)
					{
						is_receive = true;
						result = !block_a.hashables.link.is_zero () ? nano::block_status::progress : nano::block_status::gap_source; // Is the first block receiving from a send ? (Unambiguous)
					}
				}
				if (result == nano::block_status::progress)
				{
					if (!follows_head)
					{
						// What the account can receive depends on the competing block, so a receive is asked only for the epoch of its source, which lifts the account unless it is at the last epoch already
						bool const source_matters = is_receive && epoch != nano::epoch::max;
						if (source_matters)
						{
							auto const source = block_a.hashables.link.as_block_hash ();
							if (auto const receivable = ledger.store.pending.get (transaction, nano::pending_key (block_a.hashables.account, source)))
							{
								source_epoch = receivable.value ().epoch;
							}
							else if (auto const source_block = ledger.store.block.get (transaction, source))
							{
								source_epoch = source_block->sideband ().details.epoch;
							}
							else
							{
								// Without the source the work this block needs cannot be told, an absent source may still arrive and a pruned one never tells
								result = ledger.store.pruned.exists (transaction, source) ? nano::block_status::fork : nano::block_status::gap_source; // Have we seen the source block already? (Harmless)
							}
							epoch = std::max (epoch, source_epoch);
						}
					}
					else if (!is_send)
					{
						if (!block_a.hashables.link.is_zero ())
						{
							result = ledger.any.block_exists_or_pruned (transaction, block_a.hashables.link.as_block_hash ()) ? nano::block_status::progress : nano::block_status::gap_source; // Have we seen the source block already? (Harmless)
							if (result == nano::block_status::progress)
							{
								nano::pending_key key (block_a.hashables.account, block_a.hashables.link.as_block_hash ());
								pending = ledger.store.pending.get (transaction, key);
								result = !pending ? nano::block_status::unreceivable : nano::block_status::progress; // Has this source already been received (Malformed)
								if (result == nano::block_status::progress)
								{
									result = amount == pending.value ().amount ? nano::block_status::progress : nano::block_status::balance_mismatch;
									source_epoch = pending.value ().epoch;
									epoch = std::max (epoch, source_epoch);
								}
							}
						}
						else
						{
							// If there's no link, the balance must remain the same, only the representative can change
							result = amount.is_zero () ? nano::block_status::progress : nano::block_status::balance_mismatch;
						}
					}
				}
				if (result == nano::block_status::progress)
				{
					nano::block_details block_details (epoch, is_send, is_receive, false);
					result = ledger.work.difficulty (block_a) >= ledger.work.threshold (block_a.work_version (), block_details) ? nano::block_status::progress : nano::block_status::insufficient_work; // Does this block have sufficient work? (Malformed)
					if (result == nano::block_status::progress)
					{
						result = follows_head ? nano::block_status::progress : nano::block_status::fork; // A block with the work it needs that does not follow the head is a fork (Ambiguous)
					}
					if (result == nano::block_status::progress)
					{
						ledger.stats.inc (nano::stat::type::ledger, nano::stat::detail::state_block);
						std::shared_ptr<nano::block> prev_block;
						std::shared_ptr<nano::block> source_block;
						if (ledger.flags.topo_index)
						{
							if (!block_a.hashables.previous.is_zero ())
							{
								prev_block = ledger.store.block.get (transaction, block_a.hashables.previous);
								release_assert (prev_block); // topo_index is incompatible with pruning; deps must be present
							}
							if (is_receive && !block_a.hashables.link.is_zero ())
							{
								source_block = ledger.store.block.get (transaction, block_a.hashables.link.as_block_hash ());
								release_assert (source_block); // topo_index is incompatible with pruning; deps must be present
							}
						}
						auto const topo = topology_height (prev_block, source_block);
						block_a.sideband_set (nano::block_sideband{
						/* account */ block_a.hashables.account,
						/* balance */ block_a.hashables.balance,
						/* height */ info.block_count + 1,
						/* timestamp */ nano::seconds_since_epoch (),
						/* details */ block_details,
						/* source_epoch */ source_epoch,
						/* topo_height */ topo });
						ledger.put_block (transaction, hash, block_a);
						if (topo != 0)
						{
							ledger.store.topology.put (transaction, { topo, hash });
						}

						if (!info.head.is_zero ())
						{
							// Move existing representation & add in amount delta
							// ledger.rep_weights.representation_add_dual (transaction, info.representative, 0 - info.balance.number (), block_a.hashables.representative, block_a.hashables.balance.number ());
							ledger.rep_weights.move_add_sub (transaction, info.representative, info.balance, block_a.hashables.representative, block_a.hashables.balance);
						}
						else
						{
							// Add in amount delta only
							ledger.rep_weights.add (transaction, block_a.hashables.representative, block_a.hashables.balance);
						}

						if (is_send)
						{
							nano::pending_key key (block_a.hashables.link.as_account (), hash);
							nano::pending_info info (block_a.hashables.account, amount.number (), epoch);
							ledger.put_pending (transaction, key, info);
						}
						else if (!block_a.hashables.link.is_zero ())
						{
							ledger.del_pending (transaction, nano::pending_key (block_a.hashables.account, block_a.hashables.link.as_block_hash ()), pending.value ());
						}

						nano::account_info new_info (hash, block_a.hashables.representative, info.open_block.is_zero () ? hash : info.open_block, block_a.hashables.balance, nano::seconds_since_epoch (), info.block_count + 1, epoch);
						ledger.update_account (transaction, block_a.hashables.account, info, new_info);
					}
				}
			}
		}
	}
}

void nano::ledger_processor::epoch_block_impl (nano::state_block & block_a)
{
	auto hash = block_a.hash ();
	auto existing = ledger.any.block_exists_or_pruned (transaction, hash);
	result = existing ? nano::block_status::old : nano::block_status::progress; // Have we seen this block before? (Unambiguous)
	if (result == nano::block_status::progress)
	{
		result = validate_signature (ledger.epoch_signer (block_a.hashables.link), hash, block_a.signature) ? nano::block_status::bad_signature : nano::block_status::progress; // Is this block signed correctly (Unambiguous)
		if (result == nano::block_status::progress)
		{
			debug_assert (!validate_message (ledger.epoch_signer (block_a.hashables.link), hash, block_a.signature));
			result = block_a.hashables.account.is_zero () ? nano::block_status::opened_burn_account : nano::block_status::progress; // Is this for the burn account? (Unambiguous)
			if (result == nano::block_status::progress)
			{
				// The work an epoch block needs follows from its link alone, so it is known before the account is looked at
				auto epoch = ledger.constants.epochs.epoch (block_a.hashables.link);
				nano::block_details block_details (epoch, false, false, true);
				bool const sufficient_work = ledger.work.difficulty (block_a) >= ledger.work.threshold (block_a.work_version (), block_details);
				auto const stored_info = ledger.store.account.get (transaction, block_a.hashables.account);
				auto const info = stored_info.value_or (nano::account_info{}); // An account that is not open yet starts from empty info
				if (stored_info)
				{
					// Account already exists
					result = block_a.hashables.previous.is_zero () ? nano::block_status::fork : nano::block_status::progress; // Has this account already been opened? (Ambiguous)
					if (result == nano::block_status::progress)
					{
						result = block_a.hashables.previous == info.head ? nano::block_status::progress : nano::block_status::fork; // Is the previous block the account's head block? (Ambiguous)
						if (result == nano::block_status::progress)
						{
							result = block_a.hashables.representative == info.representative ? nano::block_status::progress : nano::block_status::representative_mismatch;
						}
						else
						{
							auto const previous_account = ledger.any.block_account (transaction, block_a.hashables.previous);
							result = previous_account == block_a.hashables.account ? nano::block_status::fork : nano::block_status::block_position; // Is the previous block one of this account's blocks? (Malformed)
						}
					}
					if (result == nano::block_status::fork)
					{
						result = sufficient_work ? nano::block_status::fork : nano::block_status::insufficient_work; // Does a block that does not follow the head have sufficient work? (Malformed)
					}
				}
				else
				{
					// Account does not yet exists
					// A missing previous block was already reported as a gap, so one named here belongs to another account
					result = block_a.hashables.previous.is_zero () ? nano::block_status::progress : nano::block_status::block_position; // Does the first block in an account yield 0 for previous() ? (Malformed)
					if (result == nano::block_status::progress)
					{
						result = block_a.hashables.representative.is_zero () ? nano::block_status::progress : nano::block_status::representative_mismatch;
					}
				}
				if (result == nano::block_status::progress)
				{
					// Must be an epoch for an unopened account or the epoch upgrade must be sequential
					auto is_valid_epoch_upgrade = stored_info ? nano::epochs::is_sequential (info.epoch (), epoch) : static_cast<std::underlying_type_t<nano::epoch>> (epoch) > 0;
					result = is_valid_epoch_upgrade ? nano::block_status::progress : nano::block_status::block_position;
					if (result == nano::block_status::progress)
					{
						result = block_a.hashables.balance == info.balance ? nano::block_status::progress : nano::block_status::balance_mismatch;
						if (result == nano::block_status::progress)
						{
							result = sufficient_work ? nano::block_status::progress : nano::block_status::insufficient_work; // Does this block have sufficient work? (Malformed)
							if (result == nano::block_status::progress)
							{
								ledger.stats.inc (nano::stat::type::ledger, nano::stat::detail::epoch_block);

								// Epoch open on an unopened account is the only block type with no
								// usable block-graph dep (no `previous`, and `link` is the epoch
								// payload rather than a block hash). Topology ordering must therefore
								// treat it as a rootless start and index it at 1, alongside genesis.
								// Later receives still carry explicit dependencies on this open block
								// and their source send. For an epoch *upgrade* on an existing chain we
								// go through the standard path keyed off `previous`.
								uint64_t topo = 0;
								if (ledger.flags.topo_index)
								{
									if (block_a.hashables.previous.is_zero ())
									{
										topo = 1;
									}
									else
									{
										auto prev_block = ledger.store.block.get (transaction, block_a.hashables.previous);
										release_assert (prev_block); // previous == info.head, which is never pruned
										topo = topology_height (prev_block);
									}
								}

								block_a.sideband_set (nano::block_sideband{
								/* account */ block_a.hashables.account,
								/* balance */ block_a.hashables.balance,
								/* height */ info.block_count + 1,
								/* timestamp */ nano::seconds_since_epoch (),
								/* details */ block_details,
								/* source_epoch */ nano::epoch::epoch_0,
								/* topo_height */ topo });
								ledger.put_block (transaction, hash, block_a);
								if (topo != 0)
								{
									ledger.store.topology.put (transaction, { topo, hash });
								}
								nano::account_info new_info (hash, block_a.hashables.representative, info.open_block.is_zero () ? hash : info.open_block, info.balance, nano::seconds_since_epoch (), info.block_count + 1, epoch);
								ledger.update_account (transaction, block_a.hashables.account, info, new_info);
							}
						}
					}
				}
			}
		}
	}
}

bool nano::ledger_processor::validate_epoch_block (nano::state_block const & block_a)
{
	debug_assert (ledger.is_epoch_link (block_a.hashables.link));
	nano::amount prev_balance = 0;
	if (!block_a.hashables.previous.is_zero ())
	{
		result = ledger.store.block.exists (transaction, block_a.hashables.previous) ? nano::block_status::progress : nano::block_status::gap_previous;
		if (result == nano::block_status::progress)
		{
			prev_balance = ledger.any.block_balance (transaction, block_a.hashables.previous).value ();
		}
		else
		{
			// Check for possible regular state blocks with epoch link (send subtype)
			if (validate_signature (block_a.hashables.account, block_a.hash (), block_a.signature))
			{
				// Is epoch block signed correctly
				if (validate_signature (ledger.epoch_signer (block_a.link_field ().value ()), block_a.hash (), block_a.signature))
				{
					result = nano::block_status::bad_signature;
				}
			}
		}
	}
	return (block_a.hashables.balance == prev_balance);
}

uint64_t nano::ledger_processor::topology_height (std::shared_ptr<nano::block> const & dep1, std::shared_ptr<nano::block> const & dep2) const
{
	if (!ledger.flags.topo_index)
	{
		return 0;
	}
	uint64_t result{ 0 };
	auto consider = [&result] (std::shared_ptr<nano::block> const & dep) -> bool {
		if (!dep)
		{
			return true; // No dep at this slot — skip
		}
		auto const topo = dep->sideband ().topo_height;
		if (topo == 0)
		{
			return false; // Dependency unindexed — propagate the sentinel
		}
		result = std::max (result, topo + 1);
		return true;
	};
	if (!consider (dep1) || !consider (dep2))
	{
		return 0;
	}
	return result;
}
