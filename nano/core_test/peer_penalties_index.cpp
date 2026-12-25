#include <nano/node/peer_penalties_index.hpp>
#include <nano/secure/network_params.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <string_view>

using namespace std::chrono_literals;

namespace
{
nano::ip_address address (std::string_view text)
{
	return boost::asio::ip::make_address (text);
}

// Injected time starts at the clock's epoch, every test moves forward from here
nano::peer_penalties_index::clock::time_point const origin{};

// The live network's numbers with a table of four, small enough to fill
nano::peer_penalties_constants const constants{
	.ban_initial = 10min,
	.ban_max = 1h,
	.retention = 24h,
	.max_size = 4,
};
}

/*
 * The first strike against an address is a warning and bans nothing; the second one bans the address for the initial time
 */
TEST (peer_penalties_index, strike)
{
	nano::peer_penalties_index index{ constants };
	auto const peer = address ("::ffff:10.0.0.1");

	// An address nobody struck is not banned
	ASSERT_FALSE (index.banned (peer, origin));
	ASSERT_EQ (0, index.size ());

	// The first strike is remembered and earns no ban
	auto const first = index.strike (peer, origin);
	ASSERT_EQ (1, first.strikes);
	ASSERT_EQ (0s, first.ban);
	ASSERT_FALSE (index.banned (peer, origin));
	ASSERT_EQ (1, index.size ());

	// The second strike bans the address from that moment
	auto const second = index.strike (peer, origin + 1h);
	ASSERT_EQ (2, second.strikes);
	ASSERT_EQ (10min, second.ban);
	ASSERT_TRUE (index.banned (peer, origin + 1h));
	ASSERT_EQ (1, index.size ());
}

/*
 * A ban holds until its time has passed and not a moment longer
 */
TEST (peer_penalties_index, ban_ends)
{
	nano::peer_penalties_index index{ constants };
	auto const peer = address ("::ffff:10.0.0.1");
	index.strike (peer, origin);
	ASSERT_EQ (10min, index.strike (peer, origin).ban);

	// Banned up to the last second of the ban
	ASSERT_TRUE (index.banned (peer, origin));
	ASSERT_TRUE (index.banned (peer, origin + 10min - 1s));

	// Free again from the moment the ban ends, while the strikes stay remembered
	ASSERT_FALSE (index.banned (peer, origin + 10min));
	ASSERT_FALSE (index.banned (peer, origin + 1h));
	ASSERT_EQ (1, index.size ());
}

/*
 * Every strike after the second doubles the ban until the cap, which holds from then on
 */
TEST (peer_penalties_index, ban_doubles)
{
	nano::peer_penalties_index index{ constants };
	auto const peer = address ("::ffff:10.0.0.1");
	auto now = origin;

	// Each strike falls right after the ban before it ended
	ASSERT_EQ (0s, index.strike (peer, now).ban);
	ASSERT_EQ (10min, index.strike (peer, now).ban);
	now += 10min;
	ASSERT_EQ (20min, index.strike (peer, now).ban);
	now += 20min;
	ASSERT_EQ (40min, index.strike (peer, now).ban);
	now += 40min;

	// The next doubling would pass the cap, so the cap it is, for this strike and the ones after
	ASSERT_EQ (1h, index.strike (peer, now).ban);
	now += 1h;
	auto const capped = index.strike (peer, now);
	ASSERT_EQ (6, capped.strikes);
	ASSERT_EQ (1h, capped.ban);
	ASSERT_TRUE (index.banned (peer, now + 1h - 1s));
	ASSERT_FALSE (index.banned (peer, now + 1h));
}

/*
 * A strike against a banned address counts like any other: the ban starts over from that strike with the doubled time
 */
TEST (peer_penalties_index, strike_while_banned)
{
	nano::peer_penalties_index index{ constants };
	auto const peer = address ("::ffff:10.0.0.1");
	index.strike (peer, origin);
	ASSERT_EQ (10min, index.strike (peer, origin).ban);

	// Five minutes into the ban another strike arrives
	auto const third = index.strike (peer, origin + 5min);
	ASSERT_EQ (3, third.strikes);
	ASSERT_EQ (20min, third.ban);

	// The new ban runs from the third strike, past the end of the one it replaced
	ASSERT_TRUE (index.banned (peer, origin + 10min));
	ASSERT_TRUE (index.banned (peer, origin + 25min - 1s));
	ASSERT_FALSE (index.banned (peer, origin + 25min));
}

/*
 * A warned address is forgotten once the retention time has passed since its strike, and its next strike is a first one again
 */
TEST (peer_penalties_index, warning_forgotten)
{
	nano::peer_penalties_index index{ constants };
	auto const peer = address ("::ffff:10.0.0.1");
	auto const other = address ("::ffff:10.0.0.2");
	index.strike (peer, origin);
	index.strike (other, origin);

	// A strike just inside the retention is the second one against its address
	ASSERT_EQ (2, index.strike (other, origin + 24h - 1s).strikes);

	// A strike once the retention has passed finds the address forgotten
	auto const again = index.strike (peer, origin + 24h);
	ASSERT_EQ (1, again.strikes);
	ASSERT_EQ (0s, again.ban);
	ASSERT_FALSE (index.banned (peer, origin + 24h));
}

