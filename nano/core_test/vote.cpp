#include <nano/lib/blake2b.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/keypair.hpp>
#include <nano/lib/numbers_templ.hpp>
#include <nano/lib/object_stream_adapters.hpp>
#include <nano/lib/stream.hpp>
#include <nano/messages/confirm.hpp>
#include <nano/secure/network_params.hpp>
#include <nano/secure/vote.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>

#include <algorithm>
#include <chrono>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

/*
 * The packed timestamp keeps the duration exponent in its low four bits, which the timestamp masks off and the duration reads back
 */
TEST (vote, timestamp_and_duration_masking)
{
	// A timestamp with its low four bits set, packed with the highest duration exponent
	nano::keypair key;
	auto hash = std::vector<nano::block_hash>{ nano::dev::genesis->hash () };
	auto vote = std::make_shared<nano::vote> (key.pub, key.prv, 0x123f, 0xf, nano::test::unrooted (hash));

	// The timestamp loses those bits, the exponent 15 reads back and the duration is 2^(15 + 4) ms
	ASSERT_EQ (vote->timestamp (), 0x1230);
	ASSERT_EQ (vote->duration ().count (), 524288);
	ASSERT_EQ (vote->duration_bits (), 0xf);
}

/*
 * A vote can be signed over an empty hash set: it validates, takes only its frame and the fixed part of its body on the wire and reads back equal
 */
TEST (vote, empty_hashes)
{
	// No hash at all is within the vote's limits and signs into a valid vote
	nano::keypair key;
	nano::vote const vote{ key.pub, key.prv, 0, 0, std::vector<nano::qualified_hash>{} /* empty */ };
	ASSERT_FALSE (vote.validate ()); // validate returns false for a valid signature

	// Serialized, it is the frame around the fixed part of the body: account, signature and timestamp
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		vote.serialize (stream);
		bytes = stream.release ();
	}
	ASSERT_EQ (sizeof (uint8_t) + sizeof (nano::vote_version) + nano::vote::body_size (0, nano::vote_version::v1), bytes.size ());

	// It reads back equal, with no hashes
	bool error = false;
	nano::stream_reader stream{ bytes };
	nano::vote const read{ error, stream };
	ASSERT_FALSE (error);
	ASSERT_TRUE (read.hashes.empty ());
	ASSERT_EQ (vote, read);
}

/*
 * The full hash of a vote changes with every byte of its account and of its signature
 */
TEST (vote, full_hash_covers_account_and_signature)
{
	// A signed vote over a single hash
	nano::keypair key;
	nano::vote const original{ key.pub, key.prv, 0, 0, nano::test::unrooted ({ nano::dev::genesis->hash () }) };
	auto const full_hash = original.full_hash ();

	// A copy hashes alike, so any difference below comes from the changed byte alone
	ASSERT_EQ (full_hash, nano::vote{ original }.full_hash ());

	// Changing any single byte of the account changes the full hash
	for (size_t index = 0; index < original.account.bytes.size (); ++index)
	{
		nano::vote changed{ original };
		changed.account.bytes[index] ^= 1;
		ASSERT_NE (full_hash, changed.full_hash ()) << "account byte " << index;
	}

	// Changing any single byte of the signature changes the full hash
	for (size_t index = 0; index < original.signature.bytes.size (); ++index)
	{
		nano::vote changed{ original };
		changed.signature.bytes[index] ^= 1;
		ASSERT_NE (full_hash, changed.full_hash ()) << "signature byte " << index;
	}
}

/*
 * Hashes are split by count alone: a single hash makes a batch of its own, every batch but the last holds max_hashes, and the batches keep the hashes in order
 */
TEST (vote, batch_hashes_count)
{
	// No hashes give no batches, so no vote gets signed
	ASSERT_TRUE (nano::vote::batch_hashes ({}).empty ());

	// A single hash, far below the limit, makes one batch holding just that hash
	std::deque<nano::qualified_hash> const single{ { nano::block_hash{ 1 } } };
	auto const one = nano::vote::batch_hashes (single);
	ASSERT_EQ (1, one.size ());
	ASSERT_EQ (1, one[0].size ());
	ASSERT_EQ (single.front (), one[0].front ());

	// Two full votes worth of hashes and one more
	std::deque<nano::qualified_hash> hashes;
	for (uint64_t i = 0; i < 2 * nano::vote::max_hashes + 1; ++i)
	{
		hashes.push_back ({ nano::block_hash{ i + 1 } });
	}

	auto const batches = nano::vote::batch_hashes (hashes);

	// Two full batches and the remainder
	ASSERT_EQ (3, batches.size ());
	ASSERT_EQ (nano::vote::max_hashes, batches[0].size ());
	ASSERT_EQ (nano::vote::max_hashes, batches[1].size ());
	ASSERT_EQ (1, batches[2].size ());

	// Joined back together, the batches are the input in its order
	std::deque<nano::qualified_hash> joined;
	for (auto const & batch : batches)
	{
		joined.insert (joined.end (), batch.begin (), batch.end ());
	}
	ASSERT_EQ (hashes, joined);
}

/*
 * Hashes that fill a vote to its last slot stay in one vote, only the hash after them opens the next, and two votes filled exactly leave no empty third
 */
TEST (vote, batch_hashes_exact_fit)
{
	// Exactly as many hashes as a vote carries
	std::deque<nano::qualified_hash> hashes;
	for (uint64_t i = 0; i < nano::vote::max_hashes; ++i)
	{
		hashes.push_back ({ nano::block_hash{ i + 1 } });
	}

	// They make a single full batch
	auto const full = nano::vote::batch_hashes (hashes);
	ASSERT_EQ (1, full.size ());
	ASSERT_EQ (nano::vote::max_hashes, full[0].size ());

	// One more hash goes alone into a second batch, the full one stays as it was
	hashes.push_back ({ nano::block_hash{ 9999 } });
	auto const batches = nano::vote::batch_hashes (hashes);
	ASSERT_EQ (2, batches.size ());
	ASSERT_EQ (full[0], batches[0]);
	ASSERT_EQ (1, batches[1].size ());
	ASSERT_EQ (hashes.back (), batches[1].front ());

	// Filling the second vote to its last slot too gives two full batches and no empty third
	for (uint64_t i = hashes.size (); i < 2 * nano::vote::max_hashes; ++i)
	{
		hashes.push_back ({ nano::block_hash{ i + 1 } });
	}
	auto const two = nano::vote::batch_hashes (hashes);
	ASSERT_EQ (2, two.size ());
	ASSERT_EQ (full[0], two[0]);
	ASSERT_EQ (nano::vote::max_hashes, two[1].size ());
	ASSERT_EQ (hashes.back (), two[1].back ());
}

