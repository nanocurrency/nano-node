#pragma once

#include <nano/lib/fwd.hpp>
#include <nano/lib/numbers.hpp>
#include <nano/secure/common.hpp>

#include <cstddef>
#include <memory>
#include <vector>

namespace nano::test
{
/*
 * Random generators
 */

// 32 random bytes, read as a hash or as an account
nano::hash_or_account random_hash_or_account ();
// A random block hash
nano::block_hash random_hash ();
// The given number of random block hashes
std::vector<nano::block_hash> random_hashes (std::size_t count);
// A random account
nano::account random_account ();
// A random qualified root; its halves are unrelated, so it has no compact form
nano::qualified_root random_qualified_root ();
// A random amount
nano::amount random_amount ();

// A random state block, signed by a key other than its account's and without work
std::shared_ptr<nano::block> random_block ();
// A random state block whose work passes the pool's work check
std::shared_ptr<nano::block> random_block (nano::work_pool &);
}
