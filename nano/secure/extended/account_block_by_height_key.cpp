#include <nano/lib/stream.hpp>
#include <nano/secure/extended/account_block_by_height_key.hpp>

nano::account_block_by_height_key::account_block_by_height_key (nano::account const & account_a, uint64_t height_a) :
	account{ account_a },
	height{ height_a }
{
}

void nano::account_block_by_height_key::serialize (nano::stream_writer & stream) const
{
	stream.write (account.bytes);
	stream.write (height, std::endian::big);
}

bool nano::account_block_by_height_key::deserialize (nano::stream_reader & stream)
{
	auto error{ false };
	try
	{
		stream.read (account.bytes);
		stream.read (height, std::endian::big);
	}
	catch (nano::deserialization_error const &)
	{
		error = true;
	}
	return error;
}
