#include <nano/lib/blockbuilders.hpp>
#include <nano/lib/cli.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/work.hpp>
#include <nano/node/cli.hpp>
#include <nano/node/inactive_node.hpp>
#include <nano/node/node.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/wallet.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <boost/program_options.hpp>

#include <filesystem>
#include <fstream>
#include <regex>

using namespace std::chrono_literals;

namespace
{
std::string call_cli_command (boost::program_options::variables_map const & vm);

/** What a CLI command returned and printed to stdout */
struct cli_result
{
	std::error_code error;
	std::string output;
};

/** Runs a CLI command that is allowed to fail */
cli_result run_cli_command (boost::program_options::variables_map const & vm);
/** Command line options given once each, with an empty value for an option that takes none */
boost::program_options::variables_map cli_options (std::vector<std::pair<std::string, std::string>> const & options);
}

TEST (cli, key_create)
{
	boost::program_options::variables_map vm;
	vm.emplace ("key_create", boost::program_options::variable_value ());
	auto output = call_cli_command (vm);

	// Extract the private, public and account values. The regular expression extracts anything between the semi-colon and new line.
	std::regex regexpr (": (\\w+)");
	std::smatch matches;
	std::vector<std::string> vals;
	std::string::const_iterator search_start (output.cbegin ());
	while (std::regex_search (search_start, output.cend (), matches, regexpr))
	{
		ASSERT_NE (matches[1].str (), "");
		vals.push_back (matches[1].str ());
		search_start = matches.suffix ().first;
	}

	// Get the contents of the private key and check that the public key and account are successfully derived from the private key
	auto private_key_str = vals.front ();
	nano::raw_key private_key;
	private_key.decode_hex (private_key_str);

	auto public_key = nano::pub_key (private_key);
	ASSERT_EQ (vals[1], public_key.to_string ());
	ASSERT_EQ (vals[2], public_key.to_account ());
}

TEST (cli, config_override_parsing)
{
	std::vector<nano::config_key_value_pair> key_value_pairs;
	auto config_overrides = nano::config_overrides (key_value_pairs);
	ASSERT_TRUE (config_overrides.empty ());
	key_value_pairs.push_back ({ "key", "value" });
	config_overrides = nano::config_overrides (key_value_pairs);
	ASSERT_EQ (config_overrides[0], "key=\"value\"");
	key_value_pairs.push_back ({ "node.online_weight_minimum", "40000000000000000000000000000000000000" });
	config_overrides = nano::config_overrides (key_value_pairs);
	ASSERT_EQ (config_overrides[1], "node.online_weight_minimum=\"40000000000000000000000000000000000000\"");

	// Should add this as it contains escaped quotes, and make sure these are not escaped again
	key_value_pairs.push_back ({ "key", "\"value\"" });
	config_overrides = nano::config_overrides (key_value_pairs);
	ASSERT_EQ (config_overrides[2], "key=\"value\"");
	ASSERT_EQ (config_overrides.size (), 3);

	// Try it with arrays, with and without escaped quotes
	key_value_pairs.push_back ({ "node.work_peers", "[127.0.0.1:7000,\"128.0.0.1:50000\"]" });
	config_overrides = nano::config_overrides (key_value_pairs);
	ASSERT_EQ (config_overrides[3], "node.work_peers=[\"127.0.0.1:7000\",\"128.0.0.1:50000\"]");
	ASSERT_EQ (config_overrides.size (), 4);
}

/** Overrides are read from the named command line option and are empty when it is absent */
TEST (cli, config_overrides_from_options)
{
	boost::program_options::options_description description;
	// clang-format off
	description.add_options ()
		("config", boost::program_options::value<std::vector<nano::config_key_value_pair>> ()->multitoken ())
		("rpcconfig", boost::program_options::value<std::vector<nano::config_key_value_pair>> ()->multitoken ());
	// clang-format on

	char const * argv[] = { "nano_node", "--config", "node.peering_port=7075", "--config", "node.work_peers=[a:1,b:2]" };
	boost::program_options::variables_map vm;
	boost::program_options::store (boost::program_options::parse_command_line (5, argv, description), vm);
	boost::program_options::notify (vm);

	auto overrides = nano::config_overrides (vm);
	ASSERT_EQ (overrides, (std::vector<std::string>{ "node.peering_port=\"7075\"", "node.work_peers=[\"a:1\",\"b:2\"]" }));
	ASSERT_TRUE (nano::config_overrides (vm, "rpcconfig").empty ());
}

