#pragma once

#include <nano/lib/block_sideband.hpp>
#include <nano/lib/fwd.hpp>
#include <nano/lib/optional_ptr.hpp>

#include <boost/property_tree/ptree_fwd.hpp>

#include <array>
#include <optional>

namespace nano
{
using block_uniquer = nano::uniquer<nano::uint256_union, nano::block>;
}

namespace nano
{
class block
{
public:
	virtual ~block () = default;

	// Return a digest of the hashables in this block.
	nano::block_hash const & hash () const;
	// Return a digest of hashables and non-hashables in this block.
	nano::block_hash full_hash () const;
	nano::block_sideband const & sideband () const;
	void sideband_set (nano::block_sideband const &);
	bool has_sideband () const;
	std::string to_json () const;
	virtual uint64_t block_work () const = 0;
	virtual void block_work_set (uint64_t) = 0;
	// Previous block or account number for open blocks
	virtual nano::root root () const = 0;
	// Qualified root value based on previous() and root()
	virtual nano::qualified_root qualified_root () const;
	virtual void serialize (nano::stream_writer &) const = 0;
	virtual void serialize_json (std::string &, bool = false) const = 0;
	virtual void serialize_json (boost::property_tree::ptree &) const = 0;
	virtual void visit (nano::block_visitor &) const = 0;
	virtual void visit (nano::mutable_block_visitor &) = 0;
	virtual bool operator== (nano::block const &) const = 0;
	virtual nano::block_type type () const = 0;
	virtual nano::signature const & block_signature () const = 0;
	virtual void signature_set (nano::signature const &) = 0;
	virtual bool valid_predecessor (nano::block const &) const = 0;
	virtual nano::work_version work_version () const;
	virtual std::shared_ptr<nano::block> clone () const = 0;

	// If there are any changes to the hashables, call this to update the cached hash
	void refresh ();

	bool is_send () const noexcept;
	bool is_receive () const noexcept;
	bool is_change () const noexcept;
	bool is_epoch () const noexcept;

	// Returns block hashes that this block depends on (must be confirmed before this block)
	// Non-zero entries are: [0] = previous block, [1] = source/send block (for receives)
	std::array<nano::block_hash, 2> dependencies () const;

	static size_t size (nano::block_type);

public: // Direct access to the block fields or nullopt if the block type does not have the specified field
	// Returns account field or account from sideband
	nano::account account () const noexcept;
	// Account field for open/state blocks
	virtual std::optional<nano::account> account_field () const;
	// Returns the balance field or balance from sideband
	nano::amount balance () const noexcept;
	// Balance field for open/send/state blocks
	virtual std::optional<nano::amount> balance_field () const;
	// Returns the destination account for send/state blocks that are sends
	nano::account destination () const noexcept;
	// Destination account for send blocks
	virtual std::optional<nano::account> destination_field () const;
	// Link field for state blocks
	virtual std::optional<nano::link> link_field () const;
	// Previous block if field exists or 0
	nano::block_hash previous () const noexcept;
	// Previous block in chain if the field exists
	virtual std::optional<nano::block_hash> previous_field () const = 0;
	// Representative field for open/change blocks
	virtual std::optional<nano::account> representative_field () const;
	// Returns the source block hash for open/receive/state blocks that are receives
	nano::block_hash source () const noexcept;
	// Source block for open/receive blocks
	virtual std::optional<nano::block_hash> source_field () const;

protected:
	// Adds what the block hash covers
	virtual void generate_hash (nano::blake2b<32> &) const = 0;

	mutable nano::block_hash cached_hash{ 0 };

