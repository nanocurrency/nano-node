#pragma once

#include <nano/lib/networks.hpp>
#include <nano/lib/result.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>

namespace nano
{
/*
 * Functions for determining various filesystem paths used by the node
 */
// Directory holding the per-network data directories: NANO_APP_PATH when set, the platform's application data directory otherwise
std::filesystem::path app_path ();
std::filesystem::path app_path_impl ();
// Default node data directory for the network, under app_path (); a --data_path flag replaces it, so NANO_APP_PATH then has no effect
std::filesystem::path working_path (nano::network_type network = nano::get_active_network ());
// Construct a random filename
std::filesystem::path random_filename ();
// Get a unique random path used for testing
// Can be cleaned up later with remove_temporary_directories
std::filesystem::path unique_path (nano::network_type network = nano::get_active_network ());

// Remove all directories created by unique_path
void remove_temporary_directories ();

/*
 * Functions for managing filesystem permissions, platform specific
 */
void set_umask ();
void set_secure_perm_directory (std::filesystem::path const & path);
void set_secure_perm_directory (std::filesystem::path const & path, std::error_code & ec);
void set_secure_perm_file (std::filesystem::path const & path);
void set_secure_perm_file (std::filesystem::path const & path, std::error_code & ec);

/*
 * Function to check if running Windows as an administrator
 */
bool is_windows_elevated ();

/*
 * Function to check if the Windows Event log registry key exists
 */
bool event_log_reg_entry_exists ();

/*
 * Create the load memory addresses for the executable and shared libraries.
 */
void create_load_memory_address_files ();

void remove_all_files_in_dir (std::filesystem::path const & dir);
void move_all_files_to_dir (std::filesystem::path const & from, std::filesystem::path const & to);

/**
 * Opens \p path for reading.
 * A missing file fails with std::errc::no_such_file_or_directory.
 */
nano::result<std::ifstream> open_file (std::filesystem::path const & path);

/*
 * Functions for querying filesystem capacity
 */
struct disk_space_info
{
	std::uintmax_t capacity;
	std::uintmax_t available;
};

// Capacity and free space of the filesystem holding `path`, nullopt if it cannot be determined
std::optional<disk_space_info> get_disk_space (std::filesystem::path const & path);
}

/**
 * Some systems, especially in virtualized environments, may have very low file descriptor limits,
 * causing the node to fail. This function attempts to query the limit and returns the value. If the
 * limit cannot be queried, or running on a Windows system, this returns max-value of std::size_t.
 * Increasing the limit programmatically can be done only for the soft limit, the hard one requiring
 * super user permissions to modify.
 */
namespace nano
{
constexpr std::size_t DEFAULT_FILE_DESCRIPTOR_LIMIT = 65535;

struct file_descriptor_limits
{
	std::size_t soft_limit;
	std::size_t hard_limit;
};
file_descriptor_limits get_file_descriptor_limit ();
void set_file_descriptor_limit (std::size_t limit);

// This should be called from entry points. It sets the file descriptor limit to the maximum allowed and logs any errors
void initialize_file_descriptor_limit ();
}