/*
 * Every batch signs into a valid vote: a confirm_ack carrying it declares its hash count, the full one through the v2 count, and it reads back signed with the next hashes of the input
 */
TEST (vote, batch_hashes_serialization)
{
	// A full vote worth of hashes and a few more
	nano::keypair key;
	std::deque<nano::qualified_hash> hashes;
	for (uint64_t i = 0; i < nano::vote::max_hashes + 3; ++i)
	{
		hashes.push_back ({ nano::block_hash{ i + 1 } });
	}

	auto const batches = nano::vote::batch_hashes (hashes);
	ASSERT_EQ (2, batches.size ());

	std::size_t next{ 0 };
	for (auto const & batch : batches)
	{
		nano::messages::confirm_ack ack{ nano::dev::network_params.network, std::make_shared<nano::vote> (key.pub, key.prv, nano::vote::timestamp_max, nano::vote::duration_max, batch) };
		std::vector<uint8_t> bytes;
		{
			nano::stream_writer stream;
			ack.serialize (stream);
			bytes = stream.release ();
		}

		// The header declares the batch's hash count, through the v2 count once it passes 15
		bool error = false;
		nano::stream_reader stream{ bytes };
		nano::messages::message_header header (error, stream);
		ASSERT_FALSE (error);
		ASSERT_EQ (batch.size () > 15, header.confirm_is_v2 ());
		ASSERT_EQ (batch.size (), header.confirm_is_v2 () ? header.count_v2_get () : header.count_get ());

		// The vote reads back to the last byte with a valid signature, carrying the next hashes of the input
		nano::messages::confirm_ack ack2 (error, stream, header);
		ASSERT_FALSE (error);
		ASSERT_TRUE (stream.at_end ());
		ASSERT_FALSE (ack2.vote->validate ()); // validate returns false for a valid signature
		for (auto const & qual_hash : ack2.vote->hashes)
		{
			ASSERT_EQ (hashes[next++], qual_hash);
		}
	}
	ASSERT_EQ (hashes.size (), next);
}

/*
 * A vote with hashes serializes to its declared size and reads back equal to the last byte, still carrying a valid signature
 */
TEST (vote, serialization_round_trip)
{
	// A signed vote over three hashes with a timestamp and a duration
	nano::keypair key;
	std::vector<nano::block_hash> const hashes{ nano::block_hash{ 1 }, nano::block_hash{ 2 }, nano::block_hash{ 3 } };
	nano::vote const vote{ key.pub, key.prv, 0x1230, 2, nano::test::unrooted (hashes) };

	// The wire size is the frame and the fixed part plus one hash each
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		vote.serialize (stream);
		bytes = stream.release ();
	}
	ASSERT_EQ (sizeof (uint8_t) + sizeof (nano::vote_version) + nano::vote::body_size (3, nano::vote_version::v1), bytes.size ());
	ASSERT_EQ (vote.serialized_size (), bytes.size ());

	// Reading consumes every byte and gives back the same vote, signature included
	bool error = false;
	nano::stream_reader stream{ bytes };
	nano::vote const read{ error, stream };
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream.at_end ());
	ASSERT_EQ (vote, read);
	ASSERT_EQ (hashes, nano::test::hashes_of (read));
	ASSERT_EQ (0x1230, read.timestamp ());
	ASSERT_EQ (2, read.duration_bits ());
	ASSERT_FALSE (read.validate ()); // validate returns false for a valid signature
}

/*
 * A framed vote cut short anywhere is an error: inside its frame, inside the fixed part of its body or inside any of its hashes
 */
TEST (vote, deserialize_truncated)
{
	// The bytes of a valid vote over two hashes
	nano::keypair key;
	nano::vote const vote{ key.pub, key.prv, 0x1230, 0, nano::test::unrooted ({ nano::block_hash{ 1 }, nano::block_hash{ 2 } }) };
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		vote.serialize (stream);
		bytes = stream.release ();
	}

	// Every length short of the whole frame fails to read
	for (std::size_t length = 0; length < bytes.size (); ++length)
	{
		bool error = false;
		nano::stream_reader stream{ std::span{ bytes }.first (length) };
		nano::vote const read{ error, stream };
		ASSERT_TRUE (error) << length;
	}

	// The whole frame reads
	bool error = false;
	nano::stream_reader stream{ bytes };
	nano::vote const read{ error, stream };
	ASSERT_FALSE (error);
	ASSERT_EQ (vote, read);
}

/*
 * The signed hash covers the hashes, their order and the packed timestamp, and nothing else: the account and the signature stay out of it
 */