TEST (cli, enable_rpc_flag)
{
	boost::program_options::options_description description;
	nano::add_node_flag_options (description);

	char const * argv[] = { "nano_node", "--enable_rpc" };
	boost::program_options::variables_map vm;
	boost::program_options::store (boost::program_options::parse_command_line (2, argv, description), vm);
	boost::program_options::notify (vm);

	nano::node_flags flags;
	nano::update_flags (flags, vm);

	ASSERT_TRUE (flags.enable_rpc);
}

/*
 * key_expand prints the public key and account of a private key written as exactly 64 hex digits.
 * Any other text is refused, as it would expand a different key than the one meant.
 */
TEST (cli, key_expand)
{
	nano::keypair const key;

	// A full private key expands to its public key and account
	auto const expanded = run_cli_command (cli_options ({ { "key_expand", "" }, { "key", key.prv.to_string () } }));
	ASSERT_FALSE (expanded.error);
	ASSERT_EQ ("Private: " + key.prv.to_string () + "\nPublic: " + key.pub.to_string () + "\nAccount: " + key.pub.to_account () + "\n", expanded.output);

	// A key missing its last digit, or with a 0x prefix in place of its first two digits, is refused without printing a key
	for (auto const & text : { key.prv.to_string ().substr (0, 63), "0x" + key.prv.to_string ().substr (2) })
	{
		auto const refused = run_cli_command (cli_options ({ { "key_expand", "" }, { "key", text } }));
		ASSERT_EQ (std::error_code (nano::error_cli::invalid_arguments), refused.error) << text;
		ASSERT_TRUE (refused.output.empty ()) << text;
	}
}

/*
 * account_get prints the account of a public key written as exactly 64 hex digits, and refuses any other text.
 */
TEST (cli, account_get)
{
	nano::keypair const key;

	// A full public key names its account
	auto const found = run_cli_command (cli_options ({ { "account_get", "" }, { "key", key.pub.to_string () } }));
	ASSERT_FALSE (found.error);
	ASSERT_EQ ("Account: " + key.pub.to_account () + "\n", found.output);

	// A key missing its last digit, or with a 0x prefix in place of its first two digits, is refused without printing an account
	for (auto const & text : { key.pub.to_string ().substr (0, 63), "0x" + key.pub.to_string ().substr (2) })
	{
		auto const refused = run_cli_command (cli_options ({ { "account_get", "" }, { "key", text } }));
		ASSERT_EQ (std::error_code (nano::error_cli::invalid_arguments), refused.error) << text;
		ASSERT_TRUE (refused.output.empty ()) << text;
	}
}

/*
 * The wallet commands refuse a seed or key other than exactly 64 hex digits, given with --seed or the legacy --key alike.
 * A seed missing a digit would otherwise decode as a different seed, replacing the wallet's seed or restoring the wrong one.
 */
TEST (cli, wallet_malformed_seed_or_key)
{
	// A data directory with a wallet holding an account of its seed
	auto const path = nano::unique_path ().string ();
	auto const id = nano::random_wallet_id ();
	nano::raw_key seed;
	nano::account account;
	{
		auto flags = nano::inactive_node_flag_defaults ();
		flags.read_only = false;
		nano::inactive_node node (path, flags);
		auto wallet = node.node->wallets.create (id).value ();
		account = wallet->insert_deterministic ().value ();
		seed = wallet->get_seed ().value ();
	}

	// Every command and option taking a seed or key refuses one missing its last digit
	auto const text = nano::keypair ().prv.to_string ().substr (0, 63);
	std::vector<std::vector<std::pair<std::string, std::string>>> const commands{
		{ { "wallet_create", "" }, { "seed", text } },
		{ { "wallet_create", "" }, { "key", text } },
		{ { "wallet_change_seed", "" }, { "wallet", id.to_string () }, { "seed", text } },
		{ { "wallet_change_seed", "" }, { "wallet", id.to_string () }, { "key", text } },
		{ { "wallet_add_adhoc", "" }, { "wallet", id.to_string () }, { "key", text } },
	};
	for (auto const & command : commands)
	{
		auto options = command;
		options.emplace_back ("data_path", path);
		auto const refused = run_cli_command (cli_options (options));
		ASSERT_EQ (std::error_code (nano::error_cli::invalid_arguments), refused.error) << command.front ().first << " --" << command.back ().first;
	}

	// The wallet keeps its seed and its only account, and no wallet was created
	nano::inactive_node node (path, nano::inactive_node_flag_defaults ());
	ASSERT_EQ (1, node.node->wallets.wallet_count ());
	auto wallet = node.node->wallets.open (id);
	ASSERT_NE (nullptr, wallet);
	ASSERT_TRUE (wallet->enter_password (""));
	ASSERT_EQ (seed, wallet->get_seed ().value ());
	auto const accounts = wallet->accounts ();
	ASSERT_EQ (1, accounts.size ());
	ASSERT_EQ (account, accounts.front ());
}

