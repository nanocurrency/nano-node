#include <nano/lib/blocks.hpp>
#include <nano/lib/cli.hpp>
#include <nano/lib/config_file.hpp>
#include <nano/lib/config_template.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/logging.hpp>
#include <nano/lib/stats.hpp>
#include <nano/lib/tomlconfig.hpp>
#include <nano/node/cli.hpp>
#include <nano/node/daemonconfig.hpp>
#include <nano/node/endpoint.hpp>
#include <nano/node/inactive_node.hpp>
#include <nano/node/make_store.hpp>
#include <nano/node/migrations.hpp>
#include <nano/node/network.hpp>
#include <nano/node/node.hpp>
#include <nano/node/openclwork.hpp>
#include <nano/node/peer_blocklist.hpp>
#include <nano/node/unchecked_map.hpp>
#include <nano/node/wallet.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/secure/ledger_set_cemented.hpp>
#include <nano/store/ledger/account.hpp>
#include <nano/store/ledger/block.hpp>
#include <nano/store/ledger/confirmation_height.hpp>
#include <nano/store/ledger/final_vote.hpp>
#include <nano/store/ledger/online_weight.hpp>
#include <nano/store/ledger/peer.hpp>
#include <nano/store/ledger/pruned.hpp>
#include <nano/store/ledger/topology.hpp>
#include <nano/store/meta.hpp>

#include <boost/format.hpp>

#include <fmt/chrono.h>

namespace
{
void reset_confirmation_heights (nano::ledger_constants & constants, nano::store::ledger_store & store);
bool is_using_rocksdb (std::filesystem::path const & data_path, boost::program_options::variables_map const & vm, std::error_code & ec);
}

std::string nano::error_cli_messages::message (int ev) const
{
	switch (static_cast<nano::error_cli> (ev))
	{
		case nano::error_cli::generic:
			return "Unknown error";
		case nano::error_cli::parse_error:
			return "Could not parse command line";
		case nano::error_cli::invalid_arguments:
			return "Invalid arguments";
		case nano::error_cli::unknown_command:
			return "Unknown command";
		case nano::error_cli::database_write_error:
			return "Database write error";
		case nano::error_cli::reading_config:
			return "Config file read error";
		case nano::error_cli::ambiguous_pruning_voting_options:
			return "Flag --enable_pruning and --enable_voting in node config cannot be used together";
		case nano::error_cli::ambiguous_peering_only_options:
			return "Flag --peering_only cannot be used together with --enable_voting or --enable_pruning";
		case nano::error_cli::unsupported_database_backend:
			return "Command only works on the LMDB backend";
	}

	return "Invalid error code";
}

void nano::add_node_options (boost::program_options::options_description & description_a)
{
	// clang-format off
	description_a.add_options ()
	("initialize", "Initialize the data folder, if it is not already initialised. This command is meant to be run when the data folder is empty, to populate it with the genesis block.")
	("account_create", "Insert next deterministic key in to <wallet>")
	("account_get", "Get account number for the <key>")
	("account_key", "Get the public key for <account>")
	("vacuum", "Compact database. If data_path is missing, the database in data directory is compacted. LMDB only.")
	("snapshot", "Compact database and create snapshot, functions similar to vacuum but does not replace the existing database. LMDB only.")
	("data_path", boost::program_options::value<std::string> (), "Use the supplied path as the data directory")
	("network", boost::program_options::value<std::string> (), "Use the supplied network (live, test, beta or dev)")
	("clear_send_ids", "Remove all send IDs from the database (dangerous: not intended for production use)")
	("online_weight_clear", "Clear online weight history records")
	("peer_clear", "Clear online peers database dump")
	("unchecked_clear", "Clear unchecked blocks")
	("confirmation_height_clear", "Clear confirmation height. Requires an <account> option that can be 'all' to clear all accounts")
	("final_vote_clear", "Clear final votes")
	("migrate_database_lmdb_to_rocksdb", "Migrates LMDB database to RocksDB")
	("upgrade_database", "Upgrade the ledger database to the latest version without starting the node")
	("database_info", "Print information about the ledger database")
	("populate_topo_index", "Build the topology index for an existing ledger and enable the topo_index flag. One-off operation, may take a long time.")
	("drop_topo_index", "Drop the topology index and disable the topo_index flag. Required before enabling pruning on a ledger that has topo_index enabled.")
	("populate_extended_ledger_indices", "Build extended ledger indices for an existing ledger. One-off operation, may take a long time.")
	("drop_extended_ledger_indices", "Drop extended ledger index data and mark all extended ledger indices disabled.")
	("rollback", "Rolls back the specified block hash, effectively removing this block and all blocks following it")
	("diagnostics", "Run internal diagnostics")
	("generate_config", boost::program_options::value<std::string> (), "Write configuration to stdout, populated with defaults suitable for this system. Pass the configuration type node, rpc, log or blocklist. See also use_defaults.")
	("update_config", "Reads the current node configuration and updates it with missing keys and values and delete keys that are no longer used. Updated configuration is written to stdout.")
	("key_create", "Generates a adhoc random keypair and prints it to stdout")
	("key_expand", "Derive public key and account number from <key>")
	("wallet_add_adhoc", "Insert <key> in to <wallet>")
	("wallet_create", "Creates a new wallet and prints the ID")
	("wallet_change_seed", "Changes seed for <wallet> to <key>")
	("wallet_decrypt_unsafe", "Decrypts <wallet> using <password>, !!THIS WILL PRINT YOUR PRIVATE KEY TO STDOUT!!")
	("wallet_destroy", "Destroys <wallet> and all keys it contains")
	("wallet_import", "Imports keys in <file> using <password> in to <wallet>")
	("wallet_list", "Dumps wallet IDs and public keys")
	("wallet_remove", "Remove <account> from <wallet>")
	("wallet_representative_get", "Prints default representative for <wallet>")
	("wallet_representative_set", "Set <account> as default representative for <wallet>")
	("all", "Only valid with --final_vote_clear")
	("account", boost::program_options::value<std::string> (), "Defines <account> for other commands")
	("root", boost::program_options::value<std::string> (), "Defines <root> for other commands")
	("hash", boost::program_options::value<std::string> (), "Defines <hash> for other commands")
	("file", boost::program_options::value<std::string> (), "Defines <file> for other commands")
	("key", boost::program_options::value<std::string> (), "Defines the <key> for other commands, hex")
	("seed", boost::program_options::value<std::string> (), "Defines the <seed> for other commands, hex")
	("password", boost::program_options::value<std::string> (), "Defines <password> for other commands")
	("wallet", boost::program_options::value<std::string> (), "Defines <wallet> for other commands")
	("force", boost::program_options::value<bool>(), "Bool to force command if allowed")
	("use_defaults", "If present, the generate_config command will generate uncommented entries");
	// clang-format on
}

