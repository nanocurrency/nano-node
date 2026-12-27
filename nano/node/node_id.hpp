#pragma once

#include <nano/lib/keypair.hpp>

#include <filesystem>

namespace nano
{
// Node ID key saved in the data directory, generated when there is none
nano::keypair load_or_create_node_id (std::filesystem::path const & application_path);
}
