#include <nano/lib/stream.hpp>
#include <nano/secure/extended/account_receivable_by_amount_info.hpp>

nano::account_receivable_by_amount_info::account_receivable_by_amount_info (nano::account const & source_a, nano::epoch epoch_a) :
	source{ source_a },
	epoch{ epoch_a }
{
}

void nano::account_receivable_by_amount_info::serialize (nano::stream_writer & stream) const
{
	stream.write (source.bytes);
	stream.write (epoch);
}

bool nano::account_receivable_by_amount_info::deserialize (nano::stream_reader & stream)
{
	auto error{ false };
	try
	{
		stream.read (source.bytes);
		stream.read (epoch);
	}
	catch (nano::deserialization_error const &)
	{
		error = true;
	}
	return error;
}

size_t nano::account_receivable_by_amount_info::db_size () const
{
	return sizeof (source) + sizeof (epoch);
}
