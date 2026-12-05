#include <nano/lib/constants.hpp>
#include <nano/messages/deserialize_message.hpp>
#include <nano/messages/message.hpp>
#include <nano/messages/uniquers.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace
{
nano::block_uniquer block_uniquer;
nano::vote_uniquer vote_uniquer;

// Dev network constants with no work required, so that every block the fuzzer makes up passes the parser's work check
nano::work_thresholds const zero_work{ 0, 0, 0 };
nano::network_constants const network{ zero_work, nano::network_type::nano_dev_network };
}

/** Parses the buffer the two ways the node does: whole, as the inproc channel does, and header first with whatever of the declared payload length follows, as the TCP server does */
void fuzz_message_parsing (uint8_t const * data, size_t size)
{
	nano::buffer_view const buffer{ data, size };

	nano::deserialize_message (buffer, network, &block_uniquer, &vote_uniquer);

	auto [header, status] = nano::deserialize_message_header (buffer, network);
	if (header)
	{
		auto const payload = buffer.subspan (nano::messages::message_header::size);
		nano::deserialize_message_payload (payload.first (std::min (payload.size (), header->payload_length_bytes ())), *header, network, /* digest */ 0, &block_uniquer, &vote_uniquer);
	}
}

/** Fuzzer entry point */
extern "C" int LLVMFuzzerTestOneInput (uint8_t const * data, size_t size)
{
	fuzz_message_parsing (data, size);
	return 0;
}
