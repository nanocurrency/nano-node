#include <nano/lib/stream.hpp>
#include <nano/secure/extended/account_delegator_by_weight_key.hpp>

nano::account_delegator_by_weight_key::account_delegator_by_weight_key (nano::account const & representative_a, nano::amount const & weight_a, nano::account const & delegator_a) :
	representative{ representative_a },
	weight{ weight_a },
	delegator{ delegator_a }
{
}

nano::account_delegator_by_weight_key::account_delegator_by_weight_key (nano::stream_reader & stream_a)
{
	deserialize (stream_a);
}

void nano::account_delegator_by_weight_key::serialize (nano::stream_writer & stream) const
{
	stream.write (representative.bytes);
	stream.write (weight.bytes);
	stream.write (delegator.bytes);
}

void nano::account_delegator_by_weight_key::deserialize (nano::stream_reader & stream)
{
	stream.read (representative.bytes);
	stream.read (weight.bytes);
	stream.read (delegator.bytes);
}
