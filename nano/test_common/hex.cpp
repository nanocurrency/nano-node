#include <nano/test_common/hex.hpp>

#include <boost/algorithm/hex.hpp>

#include <iterator>

std::string nano::test::to_hex (std::span<uint8_t const> bytes)
{
	std::string result;
	boost::algorithm::hex (bytes.begin (), bytes.end (), std::back_inserter (result));
	return result;
}

std::vector<uint8_t> nano::test::from_hex (std::string_view hex)
{
	std::vector<uint8_t> result;
	boost::algorithm::unhex (hex.begin (), hex.end (), std::back_inserter (result));
	return result;
}
