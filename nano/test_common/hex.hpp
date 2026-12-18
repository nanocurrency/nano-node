#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace nano::test
{
// Bytes as uppercase hex, two digits each
std::string to_hex (std::span<uint8_t const> bytes);

// The bytes a hex text stands for; throws on a text that is not whole bytes of hex
std::vector<uint8_t> from_hex (std::string_view hex);
}
