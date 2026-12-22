#include <nano/lib/blocks.hpp>
#include <nano/lib/object_stream.hpp>
#include <nano/lib/stream.hpp>
#include <nano/messages/message_visitor.hpp>
#include <nano/messages/publish.hpp>

namespace nano::messages
{
publish::publish (bool & error_a, nano::stream_reader & stream_a, message_header const & header_a, nano::filter_digest const & digest_a, nano::block_uniquer * uniquer_a) :
	message (header_a),
	digest{ digest_a }
{
	if (!error_a)
	{
		error_a = deserialize (stream_a, uniquer_a);
	}
}

publish::publish (nano::network_constants const & constants, std::shared_ptr<nano::block> const & block_a, bool is_originator_a) :
	message (constants, message_type::publish),
	block{ block_a }
{
	header.block_type_set (block->type ());
	header.flag_set (originator_flag, is_originator_a);
}

void publish::serialize (nano::stream_writer & stream) const
{
	debug_assert (block != nullptr);
	header.serialize (stream);
	block->serialize (stream);
}

bool publish::deserialize (nano::stream_reader & stream, nano::block_uniquer * uniquer)
{
	debug_assert (header.type == message_type::publish);
	auto error (false);
	try
	{
		block = nano::deserialize_block (stream, header.block_type (), uniquer);
	}
	catch (nano::deserialization_error const &)
	{
		error = true;
	}
	return error;
}

void publish::visit (message_visitor & visitor_a) const
{
	visitor_a.publish (*this);
}

bool publish::operator== (publish const & other_a) const
{
	return *block == *other_a.block;
}

bool publish::is_originator () const
{
	return header.flag_test (originator_flag);
}

void publish::operator() (nano::object_stream & obs) const
{
	message::operator() (obs); // Write common data

	obs.write ("block", block);
	obs.write ("originator", is_originator ());
}
}
