#include <nano/lib/object_stream.hpp>
#include <nano/lib/stream.hpp>
#include <nano/lib/utility.hpp>
#include <nano/messages/bulk_pull_account.hpp>
#include <nano/messages/message_visitor.hpp>

namespace nano::messages
{
bulk_pull_account::bulk_pull_account (nano::network_constants const & constants) :
	message (constants, message_type::bulk_pull_account)
{
}

bulk_pull_account::bulk_pull_account (bool & error_a, nano::stream_reader & stream_a, message_header const & header_a) :
	message (header_a)
{
	if (!error_a)
	{
		error_a = deserialize (stream_a);
	}
}

void bulk_pull_account::visit (message_visitor & visitor_a) const
{
	visitor_a.bulk_pull_account (*this);
}

void bulk_pull_account::serialize (nano::stream_writer & stream) const
{
	header.serialize (stream);
	stream.write (account);
	stream.write (minimum_amount);
	stream.write (flags);
}

bool bulk_pull_account::deserialize (nano::stream_reader & stream)
{
	debug_assert (header.type == message_type::bulk_pull_account);
	auto error (false);
	try
	{
		stream.read (account);
		stream.read (minimum_amount);
		stream.read (flags);
	}
	catch (nano::deserialization_error const &)
	{
		error = true;
	}

	return error;
}

void bulk_pull_account::operator() (nano::object_stream & obs) const
{
	message::operator() (obs); // Write common data

	obs.write ("account", account);
	obs.write ("minimum_amount", minimum_amount);
	obs.write ("flags", static_cast<uint8_t> (flags)); // TODO: Prettier flag printing
}
}