TEST (vote, hash_covers_hashes_and_timestamp)
{
	// A vote over two hashes
	nano::keypair key;
	std::vector<nano::block_hash> const hashes{ nano::block_hash{ 1 }, nano::block_hash{ 2 } };
	nano::vote const original{ key.pub, key.prv, 0x1230, 1, nano::test::unrooted (hashes) };
	auto const hash = original.hash ();

	// Another hash set, the same hashes in the other order, another timestamp and another duration all hash differently
	nano::vote const other_hashes{ key.pub, key.prv, 0x1230, 1, nano::test::unrooted ({ nano::block_hash{ 1 }, nano::block_hash{ 3 } }) };
	nano::vote const reordered{ key.pub, key.prv, 0x1230, 1, nano::test::unrooted ({ nano::block_hash{ 2 }, nano::block_hash{ 1 } }) };
	nano::vote const other_timestamp{ key.pub, key.prv, 0x1240, 1, nano::test::unrooted (hashes) };
	nano::vote const other_duration{ key.pub, key.prv, 0x1230, 2, nano::test::unrooted (hashes) };
	ASSERT_NE (hash, other_hashes.hash ());
	ASSERT_NE (hash, reordered.hash ());
	ASSERT_NE (hash, other_timestamp.hash ());
	ASSERT_NE (hash, other_duration.hash ());

	// The low bits of the timestamp argument are masked off before packing, so they do not reach the hash
	nano::vote const low_bits{ key.pub, key.prv, 0x123f, 1, nano::test::unrooted (hashes) };
	ASSERT_EQ (hash, low_bits.hash ());

	// Another signer over the same content hashes alike, so the hash alone does not identify a vote
	nano::keypair other;
	nano::vote const other_signer{ other.pub, other.prv, 0x1230, 1, nano::test::unrooted (hashes) };
	ASSERT_EQ (hash, other_signer.hash ());

	// Changing the account and the signature of a copy leaves the hash alone
	nano::vote changed{ original };
	changed.account.bytes[0] ^= 1;
	changed.signature.bytes[0] ^= 1;
	ASSERT_EQ (hash, changed.hash ());
}

/*
 * validate accepts a vote only as signed: a changed hash, account or timestamp, a damaged signature and a signature by another key all fail
 */
TEST (vote, validate_rejects_tampering)
{
	// A vote signed by its account
	nano::keypair key;
	std::vector<nano::block_hash> const hashes{ nano::block_hash{ 1 }, nano::block_hash{ 2 } };
	nano::vote const original{ key.pub, key.prv, 0x1230, 0, nano::test::unrooted (hashes) };
	ASSERT_FALSE (original.validate ()); // validate returns false for a valid signature

	// A changed hash
	nano::vote tampered_hash{ original };
	tampered_hash.hashes[1].hash.bytes[0] ^= 1;
	ASSERT_TRUE (tampered_hash.validate ());

	// Another account under the same signature
	nano::vote tampered_account{ original };
	tampered_account.account = nano::keypair{}.pub;
	ASSERT_TRUE (tampered_account.validate ());

	// A damaged signature
	nano::vote tampered_signature{ original };
	tampered_signature.signature.bytes[0] ^= 1;
	ASSERT_TRUE (tampered_signature.validate ());

	// The signature carried over to a vote with another timestamp
	nano::vote other_timestamp{ key.pub, key.prv, 0x1240, 0, nano::test::unrooted (hashes) };
	other_timestamp.signature = original.signature;
	ASSERT_TRUE (other_timestamp.validate ());

	// A vote signed with a key that is not the account's
	nano::keypair other;
	nano::vote const wrong_signer{ key.pub, other.prv, 0x1230, 0, nano::test::unrooted (hashes) };
	ASSERT_TRUE (wrong_signer.validate ());
}

/*
 * Two votes are equal only when every field agrees: hashes, account, signature and the packed timestamp
 */
TEST (vote, equality)
{
	// A vote and its copy
	nano::keypair key;
	std::vector<nano::block_hash> const hashes{ nano::block_hash{ 1 } };
	nano::vote const original{ key.pub, key.prv, 0x1230, 0, nano::test::unrooted (hashes) };
	nano::vote const copy{ original };
	ASSERT_EQ (original, copy);
	ASSERT_FALSE (original != copy);

	// Each field on its own breaks equality
	nano::vote other_hashes{ original };
	other_hashes.hashes.push_back ({ nano::block_hash{ 2 } });
	ASSERT_NE (original, other_hashes);

	nano::vote other_account{ original };
	other_account.account.bytes[0] ^= 1;
	ASSERT_NE (original, other_account);

	nano::vote other_signature{ original };
	other_signature.signature.bytes[0] ^= 1;
	ASSERT_NE (original, other_signature);

	// Another duration alone changes the packed timestamp
	nano::vote other_duration{ key.pub, key.prv, 0x1230, 1, nano::test::unrooted (hashes) };
	other_duration.signature = original.signature;
	ASSERT_NE (original, other_duration);

	// Signing draws a fresh nonce, so the same content signed again hashes alike but is not the same vote
	nano::vote const signed_again{ key.pub, key.prv, 0x1230, 0, nano::test::unrooted (hashes) };
	ASSERT_EQ (original.hash (), signed_again.hash ());
	ASSERT_NE (original, signed_again);
}

/*
 * A final vote is the all-ones packed timestamp: timestamp () returns the marker whole, duration bits included, and is_final recognizes it
 */
TEST (vote, final_vote)
{
	// A final vote: the highest timestamp with the highest duration exponent
	nano::keypair key;
	std::vector<nano::block_hash> const hashes{ nano::block_hash{ 1 } };
	nano::vote const final{ key.pub, key.prv, nano::vote::timestamp_max, nano::vote::duration_max, nano::test::unrooted (hashes) };
	ASSERT_TRUE (final.is_final ());
	ASSERT_EQ (nano::vote::timestamp_final, final.timestamp ());
	ASSERT_EQ (nano::vote::duration_max, final.duration_bits ());

	// The test helper makes the same final vote, up to its fresh signature
	auto const helper = nano::test::make_final_vote (key, hashes);
	ASSERT_TRUE (helper->is_final ());
	ASSERT_EQ (final.hash (), helper->hash ());

	// The highest duration on any other timestamp is not final, and that timestamp reads back masked as usual
	nano::vote const long_lived{ key.pub, key.prv, nano::vote::timestamp_max - nano::vote::timestamp_min, nano::vote::duration_max, nano::test::unrooted (hashes) };
	ASSERT_FALSE (long_lived.is_final ());
	ASSERT_EQ (nano::vote::timestamp_max - nano::vote::timestamp_min, long_lived.timestamp ());

	// The marker check on raw packed timestamps
	ASSERT_TRUE (nano::vote::is_final_timestamp (nano::vote::timestamp_final));
	ASSERT_FALSE (nano::vote::is_final_timestamp (nano::vote::timestamp_max));
	ASSERT_FALSE (nano::vote::is_final_timestamp (nano::vote::timestamp_final - 1));
}