/*
 * The wallet commands take a seed or key written as exactly 64 hex digits, given with --seed or the legacy --key.
 */
TEST (cli, wallet_seed_and_key)
{
	// An initialized data directory, which the wallet commands open read only
	auto const path = nano::unique_path ().string ();
	{
		auto flags = nano::inactive_node_flag_defaults ();
		flags.read_only = false;
		nano::inactive_node node (path, flags);
	}
	// Prints the seed of a wallet, followed by its keys
	auto decrypt = [&path] (nano::wallet_id const & id) {
		return run_cli_command (cli_options ({ { "wallet_decrypt_unsafe", "" }, { "wallet", id.to_string () }, { "data_path", path } })).output;
	};

	// wallet_create restores a new wallet from the seed and prints its id
	auto const seed = nano::keypair ().prv;
	auto const created = run_cli_command (cli_options ({ { "wallet_create", "" }, { "seed", seed.to_string () }, { "data_path", path } }));
	ASSERT_FALSE (created.error);
	auto const id = nano::try_parse_wallet_id (created.output.substr (0, created.output.find ('\n')));
	ASSERT_TRUE (id);
	ASSERT_TRUE (decrypt (*id).starts_with ("Seed: " + seed.to_string () + "\n"));

	// wallet_change_seed replaces the seed with one given through --key
	auto const new_seed = nano::keypair ().prv;
	ASSERT_FALSE (run_cli_command (cli_options ({ { "wallet_change_seed", "" }, { "wallet", id->to_string () }, { "key", new_seed.to_string () }, { "data_path", path } })).error);
	ASSERT_TRUE (decrypt (*id).starts_with ("Seed: " + new_seed.to_string () + "\n"));

	// wallet_add_adhoc adds the private key
	nano::keypair const adhoc;
	ASSERT_FALSE (run_cli_command (cli_options ({ { "wallet_add_adhoc", "" }, { "wallet", id->to_string () }, { "key", adhoc.prv.to_string () }, { "data_path", path } })).error);
	ASSERT_NE (std::string::npos, decrypt (*id).find ("Pub: " + adhoc.pub.to_account () + " Prv: " + adhoc.prv.to_string () + "\n"));
}

/*
 * Node flags that no longer have any effect still parse, so command lines written for older releases keep working.
 */
TEST (cli, deprecated_node_flags)
{
	boost::program_options::options_description description;
	nano::add_node_flag_options (description);

	// Each flag is a known option rather than a parse error, disable_large_votes with the boolean it always required
	for (auto const flag : { "--disable_lazy_bootstrap", "--disable_legacy_bootstrap", "--disable_wallet_bootstrap", "--disable_bootstrap_bulk_pull_server", "--disable_bootstrap_bulk_push_client", "--disable_large_votes=true" })
	{
		char const * argv[] = { "nano_node", flag };
		boost::program_options::variables_map vm;
		ASSERT_NO_THROW (boost::program_options::store (boost::program_options::parse_command_line (2, argv, description), vm)) << flag;
	}
}

/*
 * Snapshot refuses a ledger in RocksDB, here chosen through database_backend rather than the deprecated rocksdb.enable.
 * A copy of a RocksDB ledger opened read only would miss the writes not yet flushed from its log.
 */
