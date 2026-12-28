#pragma once

#include <nano/lib/keypair.hpp>
#include <nano/lib/result.hpp>

#include <filesystem>

namespace nano
{
/*
 * Reads a node ID from the file that holds its private key as exactly 64 hex digits.
 * A missing or empty file fails with std::errc::no_such_file_or_directory, and one that holds anything else with nano::error_common::bad_private_key.
 */
[[nodiscard]] nano::result<nano::keypair> read_node_id (std::filesystem::path const & path);

/*
 * Writes the private key of a node ID to a file that only its owner can read, in place of whatever the file held.
 */
[[nodiscard]] nano::result<void> write_node_id (std::filesystem::path const & path, nano::keypair const & node_id);

/*
 * Returns the node ID saved in the data directory, or saves a new one there if there is none.
 * The node ID is a temporary one if its file cannot be read or written, or holds anything but exactly 64 hex digits.
 */
nano::keypair load_or_create_node_id (std::filesystem::path const & application_path);
}
