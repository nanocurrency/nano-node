#include <nano/crypto_lib/random_pool.hpp>
#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/blocks.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/timer.hpp>
#include <nano/lib/work.hpp>
#include <nano/lib/work_version.hpp>
#include <nano/node/openclconfig.hpp>
#include <nano/node/openclwork.hpp>
#include <nano/secure/common.hpp>
#include <nano/secure/network_params.hpp>
#include <nano/test_common/shared_values.hpp>

#include <gtest/gtest.h>

#include <future>
#include <iostream>
#include <limits>

// produce one proof of work for a block and check that its difficulty is higher than the base difficulty
TEST (work, one)
{
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	nano::block_builder builder;
	auto block = builder
				 .change ()
				 .previous (1)
				 .representative (1)
				 .sign (nano::keypair ().prv, 3)
				 .work (4)
				 .build ();
	block->block_work_set (*pool.generate (block->root ()));
	ASSERT_LT (nano::dev::network_params.work.threshold_base (block->work_version ()), nano::dev::network_params.work.difficulty (*block));
}

// create a work_pool with zero threads and check that pool.generate returns no result
TEST (work, disabled)
{
	nano::work_pool pool{ nano::dev::network_params.network, 0 };
	auto result (pool.generate (nano::block_hash ()));
	ASSERT_FALSE (result.has_value ());
}

// create a block with bad pow then fix it and check that it validates
TEST (work, validate)
{
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	nano::block_builder builder;
	auto send_block = builder
					  .send ()
					  .previous (1)
					  .destination (1)
					  .balance (2)
					  .sign (nano::keypair ().prv, 4)
					  .work (6)
					  .build ();
	ASSERT_LT (nano::dev::network_params.work.difficulty (*send_block), nano::dev::network_params.work.threshold_base (send_block->work_version ()));
	send_block->block_work_set (*pool.generate (send_block->root ()));
	ASSERT_GE (nano::dev::network_params.work.difficulty (*send_block), nano::dev::network_params.work.threshold_base (send_block->work_version ()));
}

// repeatedly start and cancel a work calculation and check that the callback is eventually called
TEST (work, cancel)
{
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	const nano::root key (1);
	auto iterations = 0;
	auto done = false;
	while (!done)
	{
		pool.generate (nano::work_version::work_1, key, nano::dev::network_params.work.base, [&done] (std::optional<uint64_t> work_a) {
			done = !work_a;
		});
		pool.cancel (key);
		++iterations;
		ASSERT_LT (iterations, 200);
	}
}

TEST (work, cancel_one_out_of_many)
{
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	nano::root key1 (1);
	nano::root key2 (2);
	nano::root key3 (1);
	nano::root key4 (1);
	nano::root key5 (3);
	nano::root key6 (1);
	pool.generate (nano::work_version::work_1, key1, nano::dev::network_params.work.base, [] (std::optional<uint64_t>) {});
	pool.generate (nano::work_version::work_1, key2, nano::dev::network_params.work.base, [] (std::optional<uint64_t>) {});
	pool.generate (nano::work_version::work_1, key3, nano::dev::network_params.work.base, [] (std::optional<uint64_t>) {});
	pool.generate (nano::work_version::work_1, key4, nano::dev::network_params.work.base, [] (std::optional<uint64_t>) {});
	pool.generate (nano::work_version::work_1, key5, nano::dev::network_params.work.base, [] (std::optional<uint64_t>) {});
	pool.generate (nano::work_version::work_1, key6, nano::dev::network_params.work.base, [] (std::optional<uint64_t>) {});
	pool.cancel (key1);
}

// check that opencl hardware offloading works
TEST (work, opencl)
{
	nano::logger logger;
	nano::opencl_environment environment;

	// Runs only on a machine that has a device
	if (environment.platforms.empty () || environment.platforms.begin ()->devices.empty ())
	{
		GTEST_SKIP () << "Device with OpenCL support not found. Skipping OpenCL test" << std::endl;
	}

	// The first device of the first platform can be set up
	nano::opencl_config config (0, 0, 16 * 1024);
	auto opencl = nano::opencl_work::create (true, config, logger, nano::dev::network_params.work);
	ASSERT_TRUE (opencl);

	// 0 threads, should add 1 for managing OpenCL
	bool opencl_function_called = false;
	nano::work_pool pool{ nano::dev::network_params.network, 0, std::chrono::nanoseconds (0),
		[&opencl, &opencl_function_called] (nano::work_version const version_a, nano::root const & root_a, uint64_t difficulty_a, std::atomic<int> & ticket_a) {
			opencl_function_called = true;
			return opencl->generate_work (version_a, root_a, difficulty_a);
		} };
	ASSERT_NE (nullptr, pool.opencl);

	// The work it finds meets the difficulty asked for, which rises with every root
	nano::root root;
	uint64_t difficulty (0xffff000000000000);
	uint64_t difficulty_add (0x00000f0000000000);
	for (auto i (0); i < 16; ++i)
	{
		nano::random_pool::generate_block (root.bytes.data (), root.bytes.size ());
		auto nonce_opt = pool.generate (nano::work_version::work_1, root, difficulty);
		ASSERT_TRUE (nonce_opt.has_value ());
		auto nonce = nonce_opt.value ();
		ASSERT_GE (nano::dev::network_params.work.difficulty (nano::work_version::work_1, root, nonce), difficulty);
		difficulty += difficulty_add;
	}

	// The pool had the device generate it
	ASSERT_TRUE (opencl_function_called);
}