TEST (cli, snapshot_rocksdb_backend)
{
	// A ledger in RocksDB, chosen through --config so that it takes precedence over NANO_BACKEND
	auto const path = nano::unique_path ();
	std::vector<std::string> const rocksdb_override{ "node.database_backend=\"rocksdb\"" };
	{
		auto flags = nano::inactive_node_flag_defaults ();
		flags.read_only = false;
		flags.config_overrides = rocksdb_override;
		nano::inactive_node node (path, flags);
	}
	auto options = cli_options ({ { "snapshot", "" }, { "data_path", path.string () } });
	options.emplace ("config", boost::program_options::variable_value (std::vector<nano::config_key_value_pair>{ { "node.database_backend", "rocksdb" } }, false));

	auto const result = run_cli_command (options);
	ASSERT_EQ (std::error_code (nano::error_cli::unsupported_database_backend), result.error);

	// No copy was made, at the RocksDB path or the LMDB one
	ASSERT_FALSE (std::filesystem::exists (path / "rocksdb" / "backup"));
	ASSERT_FALSE (std::filesystem::exists (path / "snapshot.ldb"));
}

/*
 * Snapshot copies a ledger in LMDB next to it, and the copy opens as a ledger holding the same blocks.
 * The check looks for a block past genesis, since opening an empty ledger for writing seeds the genesis block.
 */
TEST (cli, snapshot_lmdb_backend)
{
	// A send past genesis for the ledger to hold
	nano::work_pool pool{ nano::dev::network_params.network, std::numeric_limits<unsigned>::max () };
	nano::keypair const destination;
	nano::block_builder builder;
	auto const send = builder
					  .state ()
					  .account (nano::dev::genesis_key.pub)
					  .previous (nano::dev::genesis->hash ())
					  .representative (nano::dev::genesis_key.pub)
					  .balance (nano::dev::constants.genesis_amount - nano::Knano_ratio)
					  .link (destination.pub)
					  .sign (nano::dev::genesis_key.prv, nano::dev::genesis_key.pub)
					  .work (*pool.generate (nano::dev::genesis->hash ()))
					  .build ();

	// A ledger in LMDB holding the send, chosen through --config so that it takes precedence over NANO_BACKEND
	auto const path = nano::unique_path ();
	std::vector<std::string> const lmdb_override{ "node.database_backend=\"lmdb\"" };
	{
		auto flags = nano::inactive_node_flag_defaults ();
		flags.read_only = false;
		flags.config_overrides = lmdb_override;
		nano::inactive_node node (path, flags);
		ASSERT_EQ (nano::block_status::progress, node.node->process (send));
	}
	auto options = cli_options ({ { "snapshot", "" }, { "data_path", path.string () } });
	options.emplace ("config", boost::program_options::variable_value (std::vector<nano::config_key_value_pair>{ { "node.database_backend", "lmdb" } }, false));

	auto const result = run_cli_command (options);
	ASSERT_FALSE (result.error);
	ASSERT_NE (std::string::npos, result.output.find ("Snapshot completed"));
	ASSERT_TRUE (std::filesystem::exists (path / "data.ldb"));
	ASSERT_TRUE (std::filesystem::exists (path / "snapshot.ldb"));

	// The snapshot, put in place of the ledger of a fresh data directory, opens and holds the send
	auto const restore_path = nano::unique_path ();
	std::filesystem::copy_file (path / "snapshot.ldb", restore_path / "data.ldb");
	auto flags = nano::inactive_node_flag_defaults ();
	flags.read_only = false;
	flags.config_overrides = lmdb_override;
	nano::inactive_node node (restore_path, flags);
	ASSERT_NE (nullptr, node.node->block (send->hash ()));
}

/*
 * Vacuum refuses a ledger in RocksDB, here chosen through database_backend rather than the deprecated rocksdb.enable.
 * RocksDB compacts its own data, and copying a ledger opened read only would leave out writes not yet flushed from its log.
 */