/*
 * Each duration exponent doubles the duration, from 16 ms at zero to 2^19 ms at the highest, and reads back as the bits it was packed with
 */
TEST (vote, duration_exponents)
{
	nano::keypair key;
	std::vector<nano::block_hash> const hashes{ nano::block_hash{ 1 } };
	for (uint8_t exponent = 0; exponent <= nano::vote::duration_max; ++exponent)
	{
		nano::vote const vote{ key.pub, key.prv, 0x1230, exponent, nano::test::unrooted (hashes) };
		ASSERT_EQ (exponent, vote.duration_bits ());
		ASSERT_EQ (std::chrono::milliseconds{ 16 << exponent }, vote.duration ());
		ASSERT_EQ (0x1230, vote.timestamp ());
	}
}

/*
 * The JSON form carries the account, the signature, the masked timestamp (also as the legacy sequence), the duration exponent and the hashes in order
 */
TEST (vote, json)
{
	// A vote over two hashes with a duration, its timestamp argument carrying low bits
	nano::keypair key;
	std::vector<nano::block_hash> const hashes{ nano::block_hash{ 1 }, nano::block_hash{ 2 } };
	nano::vote const vote{ key.pub, key.prv, 0x123f, 3, nano::test::unrooted (hashes) };

	// Parsed back, each field reads as the vote's own formatting of it
	boost::property_tree::ptree tree;
	std::stringstream stream{ vote.to_json () };
	boost::property_tree::read_json (stream, tree);
	ASSERT_EQ (key.pub.to_account (), tree.get<std::string> ("account"));
	ASSERT_EQ (vote.signature.to_string (), tree.get<std::string> ("signature"));
	ASSERT_EQ (std::to_string (0x1230), tree.get<std::string> ("timestamp"));
	ASSERT_EQ (tree.get<std::string> ("timestamp"), tree.get<std::string> ("sequence"));
	ASSERT_EQ ("3", tree.get<std::string> ("duration"));

	// The hashes come as an array in their order
	std::vector<std::string> blocks;
	for (auto const & entry : tree.get_child ("blocks"))
	{
		blocks.push_back (entry.second.get_value<std::string> ());
	}
	ASSERT_EQ ((std::vector<std::string>{ hashes[0].to_string (), hashes[1].to_string () }), blocks);
}

/*
 * The duration exponent has four bits, and the maximum timestamp is reserved for final votes: any other duration on it would make a non-final vote outranking every real timestamp.
 * Both checks hold in release builds, since a vote signed past them is ranked by the whole network, so each gets a death test.
 */
TEST (vote_DeathTest, duration_exponent_past_four_bits)
{
	nano::keypair key;
	ASSERT_DEATH_IF_SUPPORTED ((nano::vote{ key.pub, key.prv, 0x1230, nano::vote::duration_max + 1, nano::test::unrooted ({ nano::block_hash{ 1 } }) }), "does not fit in the four duration bits");
}

TEST (vote_DeathTest, max_timestamp_without_final_duration)
{
	nano::keypair key;
	ASSERT_DEATH_IF_SUPPORTED ((nano::vote{ key.pub, key.prv, nano::vote::timestamp_max, 0, nano::test::unrooted ({ nano::block_hash{ 1 } }) }), "reserved for final votes");
}

TEST (vote_DeathTest, final_marker_bits_without_final_duration)
{
	// The low bits of the timestamp argument are masked off, so the all-ones marker with another duration is the maximum timestamp too
	nano::keypair key;
	ASSERT_DEATH_IF_SUPPORTED ((nano::vote{ key.pub, key.prv, nano::vote::timestamp_final, 0, nano::test::unrooted ({ nano::block_hash{ 1 } }) }), "reserved for final votes");
}

/*
 * vote_uniquer tests
 */

/*
 * A null vote passes through the uniquer untouched
 */
TEST (vote_uniquer, null)
{
	nano::vote_uniquer uniquer;
	ASSERT_EQ (nullptr, uniquer.unique (nullptr));
}

/*
 * Two instances of one vote unique to the instance seen first
 */
TEST (vote_uniquer, same_vote)
{
	// A vote and a second instance equal to it
	nano::vote_uniquer uniquer;
	nano::keypair key;
	auto vote1 = nano::test::make_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 1 } }, 0, 0);
	auto vote2 = std::make_shared<nano::vote> (*vote1);

	// The first instance is recorded, the second resolves to it
	ASSERT_EQ (vote1, uniquer.unique (vote1));
	ASSERT_EQ (vote1, uniquer.unique (vote2));
}

/*
 * Votes over different hashes stay distinct instances
 */
TEST (vote_uniquer, different_votes)
{
	nano::vote_uniquer uniquer;
	nano::keypair key;
	auto vote1 = nano::test::make_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 1 } }, 0, 0);
	auto vote2 = nano::test::make_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 2 } }, 0, 0);
	ASSERT_EQ (vote1, uniquer.unique (vote1));
	ASSERT_EQ (vote2, uniquer.unique (vote2));
}

/*
 * Entries whose vote nobody holds any more are dropped on the first unique call after the cleanup cutoff
 */
TEST (vote_uniquer, cleanup)
{
	// Two distinct votes recorded, then one of them released by everyone
	nano::vote_uniquer uniquer;
	nano::keypair key;
	auto vote1 = nano::test::make_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 0 } }, 0, 0);
	auto vote2 = nano::test::make_vote (key, std::vector<nano::block_hash>{ nano::block_hash{ 0 } }, nano::vote::timestamp_min, 0);
	auto vote3 = uniquer.unique (vote1);
	auto vote4 = uniquer.unique (vote2);
	vote2.reset ();
	vote4.reset ();
	ASSERT_EQ (2, uniquer.size ());

	// After the cutoff, the next call sweeps the expired entry
	std::this_thread::sleep_for (nano::vote_uniquer::cleanup_cutoff);
	auto vote5 = uniquer.unique (vote1);
	ASSERT_EQ (1, uniquer.size ());
}

