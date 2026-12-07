#include <nano/lib/config.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/memory.hpp>

#include <gtest/gtest.h>

#include <QApplication>
#include <iostream>

QApplication * test_application = nullptr;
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
	nano::node_singleton_memory_pool_purge_guard memory_pool_cleanup_guard;
	QApplication application (argc, argv);
	test_application = &application;
	testing::InitGoogleTest (&argc, argv);
	auto res = RUN_ALL_TESTS ();
	nano::test::cleanup_dev_directories_on_exit ();
	return res;
}