// repeat difficulty calculations until a difficulty in a certain range is found
TEST (work, difficulty)
{
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	const nano::root root (1);
	uint64_t difficulty1 = 0xff00000000000000;
	uint64_t difficulty2 = 0xfff0000000000000;
	uint64_t difficulty3 = 0xffff000000000000;

	// find a difficulty between difficulty1 and difficulty2
	uint64_t result_difficulty1 = 0;
	do
	{
		auto work1 = *pool.generate (nano::work_version::work_1, root, difficulty1);
		result_difficulty1 = nano::dev::network_params.work.difficulty (nano::work_version::work_1, root, work1);
	} while (result_difficulty1 > difficulty2);
	ASSERT_GT (result_difficulty1, difficulty1);

	// find a difficulty between difficulty2 and difficulty3
	uint64_t result_difficulty2 (0);
	do
	{
		auto work2 = *pool.generate (nano::work_version::work_1, root, difficulty2);
		result_difficulty2 = nano::dev::network_params.work.difficulty (nano::work_version::work_1, root, work2);
	} while (result_difficulty2 > difficulty3);
	ASSERT_GT (result_difficulty2, difficulty2);
}

// check that the pow_rate_limiter of work_pool works, this test can fail occasionally
TEST (work, eco_pow)
{
	auto work_func = [] (std::promise<std::chrono::nanoseconds> & promise, std::chrono::nanoseconds interval) {
		nano::work_pool pool{ nano::dev::network_params.network, 1, interval };
		constexpr auto num_iterations = 5;

		nano::timer<std::chrono::nanoseconds> timer;
		timer.start ();
		for (int i = 0; i < num_iterations; ++i)
		{
			nano::root root (1);
			uint64_t difficulty1 (0xff00000000000000);
			uint64_t difficulty2 (0xfff0000000000000);
			uint64_t result_difficulty (0);
			do
			{
				auto work = *pool.generate (nano::work_version::work_1, root, difficulty1);
				result_difficulty = nano::dev::network_params.work.difficulty (nano::work_version::work_1, root, work);
			} while (result_difficulty > difficulty2);
			ASSERT_GT (result_difficulty, difficulty1);
		}

		promise.set_value_at_thread_exit (timer.stop ());
	};

	std::promise<std::chrono::nanoseconds> promise1;
	std::future<std::chrono::nanoseconds> future1 = promise1.get_future ();
	std::promise<std::chrono::nanoseconds> promise2;
	std::future<std::chrono::nanoseconds> future2 = promise2.get_future ();

	std::thread thread1 (work_func, std::ref (promise1), std::chrono::nanoseconds (0));
	std::thread thread2 (work_func, std::ref (promise2), std::chrono::milliseconds (10));

	thread1.join ();
	thread2.join ();

	// Confirm that the eco pow rate limiter is working.
	// It's possible under some unlucky circumstances that this fails to the random nature of valid work generation.
	ASSERT_LT (future1.get (), future2.get ());
}

/*
 * The work value keeps its known value: the 8-byte BLAKE2b digest of the work in little-endian byte order and the root, read as a little-endian number
 */
