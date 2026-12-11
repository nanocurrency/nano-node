#pragma once

#include <nano/node/node.hpp>
#include <nano/wallet/wallet_result.hpp>

#include <boost/thread.hpp>

#include <QtGui>
#include <QtWidgets>
#include <set>

namespace nano_qt
{
static const QString saved_ratio_key = "settings/ratio";
class wallet;
class eventloop_processor : public QObject
{
public:
	bool event (QEvent *) override;
};
class eventloop_event : public QEvent
{
public:
	eventloop_event (std::function<void ()> const &);
	std::function<void ()> action;
};
class settings
{
public:
	settings (nano_qt::wallet &);
	void refresh_representative ();
	void activate ();
	void update_locked (bool, bool);

	// Matches the lock button and password field to the shown wallet
	void update_lock_toggle ();

	QWidget * window;
	QVBoxLayout * layout;
	QLineEdit * password;
	QPushButton * lock_toggle;
	QFrame * sep1;
	QLineEdit * new_password;
	QLineEdit * retype_password;
	QPushButton * change;
	QFrame * sep2;
	QLabel * representative;
	QLabel * current_representative;
	QLineEdit * new_representative;
	QPushButton * change_rep;
	QPushButton * back;
	nano_qt::wallet & wallet;
};
class advanced_actions
{
public:
	advanced_actions (nano_qt::wallet &);
	QWidget * window;
	QVBoxLayout * layout;
	QPushButton * show_ledger;
	QPushButton * show_peers;
	QPushButton * search_for_receivables;
	QPushButton * bootstrap;
	QPushButton * wallet_refresh;
	QPushButton * create_block;
	QPushButton * enter_block;
	QPushButton * block_viewer;
	QPushButton * account_viewer;
	QPushButton * stats_viewer;
	QWidget * scale_window;
	QHBoxLayout * scale_layout;
	QLabel * scale_label;
	QButtonGroup * ratio_group;
	QRadioButton * nano_unit;
	QRadioButton * raw_unit;
	QPushButton * back;

	QWidget * ledger_window;
	QVBoxLayout * ledger_layout;
	QStandardItemModel * ledger_model;
	QTableView * ledger_view;
	QPushButton * ledger_refresh;
	QPushButton * ledger_back;

	QWidget * peers_window;
	QVBoxLayout * peers_layout;
	QStandardItemModel * peers_model;
	QTableView * peers_view;
	QHBoxLayout * peer_summary_layout;
	QLabel * bootstrap_label;
	QLabel * peer_count_label;
	QLineEdit * bootstrap_line;
	QPushButton * peers_refresh;
	QPushButton * peers_back;