TEST (cli, vacuum_rocksdb_backend)
{
	// A ledger in RocksDB, chosen through --config so that it takes precedence over NANO_BACKEND
	auto const path = nano::unique_path ();
	std::vector<std::string> const rocksdb_override{ "node.database_backend=\"rocksdb\"" };
	{
		auto flags = nano::inactive_node_flag_defaults ();
		flags.read_only = false;
		flags.config_overrides = rocksdb_override;
		nano::inactive_node node (path, flags);
	}
	auto options = cli_options ({ { "vacuum", "" }, { "data_path", path.string () } });
	options.emplace ("config", boost::program_options::variable_value (std::vector<nano::config_key_value_pair>{ { "node.database_backend", "rocksdb" } }, false));

	auto const result = run_cli_command (options);
	ASSERT_EQ (std::error_code (nano::error_cli::unsupported_database_backend), result.error);

	// Nothing was copied or moved, at the RocksDB path or the LMDB ones
	ASSERT_FALSE (std::filesystem::exists (path / "rocksdb" / "backup"));
	ASSERT_FALSE (std::filesystem::exists (path / "data.ldb"));
	ASSERT_FALSE (std::filesystem::exists (path / "vacuumed.ldb"));

	// The ledger still opens and holds its genesis block
	auto flags = nano::inactive_node_flag_defaults ();
	flags.config_overrides = rocksdb_override;
	nano::inactive_node node (path, flags);
	ASSERT_NE (nullptr, node.node->block (node.node->network_params.ledger.genesis->hash ()));
}

/*
 * Vacuum replaces a ledger in LMDB with a compacted copy and keeps the old one as a backup.
 */
TEST (cli, vacuum_lmdb_backend)
{
	// A ledger in LMDB, chosen through --config so that it takes precedence over NANO_BACKEND
	auto const path = nano::unique_path ();
	std::vector<std::string> const lmdb_override{ "node.database_backend=\"lmdb\"" };
	{
		auto flags = nano::inactive_node_flag_defaults ();
		flags.read_only = false;
		flags.config_overrides = lmdb_override;
		nano::inactive_node node (path, flags);
	}
	auto options = cli_options ({ { "vacuum", "" }, { "data_path", path.string () } });
	options.emplace ("config", boost::program_options::variable_value (std::vector<nano::config_key_value_pair>{ { "node.database_backend", "lmdb" } }, false));

	auto const result = run_cli_command (options);
	ASSERT_FALSE (result.error);
	ASSERT_NE (std::string::npos, result.output.find ("Vacuum completed"));

	// The compacted copy took the ledger's place and the old ledger is the backup
	ASSERT_TRUE (std::filesystem::exists (path / "data.ldb"));
	ASSERT_TRUE (std::filesystem::exists (path / "backup.vacuum.ldb"));
	ASSERT_FALSE (std::filesystem::exists (path / "vacuumed.ldb"));

	// The vacuumed ledger opens and holds the genesis block
	auto flags = nano::inactive_node_flag_defaults ();
	flags.config_overrides = lmdb_override;
	nano::inactive_node node (path, flags);
	ASSERT_NE (nullptr, node.node->block (node.node->network_params.ledger.genesis->hash ()));
}

/*
 * The wallet commands that need an unlocked wallet take its password with --password. A wrong password refuses
 * each of them and leaves the wallet as it was, the right one lets each of them through
 */
TEST (cli, wallet_password)
{
	// An initialized data directory, which the wallet commands open read only
	auto const path = nano::unique_path ().string ();
	{
		auto flags = nano::inactive_node_flag_defaults ();
		flags.read_only = false;
		nano::inactive_node node (path, flags);
	}
	// Runs a command on the wallet with a password, the options that every command takes are added here
	auto run = [&path] (nano::wallet_id const & id, std::string const & password, std::vector<std::pair<std::string, std::string>> options) {
		options.insert (options.end (), { { "wallet", id.to_string () }, { "password", password }, { "data_path", path } });
		return run_cli_command (cli_options (options));
	};

	// A wallet restored from a seed, with a password of its own
	auto const seed = nano::keypair ().prv;
	auto const created = run_cli_command (cli_options ({ { "wallet_create", "" }, { "seed", seed.to_string () }, { "password", "secret" }, { "data_path", path } }));
	ASSERT_FALSE (created.error);
	auto const id = nano::try_parse_wallet_id (created.output.substr (0, created.output.find ('\n')));
	ASSERT_TRUE (id);

	// A wrong password refuses every command, and none of them prints an account, a key or the seed
	nano::keypair const adhoc;
	auto const new_seed = nano::keypair ().prv;
	std::vector<std::vector<std::pair<std::string, std::string>>> const commands{
		{ { "account_create", "" } },
		{ { "wallet_add_adhoc", "" }, { "key", adhoc.prv.to_string () } },
		{ { "wallet_change_seed", "" }, { "seed", new_seed.to_string () } },
		{ { "wallet_decrypt_unsafe", "" } },
	};
	for (auto const & command : commands)
	{
		auto const refused = run (*id, "wrong", command);
		ASSERT_EQ (std::error_code (nano::error_cli::invalid_arguments), refused.error) << command.front ().first;
		ASSERT_TRUE (refused.output.empty ()) << command.front ().first << " printed: " << refused.output;
	}

	// The wallet still has its seed and holds neither the key nor a second account
	auto const unchanged = run (*id, "secret", { { "wallet_decrypt_unsafe", "" } });
	ASSERT_FALSE (unchanged.error);
	ASSERT_TRUE (unchanged.output.starts_with ("Seed: " + seed.to_string () + "\n"));
	ASSERT_EQ (std::string::npos, unchanged.output.find (adhoc.pub.to_account ()));
	ASSERT_EQ (1, std::count (unchanged.output.begin (), unchanged.output.end (), '\n') - 1);

	// The right password lets every command through
	for (auto const & command : commands)
	{
		auto const accepted = run (*id, "secret", command);
		ASSERT_FALSE (accepted.error) << command.front ().first;
	}
	auto const changed = run (*id, "secret", { { "wallet_decrypt_unsafe", "" } });
	ASSERT_TRUE (changed.output.starts_with ("Seed: " + new_seed.to_string () + "\n"));
	ASSERT_NE (std::string::npos, changed.output.find ("Pub: " + adhoc.pub.to_account () + " Prv: " + adhoc.prv.to_string () + "\n"));
}