/*
 * A final vote satisfies either finality requirement, a non-final vote only the request for any vote
 */
TEST (vote, satisfies_finality)
{
	nano::keypair key;
	auto const hashes = std::vector<nano::block_hash>{ nano::block_hash{ 1 } };
	auto const vote_normal = nano::test::make_vote (key, hashes, nano::vote::timestamp_min, 0);
	auto const vote_final = nano::test::make_final_vote (key, hashes);
	ASSERT_FALSE (vote_normal->is_final ());
	ASSERT_TRUE (vote_final->is_final ());

	// Only the final vote passes a request for final votes, both pass a request for any vote
	ASSERT_FALSE (vote_normal->satisfies (nano::vote_finality::final));
	ASSERT_TRUE (vote_normal->satisfies (nano::vote_finality::any));
	ASSERT_TRUE (vote_final->satisfies (nano::vote_finality::final));
	ASSERT_TRUE (vote_final->satisfies (nano::vote_finality::any));
}

/*
 * Framed votes laid back to back in one stream read one after another, each read leaving the next vote unread
 */
TEST (vote, deserialize_back_to_back)
{
	// Two signed votes with different hash counts, written one after the other
	nano::keypair key;
	nano::vote const first{ key.pub, key.prv, 0x1230, 1, nano::test::unrooted ({ nano::block_hash{ 1 }, nano::block_hash{ 2 } }) };
	nano::vote const second{ key.pub, key.prv, 0x4560, 2, nano::test::unrooted ({ nano::block_hash{ 3 } }) };
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		first.serialize (stream);
		second.serialize (stream);
		bytes = stream.release ();
	}

	// The constructor reads the first frame and stops where the second vote begins
	bool error = false;
	nano::stream_reader stream{ bytes };
	nano::vote const read_first{ error, stream };
	ASSERT_FALSE (error);
	ASSERT_EQ (first, read_first);
	ASSERT_EQ (second.serialized_size (), stream.remaining ());

	// The next read takes the second vote and consumes every byte, signature intact
	nano::vote const read_second{ error, stream };
	ASSERT_FALSE (error);
	ASSERT_EQ (second, read_second);
	ASSERT_TRUE (stream.at_end ());
	ASSERT_FALSE (read_second.validate ()); // validate returns false for a valid signature
}

/*
 * A body read needs every hash its count names: a stream ending inside the fixed part, inside a hash or after fewer hashes than the count is an error
 */
TEST (vote, deserialize_body_truncated)
{
	// The body of a valid vote over two hashes
	nano::keypair key;
	nano::vote const vote{ key.pub, key.prv, 0x1230, 0, nano::test::unrooted ({ nano::block_hash{ 1 }, nano::block_hash{ 2 } }) };
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		vote.serialize_body (stream);
		bytes = stream.release ();
	}

	// Reads the first length bytes as a body of two hashes, returning true on error
	auto fails = [&] (std::size_t length) {
		bool error = false;
		nano::stream_reader stream{ std::span{ bytes }.first (length) };
		nano::vote const read{ error, stream, /* count */ 2, nano::vote_version::v1 };
		return error;
	};

	// Cut inside the fixed part or inside the second hash, nothing reads
	ASSERT_TRUE (fails (nano::vote::body_size (0, nano::vote_version::v1) - 1));
	ASSERT_TRUE (fails (nano::vote::body_size (2, nano::vote_version::v1) - 1));

	// Cut right after the first hash, the count of two makes it an error
	ASSERT_TRUE (fails (nano::vote::body_size (1, nano::vote_version::v1)));

	// The whole body reads
	ASSERT_FALSE (fails (nano::vote::body_size (2, nano::vote_version::v1)));
}

/*
 * A framed vote starts with its hash count and its version, then carries the body exactly as serialize_body writes it
 */
TEST (vote, frame_layout)
{
	// A vote over three hashes, framed and bare
	nano::keypair key;
	nano::vote const vote{ key.pub, key.prv, 0x1230, 2, nano::test::unrooted ({ nano::block_hash{ 1 }, nano::block_hash{ 2 }, nano::block_hash{ 3 } }) };
	std::vector<uint8_t> framed;
	{
		nano::stream_writer stream;
		vote.serialize (stream);
		framed = stream.release ();
	}
	std::vector<uint8_t> body;
	{
		nano::stream_writer stream;
		vote.serialize_body (stream);
		body = stream.release ();
	}

	// The count comes first, version 1 next to the body, and the body follows unchanged
	ASSERT_EQ (body.size () + 2, framed.size ());
	ASSERT_EQ (3, framed[0]);
	ASSERT_EQ (1, framed[1]);
	ASSERT_TRUE (std::equal (body.begin (), body.end (), framed.begin () + 2));

	// The bare body reads back once its count and version are supplied
	bool error = false;
	nano::stream_reader stream{ body };
	nano::vote const read{ error, stream, /* count */ 3, nano::vote_version::v1 };
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream.at_end ());
	ASSERT_EQ (vote, read);
}

/*
 * A vote in a version this node does not know cannot be read, framed or bare, while the same bytes as version 1 read
 */
TEST (vote, unknown_version)
{
	// The frame of a valid vote over one hash
	nano::keypair key;
	nano::vote const vote{ key.pub, key.prv, 0x1230, 0, nano::test::unrooted ({ nano::block_hash{ 1 } }) };
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		vote.serialize (stream);
		bytes = stream.release ();
	}

	// Reads the frame with its version byte replaced, returning true on error
	auto fails = [&] (uint8_t version) {
		auto copy = bytes;
		copy[1] = version;
		bool error = false;
		nano::stream_reader stream{ copy };
		nano::vote const read{ error, stream };
		return error;
	};

	// Version 1 reads, a zero byte and every version past the highest this node reads do not
	ASSERT_FALSE (fails (1));
	ASSERT_TRUE (fails (0));
	for (unsigned version = static_cast<unsigned> (nano::vote::version_max) + 1; version <= 0xff; ++version)
	{
		ASSERT_TRUE (fails (static_cast<uint8_t> (version))) << version;
	}

	// A body read refuses an unknown version as well
	bool error = false;
	nano::stream_reader stream{ std::span{ bytes }.subspan (2) };
	nano::vote const read{ error, stream, /* count */ 1, static_cast<nano::vote_version> (3) };
	ASSERT_TRUE (error);
}

