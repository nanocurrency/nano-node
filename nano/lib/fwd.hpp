#pragma once

#include <cstddef>
#include <cstdint>
#include <iosfwd>

struct uint8_char_traits;

namespace nano
{
enum class block_type : uint8_t;
enum class epoch : uint8_t;
enum class network_type : uint16_t;
enum class database_backend;
enum class work_version;

class uint128_union;
class uint256_union;
class uint512_union;
class amount;
class block_hash;
class fan;
class kdf;
class public_key;
class wallet_config;
class wallet_id;
class hash_or_account;
class link;
class root;
class raw_key;
class signature;
class qualified_root;
class account;

class background_pacer;
class block;
class block_details;
class block_visitor;
class container_info;
class duplicate_filter;
class error;
class jsonconfig;
class lmdb_config;
class keypair;
class logger;
class mutable_block_visitor;
class mutex;
class null_mutex;
class network_constants;
class object_stream;
class paced_logger;
class pacer_ticket;
class rocksdb_config;
class signature_verification;
class signature_verifier;
class stats;
class stats_config;
class thread_pool;
class thread_runner;
class tomlconfig;
class work_peer_client;
class work_pool;
class work_thresholds;

struct bootstrap_weights;
struct disk_space_info;
struct env_override;
struct limiter_result;
struct rate_limit;
struct signed_message;
struct work_peer;
struct work_request;
struct work_result;
struct work_summary;

template <std::size_t Size>
class blake2b;

template <typename Key, typename Value>
class uniquer;

template <typename E>
class enum_flags;

template <typename Mutex>
class rate_limiter_impl;
using rate_limiter = nano::rate_limiter_impl<nano::mutex>;
using rate_limiter_st = nano::rate_limiter_impl<nano::null_mutex>;

enum class node_capabilities : uint64_t;
using node_capabilities_flags = nano::enum_flags<nano::node_capabilities>;

using stream = std::basic_streambuf<uint8_t, uint8_char_traits>;

using seconds_t = uint64_t;
using millis_t = uint64_t;
}

namespace nano::rate
{
class token_bucket;
}

namespace nano::stat
{
enum class type;
enum class detail;
enum class dir;
}
