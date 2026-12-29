#pragma once

#include <nano/lib/fwd.hpp>
#include <nano/store/fwd.hpp>

namespace nano
{
class account_info;
struct block_confirmation_info;
struct election_actions;
class election_ballot;
struct election_constants;
class election_core;
struct election_effects;
class election_pacing;
struct election_quorum;
struct election_snapshot;
struct election_status;
class ledger;
class ledger_cache;
class ledger_constants;
class network_params;
class pending_info;
class pending_key;
class vote;
struct vote_intent;
class vote_permit;
class voting_policy;

enum class block_status;
enum class confirmation_type;
enum class election_behavior;
enum class election_state;
enum class vote_code : uint8_t;
enum class vote_finality : uint8_t;
enum class vote_source : uint8_t;
enum class vote_type;
enum class vote_version : uint8_t;
}

namespace nano::secure
{
class read_transaction;
class transaction;
class write_transaction;
}