/*
 * The body of a framed vote is found from its hash count and version alone: bytes past it are left out, and bytes cut short or naming a version this node cannot read give none
 */
TEST (vote, framed_body)
{
	// A vote over two hashes, framed and bare
	nano::keypair key;
	nano::vote const vote{ key.pub, key.prv, 0x1230, 0, nano::test::unrooted ({ nano::block_hash{ 1 }, nano::block_hash{ 2 } }) };
	std::vector<uint8_t> framed;
	{
		nano::stream_writer stream;
		vote.serialize (stream);
		framed = stream.release ();
	}
	std::vector<uint8_t> body;
	{
		nano::stream_writer stream;
		vote.serialize_body (stream);
		body = stream.release ();
	}

	// The body follows the frame's two bytes, version 1
	auto const found = nano::vote::framed_body (framed);
	ASSERT_TRUE (found);
	ASSERT_EQ (nano::vote_version::v1, found->version);
	ASSERT_TRUE (std::ranges::equal (body, found->bytes));

	// Bytes past the body are left out
	auto longer = framed;
	longer.push_back (0xab);
	auto const found_longer = nano::vote::framed_body (longer);
	ASSERT_TRUE (found_longer);
	ASSERT_TRUE (std::ranges::equal (body, found_longer->bytes));

	// Cut short anywhere, nothing is found
	for (std::size_t length = 0; length < framed.size (); ++length)
	{
		ASSERT_FALSE (nano::vote::framed_body (std::span<uint8_t const> (framed).first (length))) << length;
	}

	// Nor in a version this node cannot read
	auto unknown = framed;
	unknown[1] = 3;
	ASSERT_FALSE (nano::vote::framed_body (unknown));
}

/*
 * The hash keeps its known value: the BLAKE2b-256 digest of the "vote " prefix, the hashes and the packed timestamp in little-endian byte order
 */
TEST (vote, hash_known_answer)
{
	// A vote over two hashes whose packed timestamp, 0x0123456789abcde1, has eight different bytes, so another byte order changes the digest
	nano::vote const vote{ nano::dev::genesis_key.pub, nano::dev::genesis_key.prv, 0x0123'4567'89ab'cde0, 1, nano::test::unrooted ({ nano::block_hash{ 1 }, nano::block_hash{ 2 } }) };

	// The digest computed outside the node
	ASSERT_EQ ("6EF6AA77CC8E37F8A22590A803295656631CD198BF0B18C6B07DC4B1922D5372", vote.hash ().to_string ());
}

/*
 * The full hash keeps its known value: the BLAKE2b-256 digest of the vote hash, the account and the signature
 */
TEST (vote, full_hash_known_answer)
{
	// A vote with a fixed signature, the dev genesis block's, since signing gives another one each time
	nano::vote vote{ nano::dev::genesis_key.pub, nano::dev::genesis_key.prv, 0x0123'4567'89ab'cde0, 1, nano::test::unrooted ({ nano::block_hash{ 1 }, nano::block_hash{ 2 } }) };
	vote.signature = nano::dev::genesis->block_signature ();

	// The digest computed outside the node
	ASSERT_EQ ("29871FAFF0E26E5419118EE5E2D644A545BACCBF7DE5CE48BB74B9E6C24ACD1D", vote.full_hash ().to_string ());
}

/*
 * Version 1 signs no roots, so a vote built from hashes that carry roots keeps them zero: it signs the digest of the same hashes without roots and equals what reads back from the wire
 */
TEST (vote, version_1_drops_roots)
{
	// A hash at a root of each shape
	nano::keypair key;
	std::vector<nano::qualified_hash> const rooted{ { nano::block_hash{ 1 }, nano::qualified_root{ nano::root{ 7 }, nano::block_hash{ 7 } } }, { nano::block_hash{ 2 }, nano::qualified_root{ nano::root{ 8 }, nano::block_hash{ 0 } } } };
	nano::vote const vote{ key.pub, key.prv, 0x1230, 0, rooted };

	// The roots are gone, the hashes stay in order
	ASSERT_EQ (nano::test::unrooted ({ nano::block_hash{ 1 }, nano::block_hash{ 2 } }), vote.hashes);

	// It signs what a vote built without roots signs
	nano::vote const unrooted{ key.pub, key.prv, 0x1230, 0, nano::test::unrooted ({ nano::block_hash{ 1 }, nano::block_hash{ 2 } }) };
	ASSERT_EQ (unrooted.hash (), vote.hash ());

	// And it reads back from the wire equal
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		vote.serialize (stream);
		bytes = stream.release ();
	}
	bool error = false;
	nano::stream_reader stream{ bytes };
	nano::vote const read{ error, stream };
	ASSERT_FALSE (error);
	ASSERT_EQ (vote, read);
}

/*
 * This node reads and signs versions 1 and 2, nothing before the first and nothing past the second
 */
TEST (vote, readable_versions)
{
	ASSERT_EQ (nano::vote_version::v2, nano::vote::version_max);
	ASSERT_TRUE (nano::vote::readable (nano::vote_version::v1));
	ASSERT_TRUE (nano::vote::readable (nano::vote_version::v2));
	ASSERT_FALSE (nano::vote::readable (static_cast<nano::vote_version> (0)));
	ASSERT_FALSE (nano::vote::readable (static_cast<nano::vote_version> (3)));
}

/*
 * A version 2 vote keeps the qualified root of each hash: it frames itself as version 2 with 65 bytes per hash, validates and reads back equal, roots included
 */
TEST (vote, version_2_round_trip)
{
	// Hashes at roots of both shapes
	nano::keypair key;
	std::vector<nano::qualified_hash> const hashes{ { nano::block_hash{ 1 }, nano::qualified_root{ nano::root{ 7 }, nano::block_hash{ 7 } } }, { nano::block_hash{ 2 }, nano::qualified_root{ nano::root{ 8 }, nano::block_hash{ 0 } } } };
	nano::vote const vote{ key.pub, key.prv, 0x1230, 2, hashes, nano::vote_version::v2 };
	ASSERT_EQ (nano::vote_version::v2, vote.version);
	ASSERT_EQ (hashes, vote.hashes);
	ASSERT_FALSE (vote.validate ()); // validate returns false for a valid signature

	// The frame names two hashes and version 2, then account, signature, timestamp and 65 bytes per hash
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		vote.serialize (stream);
		bytes = stream.release ();
	}
	ASSERT_EQ (2, bytes[0]);
	ASSERT_EQ (2, bytes[1]);
	ASSERT_EQ (2 + 32 + 64 + 8 + 2 * 65, bytes.size ());
	ASSERT_EQ (vote.serialized_size (), bytes.size ());

	// It reads back equal, signature intact
	bool error = false;
	nano::stream_reader stream{ bytes };
	nano::vote const read{ error, stream };
	ASSERT_FALSE (error);
	ASSERT_TRUE (stream.at_end ());
	ASSERT_EQ (vote, read);
	ASSERT_EQ (nano::vote_version::v2, read.version);
	ASSERT_FALSE (read.validate ()); // validate returns false for a valid signature
}