TEST (work, value_known_answer)
{
	// The dev genesis block's root and work, whose work has eight different bytes, so another byte order changes the value
	auto const & genesis = *nano::dev::genesis;

	// The value computed outside the node
	ASSERT_EQ (0xff14'75ba'5c83'2b89ULL, nano::dev::network_params.work.value (genesis.root (), genesis.block_work ()));
}

/*
 * A platform or a device that is not there gives no OpenCL work generator, whether or not this machine has the library
 */
TEST (work, opencl_unknown_device)
{
	nano::logger logger;
	auto & thresholds = nano::dev::network_params.work;
	auto const missing = std::numeric_limits<unsigned>::max ();

	// A platform past any the machine has
	nano::opencl_config const unknown_platform{ missing, /* device */ 0, /* threads */ 1024 };
	ASSERT_EQ (nullptr, nano::opencl_work::create (true, unknown_platform, logger, thresholds));

	// A device past any its first platform has
	nano::opencl_config const unknown_device{ /* platform */ 0, missing, /* threads */ 1024 };
	ASSERT_EQ (nullptr, nano::opencl_work::create (true, unknown_device, logger, thresholds));
}

/*
 * Two requests for the same root are queued and one of them is cancelled by its id.
 * Only that request is answered with no work, the other one stays queued until it is cancelled itself
 */
TEST (work, cancel_item)
{
	nano::work_pool pool{ nano::dev::network_params.network, /* max threads */ 1 };
	nano::root const root{ 1 };
	// No work reaches this difficulty, so both requests stay queued until they are cancelled
	auto const unreachable = std::numeric_limits<uint64_t>::max ();

	// Queue two requests for the same root and count the answers each one gets
	nano::test::shared_counter answers1;
	nano::test::shared_counter answers2;
	auto const id1 = pool.generate (nano::work_version::work_1, root, unreachable, [answers1] (std::optional<uint64_t> const & work) {
		ASSERT_FALSE (work.has_value ());
		answers1.inc ();
	});
	auto const id2 = pool.generate (nano::work_version::work_1, root, unreachable, [answers2] (std::optional<uint64_t> const & work) {
		ASSERT_FALSE (work.has_value ());
		answers2.inc ();
	});
	ASSERT_NE (id1, id2);
	ASSERT_EQ (2, pool.size ());

	// Cancelling the second request answers it alone
	ASSERT_TRUE (pool.cancel_item (id2));
	ASSERT_EQ (0, answers1.value ());
	ASSERT_EQ (1, answers2.value ());
	ASSERT_EQ (1, pool.size ());

	// A request that is no longer queued cannot be cancelled again
	ASSERT_FALSE (pool.cancel_item (id2));
	ASSERT_EQ (1, answers2.value ());

	// Cancelling the first request, the one the threads are working on, answers it too
	ASSERT_TRUE (pool.cancel_item (id1));
	ASSERT_EQ (1, answers1.value ());
	ASSERT_EQ (0, pool.size ());
}

/*
 * A callback calls back into the pool while its request is being cancelled, by root and by id.
 * The pool runs callbacks without holding its mutex, so the call goes through
 */
TEST (work, cancel_callback_reentry)
{
	nano::work_pool pool{ nano::dev::network_params.network, /* max threads */ 1 };
	nano::root const root{ 1 };
	auto const unreachable = std::numeric_limits<uint64_t>::max ();

	// The callback reads the queue size, which takes the pool's mutex
	nano::test::shared_counter answers;
	auto const callback = [&pool, answers] (std::optional<uint64_t> const & work) {
		ASSERT_EQ (0, pool.size ());
		answers.inc ();
	};

	// Cancel by root
	pool.generate (nano::work_version::work_1, root, unreachable, callback);
	pool.cancel (root);
	ASSERT_EQ (1, answers.value ());

	// Cancel by id
	auto const id = pool.generate (nano::work_version::work_1, root, unreachable, callback);
	ASSERT_TRUE (pool.cancel_item (id));
	ASSERT_EQ (2, answers.value ());
}

/*
 * Stopping the pool answers the requests still queued with no work, and so does queueing a request afterwards,
 * so that every request gets exactly one answer
 */
TEST (work, stop_answers_queued)
{
	nano::work_pool pool{ nano::dev::network_params.network, /* max threads */ 1 };
	nano::root const root{ 1 };
	auto const unreachable = std::numeric_limits<uint64_t>::max ();

	// Queue a request that cannot finish
	nano::test::shared_counter answers;
	auto const callback = [answers] (std::optional<uint64_t> const & work) {
		ASSERT_FALSE (work.has_value ());
		answers.inc ();
	};
	pool.generate (nano::work_version::work_1, root, unreachable, callback);
	ASSERT_EQ (0, answers.value ());

	// Stopping answers it
	pool.stop ();
	ASSERT_EQ (1, answers.value ());
	ASSERT_EQ (0, pool.size ());

	// A request queued after the stop is answered right away, and the blocking variant returns no work
	pool.generate (nano::work_version::work_1, root, unreachable, callback);
	ASSERT_EQ (2, answers.value ());
	ASSERT_FALSE (pool.generate (nano::work_version::work_1, root, unreachable).has_value ());
}
