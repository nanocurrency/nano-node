#pragma once

#include <nano/lib/numbers.hpp>
#include <nano/messages/message.hpp>
#include <nano/messages/message_type.hpp>

namespace nano::messages
{
/*
 * Legacy bootstrap request for an account's receivable blocks, which this node does not serve.
 *
 * Payload:
 * [32]      account
 * [16]      minimum amount, big endian; smaller receivables are left out
 * [1]       what the answer lists, see bulk_pull_account_flags: 0 hash and amount of each receivable, 1 the source accounts, 2 hash, amount and source account of each receivable
 */
class bulk_pull_account final : public message
{
public:
	explicit bulk_pull_account (nano::network_constants const & constants);
	bulk_pull_account (nano::stream_reader &, message_header const &); // @throws nano::deserialization_error
	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
	void visit (message_visitor &) const override;
	nano::account account;
	nano::amount minimum_amount;
	bulk_pull_account_flags flags;
	static std::size_t constexpr size = sizeof (account) + sizeof (minimum_amount) + sizeof (bulk_pull_account_flags);

public: // Logging
	void operator() (nano::object_stream &) const override;
};
}
