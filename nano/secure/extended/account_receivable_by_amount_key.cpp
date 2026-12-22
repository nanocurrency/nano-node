#include <nano/lib/stream.hpp>
#include <nano/secure/extended/account_receivable_by_amount_key.hpp>

nano::account_receivable_by_amount_key::account_receivable_by_amount_key (nano::account const & account_a, nano::amount const & amount_a, nano::block_hash const & send_block_hash_a) :
	account{ account_a },
	amount{ amount_a },
	send_block_hash{ send_block_hash_a }
{
}

void nano::account_receivable_by_amount_key::serialize (nano::stream_writer & stream) const
{
	stream.write (account.bytes);
	stream.write (amount.bytes);
	stream.write (send_block_hash.bytes);
}

bool nano::account_receivable_by_amount_key::deserialize (nano::stream_reader & stream)
{
	auto error{ false };
	try
	{
		stream.read (account.bytes);
		stream.read (amount.bytes);
		stream.read (send_block_hash.bytes);
	}
	catch (nano::deserialization_error const &)
	{
		error = true;
	}
	return error;
}