	nano_qt::wallet & wallet;

private:
	void refresh_ledger ();
	void refresh_peers ();
	void refresh_stats ();
};
class block_entry
{
public:
	block_entry (nano_qt::wallet &);
	QWidget * window;
	QVBoxLayout * layout;
	QPlainTextEdit * block;
	QLabel * status;
	QPushButton * process;
	QPushButton * back;
	nano_qt::wallet & wallet;
};
class block_creation
{
public:
	block_creation (nano_qt::wallet &);
	void deactivate_all ();
	void activate_send ();
	void activate_receive ();
	void activate_change ();
	void activate_open ();
	void create_send ();
	void create_receive ();
	void create_change ();
	void create_open ();
	QWidget * window;
	QVBoxLayout * layout;
	QButtonGroup * group;
	QHBoxLayout * button_layout;
	QRadioButton * send;
	QRadioButton * receive;
	QRadioButton * change;
	QRadioButton * open;
	QLabel * account_label;
	QLineEdit * account;
	QLabel * source_label;
	QLineEdit * source;
	QLabel * amount_label;
	QLineEdit * amount;
	QLabel * destination_label;
	QLineEdit * destination;
	QLabel * representative_label;
	QLineEdit * representative;
	QPlainTextEdit * block;
	QLabel * status;
	QPushButton * create;
	QPushButton * back;
	nano_qt::wallet & wallet;
};
class self_pane
{
public:
	self_pane (nano_qt::wallet &, nano::account const &);
	void set_balance_text (std::pair<nano::uint128_t, nano::uint128_t>);
	QWidget * window;
	QVBoxLayout * layout;
	QHBoxLayout * self_layout;
	QWidget * self_window;
	QLabel * your_account_label;
	QLabel * version;
	QWidget * account_window;
	QHBoxLayout * account_layout;
	QLineEdit * account_text;
	QPushButton * copy_button;
	QWidget * balance_window;
	QHBoxLayout * balance_layout;
	QLabel * balance_label;
	nano_qt::wallet & wallet;
};
class accounts
{
public:
	accounts (nano_qt::wallet &);
	void refresh ();
	void refresh_wallet_balance ();
	QLabel * wallet_balance_label;
	QWidget * window;
	QVBoxLayout * layout;
	QStandardItemModel * model;
	QTableView * view;
	QPushButton * use_account;
	QPushButton * create_account;
	QPushButton * import_wallet;
	QPushButton * backup_seed;
	QPushButton * show_wallets;
	QFrame * separator;
	QLineEdit * account_key_line;
	QPushButton * account_key_button;
	QPushButton * back;
	nano_qt::wallet & wallet;

private:
	// Refreshes the wallet balance now and every minute after
	void ongoing_refresh_wallet_balance ();
};
// Lists the wallets in the store, switches the shown one and adds new ones
class wallets_viewer
{
public:
	wallets_viewer (nano_qt::wallet &);
	void refresh ();
	QWidget * window;
	QVBoxLayout * layout;
	QStandardItemModel * model;
	QTableView * view;
	QPushButton * use_wallet;
	QPushButton * create_wallet;
	QFrame * separator;
	QLineEdit * seed;
	QPushButton * restore_wallet;
	QPushButton * back;
	nano_qt::wallet & wallet;

private:
	// Adds a wallet to the store, restoring the accounts of seed when given, and shows it
	[[nodiscard]] nano::wallet::wallet_result<void> add_wallet (std::optional<nano::raw_key> const & seed);
};
class import
{
public:
	import (nano_qt::wallet &);
	QWidget * window;
	QVBoxLayout * layout;
	QLabel * seed_label;
	QLineEdit * seed;
	QLabel * clear_label;
	QLineEdit * clear_line;
	QPushButton * import_seed;
	QFrame * separator;
	QLabel * filename_label;
	QLineEdit * filename;
	QLabel * password_label;
	QLineEdit * password;
	QPushButton * perform;
	QPushButton * back;
	nano_qt::wallet & wallet;
};
class history
{
public:
	history (nano::ledger &, nano::account const &, nano_qt::wallet &);
	void refresh ();
	QWidget * window;
	QVBoxLayout * layout;
	QStandardItemModel * model;
	QTableView * view;
	QWidget * tx_window;
	QHBoxLayout * tx_layout;
	QLabel * tx_label;
	QSpinBox * tx_count;
	nano::ledger & ledger;
	nano::account account;
	nano_qt::wallet & wallet;
};
class block_viewer
{
public:
	block_viewer (nano_qt::wallet &);
	void rebroadcast_action (nano::block_hash const &);
	QWidget * window;
	QVBoxLayout * layout;
	QLabel * hash_label;
	QLineEdit * hash;
	QLabel * block_label;
	QPlainTextEdit * block;
	QLabel * successor_label;
	QLineEdit * successor;
	QPushButton * retrieve;
	QPushButton * rebroadcast;
	QPushButton * back;
	nano_qt::wallet & wallet;
};
class account_viewer
{
public:
	account_viewer (nano_qt::wallet &);
	QWidget * window;
	QVBoxLayout * layout;
	QLabel * account_label;
	QLineEdit * account_line;
	QPushButton * refresh;
	QWidget * balance_window;
	QHBoxLayout * balance_layout;
	QLabel * balance_label;
	nano_qt::history history;
	QPushButton * back;
	nano::account account;
	nano_qt::wallet & wallet;
};
class stats_viewer
{
public:
	stats_viewer (nano_qt::wallet &);
	QWidget * window;
	QVBoxLayout * layout;
	QPushButton * refresh;
	QPushButton * clear;
	QStandardItemModel * model;
	QTableView * view;
	QPushButton * back;
	nano_qt::wallet & wallet;
	void refresh_stats ();
};
enum class status_types
{
	not_a_status,
	disconnected,
	working,
	locked,
	vulnerable,
	active,
	synchronizing,
	nominal
};
class status
{
public:
	status (nano_qt::wallet &);
	void erase (nano_qt::status_types);
	void insert (nano_qt::status_types);
	void set_text ();
	std::string text ();
	std::string color ();
	std::set<nano_qt::status_types> active;
	nano_qt::wallet & wallet;
};
class wallet : public std::enable_shared_from_this<nano_qt::wallet>
{
public:
	wallet (QApplication &, nano_qt::eventloop_processor &, nano::node &, std::shared_ptr<nano::wallet::wallet> const &, nano::public_key const &);
	void start ();
	void refresh ();

