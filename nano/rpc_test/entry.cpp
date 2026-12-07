#include <nano/lib/config.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/memory.hpp>
#include <nano/node/endpoint.hpp>

#include <gtest/gtest.h>

#include <iostream>

namespace nano
{
namespace test
{
	void cleanup_dev_directories_on_exit ();
}
}

int main (int argc, char ** argv)
{
	nano::initialize_file_descriptor_limit ();
	nano::logger::initialize_for_tests (nano::log_config::tests_default ());
	nano::force_nano_dev_network ();
	std::cerr << "Tests use the " << nano::to_string (nano::default_database_backend ()) << " database backend" << std::endl;
	nano::set_use_memory_pools (false);
	nano::node_singleton_memory_pool_purge_guard cleanup_guard;
	testing::InitGoogleTest (&argc, argv);
	auto res = RUN_ALL_TESTS ();
	nano::test::cleanup_dev_directories_on_exit ();
	return res;
}
