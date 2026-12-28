#include <nano/lib/blocks.hpp>
#include <nano/lib/epoch.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/network_params.hpp>

#include <gtest/gtest.h>

TEST (epochs, is_epoch_link)
{
	nano::epochs epochs;
	// Test epoch 1
	nano::keypair key1;
	auto link1 = 42;
	auto link2 = 43;
	ASSERT_FALSE (epochs.is_epoch_link (link1));
	ASSERT_FALSE (epochs.is_epoch_link (link2));
	epochs.add (nano::epoch::epoch_1, key1.pub, link1);
	ASSERT_TRUE (epochs.is_epoch_link (link1));
	ASSERT_FALSE (epochs.is_epoch_link (link2));
	ASSERT_EQ (key1.pub, epochs.signer (nano::epoch::epoch_1));
	ASSERT_EQ (epochs.epoch (link1), nano::epoch::epoch_1);

	// Test epoch 2
	nano::keypair key2;
	epochs.add (nano::epoch::epoch_2, key2.pub, link2);
	ASSERT_TRUE (epochs.is_epoch_link (link2));
	ASSERT_EQ (key2.pub, epochs.signer (nano::epoch::epoch_2));
	ASSERT_EQ (nano::uint256_union (link1), epochs.link (nano::epoch::epoch_1));
	ASSERT_EQ (nano::uint256_union (link2), epochs.link (nano::epoch::epoch_2));
	ASSERT_EQ (epochs.epoch (link2), nano::epoch::epoch_2);
}

TEST (epochs, is_sequential)
{
	ASSERT_TRUE (nano::epochs::is_sequential (nano::epoch::epoch_0, nano::epoch::epoch_1));
	ASSERT_TRUE (nano::epochs::is_sequential (nano::epoch::epoch_1, nano::epoch::epoch_2));

	ASSERT_FALSE (nano::epochs::is_sequential (nano::epoch::epoch_0, nano::epoch::epoch_2));
	ASSERT_FALSE (nano::epochs::is_sequential (nano::epoch::epoch_0, nano::epoch::invalid));
	ASSERT_FALSE (nano::epochs::is_sequential (nano::epoch::unspecified, nano::epoch::epoch_1));
	ASSERT_FALSE (nano::epochs::is_sequential (nano::epoch::epoch_1, nano::epoch::epoch_0));
	ASSERT_FALSE (nano::epochs::is_sequential (nano::epoch::epoch_2, nano::epoch::epoch_0));
	ASSERT_FALSE (nano::epochs::is_sequential (nano::epoch::epoch_2, nano::epoch::epoch_2));
}

/*
 * Every released epoch's link reads like an epoch link, and so does one of an epoch this node does not know, while accounts, block hashes and other texts do not
 */
TEST (epochs, could_be_epoch_link)
{
	auto const & epochs = nano::dev::constants.epochs;

	// The links of all released epochs
	auto const first = static_cast<std::underlying_type_t<nano::epoch>> (nano::epoch::epoch_1);
	auto const last = static_cast<std::underlying_type_t<nano::epoch>> (nano::epoch::max);
	for (auto value = first; value <= last; ++value)
	{
		ASSERT_TRUE (nano::epochs::could_be_epoch_link (epochs.link (static_cast<nano::epoch> (value))));
	}

	// The link of an epoch still to come is not known, but reads like the others
	nano::link const next{ "epoch v99 block" };
	ASSERT_FALSE (epochs.is_epoch_link (next));
	ASSERT_TRUE (nano::epochs::could_be_epoch_link (next));

	// A link is an account in a send, a block hash in a receive and zero in a change
	ASSERT_FALSE (nano::epochs::could_be_epoch_link (nano::dev::genesis_key.pub));
	ASSERT_FALSE (nano::epochs::could_be_epoch_link (nano::dev::genesis->hash ()));
	ASSERT_FALSE (nano::epochs::could_be_epoch_link (0));

	// The text has to start the link and to name a version
	ASSERT_FALSE (nano::epochs::could_be_epoch_link (nano::link{ "epoch" }));
	ASSERT_FALSE (nano::epochs::could_be_epoch_link (nano::link{ " epoch v1 block" }));
}