void nano::add_node_flag_options (boost::program_options::options_description & description_a)
{
	// clang-format off
	description_a.add_options()
		("disable_add_initial_peers", "Disable contacting the peer in the peers table at startup")
		("disable_max_peers_per_ip", "Disables the limit on the number of peer connections allowed per IP address")
		("disable_max_peers_per_subnetwork", "Disables the limit on the number of peer connections allowed per subnetwork")
		("disable_activate_successors", "Disables activate_successors in active_elections")
		("disable_elections", "Disables starting elections and block confirmation; the node only processes and pulls blocks without confirming them")
		("disable_bounded_backlog", "Disables the bounded backlog")
		("disable_backup", "Disable wallet automatic backups")
		("disable_lazy_bootstrap", "Deprecated, has no effect")
		("disable_legacy_bootstrap", "Deprecated, has no effect")
		("disable_wallet_bootstrap", "Deprecated, has no effect")
		("disable_ongoing_bootstrap", "Disable ongoing bootstrap")
		("disable_reachout", "Disable peer reachout")
		("disable_reachout_preconfigured", "Disable preconfigured peer reachout")
		("disable_rep_crawler", "Disable rep crawler")
		("disable_request_loop", "Disable request loop")
		("disable_bootstrap_listener", "Disables bootstrap processing for TCP listener (not including realtime network TCP connections)")
		("disable_providing_telemetry_metrics", "Disable using any node information in the telemetry_ack messages.")
		("disable_block_processor_unchecked_deletion", "Disable deletion of unchecked blocks after processing")
		("disable_bootstrap_bulk_pull_server", "Deprecated, has no effect")
		("disable_bootstrap_bulk_push_client", "Deprecated, has no effect")
		("disable_tcp_realtime", "Disables TCP realtime connections")
		("disable_search_pending", "Disables the periodic search for pending transactions")
		("disable_wallet_reload", "Disables the periodic reload of the wallets, which picks up those that another process added or removed")
		("disable_work_precache", "Disables generating work ahead of a wallet account's next block, work is then generated when the block is created")
		("disable_topo_index", "Initialize a fresh ledger without the topology index. Required for pruning. Has no effect on an existing ledger; use --drop_topo_index to disable on an existing ledger.")
		("enable_pruning", "Enable experimental ledger pruning. Permanently marks the ledger as pruned on first use; subsequent launches keep pruning even without this flag")
		("peering_only", "Run as a peering-only node: keep a genesis-only ledger, run no ledger subsystems, and participate only in the peer-to-peer network (peer discovery/bootstrap)")
		("enable_rpc", "Enable RPC")
		("enable_voting", "Enable voting")
		("super_rebroadcaster", "Broadcast all blocks and votes to all peers (high bandwidth usage)")
		("allow_bootstrap_peers_duplicates", "Allow multiple connections to same peer in bootstrap attempts")
		("fast_bootstrap", "Increase bootstrap speed for high end nodes with higher limits")
		("block_processor_batch_size", boost::program_options::value<std::size_t>(), "Increase block processor transaction batch write size, default 0 (limited by config block_processor_batch_max_time), 256k for fast_bootstrap")
		("block_processor_full_size", boost::program_options::value<std::size_t>(), "Increase block processor allowed blocks queue size before dropping live network packets and holding bootstrap download, default 65536, 1 million for fast_bootstrap")
		("block_processor_verification_size", boost::program_options::value<std::size_t>(), "Increase batch signature verification size in block processor, default 0 (limited by config signature_checker_threads), unlimited for fast_bootstrap")
		("vote_processor_capacity", boost::program_options::value<std::size_t>(), "Vote processor queue size before dropping votes, default 144k")
		("disable_large_votes", boost::program_options::value<bool>(), "Deprecated, has no effect")
		("skip_consistency_check", "Skip ledger consistency check on startup, this is not recommended and should only be used for testing or recovery purposes");
	// clang-format on
}

void nano::update_flags (nano::node_flags & flags_a, boost::program_options::variables_map const & vm)
{
	flags_a.disable_add_initial_peers = (vm.count ("disable_add_initial_peers") > 0);
	flags_a.disable_max_peers_per_ip = (vm.count ("disable_max_peers_per_ip") > 0);
	flags_a.disable_max_peers_per_subnetwork = (vm.count ("disable_max_peers_per_subnetwork") > 0);
	flags_a.disable_activate_successors = (vm.count ("disable_activate_successors") > 0);
	flags_a.disable_elections = (vm.count ("disable_elections") > 0);
	flags_a.disable_backup = (vm.count ("disable_backup") > 0);
	flags_a.disable_ongoing_bootstrap = (vm.count ("disable_ongoing_bootstrap") > 0);
	flags_a.disable_reachout = (vm.count ("disable_reachout") > 0);
	flags_a.disable_reachout_preconfigured = (vm.count ("disable_reachout_preconfigured") > 0);
	flags_a.disable_rep_crawler = (vm.count ("disable_rep_crawler") > 0);
	flags_a.disable_request_loop = (vm.count ("disable_request_loop") > 0);
	flags_a.disable_tcp_realtime = (vm.count ("disable_tcp_realtime") > 0);
	flags_a.disable_search_pending = (vm.count ("disable_search_pending") > 0);
	flags_a.disable_wallet_reload = (vm.count ("disable_wallet_reload") > 0);
	flags_a.disable_work_precache = (vm.count ("disable_work_precache") > 0);
	flags_a.disable_bounded_backlog = (vm.count ("disable_bounded_backlog") > 0);
	if (!flags_a.inactive_node)
	{
		flags_a.disable_bootstrap_listener = (vm.count ("disable_bootstrap_listener") > 0);
	}
	flags_a.disable_providing_telemetry_metrics = (vm.count ("disable_providing_telemetry_metrics") > 0);
	flags_a.disable_block_processor_unchecked_deletion = (vm.count ("disable_block_processor_unchecked_deletion") > 0);
	flags_a.disable_topo_index = (vm.count ("disable_topo_index") > 0);
	flags_a.enable_pruning = (vm.count ("enable_pruning") > 0);
	flags_a.peering_only = (vm.count ("peering_only") > 0);
	flags_a.enable_rpc = (vm.count ("enable_rpc") > 0);
	flags_a.enable_voting = (vm.count ("enable_voting") > 0);
	flags_a.super_rebroadcaster = (vm.count ("super_rebroadcaster") > 0);
	flags_a.allow_bootstrap_peers_duplicates = (vm.count ("allow_bootstrap_peers_duplicates") > 0);
	flags_a.fast_bootstrap = (vm.count ("fast_bootstrap") > 0);
	if (flags_a.fast_bootstrap)
	{
		flags_a.disable_block_processor_unchecked_deletion = true;
		flags_a.block_processor_batch_size = 256 * 1024;
		flags_a.block_processor_full_size = 1024 * 1024;
		flags_a.block_processor_verification_size = std::numeric_limits<std::size_t>::max ();
	}
	auto block_processor_batch_size_it = vm.find ("block_processor_batch_size");
	if (block_processor_batch_size_it != vm.end ())
	{
		flags_a.block_processor_batch_size = block_processor_batch_size_it->second.as<std::size_t> ();
	}
	auto block_processor_full_size_it = vm.find ("block_processor_full_size");
	if (block_processor_full_size_it != vm.end ())
	{
		flags_a.block_processor_full_size = block_processor_full_size_it->second.as<std::size_t> ();
	}
	auto block_processor_verification_size_it = vm.find ("block_processor_verification_size");
	if (block_processor_verification_size_it != vm.end ())
	{
		flags_a.block_processor_verification_size = block_processor_verification_size_it->second.as<std::size_t> ();
	}
	auto vote_processor_capacity_it = vm.find ("vote_processor_capacity");
	if (vote_processor_capacity_it != vm.end ())
	{
		flags_a.vote_processor_capacity = vote_processor_capacity_it->second.as<std::size_t> ();
	}
	if (vm.contains ("skip_consistency_check"))
	{
		flags_a.generate_cache.consistency_check = false;
	}
	flags_a.config_overrides = nano::config_overrides (vm);
	flags_a.rpc_config_overrides = nano::config_overrides (vm, "rpcconfig");
	if (auto it = vm.find ("runtime_info_file"); it != vm.end ())
	{
		flags_a.runtime_info_file = it->second.as<std::string> ();
	}
}

std::error_code nano::flags_config_conflicts (nano::node_flags const & flags_a, nano::node_config const & config_a)
{
	std::error_code ec;
	if (flags_a.enable_pruning && (config_a.enable_voting || flags_a.enable_voting))
	{
		ec = nano::error_cli::ambiguous_pruning_voting_options;
	}
	if (flags_a.peering_only && (config_a.enable_voting || flags_a.enable_voting || flags_a.enable_pruning))
	{
		ec = nano::error_cli::ambiguous_peering_only_options;
	}
	return ec;
}

namespace
{
void database_write_lock_error (std::error_code & ec)
{
	std::cerr << "Write database error, this cannot be run while the node is already running\n";
	ec = nano::error_cli::database_write_error;
}

void copy_database (std::filesystem::path const & data_path, boost::program_options::variables_map const & vm, std::filesystem::path const & output_path)
{
	bool needs_to_write = vm.count ("unchecked_clear") || vm.count ("clear_send_ids") || vm.count ("online_weight_clear") || vm.count ("peer_clear") || vm.count ("confirmation_height_clear") || vm.count ("final_vote_clear");

	auto node_flags = nano::inactive_node_flag_defaults ();
	node_flags.read_only = !needs_to_write;
	nano::update_flags (node_flags, vm);

	nano::inactive_node node (data_path, node_flags);

	auto & store (node.node->store);
	if (vm.count ("unchecked_clear"))
	{
		node.node->unchecked.clear ();
	}
	if (vm.count ("clear_send_ids"))
	{
		node.node->wallets.clear_send_ids ();
	}
	if (vm.count ("online_weight_clear"))
	{
		node.node->store.online_weight.clear ();
	}
	if (vm.count ("peer_clear"))
	{
		node.node->store.peer.clear ();
	}
	if (vm.count ("confirmation_height_clear"))
	{
		reset_confirmation_heights (node.node->network_params.ledger, store);
	}
	if (vm.count ("final_vote_clear"))
	{
		node.node->store.final_vote.clear ();
	}

	node.node->copy_with_compaction (output_path);
}
}