/*
 * wallet_decrypt_unsafe prints the key of every account the wallet holds one for. An account the wallet only
 * watches has none: it is listed as watch-only and is no failure. Key data that yields no key is one
 */
TEST (cli, wallet_decrypt_unsafe_keyless_accounts)
{
	// A wallet that holds the key of one account and watches another, which no command line option adds
	auto const path = nano::unique_path ().string ();
	auto const id = nano::random_wallet_id ();
	nano::keypair const adhoc;
	nano::keypair const watched;
	{
		auto flags = nano::inactive_node_flag_defaults ();
		flags.read_only = false;
		nano::inactive_node node (path, flags);
		auto wallet = node.node->wallets.create (id).value ();
		ASSERT_TRUE (wallet->insert_adhoc (adhoc.prv, nano::wallet::next_work::on_demand));
		ASSERT_TRUE (wallet->insert_watch (watched.pub));
	}

	// The command succeeds and lists both accounts, the watched one without a key
	auto const decrypted = run_cli_command (cli_options ({ { "wallet_decrypt_unsafe", "" }, { "wallet", id.to_string () }, { "data_path", path } }));
	ASSERT_FALSE (decrypted.error);
	ASSERT_NE (std::string::npos, decrypted.output.find ("Pub: " + adhoc.pub.to_account () + " Prv: " + adhoc.prv.to_string () + "\n"));
	ASSERT_NE (std::string::npos, decrypted.output.find ("Pub: " + watched.pub.to_account () + " (watch-only)\n"));
	ASSERT_EQ (std::string::npos, decrypted.output.find (watched.prv.to_string ()));

	// A third account gets key data that yields no key
	nano::keypair const unusable;
	{
		auto flags = nano::inactive_node_flag_defaults ();
		flags.read_only = false;
		nano::inactive_node node (path, flags);
		auto wallet = node.node->wallets.open (id);
		ASSERT_NE (nullptr, wallet);
		auto const transaction = wallet->store.tx_begin_write ();
		ASSERT_TRUE (transaction);
		wallet->store.entry_put_raw (transaction.value (), unusable.pub, nano::wallet::wallet_value (nano::raw_key{ nano::uint256_t{ 1 } << 200 }, 0));
	}

	// The command fails for that account and prints no key for it, the other two are listed as before
	auto const failed = run_cli_command (cli_options ({ { "wallet_decrypt_unsafe", "" }, { "wallet", id.to_string () }, { "data_path", path } }));
	ASSERT_EQ (std::error_code (nano::error_wallet::bad_private_key), failed.error);
	ASSERT_EQ (std::string::npos, failed.output.find (unusable.pub.to_account ()));
	ASSERT_NE (std::string::npos, failed.output.find ("Pub: " + adhoc.pub.to_account () + " Prv: " + adhoc.prv.to_string () + "\n"));
	ASSERT_NE (std::string::npos, failed.output.find ("Pub: " + watched.pub.to_account () + " (watch-only)\n"));
}

