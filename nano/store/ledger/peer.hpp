#pragma once

#include <nano/lib/numbers.hpp>
#include <nano/secure/endpoint_key.hpp>
#include <nano/store/backend.hpp>
#include <nano/store/typed_iterator.hpp>
#include <nano/store/typed_iterator_templ.hpp>

#include <deque>

namespace nano::store::ledger
{
class peer_view
{
public:
	// Walks the endpoints alone, `get` reads when a peer was last seen
	using iterator = store::typed_iterator<nano::endpoint_key, std::nullptr_t>;

public:
	explicit peer_view (nano::store::backend &);

	void put (nano::store::write_transaction const &, nano::endpoint_key const &, nano::millis_t timestamp);
	nano::millis_t get (nano::store::transaction const &, nano::endpoint_key const &) const;
	void del (nano::store::write_transaction const &, nano::endpoint_key const &);
	bool exists (nano::store::transaction const &, nano::endpoint_key const &) const;
	size_t count (nano::store::transaction const &) const;
	void clear ();
	iterator begin (nano::store::transaction const &) const;
	iterator end (nano::store::transaction const &) const;

	// The peers last seen before `from` or after `to`
	std::deque<nano::endpoint_key> find_outside (nano::store::transaction const &, nano::millis_t from, nano::millis_t to) const;

private:
	nano::store::backend & backend;
};
}