std::error_code nano::handle_node_options (boost::program_options::variables_map const & vm)
{
	std::error_code ec;
	std::filesystem::path data_path = vm.count ("data_path") ? std::filesystem::path (vm["data_path"].as<std::string> ()) : nano::working_path ();

	if (vm.count ("initialize"))
	{
		nano::logger::initialize (nano::log_config::daemon_default (), data_path, nano::config_overrides (vm));

		auto node_flags = nano::inactive_node_flag_defaults ();
		node_flags.read_only = false;
		nano::update_flags (node_flags, vm);
		nano::inactive_node node (data_path, node_flags);
	}
	else if (vm.count ("account_create"))
	{
		if (vm.count ("wallet") == 1)
		{
			nano::wallet_id wallet_id;
			if (!wallet_id.decode_hex (vm["wallet"].as<std::string> ()))
			{
				std::string password;
				if (vm.count ("password") > 0)
				{
					password = vm["password"].as<std::string> ();
				}
				auto inactive_node = nano::default_inactive_node (data_path, vm);
				auto wallet = inactive_node->node->wallets.open (wallet_id);
				if (wallet != nullptr)
				{
					if (wallet->enter_password (password))
					{
						auto pub_result = wallet->insert_deterministic ();
						if (pub_result)
						{
							std::cout << boost::str (boost::format ("Account: %1%\n") % pub_result.value ().to_account ());
						}
						else
						{
							std::cerr << "Failed to create account\n";
							ec = pub_result.error ();
						}
					}
					else
					{
						std::cerr << "Invalid password\n";
						ec = nano::error_cli::invalid_arguments;
					}
				}
				else
				{
					std::cerr << "Wallet doesn't exist\n";
					ec = nano::error_cli::invalid_arguments;
				}
			}
			else
			{
				std::cerr << "Invalid wallet id\n";
				ec = nano::error_cli::invalid_arguments;
			}
		}
		else
		{
			std::cerr << "account_create command requires one <wallet> option and optionally one <password> option\n";
			ec = nano::error_cli::invalid_arguments;
		}
	}
	else if (vm.count ("account_get") > 0)
	{
		if (vm.count ("key") == 1)
		{
			if (auto pub = nano::try_parse_public_key (vm["key"].as<std::string> ()))
			{
				std::cout << "Account: " << pub->to_account () << std::endl;
			}
			else
			{
				std::cerr << "Invalid key\n";
				ec = nano::error_cli::invalid_arguments;
			}
		}
		else
		{
			std::cerr << "account command requires one <key> option\n";
			ec = nano::error_cli::invalid_arguments;
		}
	}
	else if (vm.count ("account_key") > 0)
	{
		if (vm.count ("account") == 1)
		{
			nano::account account;
			account.decode_account (vm["account"].as<std::string> ());
			std::cout << "Hex: " << account.to_string () << std::endl;
		}
		else
		{
			std::cerr << "account_key command requires one <account> option\n";
			ec = nano::error_cli::invalid_arguments;
		}
	}
	else if (vm.count ("vacuum") > 0)
	{
		try
		{
			auto using_rocksdb = is_using_rocksdb (data_path, vm, ec);
			if (!ec && using_rocksdb)
			{
				std::cerr << "Vacuum only works on the LMDB backend" << std::endl;
				ec = nano::error_cli::unsupported_database_backend;
			}
			if (!ec)
			{
				auto const source_path = data_path / "data.ldb";
				auto const backup_path = data_path / "backup.vacuum.ldb";
				auto const vacuum_path = data_path / "vacuumed.ldb";
				std::cout << "Vacuuming database copy in " << data_path << "\n";
				std::cout << "This may take a while..." << std::endl;

				copy_database (data_path, vm, vacuum_path);

				// Note that these throw on failure
				std::cout << "Finalizing" << std::endl;
				std::filesystem::remove (backup_path);
				std::filesystem::rename (source_path, backup_path);
				std::filesystem::rename (vacuum_path, source_path);
				std::cout << "Vacuum completed" << std::endl;
			}
		}
		catch (std::filesystem::filesystem_error const & ex)
		{
			std::cerr << "Vacuum failed during a file operation: " << ex.what () << std::endl;
			ec = nano::error_cli::generic;
		}
		catch (std::exception const & ex)
		{
			std::cerr << "Vacuum failed: " << ex.what () << std::endl;
			ec = nano::error_cli::generic;
		}
		catch (...)
		{
			std::cerr << "Vacuum failed (unknown reason)" << std::endl;
			ec = nano::error_cli::generic;
		}
	}
	else if (vm.count ("snapshot"))
	{
		try
		{
			auto using_rocksdb = is_using_rocksdb (data_path, vm, ec);
			if (!ec && using_rocksdb)
			{
				std::cerr << "Snapshot only works on the LMDB backend, for RocksDB copy the rocksdb directory of a stopped node" << std::endl;
				ec = nano::error_cli::unsupported_database_backend;
			}
			if (!ec)
			{
				auto const source_path = data_path / "data.ldb";
				auto const snapshot_path = data_path / "snapshot.ldb";

				std::cout << "Database snapshot of " << source_path << " to " << snapshot_path << " in progress" << std::endl;
				std::cout << "This may take a while..." << std::endl;

				copy_database (data_path, vm, snapshot_path);
				std::cout << "Snapshot completed, This can be found at " << snapshot_path << std::endl;
			}
		}
		catch (std::filesystem::filesystem_error const & ex)
		{
			std::cerr << "Snapshot failed during a file operation: " << ex.what () << std::endl;
			ec = nano::error_cli::generic;
		}
		catch (std::exception const & ex)
		{
			std::cerr << "Snapshot failed: " << ex.what () << std::endl;
			ec = nano::error_cli::generic;
		}
		catch (...)
		{
			std::cerr << "Snapshot failed (unknown reason)" << std::endl;
			ec = nano::error_cli::generic;
		}
	}
	else if (vm.count ("migrate_database_lmdb_to_rocksdb"))
	{
		auto data_path = vm.count ("data_path") ? std::filesystem::path (vm["data_path"].as<std::string> ()) : nano::working_path ();

		nano::logger::initialize (nano::log_config::daemon_default (), data_path, nano::config_overrides (vm));

		nano::lmdb_config lmdb_config;
		nano::rocksdb_config rocksdb_config;
		{
			nano::network_params network_params{ nano::get_active_network () };
			nano::daemon_config daemon_config{ data_path, network_params };
			if (!nano::read_node_config_toml (data_path, daemon_config, nano::config_overrides (vm)))
			{
				lmdb_config = daemon_config.node.lmdb_config;
				rocksdb_config = daemon_config.node.rocksdb_config;
			}
		}

		try
		{
			nano::migrate_lmdb_to_rocksdb (data_path, lmdb_config, rocksdb_config);
		}
		catch (std::exception const & e)
		{
			nano::default_logger ().error (nano::log::type::migration, "Migration failed: {}", e.what ());
			std::cerr << "Migration failed: " << e.what () << std::endl;
			ec = nano::error_cli::generic;
		}
	}
	else if (vm.count ("upgrade_database"))
	{
		nano::logger::initialize (nano::log_config::daemon_default (), data_path, nano::config_overrides (vm));

		nano::network_params network_params{ nano::get_active_network () };
		nano::daemon_config daemon_config{ data_path, network_params };

		if (auto error = nano::read_node_config_toml (data_path, daemon_config, nano::config_overrides (vm)))
		{
			std::cerr << "Error reading config: " << error.get_message () << std::endl;
			ec = nano::error_cli::reading_config;
		}
		else
		{
			try
			{
				auto & logger = nano::default_logger ();
				nano::stats stats{ logger };
				auto store = nano::make_store (logger, stats, data_path, network_params.ledger, false, true, daemon_config.node);
				std::cout << "Database upgrade completed successfully" << std::endl;
				std::cout << "Database version: " << store->get_version () << " (" << store->get_vendor () << ")" << std::endl;
			}
			catch (std::exception const & e)
			{
				std::cerr << "Database upgrade failed: " << e.what () << std::endl;
				ec = nano::error_cli::generic;
			}
		}
	}
	else if (vm.count ("database_info"))
	{
		nano::network_params network_params{ nano::get_active_network () };
		nano::daemon_config daemon_config{ data_path, network_params };

		if (auto error = nano::read_node_config_toml (data_path, daemon_config, nano::config_overrides (vm)))
		{
			std::cerr << "Error reading config: " << error.get_message () << std::endl;
			ec = nano::error_cli::reading_config;
		}
		else
		{
			try
			{
				auto & logger = nano::default_logger ();
				nano::stats stats{ logger };

				// Build the raw backend first and peek at the schema version.
				// This avoids triggering ledger upgrade, so we can inspect outdated ledgers without modifying them.
				auto backend = nano::make_backend (logger, data_path, /* add_db_postfix */ true, daemon_config.node);
				auto meta = backend->fetch_meta ();

				if (!meta)
				{
					std::cout << "Path:             " << backend->get_database_path () << std::endl;
					std::cout << "Backend:          " << backend->get_vendor () << std::endl;
					std::cout << "No ledger found" << std::endl;
				}
				else if (meta->version != nano::store::ledger_store::version_current)
				{
					std::cout << "Path:             " << backend->get_database_path () << std::endl;
					std::cout << "Backend:          " << backend->get_vendor () << std::endl;
					std::cout << "Version:          " << meta->version << std::endl;
					std::cout << std::endl;
					std::cout << "Note: ledger schema is outdated. Run --upgrade_database to upgrade. Flags and counts are not displayed for outdated schemas." << std::endl;
				}
				else
				{
					std::cout << "Loading ledger store for database info: " << backend->get_database_path () << " (" << backend->get_vendor () << ")" << std::endl;

					// Schema is current; safe to wrap in ledger_store and read flags/counts
					nano::store::ledger_store_params params;
					nano::store::ledger_store store{ std::move (backend), nano::store::open_mode::read_only, stats, logger, params };

					auto txn = store.tx_begin_read ();

					bool const pruning = store.meta.get_flag (txn, nano::store::meta_key::pruning_enabled);
					bool const topo_index = store.meta.get_flag (txn, nano::store::meta_key::topo_index_enabled);
					bool const account_delegator_by_weight_index = store.meta.get_flag (txn, nano::store::meta_key::account_delegator_by_weight_index_enabled);
					bool const account_receivable_by_amount_index = store.meta.get_flag (txn, nano::store::meta_key::account_receivable_by_amount_index_enabled);
					bool const receive_block_by_send_block_index = store.meta.get_flag (txn, nano::store::meta_key::receive_block_by_send_block_index_enabled);
					bool const account_block_by_height_index = store.meta.get_flag (txn, nano::store::meta_key::account_block_by_height_index_enabled);

					std::cout << "Path:             " << store.get_database_path () << std::endl;
					std::cout << "Backend:          " << store.get_vendor () << std::endl;
					std::cout << "Version:          " << store.get_version () << std::endl;

					// On a freshly initialized ledger this equals the ledger initialization time;
					// On an existing ledger it advances each time a block on the genesis account is processed.
					if (auto genesis_info = store.account.get (txn, network_params.ledger.genesis->account ()))
					{
						std::cout << "Genesis:          " << fmt::format ("{:%Y-%m-%d %H:%M:%S} UTC", fmt::gmtime (static_cast<std::time_t> (genesis_info->modified))) << " (" << genesis_info->modified << ")" << std::endl;
					}

					std::cout << "Flags:" << std::endl;
					std::cout << "  pruning:                            " << (pruning ? "enabled" : "disabled") << std::endl;
					std::cout << "  topo_index:                         " << (topo_index ? "enabled" : "disabled") << std::endl;
					std::cout << "  account_delegator_by_weight_index:  " << (account_delegator_by_weight_index ? "enabled" : "disabled") << std::endl;
					std::cout << "  account_receivable_by_amount_index: " << (account_receivable_by_amount_index ? "enabled" : "disabled") << std::endl;
					std::cout << "  receive_block_by_send_block_index:  " << (receive_block_by_send_block_index ? "enabled" : "disabled") << std::endl;
					std::cout << "  account_block_by_height_index:      " << (account_block_by_height_index ? "enabled" : "disabled") << std::endl;
					std::cout << "Counts:" << std::endl;
					std::cout << "  blocks:         " << store.block.count (txn) << std::endl;
					std::cout << "  accounts:       " << store.account.count (txn) << std::endl;
					std::cout << "  pruned:         " << store.pruned.count (txn) << std::endl;
				}
			}
			catch (std::exception const & e)
			{
				std::cerr << "Failed to read database info: " << e.what () << std::endl;
				ec = nano::error_cli::generic;
			}
		}
	}
	else if (vm.count ("populate_topo_index"))
	{
		nano::logger::initialize (nano::log_config::daemon_default (), data_path, nano::config_overrides (vm));

		nano::network_params network_params{ nano::get_active_network () };
		nano::daemon_config daemon_config{ data_path, network_params };

		if (auto error = nano::read_node_config_toml (data_path, daemon_config, nano::config_overrides (vm)))
		{
			std::cerr << "Error reading config: " << error.get_message () << std::endl;
			ec = nano::error_cli::reading_config;
		}
		else
		{
			try
			{
				auto & logger = nano::default_logger ();
				nano::stats stats{ logger };
				auto store = nano::make_store (logger, stats, data_path, network_params.ledger, false, true, daemon_config.node);
				nano::ledger ledger{ *store, network_params, stats, logger };

				if (ledger.flags.topo_index)
				{
					std::cout << "Topology index is already populated" << std::endl;
				}
				else
				{
					ledger.populate_topo_index ();
					std::cout << "Topology index populated" << std::endl;
				}
			}
			catch (std::exception const & e)
			{
				std::cerr << "Failed to populate topology index: " << e.what () << std::endl;
				ec = nano::error_cli::generic;
			}
		}
	}
	else if (vm.count ("drop_topo_index"))
	{
		nano::logger::initialize (nano::log_config::daemon_default (), data_path, nano::config_overrides (vm));

		nano::network_params network_params{ nano::get_active_network () };
		nano::daemon_config daemon_config{ data_path, network_params };

		if (auto error = nano::read_node_config_toml (data_path, daemon_config, nano::config_overrides (vm)))
		{
			std::cerr << "Error reading config: " << error.get_message () << std::endl;
			ec = nano::error_cli::reading_config;
		}
		else
		{
			try
			{
				auto & logger = nano::default_logger ();
				nano::stats stats{ logger };
				auto store = nano::make_store (logger, stats, data_path, network_params.ledger, false, true, daemon_config.node);
				// Skip cache generation and load-time consistency checks so a corrupted store can still be recovered
				nano::ledger ledger{ *store, network_params, stats, logger, nano::ledger_options{ .generate_cache = nano::generate_cache_flags::all_disabled () } };

				if (!ledger.flags.topo_index)
				{
					std::cout << "Topology index is not enabled" << std::endl;
				}
				else
				{
					ledger.drop_topo_index ();
					std::cout << "Topology index dropped" << std::endl;
				}
			}
			catch (std::exception const & e)
			{
				std::cerr << "Failed to drop topology index: " << e.what () << std::endl;
				ec = nano::error_cli::generic;
			}
		}
	}
	else if (vm.count ("populate_extended_ledger_indices"))
	{
		nano::logger::initialize (nano::log_config::daemon_default (), data_path, nano::config_overrides (vm));

		nano::network_params network_params{ nano::get_active_network () };
		nano::daemon_config daemon_config{ data_path, network_params };

		if (auto error = nano::read_node_config_toml (data_path, daemon_config, nano::config_overrides (vm)))
		{
			std::cerr << "Error reading config: " << error.get_message () << std::endl;
			ec = nano::error_cli::reading_config;
		}
		else
		{
			try
			{
				auto & logger = nano::default_logger ();
				nano::stats stats{ logger };
				auto store = nano::make_store (logger, stats, data_path, network_params.ledger, false, true, daemon_config.node);
				nano::ledger ledger{ *store, network_params, stats, logger };

				if (!ledger.flags.all_extended_ledger_indices_enabled ())
				{
					ledger.populate_extended_ledger_indices ();
					std::cout << "Extended ledger indices populated" << std::endl;
				}
				else
				{
					std::cout << "Extended ledger indices are already populated" << std::endl;
				}
			}
			catch (std::exception const & e)
			{
				std::cerr << "Failed to populate extended ledger indices: " << e.what () << std::endl;
				ec = nano::error_cli::generic;
			}
		}
	}
	else if (vm.count ("drop_extended_ledger_indices"))
	{
		nano::logger::initialize (nano::log_config::daemon_default (), data_path, nano::config_overrides (vm));

		nano::network_params network_params{ nano::get_active_network () };
		nano::daemon_config daemon_config{ data_path, network_params };

		if (auto error = nano::read_node_config_toml (data_path, daemon_config, nano::config_overrides (vm)))
		{
			std::cerr << "Error reading config: " << error.get_message () << std::endl;
			ec = nano::error_cli::reading_config;
		}
		else
		{
			try
			{
				auto & logger = nano::default_logger ();
				nano::stats stats{ logger };
				auto store = nano::make_store (logger, stats, data_path, network_params.ledger, false, true, daemon_config.node);
				// Skip cache generation and load-time consistency checks so corrupted index state can still be dropped
				nano::ledger ledger{ *store, network_params, stats, logger, nano::ledger_options{ .generate_cache = nano::generate_cache_flags::all_disabled () } };

				if (ledger.flags.any_extended_ledger_index_enabled ())
				{
					ledger.drop_extended_ledger_indices ();
					std::cout << "Extended ledger indices dropped" << std::endl;
				}
				else
				{
					std::cout << "Extended ledger indices are not enabled" << std::endl;
				}
			}
			catch (std::exception const & e)
			{
				std::cerr << "Failed to drop extended ledger indices: " << e.what () << std::endl;
				ec = nano::error_cli::generic;
			}
		}
	}
	else if (vm.count ("rollback"))
	{
		if (vm.count ("hash") == 1)
		{
			nano::block_hash block_hash;
			if (!block_hash.decode_hex (vm["hash"].as<std::string> ()))
			{
				std::filesystem::path data_path = vm.count ("data_path") ? std::filesystem::path (vm["data_path"].as<std::string> ()) : nano::working_path ();
				auto node_flags = nano::inactive_node_flag_defaults ();
				node_flags.read_only = false;
				nano::update_flags (node_flags, vm);

				try
				{
					nano::inactive_node node (data_path, node_flags);
					auto transaction (node.node->ledger.tx_begin_write ());
					auto block = node.node->ledger.any.block_get (transaction, block_hash);
					if (block != nullptr)
					{
						if (!node.node->ledger.cemented.block_exists (transaction, block_hash))
						{
							std::cout << "Rolling back " << block_hash.to_string () << " ..." << std::endl;

							std::deque<std::shared_ptr<nano::block>> rollback_list;
							bool error = node.node->ledger.rollback (transaction, block_hash, rollback_list);
							if (!error)
							{
								std::cout << "Block rollback complete" << std::endl;
								std::cout << "Rolled back " << rollback_list.size () << " dependent blocks" << std::endl;
							}
							else
							{
								std::cerr << "Error rolling back block, rolled back " << rollback_list.size () << " dependents" << std::endl;
								ec = nano::error_cli::generic;
							}
						}
						else
						{
							std::cerr << "Cannot rollback cemented block" << std::endl;
							ec = nano::error_cli::invalid_arguments;
						}
					}
					else
					{
						std::cerr << "Block not found in ledger" << std::endl;
						ec = nano::error_cli::invalid_arguments;
					}
				}
				catch (std::exception const &)
				{
					database_write_lock_error (ec);
				}
			}
			else
			{
				std::cerr << "Invalid block hash" << std::endl;
				ec = nano::error_cli::invalid_arguments;
			}
		}
		else
		{
			std::cerr << "rollback command requires one <hash> option\n";
			ec = nano::error_cli::invalid_arguments;
		}
	}
	else if (vm.count ("unchecked_clear"))
	{
		std::filesystem::path data_path = vm.count ("data_path") ? std::filesystem::path (vm["data_path"].as<std::string> ()) : nano::working_path ();
		auto node_flags = nano::inactive_node_flag_defaults ();
		node_flags.read_only = false;
		nano::update_flags (node_flags, vm);
		try
		{
			nano::inactive_node node (data_path, node_flags);
			auto transaction (node.node->store.tx_begin_write ());
			node.node->unchecked.clear ();
			std::cout << "Unchecked blocks deleted" << std::endl;
		}
		catch (std::exception const &)
		{
			database_write_lock_error (ec);
		}
	}
	else if (vm.count ("clear_send_ids"))
	{
		std::filesystem::path data_path = vm.count ("data_path") ? std::filesystem::path (vm["data_path"].as<std::string> ()) : nano::working_path ();
		auto node_flags = nano::inactive_node_flag_defaults ();
		node_flags.read_only = false;
		nano::update_flags (node_flags, vm);
		try
		{
			nano::inactive_node node (data_path, node_flags);
			node.node->wallets.clear_send_ids ();
			std::cout << "Send IDs deleted" << std::endl;
		}
		catch (std::exception const &)
		{
			database_write_lock_error (ec);
		}
	}
	else if (vm.count ("online_weight_clear"))
	{
		std::filesystem::path data_path = vm.count ("data_path") ? std::filesystem::path (vm["data_path"].as<std::string> ()) : nano::working_path ();
		auto node_flags = nano::inactive_node_flag_defaults ();
		node_flags.read_only = false;
		nano::update_flags (node_flags, vm);
		try
		{
			nano::inactive_node node (data_path, node_flags);
			node.node->store.online_weight.clear ();
			std::cout << "Online weight records are removed" << std::endl;
		}
		catch (std::exception const &)
		{
			database_write_lock_error (ec);
		}
	}
	else if (vm.count ("peer_clear"))
	{
		std::filesystem::path data_path = vm.count ("data_path") ? std::filesystem::path (vm["data_path"].as<std::string> ()) : nano::working_path ();
		auto node_flags = nano::inactive_node_flag_defaults ();
		node_flags.read_only = false;
		nano::update_flags (node_flags, vm);
		try
		{
			nano::inactive_node node (data_path, node_flags);
			node.node->store.peer.clear ();
			std::cout << "Database peers are removed" << std::endl;
		}
		catch (std::exception const &)
		{
			database_write_lock_error (ec);
		}
	}
	else if (vm.count ("confirmation_height_clear"))
	{
		std::filesystem::path data_path = vm.count ("data_path") ? std::filesystem::path (vm["data_path"].as<std::string> ()) : nano::working_path ();
		auto node_flags = nano::inactive_node_flag_defaults ();
		node_flags.read_only = false;
		nano::update_flags (node_flags, vm);
		try
		{
			nano::inactive_node node (data_path, node_flags);
			if (vm.count ("account") == 1)
			{
				auto account_str = vm["account"].as<std::string> ();
				nano::account account;
				if (!account.decode_account (account_str))
				{
					if (auto const confirmation_height_info = node.node->store.confirmation_height.get (node.node->store.tx_begin_read (), account))
					{
						auto transaction (node.node->store.tx_begin_write ());
						auto conf_height_reset_num = 0;
						if (account == node.node->network_params.ledger.genesis->account ())
						{
							conf_height_reset_num = 1;
							node.node->store.confirmation_height.put (transaction, account, { confirmation_height_info.value ().height, node.node->network_params.ledger.genesis->hash () });
						}
						else
						{
							node.node->store.confirmation_height.del (transaction, account);
						}

						std::cout << "Confirmation height of account " << account_str << " is set to " << conf_height_reset_num << std::endl;
					}
					else
					{
						std::cerr << "Could not find account" << std::endl;
						ec = nano::error_cli::generic;
					}
				}
				else if (account_str == "all")
				{
					reset_confirmation_heights (node.node->network_params.ledger, node.node->store);
					std::cout << "Confirmation heights of all accounts (except genesis which is set to 1) are set to 0" << std::endl;
				}
				else
				{
					std::cerr << "Specify either valid account id or 'all'\n";
					ec = nano::error_cli::invalid_arguments;
				}
			}
			else
			{
				std::cerr << "confirmation_height_clear command requires one <account> option that may contain an account or the value 'all'\n";
				ec = nano::error_cli::invalid_arguments;
			}
		}
		catch (std::exception const &)
		{
			database_write_lock_error (ec);
		}
	}
	else if (vm.count ("final_vote_clear"))
	{
		std::filesystem::path data_path = vm.count ("data_path") ? std::filesystem::path (vm["data_path"].as<std::string> ()) : nano::working_path ();
		auto node_flags = nano::inactive_node_flag_defaults ();
		node_flags.read_only = false;
		nano::update_flags (node_flags, vm);
		try
		{
			nano::inactive_node node (data_path, node_flags);
			if (auto root_it = vm.find ("root"); root_it != vm.cend ())
			{
				auto root_str = root_it->second.as<std::string> ();
				auto transaction (node.node->store.tx_begin_write ());
				nano::qualified_root root;
				if (!root.decode_hex (root_str))
				{
					node.node->store.final_vote.del (transaction, root);
					std::cout << "Successfully cleared final votes" << std::endl;
				}
				else
				{
					std::cerr << "Invalid root" << std::endl;
					ec = nano::error_cli::invalid_arguments;
				}
			}
			else if (vm.count ("all"))
			{
				node.node->store.final_vote.clear ();
				std::cout << "All final votes are cleared" << std::endl;
			}
			else
			{
				std::cerr << "Either specify a single --root to clear or --all to clear all final votes (not recommended)" << std::endl;
				ec = nano::error_cli::invalid_arguments;
			}
		}
		catch (std::exception const &)
		{
			database_write_lock_error (ec);
		}
	}
	else if (vm.count ("generate_config"))
	{
		auto type = vm["generate_config"].as<std::string> ();
		nano::tomlconfig toml;
		std::string_view filename;
		if (type == "node")
		{
			filename = nano::node_config_filename;
			nano::network_params network_params{ nano::get_active_network () };
			nano::daemon_config config{ data_path, network_params };
			// set the peering port to the default value so that it is printed in the example toml file
			config.node.peering_port = network_params.network.default_node_port;
			config.serialize_toml (toml);
		}
		else if (type == "rpc")
		{
			filename = nano::rpc_config_filename;
			nano::network_params network_params{ nano::get_active_network () };
			nano::rpc_config config{ network_params.network };
			config.serialize_toml (toml);
		}
		else if (type == "log")
		{
			filename = nano::log_config_filename;
			nano::log_config config = nano::log_config::sample_config ();
			config.serialize_toml (toml);
		}
		else if (type == "blocklist")
		{
			filename = nano::peer_blocklist_filename;
			nano::peer_blocklist_config config;
			config.serialize_toml (toml);
		}
		else
		{
			std::cerr << "Invalid configuration type " << type << ". Must be node, rpc, log or blocklist." << std::endl;
			ec = nano::error_cli::invalid_arguments;
		}

		if (!filename.empty ())
		{
			std::cout << "# This is an example configuration file for Nano. Visit https://docs.nano.org/running-a-node/configuration/ for more information.\n#\n"
					  << "# Fields may need to be defined in the context of a [category] above them.\n"
					  << "# The desired configuration changes should be placed in " << filename << " in the node data path.\n"
					  << "# To change a value from its default, uncomment (erasing #) the corresponding field.\n"
					  << "# It is not recommended to uncomment every field, as the default value for important fields may change in the future. Only change what you need.\n"
					  << "# Additional information for notable configuration options is available in https://docs.nano.org/running-a-node/configuration/#notable-configuration-options\n";

			std::cout << nano::render_config_template (toml, /* comment_values */ vm.count ("use_defaults") == 0) << std::endl;
		}
	}
	else if (vm.count ("update_config"))
	{
		nano::network_params network_params{ nano::get_active_network () };
		nano::daemon_config default_config{ data_path, network_params };
		nano::daemon_config current_config{ data_path, network_params };

		// Environment variables and command line overrides are deliberately left out so that the printed config reflects the file only
		auto error = nano::read_config_file (current_config, nano::node_config_filename, data_path);
		if (error)
		{
			std::cerr << "Could not read existing config file: " << error.get_message () << std::endl;
			ec = nano::error_cli::reading_config;
		}
		else
		{
			nano::tomlconfig current_toml;
			nano::tomlconfig default_toml;
			current_config.serialize_toml (current_toml);
			default_config.serialize_toml (default_toml);

			std::cout << nano::render_config_update (current_toml, default_toml);
		}
	}
	else if (vm.count ("diagnostics"))
	{
		auto inactive_node = nano::default_inactive_node (data_path, vm);
		std::cout << "Testing hash function" << std::endl;
		nano::raw_key key;
		key.clear ();
		nano::send_block send (0, 0, 0, key, 0, 0);
		std::cout << "Testing key derivation function" << std::endl;
		nano::raw_key junk1;
		junk1.clear ();
		nano::uint256_union junk2 (0);
		nano::kdf kdf{ inactive_node->node->config.network_params.kdf_work };
		kdf.phs (junk1, "", junk2);
		std::cout << "Testing time retrieval latency... " << std::flush;
		nano::timer<std::chrono::nanoseconds> timer (nano::timer_state::started);
		auto const iters = 2'000'000;
		for (auto i (0); i < iters; ++i)
		{
			(void)std::chrono::steady_clock::now ();
		}
		std::cout << timer.stop ().count () / iters << " " << timer.unit () << std::endl;
		std::cout << "Dumping OpenCL information" << std::endl;
		nano::opencl_environment environment;
		if (nano::opencl_loaded)
		{
			environment.dump (std::cout);
			std::stringstream stream;
			environment.dump (stream);
			std::cout << stream.str () << std::endl;
		}
		else
		{
			std::cerr << "Error initializing OpenCL" << std::endl;
		}
	}
	else if (vm.count ("key_create"))
	{
		nano::keypair pair;
		std::cout << "Private: " << pair.prv.to_string () << std::endl
				  << "Public: " << pair.pub.to_string () << std::endl
				  << "Account: " << pair.pub.to_account () << std::endl;
	}
	else if (vm.count ("key_expand"))
	{
		if (vm.count ("key") == 1)
		{
			if (auto prv = nano::try_parse_raw_key (vm["key"].as<std::string> ()))
			{
				nano::public_key pub (nano::pub_key (*prv));
				std::cout << "Private: " << prv->to_string () << std::endl
						  << "Public: " << pub.to_string () << std::endl
						  << "Account: " << pub.to_account () << std::endl;
			}
			else
			{
				std::cerr << "Invalid key\n";
				ec = nano::error_cli::invalid_arguments;
			}
		}
		else
		{
			std::cerr << "key_expand command requires one <key> option\n";
			ec = nano::error_cli::invalid_arguments;
		}
	}
	else if (vm.count ("wallet_add_adhoc"))
	{
		if (vm.count ("wallet") == 1 && vm.count ("key") == 1)
		{
			nano::wallet_id wallet_id;
			if (!wallet_id.decode_hex (vm["wallet"].as<std::string> ()))
			{
				std::string password;
				if (vm.count ("password") > 0)
				{
					password = vm["password"].as<std::string> ();
				}
				auto inactive_node = nano::default_inactive_node (data_path, vm);
				auto wallet = inactive_node->node->wallets.open (wallet_id);
				if (wallet != nullptr)
				{
					if (wallet->enter_password (password))
					{
						if (auto key = nano::try_parse_raw_key (vm["key"].as<std::string> ()))
						{
							auto result = wallet->insert_adhoc (*key);
							if (!result)
							{
								std::cerr << "Failed to add key\n";
								ec = result.error ();
							}
						}
						else
						{
							std::cerr << "Invalid key\n";
							ec = nano::error_cli::invalid_arguments;
						}
					}
					else
					{
						std::cerr << "Invalid password\n";
						ec = nano::error_cli::invalid_arguments;
					}
				}
				else
				{
					std::cerr << "Wallet doesn't exist\n";
					ec = nano::error_cli::invalid_arguments;
				}
			}
			else
			{
				std::cerr << "Invalid wallet id\n";
				ec = nano::error_cli::invalid_arguments;
			}
		}
		else
		{
			std::cerr << "wallet_add command requires one <wallet> option and one <key> option and optionally one <password> option\n";
			ec = nano::error_cli::invalid_arguments;
		}
	}
	else if (vm.count ("wallet_change_seed"))
	{
		if (vm.count ("wallet") == 1 && (vm.count ("seed") == 1 || vm.count ("key") == 1))
		{
			nano::wallet_id wallet_id;
			if (!wallet_id.decode_hex (vm["wallet"].as<std::string> ()))
			{
				std::string password;
				if (vm.count ("password") > 0)
				{
					password = vm["password"].as<std::string> ();
				}
				auto inactive_node = nano::default_inactive_node (data_path, vm);
				auto wallet (inactive_node->node->wallets.open (wallet_id));
				if (wallet != nullptr)
				{
					if (wallet->enter_password (password))
					{
						std::optional<nano::raw_key> seed;
						if (vm.count ("seed"))
						{
							seed = nano::try_parse_raw_key (vm["seed"].as<std::string> ());
							if (!seed)
							{
								std::cerr << "Invalid seed\n";
								ec = nano::error_cli::invalid_arguments;
							}
						}
						else
						{
							seed = nano::try_parse_raw_key (vm["key"].as<std::string> ());
							if (!seed)
							{
								std::cerr << "Invalid key seed\n";
								ec = nano::error_cli::invalid_arguments;
							}
						}
						if (!ec)
						{
							std::cout << "Changing seed and caching work. Please wait..." << std::endl;
							if (!wallet->change_seed (*seed))
							{
								std::cerr << "Wallet is locked\n";
								ec = nano::error_cli::invalid_arguments;
							}
						}
					}
					else
					{
						std::cerr << "Invalid password\n";
						ec = nano::error_cli::invalid_arguments;
					}
				}
				else
				{
					std::cerr << "Wallet doesn't exist\n";
					ec = nano::error_cli::invalid_arguments;
				}
			}
			else
			{
				std::cerr << "Invalid wallet id\n";
				ec = nano::error_cli::invalid_arguments;
			}
		}
		else
		{
			std::cerr << "wallet_change_seed command requires one <wallet> option and one <seed> option and optionally one <password> option\n";
			ec = nano::error_cli::invalid_arguments;
		}
	}
	else if (vm.count ("wallet_create"))
	{
		std::optional<nano::raw_key> seed_key;
		if (vm.count ("seed") == 1)
		{
			seed_key = nano::try_parse_raw_key (vm["seed"].as<std::string> ());
			if (!seed_key)
			{
				std::cerr << "Invalid seed\n";
				ec = nano::error_cli::invalid_arguments;
			}
		}
		else if (vm.count ("seed") > 1)
		{
			std::cerr << "wallet_create command allows one optional <seed> parameter\n";
			ec = nano::error_cli::invalid_arguments;
		}
		else if (vm.count ("key") == 1)
		{
			seed_key = nano::try_parse_raw_key (vm["key"].as<std::string> ());
			if (!seed_key)
			{
				std::cerr << "Invalid seed key\n";
				ec = nano::error_cli::invalid_arguments;
			}
		}
		else if (vm.count ("key") > 1)
		{
			std::cerr << "wallet_create command allows one optional <key> seed parameter\n";
			ec = nano::error_cli::invalid_arguments;
		}
		if (!ec)
		{
			auto inactive_node = nano::default_inactive_node (data_path, vm);
			auto wallet_key = nano::random_wallet_id ();
			auto const created = inactive_node->node->wallets.create (wallet_key);
			if (created)
			{
				auto const & wallet = created.value ();
				if (vm.count ("password") > 0)
				{
					std::string password (vm["password"].as<std::string> ());
					auto const changed = wallet->rekey (password);
					if (!changed)
					{
						std::cerr << "Password change error\n";
						ec = nano::error_cli::invalid_arguments;
					}
				}
				if (seed_key)
				{
					if (!wallet->change_seed (*seed_key))
					{
						std::cerr << "Wallet is locked\n";
						ec = nano::error_cli::invalid_arguments;
					}
				}
				std::cout << wallet_key.to_string () << std::endl;
			}
			else
			{
				std::cerr << make_error_code (created.error ()).message () << "\n";
				ec = created.error ();
			}
		}
	}
	else if (vm.count ("wallet_decrypt_unsafe"))
	{
		if (vm.count ("wallet") == 1)
		{
			std::string password;
			if (vm.count ("password") == 1)
			{
				password = vm["password"].as<std::string> ();
			}
			nano::wallet_id wallet_id;
			if (!wallet_id.decode_hex (vm["wallet"].as<std::string> ()))
			{
				auto inactive_node = nano::default_inactive_node (data_path, vm);
				auto node = inactive_node->node;
				auto existing (node->wallets.open (wallet_id));
				if (existing != nullptr)
				{
					if (existing->enter_password (password))
					{
						auto seed_result = existing->get_seed ();
						if (seed_result)
						{
							std::cout << boost::str (boost::format ("Seed: %1%\n") % seed_result.value ().to_string ());
							for (auto const & account : existing->accounts ())
							{
								auto key_result = existing->fetch_prv (account);
								if (key_result)
								{
									std::cout << boost::str (boost::format ("Pub: %1% Prv: %2%\n") % account.to_account () % key_result.value ().to_string ());
									if (nano::pub_key (key_result.value ()) != account)
									{
										std::cerr << boost::str (boost::format ("Invalid private key %1%\n") % key_result.value ().to_string ());
										ec = nano::error_cli::generic;
									}
								}
								else if (key_result.error () == nano::error_wallet::account_watch_only)
								{
									// A watched account has no key to print, which is no failure
									std::cout << boost::str (boost::format ("Pub: %1% (watch-only)\n") % account.to_account ());
								}
								else
								{
									std::cerr << boost::str (boost::format ("Unable to fetch private key for account %1% (%2%)\n") % account.to_account () % key_result.error ());
									ec = key_result.error ();
								}
							}
						}
						else
						{
							std::cerr << boost::str (boost::format ("Unable to retrieve seed: %1%\n") % seed_result.error ());
							ec = seed_result.error ();
						}
					}
					else
					{
						std::cerr << "Invalid password\n";
						ec = nano::error_cli::invalid_arguments;
					}
				}
				else
				{
					std::cerr << "Wallet doesn't exist\n";
					ec = nano::error_cli::invalid_arguments;
				}
			}
			else
			{
				std::cerr << "Invalid wallet id\n";
				ec = nano::error_cli::invalid_arguments;
			}
		}
		else
		{
			std::cerr << "wallet_decrypt_unsafe requires one <wallet> option\n";
			ec = nano::error_cli::invalid_arguments;
		}
	}
	else if (vm.count ("wallet_destroy"))
	{
		if (vm.count ("wallet") == 1)
		{
			nano::wallet_id wallet_id;
			if (!wallet_id.decode_hex (vm["wallet"].as<std::string> ()))
			{
				auto inactive_node = nano::default_inactive_node (data_path, vm);
				auto node = inactive_node->node;
				if (!node->wallets.destroy (wallet_id))
				{
					std::cerr << "Wallet doesn't exist\n";
					ec = nano::error_cli::invalid_arguments;
				}
			}
			else
			{
				std::cerr << "Invalid wallet id\n";
				ec = nano::error_cli::invalid_arguments;
			}
		}
		else
		{
			std::cerr << "wallet_destroy requires one <wallet> option\n";
			ec = nano::error_cli::invalid_arguments;
		}
	}
	else if (vm.count ("wallet_import"))
	{
		if (vm.count ("file") == 1)
		{
			std::string filename (vm["file"].as<std::string> ());
			std::ifstream stream;
			stream.open (filename.c_str ());
			if (!stream.fail ())
			{
				std::stringstream contents;
				contents << stream.rdbuf ();
				std::string password;
				if (vm.count ("password") == 1)
				{
					password = vm["password"].as<std::string> ();
				}
				bool forced (false);
				if (vm.count ("force") == 1)
				{
					forced = vm["force"].as<bool> ();
				}
				if (vm.count ("wallet") == 1)
				{
					nano::wallet_id wallet_id;
					if (!wallet_id.decode_hex (vm["wallet"].as<std::string> ()))
					{
						auto inactive_node = nano::default_inactive_node (data_path, vm);
						auto node = inactive_node->node;
						auto existing (node->wallets.open (wallet_id));
						if (existing != nullptr)
						{
							bool valid (!existing->is_locked ());
							if (!valid)
							{
								valid = existing->enter_password (password).has_value ();
							}
							if (valid)
							{
								auto const imported = existing->import (contents.str (), password);
								if (imported)
								{
									std::cout << "Import completed\n";
								}
								else
								{
									std::cerr << make_error_code (imported.error ()).message () << "\n";
									ec = imported.error ();
								}
							}
							else
							{
								std::cerr << boost::str (boost::format ("Invalid password for wallet %1%\nNew wallet should have empty (default) password or passwords for new wallet & json file should match\n") % wallet_id.to_string ());
								ec = nano::error_cli::invalid_arguments;
							}
						}
						else
						{
							if (!forced)
							{
								std::cerr << "Wallet doesn't exist\n";
								ec = nano::error_cli::invalid_arguments;
							}
							else
							{
								auto const created = node->wallets.create_from_json (wallet_id, contents.str ());
								if (!created)
								{
									std::cerr << make_error_code (created.error ()).message () << "\n";
									ec = created.error ();
								}
								else
								{
									std::cout << "Import completed\n";
								}
							}
						}
					}
					else
					{
						std::cerr << "Invalid wallet id\n";
						ec = nano::error_cli::invalid_arguments;
					}
				}
				else
				{
					std::cerr << "wallet_import requires one <wallet> option\n";
					ec = nano::error_cli::invalid_arguments;
				}
			}
			else
			{
				std::cerr << "Unable to open <file>\n";
				ec = nano::error_cli::invalid_arguments;
			}
		}
		else
		{
			std::cerr << "wallet_import requires one <file> option\n";
			ec = nano::error_cli::invalid_arguments;
		}
	}
	else if (vm.count ("wallet_list"))
	{
		auto inactive_node = nano::default_inactive_node (data_path, vm);
		auto node = inactive_node->node;
		for (auto const & [id, wallet] : node->wallets.all_wallets ())
		{
			std::cout << boost::str (boost::format ("Wallet ID: %1%\n") % id.to_string ());
			for (auto const & account : wallet->accounts ())
			{
				std::cout << account.to_account () << '\n';
			}
		}
	}
	else if (vm.count ("wallet_remove"))
	{
		if (vm.count ("wallet") == 1 && vm.count ("account") == 1)
		{
			auto inactive_node = nano::default_inactive_node (data_path, vm);
			auto node = inactive_node->node;
			nano::wallet_id wallet_id;
			if (!wallet_id.decode_hex (vm["wallet"].as<std::string> ()))
			{
				auto wallet (node->wallets.open (wallet_id));
				if (wallet != nullptr)
				{
					std::string password;
					if (vm.count ("password") > 0)
					{
						password = vm["password"].as<std::string> ();
					}
					nano::account account_id;
					if (!account_id.decode_account (vm["account"].as<std::string> ()))
					{
						if (wallet->enter_password (password))
						{
							auto const removed = wallet->remove_account (account_id);
							if (!removed)
							{
								std::cerr << make_error_code (removed.error ()).message () << "\n";
								ec = nano::error_cli::invalid_arguments;
							}
						}
						else
						{
							std::cerr << "Invalid password\n";
							ec = nano::error_cli::invalid_arguments;
						}
					}
					else
					{
						std::cerr << "Invalid account id\n";
						ec = nano::error_cli::invalid_arguments;
					}
				}
				else
				{
					std::cerr << "Wallet not found\n";
					ec = nano::error_cli::invalid_arguments;
				}
			}
			else
			{
				std::cerr << "Invalid wallet id\n";
				ec = nano::error_cli::invalid_arguments;
			}
		}
		else
		{
			std::cerr << "wallet_remove command requires one <wallet> and one <account> option\n";
			ec = nano::error_cli::invalid_arguments;
		}
	}
	else if (vm.count ("wallet_representative_get"))
	{
		if (vm.count ("wallet") == 1)
		{
			nano::wallet_id wallet_id;
			if (!wallet_id.decode_hex (vm["wallet"].as<std::string> ()))
			{
				auto inactive_node = nano::default_inactive_node (data_path, vm);
				auto node = inactive_node->node;
				auto wallet (node->wallets.open (wallet_id));
				if (wallet != nullptr)
				{
					auto representative (wallet->get_representative ());
					std::cout << boost::str (boost::format ("Representative: %1%\n") % representative.to_account ());
				}
				else
				{
					std::cerr << "Wallet not found\n";
					ec = nano::error_cli::invalid_arguments;
				}
			}
			else
			{
				std::cerr << "Invalid wallet id\n";
				ec = nano::error_cli::invalid_arguments;
			}
		}
		else
		{
			std::cerr << "wallet_representative_get requires one <wallet> option\n";
			ec = nano::error_cli::invalid_arguments;
		}
	}
	else if (vm.count ("wallet_representative_set"))
	{
		if (vm.count ("wallet") == 1)
		{
			if (vm.count ("account") == 1)
			{
				nano::wallet_id wallet_id;
				if (!wallet_id.decode_hex (vm["wallet"].as<std::string> ()))
				{
					nano::account account;
					if (!account.decode_account (vm["account"].as<std::string> ()))
					{
						auto inactive_node = nano::default_inactive_node (data_path, vm);
						auto node = inactive_node->node;
						auto wallet (node->wallets.open (wallet_id));
						if (wallet != nullptr)
						{
							auto const changed = wallet->set_representative (account);
							if (!changed)
							{
								std::cerr << make_error_code (changed.error ()).message () << "\n";
								ec = nano::error_cli::invalid_arguments;
							}
						}
						else
						{
							std::cerr << "Wallet not found\n";
							ec = nano::error_cli::invalid_arguments;
						}
					}
					else
					{
						std::cerr << "Invalid account\n";
						ec = nano::error_cli::invalid_arguments;
					}
				}
				else
				{
					std::cerr << "Invalid wallet id\n";
					ec = nano::error_cli::invalid_arguments;
				}
			}
			else
			{
				std::cerr << "wallet_representative_set requires one <account> option\n";
				ec = nano::error_cli::invalid_arguments;
			}
		}
		else
		{
			std::cerr << "wallet_representative_set requires one <wallet> option\n";
			ec = nano::error_cli::invalid_arguments;
		}
	}
	else
	{
		ec = nano::error_cli::unknown_command;
	}

	return ec;
}

