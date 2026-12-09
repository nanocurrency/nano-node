#pragma once

#include <nano/lib/logging_enums.hpp>

#include <boost/multi_index/hashed_index.hpp>
#include <boost/multi_index/member.hpp>
#include <boost/multi_index/ordered_index.hpp>
#include <boost/multi_index_container.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>

namespace mi = boost::multi_index;

namespace nano
{
/**
 * Holds paced log messages back, letting one line of each message out per period.
 * Remembers only the messages it currently holds back, the ones expiring first are evicted beyond its size limit.
 * Not thread-safe, its owner guards it
 */
class log_pacing final
{
public:
	static std::size_t constexpr default_max_size = 4 * 1024;

public:
	explicit log_pacing (std::size_t max_size = default_max_size);

	// Whether a line of the message with the given identity goes out now; one that does holds the message back for `period`
	bool admit (uint64_t id, std::chrono::steady_clock::duration period, std::chrono::steady_clock::time_point now);

	// Messages currently held back
	std::size_t size () const;

private:
	// A message held back from logging until its expiry
	struct entry
	{
		uint64_t id;
		std::chrono::steady_clock::time_point expiry;
	};

	std::size_t const max_size;

	// clang-format off
	class tag_id {};
	class tag_expiry {};

	using ordered_entries = boost::multi_index_container<entry,
	mi::indexed_by<
		mi::hashed_unique<mi::tag<tag_id>,
			mi::member<entry, uint64_t, &entry::id>>,
		mi::ordered_non_unique<mi::tag<tag_expiry>,
			mi::member<entry, std::chrono::steady_clock::time_point, &entry::expiry>>
	>>;
	// clang-format on

	ordered_entries entries;
};
}

namespace nano::log
{
// Whether a logger logging from `threshold` paces the lines it logs at `level` in the given mode rather than logging every one
bool is_paced (nano::log::level level, nano::log::level threshold, nano::log::pace_mode mode);
}