/*
 * A version 2 vote signs "vote", the version byte, each hash with its compact root as on the wire, then the packed timestamp: a digest no version 1 vote and no other root can share
 */
TEST (vote, version_2_digest)
{
	nano::keypair key;
	std::vector<nano::qualified_hash> const hashes{ { nano::block_hash{ 1 }, nano::qualified_root{ nano::root{ 7 }, nano::block_hash{ 7 } } }, { nano::block_hash{ 2 }, nano::qualified_root{ nano::root{ 8 }, nano::block_hash{ 0 } } } };
	nano::vote const vote{ key.pub, key.prv, 0x1230, 2, hashes, nano::vote_version::v2 };

	// The digest worked out from its parts, the timestamp packed with duration 2
	std::vector<uint8_t> input{ 'v', 'o', 't', 'e', 2 };
	{
		nano::stream_writer stream;
		stream.write (input);
		for (auto const & qual_hash : hashes)
		{
			qual_hash.serialize (stream);
		}
		stream.write (uint64_t{ 0x1232 }, std::endian::little);
		input = stream.release ();
	}
	nano::blake2b<32> hasher;
	hasher.update (input);
	nano::block_hash const expected{ hasher.final () };
	ASSERT_EQ (expected, vote.hash ());

	// Version 1 over the same hashes signs another digest
	nano::vote const first_version{ key.pub, key.prv, 0x1230, 2, hashes, nano::vote_version::v1 };
	ASSERT_NE (first_version.hash (), vote.hash ());

	// So does the first hash at a root of the other shape
	auto moved = hashes;
	moved[0].root = nano::qualified_root{ nano::root{ 7 }, nano::block_hash{ 0 } };
	ASSERT_NE ((nano::vote{ key.pub, key.prv, 0x1230, 2, moved, nano::vote_version::v2 }).hash (), vote.hash ());
}

/*
 * The signature of a version 2 vote covers its roots: a copy naming another root for one of its hashes fails validation
 */
TEST (vote, version_2_signs_roots)
{
	nano::keypair key;
	nano::vote const vote{ key.pub, key.prv, 0x1230, 2, { { nano::block_hash{ 1 }, nano::qualified_root{ nano::root{ 7 }, nano::block_hash{ 7 } } } }, nano::vote_version::v2 };
	ASSERT_FALSE (vote.validate ()); // validate returns false for a valid signature

	nano::vote tampered{ vote };
	tampered.hashes[0].root = nano::qualified_root{ nano::root{ 9 }, nano::block_hash{ 9 } };
	ASSERT_TRUE (tampered.validate ());
}

/*
 * A vote's log output names its version as a number, and that of a version 2 vote lists the roots of its hashes too
 */
TEST (vote, log_output)
{
	nano::keypair key;
	nano::vote const first{ key.pub, key.prv, 0x1230, 0, nano::test::unrooted ({ nano::block_hash{ 1 } }) };
	nano::vote const second{ key.pub, key.prv, 0x1230, 0, { { nano::block_hash{ 1 }, nano::qualified_root{ nano::root{ 7 }, nano::block_hash{ 7 } } } }, nano::vote_version::v2 };
	auto const first_text = fmt::format ("{}", nano::streamed (first));
	auto const second_text = fmt::format ("{}", nano::streamed (second));

	ASSERT_NE (std::string::npos, nano::object_stream_adapters::to_json (first).find ("\"version\":1"));
	ASSERT_EQ (std::string::npos, first_text.find ("roots"));
	ASSERT_NE (std::string::npos, nano::object_stream_adapters::to_json (second).find ("\"version\":2"));
	ASSERT_NE (std::string::npos, second_text.find ("roots"));
}

/*
 * A version 2 vote naming a zero root with flag 0 does not read: compact () writes that root with flag 1, so the vote would hash and travel as other bytes than it arrived in
 */
TEST (vote, version_2_zero_root)
{
	// A version 2 vote over one hash at the zero qualified root, whose flag byte ends the vote
	nano::keypair key;
	nano::vote const vote{ key.pub, key.prv, 0x1230, 0, { { nano::block_hash{ 1 }, nano::qualified_root{} } }, nano::vote_version::v2 };
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		vote.serialize (stream);
		bytes = stream.release ();
	}
	ASSERT_EQ (1, bytes.back ());

	// As written, it reads back equal
	{
		bool error = false;
		nano::stream_reader stream{ bytes };
		nano::vote const read{ error, stream };
		ASSERT_FALSE (error);
		ASSERT_EQ (vote, read);
	}

	// With flag 0 on the zero root it does not read
	bytes.back () = 0;
	bool error = false;
	nano::stream_reader stream{ bytes };
	nano::vote const read{ error, stream };
	ASSERT_TRUE (error);
}

/*
 * A framed vote keeps its serialized bytes: the hash count and the version, then account, signature, the packed timestamp in little endian and the hashes
 */