	/**
	 * Contextual details about a block, some fields may or may not be set depending on block type.
	 * This field is set via sideband_set in ledger processing or deserializing blocks from the database.
	 * Otherwise it may be null (for example, an old block or fork).
	 */
	nano::optional_ptr<nano::block_sideband> sideband_m;

private:
	nano::block_hash generate_hash () const;

public: // Logging
	virtual void operator() (nano::object_stream &) const;
};

class send_hashables
{
public:
	send_hashables () = default;
	send_hashables (nano::block_hash const &, nano::account const &, nano::amount const &);
	void hash (nano::blake2b<32> &) const;
	nano::block_hash previous;
	nano::account destination;
	nano::amount balance;
	static std::size_t constexpr size = sizeof (previous) + sizeof (destination) + sizeof (balance);
};

class send_block : public nano::block
{
public:
	send_block () = default;
	send_block (nano::block_hash const &, nano::account const &, nano::amount const &, nano::raw_key const &, nano::public_key const &, uint64_t);
	explicit send_block (nano::stream_reader &); // @throws nano::deserialization_error
	explicit send_block (boost::property_tree::ptree const &); // @throws boost::property_tree::ptree_error
	virtual ~send_block () = default;
	uint64_t block_work () const override;
	void block_work_set (uint64_t) override;
	nano::root root () const override;
	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
	void serialize_json (std::string &, bool = false) const override;
	void serialize_json (boost::property_tree::ptree &) const override;
	void deserialize_json (boost::property_tree::ptree const &); // @throws boost::property_tree::ptree_error
	void visit (nano::block_visitor &) const override;
	void visit (nano::mutable_block_visitor &) override;
	nano::block_type type () const override;
	nano::signature const & block_signature () const override;
	void signature_set (nano::signature const &) override;
	bool operator== (nano::block const &) const override;
	bool operator== (nano::send_block const &) const;
	bool valid_predecessor (nano::block const &) const override;
	std::shared_ptr<nano::block> clone () const override;
	send_hashables hashables;
	nano::signature signature;
	uint64_t work;
	static std::size_t constexpr size = nano::send_hashables::size + sizeof (signature) + sizeof (work);

public: // Send block fields
	std::optional<nano::amount> balance_field () const override;
	std::optional<nano::account> destination_field () const override;
	std::optional<nano::block_hash> previous_field () const override;

public: // Logging
	void operator() (nano::object_stream &) const override;

protected:
	void generate_hash (nano::blake2b<32> &) const override;
};

class receive_hashables
{
public:
	receive_hashables () = default;
	receive_hashables (nano::block_hash const &, nano::block_hash const &);
	void hash (nano::blake2b<32> &) const;
	nano::block_hash previous;
	nano::block_hash source;
	static std::size_t constexpr size = sizeof (previous) + sizeof (source);
};

class receive_block : public nano::block
{
public:
	receive_block () = default;
	receive_block (nano::block_hash const &, nano::block_hash const &, nano::raw_key const &, nano::public_key const &, uint64_t);
	explicit receive_block (nano::stream_reader &); // @throws nano::deserialization_error
	explicit receive_block (boost::property_tree::ptree const &); // @throws boost::property_tree::ptree_error
	virtual ~receive_block () = default;
	uint64_t block_work () const override;
	void block_work_set (uint64_t) override;
	nano::root root () const override;
	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
	void serialize_json (std::string &, bool = false) const override;
	void serialize_json (boost::property_tree::ptree &) const override;
	void deserialize_json (boost::property_tree::ptree const &); // @throws boost::property_tree::ptree_error
	void visit (nano::block_visitor &) const override;
	void visit (nano::mutable_block_visitor &) override;
	nano::block_type type () const override;
	nano::signature const & block_signature () const override;
	void signature_set (nano::signature const &) override;
	bool operator== (nano::block const &) const override;
	bool operator== (nano::receive_block const &) const;
	bool valid_predecessor (nano::block const &) const override;
	std::shared_ptr<nano::block> clone () const override;
	receive_hashables hashables;
	nano::signature signature;
	uint64_t work;
	static std::size_t constexpr size = nano::receive_hashables::size + sizeof (signature) + sizeof (work);

public: // Receive block fields
	std::optional<nano::block_hash> previous_field () const override;
	std::optional<nano::block_hash> source_field () const override;

public: // Logging
	void operator() (nano::object_stream &) const override;

protected:
	void generate_hash (nano::blake2b<32> &) const override;
};

class open_hashables
{
public:
	open_hashables () = default;
	open_hashables (nano::block_hash const &, nano::account const &, nano::account const &);
	void hash (nano::blake2b<32> &) const;
	nano::block_hash source;
	nano::account representative;
	nano::account account;
	static std::size_t constexpr size = sizeof (source) + sizeof (representative) + sizeof (account);
};

class open_block : public nano::block
{
public:
	open_block () = default;
	open_block (nano::block_hash const &, nano::account const &, nano::account const &, nano::raw_key const &, nano::public_key const &, uint64_t);
	open_block (nano::block_hash const &, nano::account const &, nano::account const &, std::nullptr_t);
	explicit open_block (nano::stream_reader &); // @throws nano::deserialization_error
	explicit open_block (boost::property_tree::ptree const &); // @throws boost::property_tree::ptree_error
	virtual ~open_block () = default;
	uint64_t block_work () const override;
	void block_work_set (uint64_t) override;
	nano::root root () const override;
	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
	void serialize_json (std::string &, bool = false) const override;
	void serialize_json (boost::property_tree::ptree &) const override;
	void deserialize_json (boost::property_tree::ptree const &); // @throws boost::property_tree::ptree_error
	void visit (nano::block_visitor &) const override;
	void visit (nano::mutable_block_visitor &) override;
	nano::block_type type () const override;
	nano::signature const & block_signature () const override;
	void signature_set (nano::signature const &) override;
	bool operator== (nano::block const &) const override;
	bool operator== (nano::open_block const &) const;
	bool valid_predecessor (nano::block const &) const override;
	std::shared_ptr<nano::block> clone () const override;
	nano::open_hashables hashables;
	nano::signature signature;
	uint64_t work;
	static std::size_t constexpr size = nano::open_hashables::size + sizeof (signature) + sizeof (work);

public: // Open block fields
	std::optional<nano::account> account_field () const override;
	std::optional<nano::block_hash> previous_field () const override;
	std::optional<nano::account> representative_field () const override;
	std::optional<nano::block_hash> source_field () const override;

public: // Logging
	void operator() (nano::object_stream &) const override;

protected:
	void generate_hash (nano::blake2b<32> &) const override;
};

class change_hashables
{
public:
	change_hashables () = default;
	change_hashables (nano::block_hash const &, nano::account const &);
	void hash (nano::blake2b<32> &) const;
	nano::block_hash previous;
	nano::account representative;
	static std::size_t constexpr size = sizeof (previous) + sizeof (representative);
};

class change_block : public nano::block
{
public:
	change_block () = default;
	change_block (nano::block_hash const &, nano::account const &, nano::raw_key const &, nano::public_key const &, uint64_t);
	explicit change_block (nano::stream_reader &); // @throws nano::deserialization_error
	explicit change_block (boost::property_tree::ptree const &); // @throws boost::property_tree::ptree_error
	virtual ~change_block () = default;
	uint64_t block_work () const override;
	void block_work_set (uint64_t) override;
	nano::root root () const override;
	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
	void serialize_json (std::string &, bool = false) const override;
	void serialize_json (boost::property_tree::ptree &) const override;
	void deserialize_json (boost::property_tree::ptree const &); // @throws boost::property_tree::ptree_error
	void visit (nano::block_visitor &) const override;
	void visit (nano::mutable_block_visitor &) override;
	nano::block_type type () const override;
	nano::signature const & block_signature () const override;
	void signature_set (nano::signature const &) override;
	bool operator== (nano::block const &) const override;
	bool operator== (nano::change_block const &) const;
	bool valid_predecessor (nano::block const &) const override;
	std::shared_ptr<nano::block> clone () const override;
	nano::change_hashables hashables;
	nano::signature signature;
	uint64_t work;
	static std::size_t constexpr size = nano::change_hashables::size + sizeof (signature) + sizeof (work);

public: // Change block fields
	std::optional<nano::block_hash> previous_field () const override;
	std::optional<nano::account> representative_field () const override;

public: // Logging
	void operator() (nano::object_stream &) const override;

protected:
	void generate_hash (nano::blake2b<32> &) const override;
};

class state_hashables
{
public:
	state_hashables () = default;
	state_hashables (nano::account const &, nano::block_hash const &, nano::account const &, nano::amount const &, nano::link const &);
	void hash (nano::blake2b<32> &) const;
	// Account# / public key that operates this account
	// Uses:
	// Bulk signature validation in advance of further ledger processing
	// Arranging uncommitted transactions by account
	nano::account account;
	// Previous transaction in this chain
	nano::block_hash previous;
	// Representative of this account
	nano::account representative;
	// Current balance of this account
	// Allows lookup of account balance simply by looking at the head block
	nano::amount balance;
	// Link field contains source block_hash if receiving, destination account if sending
	nano::link link;
	// Serialized size
	static std::size_t constexpr size = sizeof (account) + sizeof (previous) + sizeof (representative) + sizeof (balance) + sizeof (link);
};

class state_block : public nano::block
{
public:
	state_block () = default;
	state_block (nano::account const & account,
	nano::block_hash const & previous,
	nano::account const & representative,
	nano::amount const & balance,
	nano::link const & link,
	nano::raw_key const & prv,
	nano::public_key const & pub,
	uint64_t work);
	explicit state_block (nano::stream_reader &); // @throws nano::deserialization_error
	explicit state_block (boost::property_tree::ptree const &); // @throws boost::property_tree::ptree_error
	virtual ~state_block () = default;
	uint64_t block_work () const override;
	void block_work_set (uint64_t) override;
	nano::root root () const override;
	void serialize (nano::stream_writer &) const override;
	void deserialize (nano::stream_reader &); // @throws nano::deserialization_error
	void serialize_json (std::string &, bool = false) const override;
	void serialize_json (boost::property_tree::ptree &) const override;
	void deserialize_json (boost::property_tree::ptree const &); // @throws boost::property_tree::ptree_error
	void visit (nano::block_visitor &) const override;
	void visit (nano::mutable_block_visitor &) override;
	nano::block_type type () const override;
	nano::signature const & block_signature () const override;
	void signature_set (nano::signature const &) override;
	bool operator== (nano::block const &) const override;
	bool operator== (nano::state_block const &) const;
	bool valid_predecessor (nano::block const &) const override;
	std::shared_ptr<nano::block> clone () const override;
	nano::state_hashables hashables;
	nano::signature signature;
	uint64_t work;
	static std::size_t constexpr size = nano::state_hashables::size + sizeof (signature) + sizeof (work);

public: // State block fields
	std::optional<nano::account> account_field () const override;
	std::optional<nano::amount> balance_field () const override;
	std::optional<nano::link> link_field () const override;
	std::optional<nano::block_hash> previous_field () const override;
	std::optional<nano::account> representative_field () const override;

public: // Logging
	void operator() (nano::object_stream &) const override;

protected:
	void generate_hash (nano::blake2b<32> &) const override;
};

class block_visitor
{
public:
	virtual void send_block (nano::send_block const &) = 0;
	virtual void receive_block (nano::receive_block const &) = 0;
	virtual void open_block (nano::open_block const &) = 0;
	virtual void change_block (nano::change_block const &) = 0;
	virtual void state_block (nano::state_block const &) = 0;
	virtual ~block_visitor () = default;
};
class mutable_block_visitor
{
public:
	virtual void send_block (nano::send_block &) = 0;
	virtual void receive_block (nano::receive_block &) = 0;
	virtual void open_block (nano::open_block &) = 0;
	virtual void change_block (nano::change_block &) = 0;
	virtual void state_block (nano::state_block &) = 0;
	virtual ~mutable_block_visitor () = default;
};

// Reads a block prefixed with an 8-bit typecode
// @throws nano::deserialization_error
std::shared_ptr<nano::block> deserialize_block (nano::stream_reader &);
// Reads a block of the given type, refusing a type that names no block; with a uniquer the block is the instance it keeps
// @throws nano::deserialization_error
std::shared_ptr<nano::block> deserialize_block (nano::stream_reader &, nano::block_type, nano::block_uniquer * = nullptr);
// Reads a block prefixed with an 8-bit typecode, giving null where deserialize_block throws deserialization_error
std::shared_ptr<nano::block> try_deserialize_block (nano::stream_reader &);
// Reads a block from its JSON form
// @throws boost::property_tree::ptree_error
std::shared_ptr<nano::block> deserialize_block_json (boost::property_tree::ptree const &, nano::block_uniquer * = nullptr);
// Reads a block from its JSON form, giving null where deserialize_block_json throws ptree_error
std::shared_ptr<nano::block> try_deserialize_block_json (boost::property_tree::ptree const &);
// Serialize a block prefixed with an 8-bit typecode
void serialize_block (nano::stream_writer &, nano::block const &);

void block_memory_pool_purge ();
}
