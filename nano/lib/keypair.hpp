#pragma once

#include <nano/lib/numbers.hpp>

namespace nano
{
/**
 * A key pair. The private key is generated from the random pool, or passed in.
 * The public key is derived using ed25519.
 */
class keypair
{
public:
	/// Create a new random keypair
	keypair ();

	/// Create a keypair given a private key
	keypair (nano::raw_key &&);

public:
	nano::public_key pub;
	nano::raw_key prv;
};
}
