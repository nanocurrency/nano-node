#pragma once

#include <nano/lib/asio.hpp>
#include <nano/lib/fwd.hpp>
#include <nano/messages/common.hpp>
#include <nano/messages/fwd.hpp>
#include <nano/messages/message_header.hpp>

#include <memory>
#include <vector>

namespace nano::messages
{
class message
{
public:
	explicit message (nano::network_constants const &, message_type);
	explicit message (message_header const &);
	virtual ~message () = default;

	virtual void serialize (nano::stream_writer &) const = 0;
	virtual void visit (message_visitor &) const = 0;

	// Bytes the message takes on the wire after its header
	virtual std::size_t payload_size () const;

	std::shared_ptr<std::vector<uint8_t>> to_bytes () const;
	nano::shared_const_buffer to_shared_const_buffer () const;

	message_type type () const;

protected:
	// Writes the header with its extensions holding the payload length, for messages that declare their length there
	void serialize_header (nano::stream_writer &, std::size_t payload_length) const;

public:
	message_header header;

public: // Logging
	virtual void operator() (nano::object_stream &) const;
};
}