TEST (vote, serialize_known_answer)
{
	// A vote over two hashes whose packed timestamp, 0x0102030405060708, has eight different bytes; the signature is set directly, since signing draws a new one each time
	nano::vote vote{ nano::account{ std::string (64, 'A') }, nano::raw_key{ 0 }, /* timestamp */ 0x0102'0304'0506'0700, /* duration */ 8, nano::test::unrooted ({ nano::block_hash{ std::string (64, '1') }, nano::block_hash{ std::string (64, '2') } }) };
	vote.signature = nano::signature{ nano::uint256_union{ std::string (64, 'B') }, nano::uint256_union{ std::string (64, 'C') } };
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		vote.serialize (stream);
		bytes = stream.release ();
	}

	auto const expected = std::string{ "02" } // hashes in the vote
	+ "01" // vote version
	+ std::string (64, 'A') // account
	+ std::string (64, 'B') + std::string (64, 'C') // signature
	+ "0807060504030201" // packed timestamp, low byte first
	+ std::string (64, '1') // first hash
	+ std::string (64, '2'); // second hash
	ASSERT_EQ (expected, nano::test::to_hex (bytes));

	// The same bytes read back as the same vote
	nano::stream_reader stream{ bytes };
	auto error = false;
	nano::vote const parsed{ error, stream };
	ASSERT_FALSE (error);
	ASSERT_EQ (vote, parsed);
	ASSERT_EQ (0x0102'0304'0506'0700, parsed.timestamp ());
	ASSERT_EQ (8, parsed.duration_bits ());
}

/*
 * A framed version 2 vote keeps its serialized bytes: the hash count and version 2, then account, signature, the packed timestamp in little endian, and each hash followed by the compact form of its root, the root's 32 bytes and a flag
 */
TEST (vote, serialize_known_answer_version_2)
{
	// A version 2 vote over a hash at a first block's root, an account with no previous block, and a hash at another block's root, its previous block; the signature is set directly, since signing draws a new one each time
	std::vector<nano::qualified_hash> const hashes{
		{ nano::block_hash{ std::string (64, '1') }, nano::qualified_root{ nano::root{ nano::uint256_union{ std::string (64, '3') } }, nano::block_hash{ 0 } } },
		{ nano::block_hash{ std::string (64, '2') }, nano::qualified_root{ nano::root{ nano::uint256_union{ std::string (64, '4') } }, nano::block_hash{ std::string (64, '4') } } }
	};
	nano::vote vote{ nano::account{ std::string (64, 'A') }, nano::raw_key{ 0 }, /* timestamp */ 0x0102'0304'0506'0700, /* duration */ 8, hashes, nano::vote_version::v2 };
	vote.signature = nano::signature{ nano::uint256_union{ std::string (64, 'B') }, nano::uint256_union{ std::string (64, 'C') } };
	std::vector<uint8_t> bytes;
	{
		nano::stream_writer stream;
		vote.serialize (stream);
		bytes = stream.release ();
	}

	auto const expected = std::string{ "02" } // hashes in the vote
	+ "02" // vote version
	+ std::string (64, 'A') // account
	+ std::string (64, 'B') + std::string (64, 'C') // signature
	+ "0807060504030201" // packed timestamp, low byte first
	+ std::string (64, '1') + std::string (64, '3') + "01" // first hash, then its root, an account, with flag 1
	+ std::string (64, '2') + std::string (64, '4') + "00"; // second hash, then its root, the previous block, with flag 0
	ASSERT_EQ (expected, nano::test::to_hex (bytes));

	// The same bytes read back as the same vote, roots included
	nano::stream_reader stream{ bytes };
	auto error = false;
	nano::vote const parsed{ error, stream };
	ASSERT_FALSE (error);
	ASSERT_EQ (vote, parsed);
	ASSERT_EQ (nano::vote_version::v2, parsed.version);
	ASSERT_EQ (hashes, parsed.hashes);
}

/*
 * A version 2 vote cut short anywhere does not read, framed or as a bare body, while the whole of either reads
 */
TEST (vote, deserialize_truncated_version_2)
{
	// A valid version 2 vote over two hashes at roots of both shapes, framed and bare
	nano::keypair key;
	std::vector<nano::qualified_hash> const hashes{ { nano::block_hash{ 1 }, nano::qualified_root{ nano::root{ 7 }, nano::block_hash{ 7 } } }, { nano::block_hash{ 2 }, nano::qualified_root{ nano::root{ 8 }, nano::block_hash{ 0 } } } };
	nano::vote const vote{ key.pub, key.prv, 0x1230, 0, hashes, nano::vote_version::v2 };
	std::vector<uint8_t> framed;
	{
		nano::stream_writer stream;
		vote.serialize (stream);
		framed = stream.release ();
	}
	std::vector<uint8_t> body;
	{
		nano::stream_writer stream;
		vote.serialize_body (stream);
		body = stream.release ();
	}

	// Every length short of the whole frame fails to read
	for (std::size_t length = 0; length < framed.size (); ++length)
	{
		bool error = false;
		nano::stream_reader stream{ std::span{ framed }.first (length) };
		nano::vote const read{ error, stream };
		ASSERT_TRUE (error) << length;
	}

	// So does every length short of the whole body
	for (std::size_t length = 0; length < body.size (); ++length)
	{
		bool error = false;
		nano::stream_reader stream{ std::span{ body }.first (length) };
		nano::vote const read{ error, stream, /* count */ 2, nano::vote_version::v2 };
		ASSERT_TRUE (error) << length;
	}

	// The whole frame and the whole body read as the same vote
	bool framed_error = false;
	nano::stream_reader framed_stream{ framed };
	nano::vote const framed_read{ framed_error, framed_stream };
	ASSERT_FALSE (framed_error);
	ASSERT_EQ (vote, framed_read);
	bool body_error = false;
	nano::stream_reader body_stream{ body };
	nano::vote const body_read{ body_error, body_stream, /* count */ 2, nano::vote_version::v2 };
	ASSERT_FALSE (body_error);
	ASSERT_EQ (vote, body_read);
}