/*
 * wallet_import creates a wallet that does not exist from the export when it is forced, with the account the export holds
 * A file that is no export is reported as such, and no wallet is created from it
 */
TEST (cli, wallet_import_forced)
{
	// The export of a wallet with an account, and a file that is no export
	auto const path = nano::unique_path ().string ();
	nano::keypair const key;
	std::string json;
	{
		auto flags = nano::inactive_node_flag_defaults ();
		flags.read_only = false;
		nano::inactive_node node (path, flags);
		auto wallet = node.node->wallets.create (nano::random_wallet_id ()).value ();
		ASSERT_TRUE (wallet->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));
		wallet->serialize_json (json);
	}
	auto const exported = std::filesystem::path{ path } / "export.json";
	std::ofstream{ exported } << json;
	auto const garbage = std::filesystem::path{ path } / "garbage.json";
	std::ofstream{ garbage } << "not a wallet";

	// Imports a file into a wallet with an id of its own, which is only created when forced
	auto import_file = [&path] (nano::wallet_id const & id, std::filesystem::path const & file, bool forced) {
		auto options = cli_options ({ { "wallet_import", "" }, { "wallet", id.to_string () }, { "file", file.string () }, { "data_path", path } });
		options.emplace ("force", boost::program_options::variable_value (forced, false));
		return run_cli_command (options);
	};
	auto const id = nano::random_wallet_id ();

	// Without force the wallet has to exist
	ASSERT_EQ (std::error_code (nano::error_cli::invalid_arguments), import_file (id, exported, false).error);

	// The file that is no export is refused with the reason, and leaves no wallet that the import below would find
	auto const refused = import_file (id, garbage, true);
	ASSERT_EQ (std::error_code (nano::error_wallet::wallet_import_failed), refused.error);
	ASSERT_TRUE (refused.output.empty ()) << refused.output;
	{
		nano::inactive_node node (path, nano::inactive_node_flag_defaults ());
		ASSERT_EQ (nullptr, node.node->wallets.open (id));
	}

	// The export is imported, which leaves the exported wallet and the one created from it
	auto const imported = import_file (id, exported, true);
	ASSERT_FALSE (imported.error);
	ASSERT_EQ ("Import completed\n", imported.output);
	nano::inactive_node node (path, nano::inactive_node_flag_defaults ());
	ASSERT_EQ (2, node.node->wallets.wallet_count ());
	auto wallet = node.node->wallets.open (id);
	ASSERT_NE (nullptr, wallet);
	ASSERT_TRUE (wallet->exists (key.pub));
}

/*
 * The commands that create a wallet report which setting to raise when the wallet store has no room for another one
 */
TEST (cli, wallet_table_limit)
{
	// A data directory with a full wallet store, and an export that can be read
	auto const path = nano::unique_path ().string ();
	nano::wallet_id existing;
	std::string json;
	{
		auto flags = nano::inactive_node_flag_defaults ();
		flags.read_only = false;
		nano::inactive_node node (path, flags);
		nano::test::fill_wallet_store (node.node->wallets);
		existing = node.node->wallets.wallet_ids ().front ();
		node.node->wallets.open (existing)->serialize_json (json);
	}
	auto const exported = std::filesystem::path{ path } / "export.json";
	std::ofstream{ exported } << json;

	// wallet_create prints no id
	auto const created = run_cli_command (cli_options ({ { "wallet_create", "" }, { "data_path", path } }));
	ASSERT_EQ (std::error_code (nano::error_wallet::wallet_lmdb_max_dbs), created.error);
	ASSERT_TRUE (created.output.empty ()) << created.output;

	// A forced wallet_import does not blame the export
	auto options = cli_options ({ { "wallet_import", "" }, { "wallet", nano::random_wallet_id ().to_string () }, { "file", exported.string () }, { "data_path", path } });
	options.emplace ("force", boost::program_options::variable_value (true, false));
	auto const imported = run_cli_command (options);
	ASSERT_EQ (std::error_code (nano::error_wallet::wallet_lmdb_max_dbs), imported.error);
	ASSERT_TRUE (imported.output.empty ()) << imported.output;

	// Nor does an import into a wallet that is there, which opens the export as one more
	auto const merged = run_cli_command (cli_options ({ { "wallet_import", "" }, { "wallet", existing.to_string () }, { "file", exported.string () }, { "data_path", path } }));
	ASSERT_EQ (std::error_code (nano::error_wallet::wallet_lmdb_max_dbs), merged.error);
	ASSERT_TRUE (merged.output.empty ()) << merged.output;
}

