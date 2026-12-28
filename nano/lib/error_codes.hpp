#pragma once

#include <string>
#include <system_error>
#include <type_traits>

// Convenience macro to implement the standard boilerplate for using std::error_code with enums
// Use this at the end of any header defining one or more error code enums.
// The zero value, which no family defines, converts to the default error code, so a value-initialized enum reads as no error
#define REGISTER_ERROR_CODES(namespace_name, enum_type)                                                    \
	namespace namespace_name                                                                               \
	{                                                                                                      \
	static_assert (static_cast<int> (enum_type::generic) > 0, "The first error enum must be generic = 1"); \
	class enum_type##_messages : public std::error_category                                                \
	{                                                                                                      \
	public:                                                                                                \
		char const * name () const noexcept override                                                       \
		{                                                                                                  \
			return #enum_type;                                                                             \
		}                                                                                                  \
                                                                                                           \
		std::string message (int ev) const override;                                                       \
	};                                                                                                     \
                                                                                                           \
	inline std::error_category const & enum_type##_category ()                                             \
	{                                                                                                      \
		static enum_type##_messages instance;                                                              \
		return instance;                                                                                   \
	}                                                                                                      \
                                                                                                           \
	inline std::error_code make_error_code (::namespace_name::enum_type err)                               \
	{                                                                                                      \
		if (static_cast<int> (err) == 0)                                                                   \
		{                                                                                                  \
			return {};                                                                                     \
		}                                                                                                  \
		return { static_cast<int> (err), enum_type##_category () };                                        \
	}                                                                                                      \
	}                                                                                                      \
	namespace std                                                                                          \
	{                                                                                                      \
	template <>                                                                                            \
	struct is_error_code_enum<::namespace_name::enum_type> : std::true_type                                \
	{                                                                                                      \
	};                                                                                                     \
	}

namespace nano
{
/** Common error codes */
enum class error_common
{
	generic = 1,
	exception,
	access_denied,
	account_not_found,
	account_exists,
	bad_account_number,
	bad_balance,
	bad_link,
	bad_previous,
	bad_representative_number,
	bad_source,
	bad_signature,
	bad_private_key,
	bad_public_key,
	bad_seed,
	bad_threshold,
	bad_wallet_number,
	bad_work_format,
	disabled_local_work_generation,
	disabled_work_generation,
	failure_work_generation,
	missing_account,
	missing_balance,
	missing_link,
	missing_previous,
	missing_representative,
	missing_signature,
	missing_work,
	invalid_amount,
	invalid_amount_big,
	invalid_count,
	invalid_index,
	invalid_ip_address,
	invalid_port,
	invalid_type_conversion,
	invalid_work,
	insufficient_balance,
	is_not_state_block,
	numeric_conversion,
	tracking_not_enabled
};

/** Block related errors */
enum class error_blocks
{
	generic = 1,
	bad_hash_number,
	invalid_block,
	invalid_block_hash,
	invalid_type,
	not_found,
	work_low
};

/** RPC related errors */
enum class error_rpc
{
	generic = 1,
	empty_response,
	bad_destination,
	bad_difficulty_format,
	bad_key,
	bad_link,
	bad_multiplier_format,
	bad_previous,
	bad_representative_number,
	bad_source,
	bad_timeout,
	bad_work_version,
	block_create_balance_mismatch,
	block_create_key_required,
	block_create_public_key_mismatch,
	block_create_requirements_state,
	block_create_requirements_open,
	block_create_requirements_receive,
	block_create_requirements_change,
	block_create_requirements_send,
	block_root_mismatch,
	block_work_enough,
	block_work_version_mismatch,
	confirmation_height_not_processing,
	confirmation_not_found,
	difficulty_limit,
	disabled_bootstrap_lazy,
	disabled_bootstrap_legacy,
	invalid_balance,
	invalid_destinations,
	invalid_epoch,
	invalid_epoch_signer,
	invalid_offset,
	invalid_missing_type,
	invalid_root,
	invalid_sources,
	invalid_subtype,
	invalid_subtype_balance,
	invalid_subtype_epoch_link,
	invalid_subtype_previous,
	invalid_timestamp,
	invalid_threads_count,
	peer_not_found,
	pruning_disabled,
	requires_port_and_address,
	rpc_control_disabled,
	sign_hash_disabled,
	source_not_found,
	stopped
};

/** process_result related errors */
enum class error_process
{
	generic = 1,
	bad_signature, // Signature was bad, forged or transmission error
	old, // Already seen and was valid
	negative_spend, // Malicious attempt to spend a negative amount
	fork, // Malicious fork based on previous
	unreceivable, // Source block doesn't exist or has already been received
	gap_previous, // Block marked as previous is unknown
	gap_source, // Block marked as source is unknown
	opened_burn_account, // Block attempts to open the burn account
	balance_mismatch, // Balance and amount delta don't match
	block_position, // This block cannot follow the previous block
	insufficient_work, // Insufficient work for this block, even though it passed the minimal validation
	other
};

/** config.json deserialization related errors */
enum class error_config
{
	generic = 1,
	invalid_value,
	missing_value
};

/** Peer connection related errors */
enum class error_network
{
	generic = 1, // Unknown error
	connection_rejected_locally, // This node refused the connection for no more specific reason, such as having stopped
	peer_banned, // The peer's address is banned for misbehavior
	peer_blocklisted, // The peer is blocklisted
	max_connections_per_ip, // Too many connections with the IP
	max_connections_per_subnetwork, // Too many connections with the subnetwork
	max_inbound_connections, // Too many inbound connections
	max_outbound_connections, // Too many outbound connections
	max_attempts, // Too many outbound connects in flight
	max_attempts_per_ip // Too many outbound connects in flight to the IP
};

/** Reasons a connection's handshake ended without a channel */
enum class error_handshake
{
	generic = 1, // Unknown error
	invalid_message, // A message that is unreadable, no handshake, empty or a second query
	wrong_network, // The peer is on another network
	outdated_version, // The peer's protocol version is below the minimum
	unsupported_version, // A query or response in a handshake version this node does not accept
	own_node_id, // The response carries this node's own id
	genesis_mismatch, // The response names another genesis
	missing_cookie, // A response arrived with no query of this node awaiting one
	invalid_signature, // The response does not sign the cookie sent on its connection
	realtime_disabled, // This node takes no realtime connections
	channel_rejected, // The channels refused the peer
	channel_duplicate, // A live channel to the same node from the same IP exists
	channel_occupied, // The endpoint, or a dead channel to the node waiting for purge, is still registered
	incomplete // Two messages went by without completing it
};

/** Wallet related errors */
enum class error_wallet
{
	generic = 1, // A wallet failure without a code of its own
	account_not_found, // The wallet holds no entry for the account
	account_not_opened, // The account has no block in the ledger yet
	account_watch_only, // The wallet holds the account without a key
	action_cancelled, // The action was dropped before it ran, because the wallets are stopping or the wallet was destroyed
	amount_below_minimum, // The amount to receive is below the wallet's receive minimum
	bad_private_key, // The key data stored for the account does not yield its key
	bad_public_key, // The key is one of the wallet's own entries, not an account
	block_fork, // The account has another block in the same place, an election can still choose this one
	block_gap_previous, // The previous block is not in the ledger, the node may still process this one once it arrives
	block_gap_source, // The source block is not in the ledger, the node may still process this one once it arrives
	block_not_found, // The block to receive is not in the ledger
	block_not_receivable, // The block has nothing for the account to receive, or it was received already
	block_old, // The block is in the ledger already
	block_outcome_unknown, // The node gave no outcome for the block, which may have reached the ledger all the same
	block_rejected, // The node found the block invalid and dropped it
	insufficient_balance, // The account holds less than the amount to send
	invalid_password, // The password does not unlock the wallet
	send_id_rejected, // The id the send was to be recorded under could not be stored
	wallet_already_exists, // A wallet has the id already, which it keeps until its destruction is over
	wallet_create_failed, // The wallet could not be created
	wallet_import_failed, // The export could not be read or taken over as a wallet
	wallet_lmdb_max_dbs, // The wallet store has no room for another wallet
	wallet_locked, // The wallet has to be unlocked first
	wallet_not_found, // No wallet has the id, or the wallet was destroyed while it was still held
	work_generation_failed // No work was generated for the block the wallet made
};
} // nano errors

REGISTER_ERROR_CODES (nano, error_common);
REGISTER_ERROR_CODES (nano, error_blocks);
REGISTER_ERROR_CODES (nano, error_rpc);
REGISTER_ERROR_CODES (nano, error_process);
REGISTER_ERROR_CODES (nano, error_config);
REGISTER_ERROR_CODES (nano, error_network);
REGISTER_ERROR_CODES (nano, error_handshake);
REGISTER_ERROR_CODES (nano, error_wallet);
