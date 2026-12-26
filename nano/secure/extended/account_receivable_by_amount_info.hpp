#pragma once

#include <nano/lib/epoch.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/lib/stream.hpp>

namespace nano
{
class account_receivable_by_amount_info final
{
public:
	account_receivable_by_amount_info () = default;
	account_receivable_by_amount_info (nano::account const &, nano::epoch);

	explicit account_receivable_by_amount_info (nano::stream_reader &); // @throws nano::deserialization_error
	void serialize (nano::stream_writer &) const;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
	size_t db_size () const;

	bool operator== (nano::account_receivable_by_amount_info const &) const = default;

	nano::account source{};
	nano::epoch epoch{ nano::epoch::epoch_0 };
};
}