std::unique_ptr<nano::inactive_node> nano::default_inactive_node (std::filesystem::path const & path_a, boost::program_options::variables_map const & vm_a)
{
	auto node_flags = nano::inactive_node_flag_defaults ();
	nano::update_flags (node_flags, vm_a);
	return std::make_unique<nano::inactive_node> (path_a, node_flags);
}

namespace
{
void reset_confirmation_heights (nano::ledger_constants & constants, nano::store::ledger_store & store)
{
	// First do a clean sweep
	store.confirmation_height.clear ();

	// Then make sure the confirmation height of the genesis account open block is 1
	auto transaction = store.tx_begin_write ();
	store.confirmation_height.put (transaction, constants.genesis->account (), { 1, constants.genesis->hash () });
}

bool is_using_rocksdb (std::filesystem::path const & data_path, boost::program_options::variables_map const & vm, std::error_code & ec)
{
	nano::network_params network_params{ nano::get_active_network () };
	nano::daemon_config config{ data_path, network_params };

	auto error = nano::read_node_config_toml (data_path, config, nano::config_overrides (vm));
	if (!error)
	{
		return config.node.effective_database_backend () == nano::database_backend::rocksdb;
	}
	else
	{
		std::cerr << "Error reading config: " << error.get_message () << std::endl;
		ec = nano::error_cli::reading_config;
	}

	return false;
}
}
