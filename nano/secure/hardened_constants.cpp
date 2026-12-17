#include <nano/crypto_lib/random_pool.hpp>
#include <nano/secure/hardened_constants.hpp>

nano::hardened_constants & nano::hardened_constants::get ()
{
	static hardened_constants instance{};
	return instance;
}

nano::hardened_constants::hardened_constants () :
	random_128{}
{
	nano::random_pool::generate_block (random_128.bytes.data (), random_128.bytes.size ());
}