	// Shows an account of the shown wallet and reports it to selection_observer
	void select_account (nano::account const &);
	// Shows another wallet of the store with its first account, creating one in a wallet that has none
	[[nodiscard]] nano::wallet::wallet_result<void> select_wallet (nano::wallet_id const &);

	void update_connected ();
	void empty_password ();
	void change_rendering_ratio (nano::uint128_t const &);
	std::string format_balance (nano::uint128_t const &) const;
	nano::uint128_t rendering_ratio;
	nano::node & node;
	std::shared_ptr<nano::wallet::wallet> wallet_m;
	nano::account account;
	nano_qt::eventloop_processor & processor;
	nano_qt::history history;
	nano_qt::accounts accounts;
	nano_qt::self_pane self;
	nano_qt::settings settings;
	nano_qt::advanced_actions advanced;
	nano_qt::block_creation block_creation;
	nano_qt::block_entry block_entry;
	nano_qt::block_viewer block_viewer;
	nano_qt::account_viewer account_viewer;
	nano_qt::stats_viewer stats_viewer;
	nano_qt::import import;
	nano_qt::wallets_viewer wallets_viewer;

	QApplication & application;
	QLabel * status;
	QStackedWidget * main_stack;

	QWidget * client_window;
	QVBoxLayout * client_layout;

	QWidget * entry_window;
	QVBoxLayout * entry_window_layout;
	QFrame * separator;
	QLabel * account_history_label;
	QPushButton * send_blocks;
	QPushButton * settings_button;
	QPushButton * accounts_button;
	QPushButton * show_advanced;

	QWidget * send_blocks_window;
	QVBoxLayout * send_blocks_layout;
	QLabel * send_account_label;
	QLineEdit * send_account;
	QLabel * send_count_label;
	QLineEdit * send_count;
	QPushButton * send_blocks_send;
	QPushButton * send_blocks_back;

	nano_qt::status active_status;
	void pop_main_stack ();
	void push_main_stack (QWidget *);
	void ongoing_refresh ();
	std::atomic<bool> needs_balance_refresh;
	std::atomic<bool> needs_deterministic_restore;

	// Called with the wallet id and account each time the user picks an account
	std::function<void (nano::wallet_id const &, nano::account const &)> selection_observer{ [] (nano::wallet_id const &, nano::account const &) {} };

private:
	// Id of the shown wallet, none once the wallet is destroyed
	std::optional<nano::wallet_id> find_wallet_id () const;

	// Mirrors lock changes of the shown wallet in the status line
	void observe_lock ();
};
}
