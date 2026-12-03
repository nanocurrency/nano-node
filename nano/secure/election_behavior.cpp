#include <nano/lib/enum_util.hpp>
#include <nano/secure/election_behavior.hpp>

std::string_view nano::to_string (nano::election_behavior behavior)
{
	return nano::enum_to_string (behavior);
}

nano::stat::detail nano::to_stat_detail (nano::election_behavior behavior)
{
	return nano::enum_convert<nano::stat::detail> (behavior);
}
