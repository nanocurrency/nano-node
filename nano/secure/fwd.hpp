#pragma once

#include <nano/lib/fwd.hpp>
#include <nano/store/fwd.hpp>

namespace nano
{
class account_info;
class election_ballot;
struct election_constants;
class ledger;
class ledger_cache;
class ledger_constants;
class network_params;
class pending_info;
class pending_key;
class vote;
class vote_permit;
class voting_policy;

enum class block_status;
enum class vote_finality : uint8_t;
enum class vote_type;
}

namespace nano::secure
{
class read_transaction;
class transaction;
class write_transaction;
}