/*
 * The retention of a banned address counts from the end of its ban, not from the strike that earned it
 */
TEST (peer_penalties_index, ban_forgotten)
{
	nano::peer_penalties_index index{ constants };
	auto const peer = address ("::ffff:10.0.0.1");
	index.strike (peer, origin);
	ASSERT_EQ (10min, index.strike (peer, origin).ban);

	// The ban ended ten minutes in, so a strike 24 hours after the banning one is still inside the retention
	auto const third = index.strike (peer, origin + 24h);
	ASSERT_EQ (3, third.strikes);
	ASSERT_EQ (20min, third.ban);

	// That ban ends twenty minutes later, and the retention has passed 24 hours after that
	auto const forgotten = index.strike (peer, origin + 24h + 20min + 24h);
	ASSERT_EQ (1, forgotten.strikes);
	ASSERT_EQ (0s, forgotten.ban);
}

/*
 * Any strike drops every address whose retention has passed, whichever address is struck
 */
TEST (peer_penalties_index, strike_forgets_others)
{
	nano::peer_penalties_index index{ constants };
	index.strike (address ("::ffff:10.0.0.1"), origin);
	index.strike (address ("::ffff:10.0.0.2"), origin + 1h);
	ASSERT_EQ (2, index.size ());

	// The first address has been remembered for its whole retention, the second for an hour less
	index.strike (address ("::ffff:10.0.0.3"), origin + 24h);
	ASSERT_EQ (2, index.size ());
	ASSERT_EQ (2, index.strike (address ("::ffff:10.0.0.2"), origin + 24h).strikes);
	ASSERT_EQ (1, index.strike (address ("::ffff:10.0.0.1"), origin + 24h).strikes);
}

/*
 * Addresses are struck and banned one by one, and the two spellings of an IPv4 address are the same address
 */
TEST (peer_penalties_index, addresses)
{
	nano::peer_penalties_index index{ constants };
	auto const peer = address ("::ffff:10.0.0.1");
	auto const neighbour = address ("::ffff:10.0.0.2");

	// Two strikes ban one address and leave its neighbour without a strike
	index.strike (peer, origin);
	index.strike (peer, origin);
	ASSERT_TRUE (index.banned (peer, origin));
	ASSERT_FALSE (index.banned (neighbour, origin));
	ASSERT_EQ (1, index.strike (neighbour, origin).strikes);

	// The plain IPv4 spelling names the same address as the mapped one
	ASSERT_TRUE (index.banned (address ("10.0.0.1"), origin));
	ASSERT_EQ (3, index.strike (address ("10.0.0.1"), origin).strikes);
	ASSERT_EQ (2, index.size ());

	// Two hosts of one IPv6 network are two addresses
	index.strike (address ("2001:db8::1"), origin);
	index.strike (address ("2001:db8::1"), origin);
	ASSERT_TRUE (index.banned (address ("2001:db8::1"), origin));
	ASSERT_FALSE (index.banned (address ("2001:db8::2"), origin));
}

/*
 * A full table takes a new address in place of the one that would be forgotten soonest, so a warned address goes before a banned one
 */
TEST (peer_penalties_index, full_table)
{
	nano::peer_penalties_index index{ constants };
	auto const banned = address ("::ffff:10.0.0.1");
	auto const oldest = address ("::ffff:10.0.0.2");

	// One banned address and three warned ones fill the table, the banned one struck first of all
	index.strike (banned, origin);
	index.strike (banned, origin);
	index.strike (oldest, origin + 1s);
	index.strike (address ("::ffff:10.0.0.3"), origin + 2s);
	index.strike (address ("::ffff:10.0.0.4"), origin + 3s);
	ASSERT_EQ (4, index.size ());

	// A fifth address takes the place of the warned address struck longest ago
	index.strike (address ("::ffff:10.0.0.5"), origin + 4s);
	ASSERT_EQ (4, index.size ());
	ASSERT_TRUE (index.banned (banned, origin + 4s));
	ASSERT_EQ (1, index.strike (oldest, origin + 5s).strikes);
}

/*
 * A lookup can come with a time from just before the latest strike, taken by a caller that then waited while the strike was recorded
 * After a warning it finds no ban, after a strike that banned the address it finds the ban, and a further strike leaves no gap in it
 */
TEST (peer_penalties_index, lookup_before_strike)
{
	nano::peer_penalties_index index{ constants };
	auto const peer = address ("::ffff:10.0.0.1");

	// The warning struck a second later bans nothing
	ASSERT_EQ (0s, index.strike (peer, origin + 1s).ban);
	ASSERT_FALSE (index.banned (peer, origin));

	// The ban struck a second later counts already
	ASSERT_EQ (10min, index.strike (peer, origin + 2s).ban);
	ASSERT_TRUE (index.banned (peer, origin + 1s));

	// Struck again while banned, the address stays banned for a lookup from before that strike
	ASSERT_EQ (20min, index.strike (peer, origin + 5min).ban);
	ASSERT_TRUE (index.banned (peer, origin + 5min - 1s));
}
