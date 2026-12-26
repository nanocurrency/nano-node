#include <nano/lib/stream.hpp>
#include <nano/secure/extended/account_block_by_height_key.hpp>

nano::account_block_by_height_key::account_block_by_height_key (nano::account const & account_a, uint64_t height_a) :
	account{ account_a },
	height{ height_a }
{
}

nano::account_block_by_height_key::account_block_by_height_key (nano::stream_reader & stream_a)
{
	deserialize (stream_a);
}

void nano::account_block_by_height_key::serialize (nano::stream_writer & stream) const
{
	stream.write (account.bytes);
	stream.write (height, std::endian::big);
}

void nano::account_block_by_height_key::deserialize (nano::stream_reader & stream)
{
	stream.read (account.bytes);
	stream.read (height, std::endian::big);
}
