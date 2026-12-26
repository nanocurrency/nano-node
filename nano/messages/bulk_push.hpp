#pragma once

#include <nano/messages/message.hpp>

namespace nano::messages
{
/*
 * Legacy bootstrap message the sender followed with blocks pushed to the receiver; this node does not take them.
 *
 * No payload
 */
class bulk_push final : public message
{
public:
	explicit bulk_push (nano::network_constants const & constants);
	explicit bulk_push (message_header const &);
	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &);
	void visit (message_visitor &) const override;

public: // Logging
	void operator() (nano::object_stream &) const override;
};
}
