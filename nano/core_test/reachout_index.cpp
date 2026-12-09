#include <nano/node/transport/reachout_index.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <string_view>

using namespace std::chrono_literals;

namespace
{
// Addresses are given as the channels container sees them, IPv6 or IPv4 mapped into IPv6
nano::tcp_endpoint endpoint (std::string_view address, uint16_t port = 7075)
{
	return { boost::asio::ip::make_address (address), port };
}

// Injected time starts at the clock's epoch, every test moves forward from here
std::chrono::steady_clock::time_point const origin{};
}

/*
 * A tracked endpoint is held: tracking it again is refused, however much later, while another port on the same address is an endpoint of its own
 */
TEST (reachout_index, track)
{
	nano::transport::reachout_index index;
	auto const peer = endpoint ("::ffff:10.0.0.1");

	// The first reachout to the endpoint is recorded
	ASSERT_TRUE (index.track (peer, origin));
	ASSERT_EQ (1, index.size ());

	// The endpoint stays held
	ASSERT_FALSE (index.track (peer, origin + 1h));
	ASSERT_EQ (1, index.size ());

	// Another port on the same address is another endpoint
	ASSERT_TRUE (index.track (endpoint ("::ffff:10.0.0.1", 7076), origin));
	ASSERT_EQ (2, index.size ());
}

/*
 * Erasing a reachout frees its endpoint at once and leaves the other reachouts alone, and erasing an endpoint that was never tracked changes nothing
 */
TEST (reachout_index, erase)
{
	nano::transport::reachout_index index;
	auto const peer = endpoint ("::ffff:10.0.0.1");
	auto const other = endpoint ("::ffff:10.0.0.2");
	ASSERT_TRUE (index.track (peer, origin));
	ASSERT_TRUE (index.track (other, origin));

	// The erased endpoint can be tracked again right away, the other one is still held
	index.erase (peer);
	ASSERT_EQ (1, index.size ());
	ASSERT_TRUE (index.track (peer, origin));
	ASSERT_FALSE (index.track (other, origin));

	// An endpoint nobody tracked is not there to erase
	index.erase (endpoint ("::ffff:10.0.0.3"));
	ASSERT_EQ (2, index.size ());
}

/*
 * A purge forgets the reachouts started before its cutoff and keeps the one started right at it and the later ones
 */
TEST (reachout_index, purge)
{
	nano::transport::reachout_index index;
	auto const early = endpoint ("::ffff:10.0.0.1");
	auto const at_cutoff = endpoint ("::ffff:10.0.0.2");
	auto const late = endpoint ("::ffff:10.0.0.3");
	ASSERT_TRUE (index.track (early, origin));
	ASSERT_TRUE (index.track (at_cutoff, origin + 10s));
	ASSERT_TRUE (index.track (late, origin + 20s));

	// Only the reachout started before the cutoff goes, which frees its endpoint
	index.purge (origin + 10s);
	ASSERT_EQ (2, index.size ());
	ASSERT_TRUE (index.track (early, origin + 30s));
	ASSERT_FALSE (index.track (at_cutoff, origin + 30s));
	ASSERT_FALSE (index.track (late, origin + 30s));

	// A cutoff past every start forgets them all
	index.purge (origin + 1h);
	ASSERT_EQ (0, index.size ());
}

/*
 * Reachouts count per IP, where an IPv4 address is one IP and an IPv6 /48 is one IP whatever the host part, and an erased reachout stops counting
 */
TEST (reachout_index, count_per_ip)
{
	nano::transport::reachout_index index;

	// Two ports of one IPv4 address count twice for it and not at all for its neighbour
	ASSERT_TRUE (index.track (endpoint ("::ffff:10.0.0.1", 7075), origin));
	ASSERT_TRUE (index.track (endpoint ("::ffff:10.0.0.1", 7076), origin));
	ASSERT_EQ (2, index.count_per_ip (endpoint ("::ffff:10.0.0.1").address ()));
	ASSERT_EQ (0, index.count_per_ip (endpoint ("::ffff:10.0.0.2").address ()));

	// Two hosts of one /48 are one IP, a host of the next /48 is another
	ASSERT_TRUE (index.track (endpoint ("2001:db8:1:1::1"), origin));
	ASSERT_TRUE (index.track (endpoint ("2001:db8:1:2::1"), origin));
	ASSERT_EQ (2, index.count_per_ip (endpoint ("2001:db8:1:ffff::1").address ()));
	ASSERT_EQ (0, index.count_per_ip (endpoint ("2001:db8:2::1").address ()));

	// An erased reachout no longer counts
	index.erase (endpoint ("::ffff:10.0.0.1", 7076));
	ASSERT_EQ (1, index.count_per_ip (endpoint ("::ffff:10.0.0.1").address ()));
}

/*
 * Reachouts count per subnetwork, an IPv4 /24 or an IPv6 /32, and a purged reachout stops counting
 */
TEST (reachout_index, count_per_subnetwork)
{
	nano::transport::reachout_index index;

	// Two addresses of one IPv4 /24 count for the whole /24, the next /24 is apart
	ASSERT_TRUE (index.track (endpoint ("::ffff:10.0.0.1"), origin));
	ASSERT_TRUE (index.track (endpoint ("::ffff:10.0.0.2"), origin));
	ASSERT_EQ (2, index.count_per_subnetwork (endpoint ("::ffff:10.0.0.200").address ()));
	ASSERT_EQ (0, index.count_per_subnetwork (endpoint ("::ffff:10.0.1.1").address ()));

	// Two /48s of one IPv6 /32 count for the whole /32, the next /32 is apart
	ASSERT_TRUE (index.track (endpoint ("2001:db8:1::1"), origin + 10s));
	ASSERT_TRUE (index.track (endpoint ("2001:db8:2::1"), origin + 10s));
	ASSERT_EQ (2, index.count_per_subnetwork (endpoint ("2001:db8:ffff::1").address ()));
	ASSERT_EQ (0, index.count_per_subnetwork (endpoint ("2001:db9::1").address ()));

	// Purged reachouts no longer count
	index.purge (origin + 10s);
	ASSERT_EQ (0, index.count_per_subnetwork (endpoint ("::ffff:10.0.0.200").address ()));
	ASSERT_EQ (2, index.count_per_subnetwork (endpoint ("2001:db8:ffff::1").address ()));
}