/*
 * wallet_import into a wallet that exists reports why it did not take the export over: a file that is no export, or a password that does not unlock it
 * With the password of the export the wallet takes its account over
 */
TEST (cli, wallet_import_reasons)
{
	// A wallet to import into, the export of another one with a password of its own, and a file that is no export
	auto const path = nano::unique_path ().string ();
	auto const id = nano::random_wallet_id ();
	nano::keypair const key;
	std::string json;
	{
		auto flags = nano::inactive_node_flag_defaults ();
		flags.read_only = false;
		nano::inactive_node node (path, flags);
		ASSERT_TRUE (node.node->wallets.create (id));
		auto wallet = node.node->wallets.create (nano::random_wallet_id ()).value ();
		ASSERT_TRUE (wallet->insert_adhoc (key.prv, nano::wallet::next_work::on_demand));
		ASSERT_TRUE (wallet->rekey ("secret"));
		wallet->serialize_json (json);
	}
	auto const exported = std::filesystem::path{ path } / "export.json";
	std::ofstream{ exported } << json;
	auto const garbage = std::filesystem::path{ path } / "garbage.json";
	std::ofstream{ garbage } << "not a wallet";

	// Imports a file into the wallet with a password for the export
	auto import_file = [&path, &id] (std::filesystem::path const & file, std::string const & password) {
		return run_cli_command (cli_options ({ { "wallet_import", "" }, { "wallet", id.to_string () }, { "file", file.string () }, { "password", password }, { "data_path", path } }));
	};

	// Each failure is reported with its reason
	auto const unreadable = import_file (garbage, "secret");
	ASSERT_EQ (std::error_code (nano::error_wallet::wallet_import_failed), unreadable.error);
	ASSERT_TRUE (unreadable.output.empty ()) << unreadable.output;
	auto const locked = import_file (exported, "wrong");
	ASSERT_EQ (std::error_code (nano::error_wallet::invalid_password), locked.error);
	ASSERT_TRUE (locked.output.empty ()) << locked.output;

	// The right password takes the account over
	auto const imported = import_file (exported, "secret");
	ASSERT_FALSE (imported.error);
	ASSERT_EQ ("Import completed\n", imported.output);
	nano::inactive_node node (path, nano::inactive_node_flag_defaults ());
	ASSERT_TRUE (node.node->wallets.open (id)->exists (key.pub));
}

namespace
{
std::string call_cli_command (boost::program_options::variables_map const & vm)
{
	std::stringstream ss;
	nano::test::cout_redirect redirect (ss.rdbuf ());

	// Execute CLI command. This populates the stringstream with a string like: "Private: 123\n Public: 456\n Account: nano_123"
	auto ec = nano::handle_node_options (vm);
	release_assert (!static_cast<bool> (ec));
	return ss.str ();
}

cli_result run_cli_command (boost::program_options::variables_map const & vm)
{
	std::stringstream ss;
	nano::test::cout_redirect redirect (ss.rdbuf ());
	auto error = nano::handle_node_options (vm);
	return { error, ss.str () };
}

boost::program_options::variables_map cli_options (std::vector<std::pair<std::string, std::string>> const & options)
{
	boost::program_options::variables_map vm;
	for (auto const & option : options)
	{
		if (option.second.empty ())
		{
			vm.emplace (option.first, boost::program_options::variable_value ());
		}
		else
		{
			vm.emplace (option.first, boost::program_options::variable_value (option.second, false));
		}
	}
	return vm;
}
}

/*
 * The reload of the wallets is on unless the command line turns it off
 */
TEST (cli, disable_wallet_reload_flag)
{
	boost::program_options::options_description description;
	nano::add_node_flag_options (description);
	ASSERT_FALSE (nano::node_flags{}.disable_wallet_reload);

	char const * argv[] = { "nano_node", "--disable_wallet_reload" };
	boost::program_options::variables_map vm;
	boost::program_options::store (boost::program_options::parse_command_line (2, argv, description), vm);
	boost::program_options::notify (vm);
	nano::node_flags flags;
	nano::update_flags (flags, vm);
	ASSERT_TRUE (flags.disable_wallet_reload);
}
