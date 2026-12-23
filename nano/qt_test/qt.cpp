#include <nano/lib/blocks.hpp>
#include <nano/lib/files.hpp>
#include <nano/lib/work_version.hpp>
#include <nano/node/bootstrap/bootstrap_config.hpp>
#include <nano/node/network.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/node/scheduler/hinted.hpp>
#include <nano/node/scheduler/optimistic.hpp>
#include <nano/node/scheduler/priority.hpp>
#include <nano/node/wallet.hpp>
#include <nano/qt/qt.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/ledger_set_any.hpp>
#include <nano/test_common/make_store.hpp>
#include <nano/test_common/network.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

#include <gtest/gtest.h>

#include <boost/property_tree/json_parser.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <nano/qt_test/QTest>
#include <thread>

using namespace std::chrono_literals;

extern QApplication * test_application;

namespace
{
/** Selects the row of \p account on the accounts screen and clicks Use account */
void use_account (nano_qt::wallet & wallet, nano::account const & account)
{
	auto & model = *wallet.accounts.model;
	for (auto row = 0; row < model.rowCount (); ++row)
	{
		if (model.item (row, 1)->text ().toStdString () == account.to_account ())
		{
			wallet.accounts.view->selectionModel ()->setCurrentIndex (model.index (row, 0), QItemSelectionModel::ClearAndSelect);
		}
	}
	QTest::mouseClick (wallet.accounts.use_account, Qt::LeftButton);
}

/** The row of the wallet with \p id on the wallets screen, -1 when it is not listed */
int wallet_row (nano_qt::wallet & wallet, nano::wallet_id const & id)
{
	auto & model = *wallet.wallets_viewer.model;
	for (auto row = 0; row < model.rowCount (); ++row)
	{
		if (model.item (row, 2)->text ().toStdString () == id.to_string ())
		{
			return row;
		}
	}
	return -1;
}

/** Whether the wallet with \p id is listed in bold, which marks the shown wallet */
bool listed_in_bold (nano_qt::wallet & wallet, nano::wallet_id const & id)
{
	auto row = wallet_row (wallet, id);
	return row >= 0 && wallet.wallets_viewer.model->item (row, 2)->font ().bold ();
}

/** Selects the row of the wallet with \p id on the wallets screen and clicks Use wallet */
void use_wallet (nano_qt::wallet & wallet, nano::wallet_id const & id)
{
	wallet.wallets_viewer.view->clearSelection ();
	if (auto row = wallet_row (wallet, id); row >= 0)
	{
		wallet.wallets_viewer.view->selectRow (row);
	}
	QTest::mouseClick (wallet.wallets_viewer.use_wallet, Qt::LeftButton);
}

/** A wallet and account reported to selection_observer */
struct selection
{
	nano::wallet_id wallet;
	nano::account account;
};
}

TEST (qt_wallet, construction)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto wallet_l = system.nodes[0]->wallets.create (nano::random_wallet_id ()).value ();
	auto key_result = wallet_l->insert_deterministic ();
	ASSERT_TRUE (key_result);
	auto key = key_result.value ();
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], wallet_l, key);
	wallet->start ();
	std::string account = key.to_account ();
	ASSERT_EQ (account, wallet->self.account_text->text ().toStdString ());
	ASSERT_EQ (1, wallet->accounts.model->rowCount ());
	auto item1 = wallet->accounts.model->item (0, 1);
	ASSERT_EQ (key.to_account (), item1->text ().toStdString ());
}

// Disabled because it does not work and it is not clearly defined what its behaviour should be:
// https://github.com/nanocurrency/nano-node/issues/3235
TEST (qt_wallet, DISABLED_status)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto wallet_l = system.nodes[0]->wallets.create (nano::random_wallet_id ()).value ();
	nano::keypair key;
	ASSERT_TRUE (wallet_l->insert_adhoc (key.prv));
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], wallet_l, key.pub);
	wallet->start ();
	auto wallet_has = [wallet] (nano_qt::status_types status_ty) {
		return wallet->active_status.active.find (status_ty) != wallet->active_status.active.end ();
	};
	ASSERT_EQ ("Status: Disconnected, Blocks: 1", wallet->status->text ().toStdString ());
	auto outer_node = nano::test::add_outer_node (system);
	nano::test::establish_tcp (system, *system.nodes[0], outer_node->network.endpoint ());
	// Because of the wallet "vulnerable" message, this won't be the message displayed.
	// However, it will still be part of the status set.
	ASSERT_FALSE (wallet_has (nano_qt::status_types::synchronizing));
	system.deadline_set (25s);
	while (!wallet_has (nano_qt::status_types::synchronizing))
	{
		test_application->processEvents ();
		ASSERT_NO_ERROR (system.poll ());
	}
	system.nodes[0]->network.purge (std::chrono::steady_clock::now () + std::chrono::seconds (5));
	while (wallet_has (nano_qt::status_types::synchronizing))
	{
		test_application->processEvents ();
	}
	ASSERT_TRUE (wallet_has (nano_qt::status_types::disconnected));
}

// this test is modelled on qt_wallet.status but it introduces another node on the network
TEST (qt_wallet, status_with_peer)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (2);
	auto wallet_l = system.nodes[0]->wallets.create (nano::random_wallet_id ()).value ();
	nano::keypair key;
	ASSERT_TRUE (wallet_l->insert_adhoc (key.prv));
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], wallet_l, key.pub);
	wallet->start ();
	auto wallet_has = [wallet] (nano_qt::status_types status_ty) {
		return wallet->active_status.active.find (status_ty) != wallet->active_status.active.end ();
	};
	// Because of the wallet "vulnerable" message, this won't be the message displayed.
	// However, it will still be part of the status set.
	system.deadline_set (25s);
	system.nodes[0]->network.purge (std::chrono::steady_clock::now () + std::chrono::seconds (5));
	while (wallet_has (nano_qt::status_types::synchronizing))
	{
		test_application->processEvents ();
		ASSERT_NO_ERROR (system.poll ());
	}
	ASSERT_TRUE (wallet_has (nano_qt::status_types::nominal));
}

TEST (qt_wallet, startup_balance)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto wallet_l = system.nodes[0]->wallets.create (nano::random_wallet_id ()).value ();
	nano::keypair key;
	ASSERT_TRUE (wallet_l->insert_adhoc (key.prv));
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], wallet_l, key.pub));
	wallet->needs_balance_refresh = true;
	wallet->start ();
	wallet->application.processEvents (QEventLoop::AllEvents);
	ASSERT_EQ ("Balance: 0 nano", wallet->self.balance_label->text ().toStdString ());
}

TEST (qt_wallet, select_account)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto wallet_l = system.nodes[0]->wallets.create (nano::random_wallet_id ()).value ();
	auto key1 = wallet_l->insert_deterministic ().value ();
	auto key2 = wallet_l->insert_deterministic ().value ();
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], wallet_l, key1);
	wallet->start ();
	ASSERT_EQ (key1, wallet->account);
	QTest::mouseClick (wallet->show_advanced, Qt::LeftButton);
	QTest::mouseClick (wallet->accounts_button, Qt::LeftButton);
	wallet->accounts.view->selectionModel ()->setCurrentIndex (wallet->accounts.model->index (0, 0), QItemSelectionModel::SelectionFlag::Select);
	QTest::mouseClick (wallet->accounts.use_account, Qt::LeftButton);
	auto key3 (wallet->account);
	wallet->accounts.view->selectionModel ()->setCurrentIndex (wallet->accounts.model->index (1, 0), QItemSelectionModel::SelectionFlag::Select);
	QTest::mouseClick (wallet->accounts.use_account, Qt::LeftButton);
	auto key4 (wallet->account);
	ASSERT_NE (key3, key4);

	// The list is populated in sorted order as it's read from store in lexical order. This may
	// be different from the insertion order.
	if (key1 < key2)
	{
		ASSERT_EQ (key2, key4);
	}
	else
	{
		ASSERT_EQ (key1, key4);
	}
}

TEST (qt_wallet, main)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto wallet_l = system.nodes[0]->wallets.create (nano::random_wallet_id ()).value ();
	nano::keypair key;
	ASSERT_TRUE (wallet_l->insert_adhoc (key.prv));
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], wallet_l, key.pub));
	wallet->start ();
	ASSERT_EQ (wallet->entry_window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->send_blocks, Qt::LeftButton);
	ASSERT_EQ (wallet->send_blocks_window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->send_blocks_back, Qt::LeftButton);
	QTest::mouseClick (wallet->settings_button, Qt::LeftButton);
	ASSERT_EQ (wallet->settings.window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->settings.back, Qt::LeftButton);
	ASSERT_EQ (wallet->entry_window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->show_advanced, Qt::LeftButton);
	ASSERT_EQ (wallet->advanced.window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->advanced.show_ledger, Qt::LeftButton);
	ASSERT_EQ (wallet->advanced.ledger_window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->advanced.ledger_back, Qt::LeftButton);
	ASSERT_EQ (wallet->advanced.window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->advanced.show_peers, Qt::LeftButton);
	ASSERT_EQ (wallet->advanced.peers_window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->advanced.peers_back, Qt::LeftButton);
	ASSERT_EQ (wallet->advanced.window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->advanced.back, Qt::LeftButton);
	ASSERT_EQ (wallet->entry_window, wallet->main_stack->currentWidget ());
}

TEST (qt_wallet, password_change)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (nano::keypair ().prv));
	nano::account account = system.wallet (0)->accounts ().front ();
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), account));
	wallet->start ();
	QTest::mouseClick (wallet->settings_button, Qt::LeftButton);
	// Password "1" should not match current empty password
	ASSERT_FALSE (system.wallet (0)->enter_password ("1"));
	// Unlock wallet with correct (empty) password before changing
	ASSERT_TRUE (system.wallet (0)->enter_password (""));
	QTest::keyClicks (wallet->settings.new_password, "1");
	QTest::keyClicks (wallet->settings.retype_password, "1");
	QTest::mouseClick (wallet->settings.change, Qt::LeftButton);
	// After password change, password "1" should work
	ASSERT_TRUE (system.wallet (0)->enter_password ("1"));
	ASSERT_EQ ("", wallet->settings.new_password->text ());
	ASSERT_EQ ("", wallet->settings.retype_password->text ());
}

TEST (qt_wallet, password_nochange)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (nano::keypair ().prv));
	nano::account account = system.wallet (0)->accounts ().front ();
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), account));
	wallet->start ();
	QTest::mouseClick (wallet->settings_button, Qt::LeftButton);
	// Wait for wallet to be initialized (password should work with empty string)
	ASSERT_TIMELY (10s, system.wallet (0)->enter_password ("").has_value ());
	// Verify empty password works
	ASSERT_TRUE (system.wallet (0)->enter_password (""));
	// Try to change password with mismatched retype
	QTest::keyClicks (wallet->settings.new_password, "1");
	QTest::keyClicks (wallet->settings.retype_password, "2");
	QTest::mouseClick (wallet->settings.change, Qt::LeftButton);
	// Password should still be empty after failed change
	ASSERT_TRUE (system.wallet (0)->enter_password (""));
	ASSERT_EQ ("1", wallet->settings.new_password->text ());
	ASSERT_EQ ("", wallet->settings.retype_password->text ());
}

TEST (qt_wallet, enter_password)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (2);
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (nano::keypair ().prv));
	nano::account account = system.wallet (0)->accounts ().front ();
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), account));
	wallet->start ();
	ASSERT_NE (-1, wallet->settings.layout->indexOf (wallet->settings.password));
	ASSERT_NE (-1, wallet->settings.layout->indexOf (wallet->settings.lock_toggle));
	ASSERT_NE (-1, wallet->settings.layout->indexOf (wallet->settings.back));
	// The wallet UI always starts as locked, so we lock it then unlock it again to update the UI.
	// This should never be a problem in actual use, as in reality, the wallet does start locked.
	QTest::mouseClick (wallet->settings.lock_toggle, Qt::LeftButton);
	QTest::mouseClick (wallet->settings.lock_toggle, Qt::LeftButton);
	test_application->processEvents ();
	ASSERT_NE (wallet->status->text ().toStdString ().rfind ("Status: Wallet password empty", 0), std::string::npos);
	ASSERT_TRUE (system.wallet (0)->rekey ("abc"));
	QTest::mouseClick (wallet->settings_button, Qt::LeftButton);
	QTest::mouseClick (wallet->settings.lock_toggle, Qt::LeftButton);
	test_application->processEvents ();
	ASSERT_NE (wallet->status->text ().toStdString ().rfind ("Status: Wallet locked", 0), std::string::npos);
	wallet->settings.new_password->setText ("");
	QTest::keyClicks (wallet->settings.password, "abc");
	QTest::mouseClick (wallet->settings.lock_toggle, Qt::LeftButton);
	auto is_running_status = [&wallet] () -> bool {
		test_application->processEvents ();
		return wallet->status->text ().toStdString ().rfind ("Status: Running", 0) != std::string::npos;
	};
	ASSERT_TIMELY (5s, is_running_status ());
	ASSERT_EQ ("", wallet->settings.password->text ());
}

TEST (qt_wallet, send)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (2);
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv));
	auto key1 = system.wallet (1)->insert_adhoc (nano::keypair ().prv).value ();
	auto account (nano::dev::genesis_key.pub);
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), account));
	wallet->start ();
	ASSERT_NE (wallet->rendering_ratio, nano::raw_ratio);
	QTest::mouseClick (wallet->send_blocks, Qt::LeftButton);
	QTest::keyClicks (wallet->send_account, key1.to_account ().c_str ());
	QTest::keyClicks (wallet->send_count, "2.03");
	QTest::mouseClick (wallet->send_blocks_send, Qt::LeftButton);
	system.deadline_set (10s);
	while (wallet->node.balance (key1).is_zero ())
	{
		ASSERT_NO_ERROR (system.poll ());
	}
	nano::uint128_t amount (wallet->node.balance (key1));
	ASSERT_EQ (2 * wallet->rendering_ratio + (3 * wallet->rendering_ratio / 100), amount);
	QTest::mouseClick (wallet->send_blocks_back, Qt::LeftButton);
	QTest::mouseClick (wallet->show_advanced, Qt::LeftButton);
	QTest::mouseClick (wallet->advanced.show_ledger, Qt::LeftButton);
	QTest::mouseClick (wallet->advanced.ledger_refresh, Qt::LeftButton);
	ASSERT_EQ (2, wallet->advanced.ledger_model->rowCount ());
	ASSERT_EQ (3, wallet->advanced.ledger_model->columnCount ());
	auto item (wallet->advanced.ledger_model->itemFromIndex (wallet->advanced.ledger_model->index (0, 1)));
	auto other_item (wallet->advanced.ledger_model->itemFromIndex (wallet->advanced.ledger_model->index (1, 1)));
	// this seems somewhat random
	ASSERT_TRUE (("2" == item->text ()) || ("2" == other_item->text ()));
}

TEST (qt_wallet, send_locked)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv));
	nano::keypair key1;
	{
		ASSERT_FALSE (system.wallet (0)->enter_password ("0"));
	}
	auto account (nano::dev::genesis_key.pub);
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), account));
	wallet->start ();
	QTest::mouseClick (wallet->send_blocks, Qt::LeftButton);
	QTest::keyClicks (wallet->send_account, key1.pub.to_account ().c_str ());
	QTest::keyClicks (wallet->send_count, "2");
	QTest::mouseClick (wallet->send_blocks_send, Qt::LeftButton);
	system.deadline_set (10s);
	while (!wallet->send_blocks_send->isEnabled ())
	{
		test_application->processEvents ();
		ASSERT_NO_ERROR (system.poll ());
	}
}

// Test disabled because it's failing intermittently.
// PR in which it got disabled: https://github.com/nanocurrency/nano-node/pull/3629
// Issue for investigating it: https://github.com/nanocurrency/nano-node/issues/3642
TEST (qt_wallet, DISABLED_process_block)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	nano::block_hash latest (system.nodes[0]->latest (nano::dev::genesis_key.pub));
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (nano::keypair ().prv));
	nano::account account = system.wallet (0)->accounts ().front ();
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), account));
	wallet->start ();
	ASSERT_EQ ("Process", wallet->block_entry.process->text ());
	ASSERT_EQ ("Back", wallet->block_entry.back->text ());
	nano::keypair key1;
	ASSERT_EQ (wallet->entry_window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->show_advanced, Qt::LeftButton);
	QTest::mouseClick (wallet->advanced.enter_block, Qt::LeftButton);
	ASSERT_EQ (wallet->block_entry.window, wallet->main_stack->currentWidget ());
	nano::send_block send (latest, key1.pub, 0, nano::dev::genesis_key.prv, nano::dev::genesis_key.pub, *system.work.generate (latest));
	std::string previous = send.hashables.previous.to_string ();
	std::string balance = send.hashables.balance.to_string ();
	std::string signature = send.signature.to_string ();
	std::string block_json;
	send.serialize_json (block_json);
	block_json.erase (std::remove (block_json.begin (), block_json.end (), '\n'), block_json.end ());
	QTest::keyClicks (wallet->block_entry.block, QString::fromStdString (block_json));
	QTest::mouseClick (wallet->block_entry.process, Qt::LeftButton);
	{
		auto transaction (system.nodes[0]->ledger.tx_begin_read ());
		system.deadline_set (10s);
		while (system.nodes[0]->ledger.any.block_exists (transaction, send.hash ()))
		{
			ASSERT_NO_ERROR (system.poll ());
		}
	}
	QTest::mouseClick (wallet->block_entry.back, Qt::LeftButton);
	ASSERT_EQ (wallet->advanced.window, wallet->main_stack->currentWidget ());
}

TEST (qt_wallet, create_send)
{
	nano_qt::eventloop_processor processor;
	nano::keypair key;
	nano::test::system system (1);
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv));
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (key.prv));
	auto account (nano::dev::genesis_key.pub);
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), account));
	wallet->start ();
	wallet->client_window->show ();
	QTest::mouseClick (wallet->show_advanced, Qt::LeftButton);
	QTest::mouseClick (wallet->advanced.create_block, Qt::LeftButton);
	QTest::mouseClick (wallet->block_creation.send, Qt::LeftButton);
	QTest::keyClicks (wallet->block_creation.account, nano::dev::genesis_key.pub.to_account ().c_str ());
	QTest::keyClicks (wallet->block_creation.amount, "100000000000000000000");
	QTest::keyClicks (wallet->block_creation.destination, key.pub.to_account ().c_str ());
	QTest::mouseClick (wallet->block_creation.create, Qt::LeftButton);
	std::string json (wallet->block_creation.block->toPlainText ().toStdString ());
	ASSERT_FALSE (json.empty ());
	boost::property_tree::ptree tree1;
	std::stringstream istream (json);
	boost::property_tree::read_json (istream, tree1);
	bool error (false);
	auto send = std::make_shared<nano::state_block> (error, tree1);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::block_status::progress, system.nodes[0]->process (send));
	ASSERT_EQ (nano::block_status::old, system.nodes[0]->process (send));
}

TEST (qt_wallet, create_open_receive)
{
	nano_qt::eventloop_processor processor;
	nano::keypair key;
	nano::test::system system (1);
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv));
	system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = 100 });
	nano::block_hash latest1 (system.nodes[0]->latest (nano::dev::genesis_key.pub));
	system.wallet (0)->send ({ .source = nano::dev::genesis_key.pub, .destination = key.pub, .amount = 100 });
	nano::block_hash latest2 (system.nodes[0]->latest (nano::dev::genesis_key.pub));
	ASSERT_NE (latest1, latest2);
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (key.prv));
	auto account (nano::dev::genesis_key.pub);
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), account));
	wallet->start ();
	wallet->client_window->show ();
	QTest::mouseClick (wallet->show_advanced, Qt::LeftButton);
	QTest::mouseClick (wallet->advanced.create_block, Qt::LeftButton);
	wallet->block_creation.open->click ();
	QTest::keyClicks (wallet->block_creation.source, latest1.to_string ().c_str ());
	QTest::keyClicks (wallet->block_creation.representative, nano::dev::genesis_key.pub.to_account ().c_str ());
	QTest::mouseClick (wallet->block_creation.create, Qt::LeftButton);
	std::string json1 (wallet->block_creation.block->toPlainText ().toStdString ());
	ASSERT_FALSE (json1.empty ());
	boost::property_tree::ptree tree1;
	std::stringstream istream1 (json1);
	boost::property_tree::read_json (istream1, tree1);
	bool error (false);
	auto open = std::make_shared<nano::state_block> (error, tree1);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::block_status::progress, system.nodes[0]->process (open));
	ASSERT_EQ (nano::block_status::old, system.nodes[0]->process (open));
	wallet->block_creation.block->clear ();
	wallet->block_creation.source->clear ();
	wallet->block_creation.receive->click ();
	QTest::keyClicks (wallet->block_creation.source, latest2.to_string ().c_str ());
	QTest::mouseClick (wallet->block_creation.create, Qt::LeftButton);
	std::string json2 (wallet->block_creation.block->toPlainText ().toStdString ());
	ASSERT_FALSE (json2.empty ());
	boost::property_tree::ptree tree2;
	std::stringstream istream2 (json2);
	boost::property_tree::read_json (istream2, tree2);
	bool error2 (false);
	auto receive = std::make_shared<nano::state_block> (error2, tree2);
	ASSERT_FALSE (error2);
	ASSERT_EQ (nano::block_status::progress, system.nodes[0]->process (receive));
	ASSERT_EQ (nano::block_status::old, system.nodes[0]->process (receive));
}

TEST (qt_wallet, create_change)
{
	nano_qt::eventloop_processor processor;
	nano::keypair key;
	nano::test::system system (1);
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv));
	auto account (nano::dev::genesis_key.pub);
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), account));
	wallet->start ();
	wallet->client_window->show ();
	QTest::mouseClick (wallet->show_advanced, Qt::LeftButton);
	QTest::mouseClick (wallet->advanced.create_block, Qt::LeftButton);
	wallet->block_creation.change->click ();
	QTest::keyClicks (wallet->block_creation.account, nano::dev::genesis_key.pub.to_account ().c_str ());
	QTest::keyClicks (wallet->block_creation.representative, key.pub.to_account ().c_str ());
	wallet->block_creation.create->click ();
	std::string json (wallet->block_creation.block->toPlainText ().toStdString ());
	ASSERT_FALSE (json.empty ());
	boost::property_tree::ptree tree1;
	std::stringstream istream (json);
	boost::property_tree::read_json (istream, tree1);
	bool error (false);
	auto change = std::make_shared<nano::state_block> (error, tree1);
	ASSERT_FALSE (error);
	ASSERT_EQ (nano::block_status::progress, system.nodes[0]->process (change));
	ASSERT_EQ (nano::block_status::old, system.nodes[0]->process (change));
}

TEST (qt_wallet, history_short_text)
{
	nano_qt::eventloop_processor processor;
	nano::keypair key;
	nano::test::system system (1);
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (key.prv));
	nano::account account = system.wallet (0)->accounts ().front ();
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), account));
	nano::logger logger;
	nano::stats stats{ logger };
	auto store = nano::test::make_store (logger, stats);
	nano::ledger ledger (*store, nano::dev::network_params, stats, logger);
	{
		auto transaction (ledger.tx_begin_write ());
		nano::keypair key;
		auto latest (ledger.any.account_head (transaction, nano::dev::genesis_key.pub));
		auto send = std::make_shared<nano::send_block> (latest, nano::dev::genesis_key.pub, 0, nano::dev::genesis_key.prv, nano::dev::genesis_key.pub, *system.work.generate (latest));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send));
		auto receive = std::make_shared<nano::receive_block> (send->hash (), send->hash (), nano::dev::genesis_key.prv, nano::dev::genesis_key.pub, *system.work.generate (send->hash ()));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive));
		auto change = std::make_shared<nano::change_block> (receive->hash (), key.pub, nano::dev::genesis_key.prv, nano::dev::genesis_key.pub, *system.work.generate (receive->hash ()));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, change));
	}
	nano_qt::history history (ledger, nano::dev::genesis_key.pub, *wallet);
	history.refresh ();
	ASSERT_EQ (4, history.model->rowCount ());
}

TEST (qt_wallet, history_pruned_source)
{
	if (nano::default_database_backend () == nano::database_backend::rocksdb)
	{
		// Don't test this in rocksdb mode
		GTEST_SKIP ();
	}

	nano_qt::eventloop_processor processor;
	nano::keypair key;
	nano::test::system system (1);
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (key.prv));
	nano::account account = system.wallet (0)->accounts ().front ();
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), account));
	nano::logger logger;
	nano::stats stats{ logger };
	auto store = nano::test::make_store (logger, stats);
	nano::ledger ledger (*store, nano::dev::network_params, stats, logger, nano::ledger_options{ .enable_pruning = true, .enable_topo_index = false });
	nano::block_hash next_pruning;
	// Basic pruning for legacy blocks. Previous block is pruned, source is pruned
	{
		auto transaction = ledger.tx_begin_write ();
		auto latest (ledger.any.account_head (transaction, nano::dev::genesis_key.pub));
		auto send1 = std::make_shared<nano::send_block> (latest, nano::dev::genesis_key.pub, nano::dev::constants.genesis_amount - 100, nano::dev::genesis_key.prv, nano::dev::genesis_key.pub, *system.work.generate (latest));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send1));
		auto send2 = std::make_shared<nano::send_block> (send1->hash (), key.pub, nano::dev::constants.genesis_amount - 200, nano::dev::genesis_key.prv, nano::dev::genesis_key.pub, *system.work.generate (send1->hash ()));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send2));
		auto receive1 = std::make_shared<nano::receive_block> (send2->hash (), send1->hash (), nano::dev::genesis_key.prv, nano::dev::genesis_key.pub, *system.work.generate (send2->hash ()));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive1));
		auto open = std::make_shared<nano::open_block> (send2->hash (), key.pub, key.pub, key.prv, key.pub, *system.work.generate (key.pub));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open));
		ledger.cement (transaction, send1->hash ());
		ASSERT_EQ (1, ledger.pruning_action (transaction, send1->hash (), 2));
		next_pruning = send2->hash ();
	}
	// Set rendering ration to raw units
	ASSERT_NE (wallet->rendering_ratio, nano::raw_ratio);
	wallet->rendering_ratio = nano::raw_ratio;
	// Genesis account pruned values
	nano_qt::history history1 (ledger, nano::dev::genesis_key.pub, *wallet);
	history1.refresh ();
	ASSERT_EQ (2, history1.model->rowCount ());
	// Source block send1 is removed
	auto type1 (history1.model->item (0, 0));
	ASSERT_EQ ("Receive (pruned source)", type1->text ().toStdString ());
	// Source block account is unknown
	auto account1 (history1.model->item (0, 1));
	ASSERT_EQ (nano::account (0).to_account (), account1->text ().toStdString ());
	// Amount is known because previous block (send2) isn't removed
	auto amount1 (history1.model->item (0, 2));
	ASSERT_EQ ("100 raw", amount1->text ().toStdString ());
	// Last not pruned block in chain (send2)
	auto type2 (history1.model->item (1, 0));
	ASSERT_EQ ("Send (pruned)", type2->text ().toStdString ());
	auto account2 (history1.model->item (1, 1));
	// Amount is unknown because previous block (send1) is removed
	ASSERT_EQ (key.pub.to_account (), account2->text ().toStdString ());
	auto amount2 (history1.model->item (1, 2));
	ASSERT_EQ ("0 raw", amount2->text ().toStdString ());
	// New account pruned values
	nano_qt::history history2 (ledger, key.pub, *wallet);
	history2.refresh ();
	ASSERT_EQ (1, history2.model->rowCount ());
	auto type3 (history2.model->item (0, 0));
	ASSERT_EQ ("Receive", type3->text ().toStdString ());
	// Source block (send2) account is known
	auto account3 (history2.model->item (0, 1));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), account3->text ().toStdString ());
	auto amount3 (history2.model->item (0, 2));
	ASSERT_EQ ("100 raw", amount3->text ().toStdString ());
	// Additional legacy test
	{
		auto transaction = ledger.tx_begin_write ();
		ledger.cement (transaction, next_pruning);
		ASSERT_EQ (1, ledger.pruning_action (transaction, next_pruning, 2));
	}
	// Genesis account pruned values
	history1.refresh ();
	ASSERT_EQ (1, history1.model->rowCount ());
	auto type4 (history1.model->item (0, 0));
	ASSERT_EQ ("Receive (pruned)", type4->text ().toStdString ());
	auto account4 (history1.model->item (0, 1));
	ASSERT_EQ (nano::account (0).to_account (), account4->text ().toStdString ());
	// Amount is unknown because previous block (send2) is removed
	auto amount4 (history1.model->item (0, 2));
	ASSERT_EQ ("0 raw", amount4->text ().toStdString ());
	// New account pruned values
	history2.refresh ();
	ASSERT_EQ (1, history2.model->rowCount ());
	auto type5 (history2.model->item (0, 0));
	ASSERT_EQ ("Receive (pruned source)", type5->text ().toStdString ());
	// Source block (send2) account is unknown
	auto account5 (history2.model->item (0, 1));
	ASSERT_EQ (nano::account (0).to_account (), account5->text ().toStdString ());
	auto amount5 (history2.model->item (0, 2));
	ASSERT_EQ ("100 raw", amount5->text ().toStdString ());
	// Pruning for state blocks. Previous block is pruned, source is pruned
	{
		auto transaction = ledger.tx_begin_write ();
		auto latest (ledger.any.account_head (transaction, nano::dev::genesis_key.pub));
		auto send3 = std::make_shared<nano::state_block> (nano::dev::genesis_key.pub, latest, nano::dev::genesis_key.pub, nano::dev::constants.genesis_amount - 200, key.pub, nano::dev::genesis_key.prv, nano::dev::genesis_key.pub, *system.work.generate (latest));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send3));
		auto latest_key (ledger.any.account_head (transaction, key.pub));
		auto receive2 = std::make_shared<nano::state_block> (key.pub, latest_key, key.pub, 200, send3->hash (), key.prv, key.pub, *system.work.generate (latest_key));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, receive2));
		ledger.cement (transaction, latest);
		ASSERT_EQ (1, ledger.pruning_action (transaction, latest, 2));
		ledger.cement (transaction, latest_key);
		ASSERT_EQ (1, ledger.pruning_action (transaction, latest_key, 2));
	}
	// Genesis account pruned values
	history1.refresh ();
	ASSERT_EQ (1, history1.model->rowCount ());
	auto type6 (history1.model->item (0, 0));
	ASSERT_EQ ("Send (pruned)", type6->text ().toStdString ());
	auto account6 (history1.model->item (0, 1));
	ASSERT_EQ (key.pub.to_account (), account6->text ().toStdString ());
	// Amount is unknown because previous block (receive1) is removed
	auto amount6 (history1.model->item (0, 2));
	ASSERT_EQ ("0 raw", amount6->text ().toStdString ());
	// New account pruned values
	history2.refresh ();
	ASSERT_EQ (1, history2.model->rowCount ());
	auto type7 (history2.model->item (0, 0));
	ASSERT_EQ ("Receive (pruned)", type7->text ().toStdString ());
	// Source block (send3) account is known
	auto account7 (history2.model->item (0, 1));
	ASSERT_EQ (nano::dev::genesis_key.pub.to_account (), account7->text ().toStdString ());
	// Amount is unknown because previous block (receive1) is removed
	auto amount7 (history2.model->item (0, 2));
	ASSERT_EQ ("0 raw", amount7->text ().toStdString ());
	// Pruning for state blocks. Change state block
	{
		auto transaction = ledger.tx_begin_write ();
		auto latest (ledger.any.account_head (transaction, nano::dev::genesis_key.pub));
		auto change = std::make_shared<nano::state_block> (nano::dev::genesis_key.pub, latest, key.pub, nano::dev::constants.genesis_amount - 200, 0, nano::dev::genesis_key.prv, nano::dev::genesis_key.pub, *system.work.generate (latest));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, change));
		ledger.cement (transaction, latest);
		ASSERT_EQ (1, ledger.pruning_action (transaction, latest, 2));
	}
	// Genesis account pruned values
	history1.refresh ();
	ASSERT_EQ (1, history1.model->rowCount ());
	auto type8 (history1.model->item (0, 0));
	ASSERT_EQ ("Change (pruned)", type8->text ().toStdString ());
	auto account8 (history1.model->item (0, 1));
	ASSERT_EQ (key.pub.to_account (), account8->text ().toStdString ());
	// Amount is 0 for change blocks
	auto amount8 (history1.model->item (0, 2));
	ASSERT_EQ ("0 raw", amount8->text ().toStdString ());
	// New account pruned values
	history2.refresh ();
	ASSERT_EQ (1, history2.model->rowCount ());
	auto type9 (history2.model->item (0, 0));
	ASSERT_EQ ("Receive (pruned)", type9->text ().toStdString ());
	// Source block (send3) account is unknown
	auto account9 (history2.model->item (0, 1));
	ASSERT_EQ (nano::account (0).to_account (), account9->text ().toStdString ());
	// Amount is unknown because previous block (receive1) is removed
	auto amount9 (history2.model->item (0, 2));
	ASSERT_EQ ("0 raw", amount9->text ().toStdString ());
	// Pruning for state blocks. Open state block
	nano::keypair key2;
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (key2.prv));
	{
		auto transaction = ledger.tx_begin_write ();
		auto latest_key (ledger.any.account_head (transaction, key.pub));
		auto send4 = std::make_shared<nano::state_block> (key.pub, latest_key, key.pub, 100, key2.pub, key.prv, key.pub, *system.work.generate (latest_key));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, send4));
		auto open2 = std::make_shared<nano::state_block> (key2.pub, 0, key2.pub, 100, send4->hash (), key2.prv, key2.pub, *system.work.generate (key2.pub));
		ASSERT_EQ (nano::block_status::progress, ledger.process (transaction, open2));
		ledger.cement (transaction, latest_key);
		ASSERT_EQ (1, ledger.pruning_action (transaction, latest_key, 2));
	}
	// New account (key) pruned values
	history2.refresh ();
	ASSERT_EQ (1, history2.model->rowCount ());
	auto type10 (history2.model->item (0, 0));
	ASSERT_EQ ("Send (pruned)", type10->text ().toStdString ());
	auto account10 (history2.model->item (0, 1));
	ASSERT_EQ (key2.pub.to_account (), account10->text ().toStdString ());
	// Amount is unknown because previous block (receive2) is removed
	auto amount10 (history2.model->item (0, 2));
	ASSERT_EQ ("0 raw", amount10->text ().toStdString ());
	// Account (key2) pruned values
	nano_qt::history history3 (ledger, key2.pub, *wallet);
	history3.refresh ();
	ASSERT_EQ (1, history3.model->rowCount ());
	// Type is "Receive" for open block because source block (send4) isn't removed
	auto type11 (history3.model->item (0, 0));
	ASSERT_EQ ("Receive", type11->text ().toStdString ());
	auto account11 (history3.model->item (0, 1));
	ASSERT_EQ (key.pub.to_account (), account11->text ().toStdString ());
	// Amount is known for open blocks
	auto amount11 (history3.model->item (0, 2));
	ASSERT_EQ ("100 raw", amount11->text ().toStdString ());
}

TEST (qt_wallet, startup_work)
{
	nano_qt::eventloop_processor processor;
	nano::keypair key;
	nano::test::system system (1);
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (key.prv));
	nano::account account = system.wallet (0)->accounts ().front ();
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), account));
	wallet->start ();
	QTest::mouseClick (wallet->show_advanced, Qt::LeftButton);
	auto work1_result = wallet->wallet_m->get_work (nano::dev::genesis_key.pub);
	ASSERT_FALSE (work1_result);
	QTest::mouseClick (wallet->accounts_button, Qt::LeftButton);
	QTest::keyClicks (wallet->accounts.account_key_line, "34F0A37AAD20F4A260F0A5B3CB3D7FB50673212263E58A380BC10474BB039CE4");
	QTest::mouseClick (wallet->accounts.account_key_button, Qt::LeftButton);
	// Wait until genesis key is added to wallet and usable work is generated
	auto has_work = [&] (nano::public_key const & account) {
		auto result = wallet->wallet_m->get_work (account);
		return result && result.value () != 0;
	};
	ASSERT_TIMELY (10s, has_work (nano::dev::genesis_key.pub));
}

TEST (qt_wallet, block_viewer)
{
	nano_qt::eventloop_processor processor;
	nano::keypair key;
	nano::test::system system (1);
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (key.prv));
	nano::account account = system.wallet (0)->accounts ().front ();
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), account));
	wallet->start ();
	QTest::mouseClick (wallet->show_advanced, Qt::LeftButton);
	ASSERT_NE (-1, wallet->advanced.layout->indexOf (wallet->advanced.block_viewer));
	QTest::mouseClick (wallet->advanced.block_viewer, Qt::LeftButton);
	ASSERT_EQ (wallet->block_viewer.window, wallet->main_stack->currentWidget ());
	nano::block_hash latest (system.nodes[0]->latest (nano::dev::genesis_key.pub));
	QTest::keyClicks (wallet->block_viewer.hash, latest.to_string ().c_str ());
	QTest::mouseClick (wallet->block_viewer.retrieve, Qt::LeftButton);
	ASSERT_FALSE (wallet->block_viewer.block->toPlainText ().toStdString ().empty ());
	QTest::mouseClick (wallet->block_viewer.back, Qt::LeftButton);
	ASSERT_EQ (wallet->advanced.window, wallet->main_stack->currentWidget ());
}

TEST (qt_wallet, import)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (2);
	std::string json;
	nano::keypair key1;
	nano::keypair key2;
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (key1.prv));
	system.wallet (0)->serialize_json (json);
	ASSERT_TRUE (system.wallet (1)->insert_adhoc (key2.prv));
	auto path{ nano::unique_path () / "wallet.json" };
	{
		std::ofstream stream;
		stream.open (path.string ().c_str ());
		stream << json;
	}
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[1], system.wallet (1), key2.pub));
	wallet->start ();
	QTest::mouseClick (wallet->show_advanced, Qt::LeftButton);
	ASSERT_EQ (wallet->advanced.window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->accounts_button, Qt::LeftButton);
	ASSERT_EQ (wallet->accounts.window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->accounts.import_wallet, Qt::LeftButton);
	ASSERT_EQ (wallet->import.window, wallet->main_stack->currentWidget ());
	QTest::keyClicks (wallet->import.filename, path.string ().c_str ());
	QTest::keyClicks (wallet->import.password, "");
	ASSERT_FALSE (system.wallet (1)->exists (key1.pub));
	QTest::mouseClick (wallet->import.perform, Qt::LeftButton);
	ASSERT_TRUE (system.wallet (1)->exists (key1.pub));

	// The dialog took the import as done and cleared the file name for the next one
	ASSERT_TRUE (wallet->import.filename->text ().isEmpty ());
}

TEST (qt_wallet, republish)
{
	nano_qt::eventloop_processor processor;

	// Configure nodes to disable bootstrap, election schedulers, and other background processes for test isolation
	nano::node_flags node_flags;
	node_flags.disable_elections = true;
	nano::node_config node_config;
	node_config.bootstrap->enable = false;

	nano::test::system system;
	auto & node1 = *system.add_node (node_config, node_flags);
	auto & node2 = *system.add_node (node_config, node_flags);

	ASSERT_TRUE (system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv));
	nano::keypair key;
	nano::block_hash hash;
	{
		auto transaction = node1.ledger.tx_begin_write ();
		auto latest (node1.ledger.any.account_head (transaction, nano::dev::genesis_key.pub));
		auto block = std::make_shared<nano::send_block> (latest, key.pub, 0, nano::dev::genesis_key.prv, nano::dev::genesis_key.pub, *system.work.generate (latest));
		hash = block->hash ();
		ASSERT_EQ (nano::block_status::progress, node1.ledger.process (transaction, block));
	}

	// Ensure node2 does not have the block initially
	ASSERT_FALSE (node2.ledger.any.block_exists (node2.ledger.tx_begin_read (), hash));

	auto account (nano::dev::genesis_key.pub);
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, node1, system.wallet (0), account));
	wallet->start ();
	QTest::mouseClick (wallet->show_advanced, Qt::LeftButton);
	ASSERT_EQ (wallet->advanced.window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->advanced.block_viewer, Qt::LeftButton);
	ASSERT_EQ (wallet->block_viewer.window, wallet->main_stack->currentWidget ());
	QTest::keyClicks (wallet->block_viewer.hash, hash.to_string ().c_str ());

	// Verify the block exists in node1 before rebroadcast
	ASSERT_TRUE (node1.ledger.any.block_exists (node1.ledger.tx_begin_read (), hash));

	QTest::mouseClick (wallet->block_viewer.rebroadcast, Qt::LeftButton);

	// Now verify that the block was received by node2 due to the rebroadcast
	ASSERT_TIMELY (10s, node2.ledger.any.block_exists (node2.ledger.tx_begin_read (), hash));
}

TEST (qt_wallet, ignore_empty_adhoc)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	nano::keypair key1;
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (key1.prv));
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), key1.pub));
	wallet->start ();
	QTest::mouseClick (wallet->show_advanced, Qt::LeftButton);
	ASSERT_EQ (wallet->advanced.window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->accounts_button, Qt::LeftButton);
	ASSERT_EQ (wallet->accounts.window, wallet->main_stack->currentWidget ());
	QTest::keyClicks (wallet->accounts.account_key_line, nano::dev::genesis_key.prv.to_string ().c_str ());
	QTest::mouseClick (wallet->accounts.account_key_button, Qt::LeftButton);
	ASSERT_EQ (1, wallet->accounts.model->rowCount ());
	ASSERT_EQ (0, wallet->accounts.account_key_line->text ().length ());
	nano::keypair key;
	QTest::keyClicks (wallet->accounts.account_key_line, key.prv.to_string ().c_str ());
	QTest::mouseClick (wallet->accounts.account_key_button, Qt::LeftButton);
	ASSERT_EQ (1, wallet->accounts.model->rowCount ());
	ASSERT_EQ (0, wallet->accounts.account_key_line->text ().length ());
	QTest::mouseClick (wallet->accounts.create_account, Qt::LeftButton);
	test_application->processEvents ();
	test_application->processEvents ();
	ASSERT_EQ (2, wallet->accounts.model->rowCount ());
}

TEST (qt_wallet, change_seed)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto key1 = system.wallet (0)->insert_deterministic ().value ();
	ASSERT_TRUE (system.wallet (0)->insert_deterministic ());
	auto seed3 = system.wallet (0)->get_seed ();
	ASSERT_TRUE (seed3);
	auto wallet_key (key1);
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), wallet_key));
	wallet->start ();
	QTest::mouseClick (wallet->show_advanced, Qt::LeftButton);
	ASSERT_EQ (wallet->advanced.window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->accounts_button, Qt::LeftButton);
	ASSERT_EQ (wallet->accounts.window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->accounts.import_wallet, Qt::LeftButton);
	ASSERT_EQ (wallet->import.window, wallet->main_stack->currentWidget ());
	nano::raw_key seed;
	seed.clear ();
	QTest::keyClicks (wallet->import.seed, seed.to_string ().c_str ());
	auto seed1 = system.wallet (0)->get_seed ();
	ASSERT_TRUE (seed1);
	ASSERT_NE (seed, seed1.value ());
	ASSERT_TRUE (system.wallet (0)->exists (key1));
	ASSERT_EQ (2, wallet->accounts.model->rowCount ());
	QTest::mouseClick (wallet->import.import_seed, Qt::LeftButton);
	ASSERT_EQ (2, wallet->accounts.model->rowCount ());
	QTest::keyClicks (wallet->import.clear_line, "clear keys");
	QTest::mouseClick (wallet->import.import_seed, Qt::LeftButton);
	ASSERT_EQ (1, wallet->accounts.model->rowCount ());
	ASSERT_TRUE (wallet->import.clear_line->text ().toStdString ().empty ());
	auto seed2 = system.wallet (0)->get_seed ();
	ASSERT_TRUE (seed2);
	ASSERT_EQ (seed, seed2.value ());
	ASSERT_FALSE (system.wallet (0)->exists (key1));
	ASSERT_NE (key1, wallet->account);
	auto key2 (wallet->account);
	ASSERT_TRUE (system.wallet (0)->exists (key2));
	QTest::keyClicks (wallet->import.seed, seed3.value ().to_string ().c_str ());
	QTest::keyClicks (wallet->import.clear_line, "clear keys");
	QTest::mouseClick (wallet->import.import_seed, Qt::LeftButton);
	ASSERT_EQ (key1, wallet->account);
	ASSERT_FALSE (system.wallet (0)->exists (key2));
	ASSERT_TRUE (system.wallet (0)->exists (key1));
}

TEST (qt_wallet, seed_work_generation)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto key1 = system.wallet (0)->insert_deterministic ().value ();
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), key1));
	wallet->start ();
	QTest::mouseClick (wallet->show_advanced, Qt::LeftButton);
	ASSERT_EQ (wallet->advanced.window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->accounts_button, Qt::LeftButton);
	ASSERT_EQ (wallet->accounts.window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->accounts.import_wallet, Qt::LeftButton);
	ASSERT_EQ (wallet->import.window, wallet->main_stack->currentWidget ());
	nano::raw_key seed;
	auto prv = nano::deterministic_key (seed, 0);
	auto pub (nano::pub_key (prv));
	QTest::keyClicks (wallet->import.seed, seed.to_string ().c_str ());
	QTest::keyClicks (wallet->import.clear_line, "clear keys");
	nano::wallet::wallet_result<uint64_t> work_result = nano::error_wallet::account_not_found;
	QTest::mouseClick (wallet->import.import_seed, Qt::LeftButton);
	system.deadline_set (10s);
	while (!work_result || work_result.value () == 0)
	{
		auto ec = system.poll ();
		work_result = system.wallet (0)->get_work (pub);
		ASSERT_NO_ERROR (ec);
	}
	auto transaction = system.nodes[0]->ledger.tx_begin_read ();
	ASSERT_GE (nano::dev::network_params.work.difficulty (nano::work_version::work_1, system.nodes[0]->ledger.latest_root (transaction, pub), work_result.value ()), system.nodes[0]->default_difficulty (nano::work_version::work_1));
}

TEST (qt_wallet, backup_seed)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto key1 = system.wallet (0)->insert_deterministic ().value ();
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), key1));
	wallet->start ();
	QTest::mouseClick (wallet->show_advanced, Qt::LeftButton);
	ASSERT_EQ (wallet->advanced.window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->accounts_button, Qt::LeftButton);
	ASSERT_EQ (wallet->accounts.window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->accounts.backup_seed, Qt::LeftButton);
	auto seed = system.wallet (0)->get_seed ();
	ASSERT_TRUE (seed);
	ASSERT_EQ (seed.value ().to_string (), test_application->clipboard ()->text ().toStdString ());
}

TEST (qt_wallet, import_locked)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto key1 = system.wallet (0)->insert_deterministic ().value ();
	ASSERT_TRUE (system.wallet (0)->rekey ("1"));
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), key1));
	wallet->start ();
	QTest::mouseClick (wallet->show_advanced, Qt::LeftButton);
	ASSERT_EQ (wallet->advanced.window, wallet->main_stack->currentWidget ());
	QTest::mouseClick (wallet->accounts_button, Qt::LeftButton);
	ASSERT_EQ (wallet->accounts.window, wallet->main_stack->currentWidget ());
	nano::raw_key seed1;
	seed1.clear ();
	QTest::keyClicks (wallet->import.seed, seed1.to_string ().c_str ());
	QTest::keyClicks (wallet->import.clear_line, "clear keys");
	ASSERT_FALSE (system.wallet (0)->enter_password (""));
	QTest::mouseClick (wallet->import.import_seed, Qt::LeftButton);
	auto seed2 = system.wallet (0)->get_seed ();
	ASSERT_FALSE (seed2);
	ASSERT_EQ (seed2.error (), nano::error_wallet::wallet_locked);
	ASSERT_TRUE (system.wallet (0)->enter_password ("1"));
	QTest::mouseClick (wallet->import.import_seed, Qt::LeftButton);
	auto seed3 = system.wallet (0)->get_seed ();
	ASSERT_TRUE (seed3);
	ASSERT_EQ (seed1, seed3.value ());
}

TEST (qt_wallet, epoch_2_validation)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto & node = system.nodes[0];

	// Upgrade the genesis account to epoch 2
	ASSERT_NE (nullptr, system.upgrade_genesis_epoch (*node, nano::epoch::epoch_1));
	ASSERT_NE (nullptr, system.upgrade_genesis_epoch (*node, nano::epoch::epoch_2));

	ASSERT_TRUE (system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv));

	auto account (nano::dev::genesis_key.pub);
	auto wallet (std::make_shared<nano_qt::wallet> (*test_application, processor, *node, system.wallet (0), account));
	wallet->start ();
	wallet->client_window->show ();

	QTest::mouseClick (wallet->show_advanced, Qt::LeftButton);
	QTest::mouseClick (wallet->advanced.create_block, Qt::LeftButton);

	auto create_and_process = [&] () -> nano::block_hash {
		wallet->block_creation.create->click ();
		std::string json (wallet->block_creation.block->toPlainText ().toStdString ());
		EXPECT_FALSE (json.empty ());
		boost::property_tree::ptree tree1;
		std::stringstream istream (json);
		boost::property_tree::read_json (istream, tree1);
		bool error (false);
		auto block = std::make_shared<nano::state_block> (error, tree1);
		EXPECT_FALSE (error);
		EXPECT_EQ (nano::block_status::progress, node->process (block));
		return block->hash ();
	};

	auto do_send = [&] (nano::public_key const & destination) -> nano::block_hash {
		wallet->block_creation.send->click ();
		wallet->block_creation.account->setText (nano::dev::genesis_key.pub.to_account ().c_str ());
		wallet->block_creation.amount->setText ("1");
		wallet->block_creation.destination->setText (destination.to_account ().c_str ());
		return create_and_process ();
	};

	auto do_open = [&] (nano::block_hash const & source, nano::public_key const & account) -> nano::block_hash {
		wallet->block_creation.open->click ();
		wallet->block_creation.source->setText (source.to_string ().c_str ());
		wallet->block_creation.representative->setText (account.to_account ().c_str ());
		return create_and_process ();
	};

	auto do_receive = [&] (nano::block_hash const & source) -> nano::block_hash {
		wallet->block_creation.receive->click ();
		wallet->block_creation.source->setText (source.to_string ().c_str ());
		return create_and_process ();
	};

	auto do_change = [&] (nano::public_key const & account, nano::public_key const & representative) -> nano::block_hash {
		wallet->block_creation.change->click ();
		wallet->block_creation.account->setText (account.to_account ().c_str ());
		wallet->block_creation.representative->setText (representative.to_account ().c_str ());
		return create_and_process ();
	};

	// An epoch 2 receive (open) block should be generated with lower difficulty with high probability
	auto tries = 0;
	auto max_tries = 20;

	while (++tries < max_tries)
	{
		nano::keypair key;
		ASSERT_TRUE (system.wallet (0)->insert_adhoc (key.prv));
		auto send1 = do_send (key.pub);
		do_open (send1, key.pub);
		auto send2 = do_send (key.pub);
		do_receive (send2);
		do_change (key.pub, nano::dev::genesis_key.pub);
	}
}

/*
 * Import seed refuses a seed other than exactly 64 hex digits, which would decode as a different seed than the one meant.
 * Importing replaces the wallet's seed and clears its accounts, so a refused import must leave both untouched.
 */
TEST (qt_wallet, import_malformed_seed)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	// The wallet holds two accounts of its seed, which an import would clear
	auto key1 = system.wallet (0)->insert_deterministic ().value ();
	auto key2 = system.wallet (0)->insert_deterministic ().value ();
	auto seed = system.wallet (0)->get_seed ().value ();
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), key1);
	wallet->start ();

	// A new seed typed without its last digit and confirmed with 'clear keys' is refused for its length, keeping the confirmation
	auto const digits = nano::keypair ().prv.to_string ();
	QTest::keyClicks (wallet->import.seed, digits.substr (0, 63).c_str ());
	QTest::keyClicks (wallet->import.clear_line, "clear keys");
	QTest::mouseClick (wallet->import.import_seed, Qt::LeftButton);
	ASSERT_EQ ("Incorrect seed, length must be 64", wallet->import.import_seed->text ().toStdString ());
	ASSERT_EQ ("clear keys", wallet->import.clear_line->text ().toStdString ());

	// Retyped with a 0x prefix in place of its first two digits, the seed has the length but not only hex digits
	wallet->import.seed->clear ();
	QTest::keyClicks (wallet->import.seed, ("0x" + digits.substr (2)).c_str ());
	QTest::mouseClick (wallet->import.import_seed, Qt::LeftButton);
	ASSERT_EQ ("Incorrect seed. Only HEX characters allowed", wallet->import.import_seed->text ().toStdString ());

	// The wallet keeps its seed and both accounts, and still shows the same account
	ASSERT_EQ (seed, system.wallet (0)->get_seed ().value ());
	ASSERT_TRUE (system.wallet (0)->exists (key1));
	ASSERT_TRUE (system.wallet (0)->exists (key2));
	ASSERT_EQ (key1, wallet->account);
}

/*
 * Import adhoc key refuses a private key other than exactly 64 hex digits, which would decode as a different key than the one meant.
 */
TEST (qt_wallet, import_malformed_adhoc_key)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	// The wallet holds a single account
	auto key1 = system.wallet (0)->insert_deterministic ().value ();
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), key1);
	wallet->start ();

	// A key missing its last digit, or with a 0x prefix in place of its first two digits, is refused and left in the field to correct
	auto const digits = nano::keypair ().prv.to_string ();
	for (auto const & text : { digits.substr (0, 63), "0x" + digits.substr (2) })
	{
		wallet->accounts.account_key_line->clear ();
		QTest::keyClicks (wallet->accounts.account_key_line, text.c_str ());
		QTest::mouseClick (wallet->accounts.account_key_button, Qt::LeftButton);
		ASSERT_EQ (text, wallet->accounts.account_key_line->text ().toStdString ());
	}

	// Neither became an account of the wallet
	ASSERT_EQ (1, system.wallet (0)->accounts ().size ());
}

/*
 * Refresh Wallet updates the wallet balance on the accounts screen right away.
 * On its own the label only catches up with the wallet once a minute.
 */
TEST (qt_wallet, refresh_wallet_balance)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	// The wallet shows a fresh account without funds
	auto key = system.wallet (0)->insert_deterministic ().value ();
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), key);
	wallet->start ();
	ASSERT_EQ ("Balance: " + wallet->format_balance (0), wallet->accounts.wallet_balance_label->text ().toStdString ());

	// Adding genesis puts the whole supply in the wallet, which the label does not pick up by itself
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv));
	ASSERT_EQ ("Balance: " + wallet->format_balance (0), wallet->accounts.wallet_balance_label->text ().toStdString ());

	// The button refreshes the label right away
	QTest::mouseClick (wallet->advanced.wallet_refresh, Qt::LeftButton);
	ASSERT_EQ ("Balance: " + wallet->format_balance (nano::dev::constants.genesis_amount), wallet->accounts.wallet_balance_label->text ().toStdString ());
}

/*
 * The history on the main screen follows the account picked with Use account.
 * The history keeps its own copy of the account it shows, so every pick has to hand the new account over.
 */
TEST (qt_wallet, select_account_history)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	// Genesis has its open block in the ledger, the new account has no blocks yet
	ASSERT_TRUE (system.wallet (0)->insert_adhoc (nano::dev::genesis_key.prv));
	auto key = system.wallet (0)->insert_deterministic ().value ();
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), key);
	wallet->start ();

	// The wallet starts on the new account, so the history is empty
	ASSERT_EQ (0, wallet->history.model->rowCount ());

	// Picking genesis shows its open block
	use_account (*wallet, nano::dev::genesis_key.pub);
	ASSERT_EQ (nano::dev::genesis_key.pub, wallet->account);
	ASSERT_EQ (1, wallet->history.model->rowCount ());

	// Picking the new account again empties the history
	use_account (*wallet, key);
	ASSERT_EQ (key, wallet->account);
	ASSERT_EQ (0, wallet->history.model->rowCount ());
}

/*
 * The account viewer shows the history of the account entered into it, independent of the account the wallet shows.
 * Like the main screen's, the viewer's history keeps its own copy of the account, handed over on every refresh.
 */
TEST (qt_wallet, account_viewer_history)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	// The wallet shows a fresh account without blocks
	auto key = system.wallet (0)->insert_deterministic ().value ();
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], system.wallet (0), key);
	wallet->start ();

	// Entering genesis shows its open block
	QTest::keyClicks (wallet->account_viewer.account_line, nano::dev::genesis_key.pub.to_account ().c_str ());
	QTest::mouseClick (wallet->account_viewer.refresh, Qt::LeftButton);
	ASSERT_EQ (1, wallet->account_viewer.history.model->rowCount ());

	// Entering the account without blocks shows an empty history
	wallet->account_viewer.account_line->clear ();
	QTest::keyClicks (wallet->account_viewer.account_line, key.to_account ().c_str ());
	QTest::mouseClick (wallet->account_viewer.refresh, Qt::LeftButton);
	ASSERT_EQ (0, wallet->account_viewer.history.model->rowCount ());
}

/*
 * Picking an account reports it to the selection observer together with the id of its wallet.
 * The wallet executable keeps the pick in its wallet config, so the wallet opens on it again after a restart.
 */
TEST (qt_wallet, select_account_observer)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	// A wallet with a known id and two accounts to pick from
	auto const id = nano::random_wallet_id ();
	auto wallet_l = system.nodes[0]->wallets.create (id).value ();
	auto key1 = wallet_l->insert_deterministic ().value ();
	auto key2 = wallet_l->insert_deterministic ().value ();
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, *system.nodes[0], wallet_l, key1);
	wallet->start ();
	// Records every pick the wallet reports
	std::vector<selection> selections;
	wallet->selection_observer = [&selections] (nano::wallet_id const & wallet_id, nano::account const & account) {
		selections.push_back ({ wallet_id, account });
	};

	// Use account reports the account picked
	use_account (*wallet, key2);
	ASSERT_EQ (1, selections.size ());
	ASSERT_EQ (id, selections.back ().wallet);
	ASSERT_EQ (key2, selections.back ().account);

	// Importing a seed replaces the accounts and reports the restored one, so the config never names a removed account
	nano::raw_key seed;
	seed.clear ();
	QTest::keyClicks (wallet->import.seed, seed.to_string ().c_str ());
	QTest::keyClicks (wallet->import.clear_line, "clear keys");
	QTest::mouseClick (wallet->import.import_seed, Qt::LeftButton);
	ASSERT_NE (key2, wallet->account);
	ASSERT_EQ (2, selections.size ());
	ASSERT_EQ (id, selections.back ().wallet);
	ASSERT_EQ (wallet->account, selections.back ().account);
}

/*
 * The wallets screen lists every wallet in the store with its balance and number of accounts, the shown one in bold.
 * Use wallet shows the selected wallet with its first account and reports the pick to the selection observer.
 */
TEST (qt_wallet, use_wallet)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	// The wallet starts on a wallet with a fresh account, a second wallet holds genesis
	auto const id1 = nano::random_wallet_id ();
	auto wallet1 = node.wallets.create (id1).value ();
	auto key1 = wallet1->insert_deterministic ().value ();
	auto const id2 = nano::random_wallet_id ();
	auto wallet2 = node.wallets.create (id2).value ();
	ASSERT_TRUE (wallet2->insert_adhoc (nano::dev::genesis_key.prv));
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, node, wallet1, key1);
	wallet->start ();
	// Records every pick the wallet reports
	std::vector<selection> selections;
	wallet->selection_observer = [&selections] (nano::wallet_id const & wallet_id, nano::account const & account) {
		selections.push_back ({ wallet_id, account });
	};

	// The screen also lists the test system's wallet, with the shown wallet in bold
	QTest::mouseClick (wallet->accounts_button, Qt::LeftButton);
	QTest::mouseClick (wallet->accounts.show_wallets, Qt::LeftButton);
	ASSERT_EQ (wallet->wallets_viewer.window, wallet->main_stack->currentWidget ());
	ASSERT_EQ (node.wallets.wallet_count (), wallet->wallets_viewer.model->rowCount ());
	ASSERT_TRUE (listed_in_bold (*wallet, id1));
	ASSERT_FALSE (listed_in_bold (*wallet, id2));

	// The row of the second wallet shows the whole supply in its single account
	auto row2 = wallet_row (*wallet, id2);
	ASSERT_GE (row2, 0);
	ASSERT_EQ (wallet->format_balance (nano::dev::constants.genesis_amount), wallet->wallets_viewer.model->item (row2, 0)->text ().toStdString ());
	ASSERT_EQ ("1", wallet->wallets_viewer.model->item (row2, 1)->text ().toStdString ());

	// Using the second wallet shows genesis, its only account, with its history and the wallet balance
	use_wallet (*wallet, id2);
	ASSERT_EQ (wallet2, wallet->wallet_m);
	ASSERT_EQ (nano::dev::genesis_key.pub, wallet->account);
	ASSERT_EQ (1, wallet->accounts.model->rowCount ());
	ASSERT_EQ (1, wallet->history.model->rowCount ());
	ASSERT_EQ ("Balance: " + wallet->format_balance (nano::dev::constants.genesis_amount), wallet->accounts.wallet_balance_label->text ().toStdString ());

	// The pick is reported and the bold row follows it
	ASSERT_EQ (1, selections.size ());
	ASSERT_EQ (id2, selections.back ().wallet);
	ASSERT_EQ (nano::dev::genesis_key.pub, selections.back ().account);
	ASSERT_TRUE (listed_in_bold (*wallet, id2));
	ASSERT_FALSE (listed_in_bold (*wallet, id1));

	// Using the shown wallet again keeps it and reports nothing
	use_wallet (*wallet, id2);
	ASSERT_EQ (1, selections.size ());
}

/*
 * Using a wallet without accounts creates its first account, as the wallet always shows one
 */
TEST (qt_wallet, use_wallet_without_accounts)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	// Taken first, system.wallet only works while the node has a single wallet
	auto system_wallet = system.wallet (0);
	auto key = system_wallet->insert_deterministic ().value ();
	// A wallet without accounts, unlocked like every new wallet so it can create one
	auto const id = nano::random_wallet_id ();
	auto empty = node.wallets.create (id).value ();
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, node, system_wallet, key);
	wallet->start ();
	// Fills the wallets screen, which use_wallet picks from
	wallet->wallets_viewer.refresh ();

	// Using it shows the account it gets
	use_wallet (*wallet, id);
	ASSERT_EQ (empty, wallet->wallet_m);
	auto accounts = empty->accounts ();
	ASSERT_EQ (1, accounts.size ());
	ASSERT_EQ (accounts.front (), wallet->account);
}

/*
 * A wallet destroyed after the list was shown, for example over RPC, cannot be used.
 * The shown wallet stays, the button reports the wallet missing and the list drops it.
 */
TEST (qt_wallet, use_wallet_destroyed)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	// Taken first, system.wallet only works while the node has a single wallet
	auto system_wallet = system.wallet (0);
	auto key = system_wallet->insert_deterministic ().value ();
	// A second wallet, listed on the wallets screen
	auto const id = nano::random_wallet_id ();
	ASSERT_TRUE (node.wallets.create (id));
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, node, system_wallet, key);
	wallet->start ();
	wallet->wallets_viewer.refresh ();
	ASSERT_GE (wallet_row (*wallet, id), 0);

	// Destroyed behind the screen's back, the wallet cannot be used and the shown one stays
	ASSERT_TRUE (node.wallets.destroy (id));
	use_wallet (*wallet, id);
	ASSERT_EQ (system_wallet, wallet->wallet_m);
	ASSERT_EQ (make_error_code (nano::error_wallet::wallet_not_found).message (), wallet->wallets_viewer.use_wallet->text ().toStdString ());

	// The failed pick refreshes the list without it
	ASSERT_EQ (-1, wallet_row (*wallet, id));
}

/*
 * The lock state on the status line and the settings screen follows the wallet switched to.
 * A wallet switched away from keeps reporting its lock changes, which must no longer reach the status line.
 * A locked wallet without accounts cannot get one, so it cannot be shown at all.
 */
TEST (qt_wallet, use_wallet_lock_state)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	// A wallet without a password, the one shown first
	auto const id_open = nano::random_wallet_id ();
	auto open = node.wallets.create (id_open).value ();
	auto key = open->insert_deterministic ().value ();
	// A locked wallet with an account
	auto const id_locked = nano::random_wallet_id ();
	auto locked = node.wallets.create (id_locked).value ();
	ASSERT_TRUE (locked->insert_deterministic ());
	ASSERT_TRUE (locked->rekey ("password"));
	locked->lock ();
	// A locked wallet without accounts
	auto const id_empty = nano::random_wallet_id ();
	auto empty = node.wallets.create (id_empty).value ();
	ASSERT_TRUE (empty->rekey ("password"));
	empty->lock ();
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, node, open, key);
	wallet->start ();
	// Whether the status line currently holds a status, shown or outranked by another
	auto has_status = [&wallet] (nano_qt::status_types status) {
		return wallet->active_status.active.contains (status);
	};
	// Fills the wallets screen, which use_wallet picks from
	wallet->wallets_viewer.refresh ();

	// The locked wallet shows as locked, with the settings screen ready to unlock it
	use_wallet (*wallet, id_locked);
	ASSERT_EQ (locked, wallet->wallet_m);
	ASSERT_TRUE (has_status (nano_qt::status_types::locked));
	ASSERT_EQ ("Unlock", wallet->settings.lock_toggle->text ().toStdString ());
	ASSERT_TRUE (wallet->settings.password->isEnabled ());

	// Entering the empty password of the wallet switched away from leaves the status alone
	ASSERT_TRUE (open->enter_password (""));
	test_application->processEvents ();
	ASSERT_TRUE (has_status (nano_qt::status_types::locked));
	ASSERT_FALSE (has_status (nano_qt::status_types::vulnerable));

	// Unlocking the shown wallet still reaches the status line
	ASSERT_TRUE (locked->enter_password ("password"));
	test_application->processEvents ();
	ASSERT_FALSE (has_status (nano_qt::status_types::locked));

	// The wallet without a password shows as unlocked, with the empty password warning
	use_wallet (*wallet, id_open);
	ASSERT_EQ (open, wallet->wallet_m);
	ASSERT_FALSE (has_status (nano_qt::status_types::locked));
	ASSERT_TRUE (has_status (nano_qt::status_types::vulnerable));
	ASSERT_EQ ("Lock", wallet->settings.lock_toggle->text ().toStdString ());
	ASSERT_FALSE (wallet->settings.password->isEnabled ());

	// The locked wallet without accounts cannot create one, so the shown wallet stays and the button says why
	use_wallet (*wallet, id_empty);
	ASSERT_EQ (open, wallet->wallet_m);
	ASSERT_EQ (key, wallet->account);
	ASSERT_TRUE (empty->accounts ().empty ());
	ASSERT_EQ (make_error_code (nano::error_wallet::wallet_locked).message (), wallet->wallets_viewer.use_wallet->text ().toStdString ());
}

/*
 * Passwords and the seed import confirmation typed for the shown wallet are cleared when another wallet is shown.
 * Left in place, an unlock, password change or seed import submitted after the switch would act on the new wallet.
 */
TEST (qt_wallet, use_wallet_clears_typed_input)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	// The wallet shown first is locked, so its unlock field takes input
	auto const id_locked = nano::random_wallet_id ();
	auto locked = node.wallets.create (id_locked).value ();
	auto key = locked->insert_deterministic ().value ();
	ASSERT_TRUE (locked->rekey ("password"));
	locked->lock ();
	// A second wallet to switch to
	auto const id_other = nano::random_wallet_id ();
	auto other = node.wallets.create (id_other).value ();
	ASSERT_TRUE (other->insert_deterministic ());
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, node, locked, key);
	wallet->start ();
	// Fills the wallets screen, which use_wallet picks from
	wallet->wallets_viewer.refresh ();

	// Typed for the locked wallet but not submitted
	QTest::keyClicks (wallet->settings.password, "password");
	QTest::keyClicks (wallet->settings.new_password, "new password");
	QTest::keyClicks (wallet->settings.retype_password, "new password");
	QTest::keyClicks (wallet->import.clear_line, "clear keys");
	ASSERT_FALSE (wallet->settings.password->text ().isEmpty ());
	ASSERT_FALSE (wallet->settings.new_password->text ().isEmpty ());
	ASSERT_FALSE (wallet->settings.retype_password->text ().isEmpty ());
	ASSERT_FALSE (wallet->import.clear_line->text ().isEmpty ());

	// None of it is left for the other wallet
	use_wallet (*wallet, id_other);
	ASSERT_EQ (other, wallet->wallet_m);
	ASSERT_TRUE (wallet->settings.password->text ().isEmpty ());
	ASSERT_TRUE (wallet->settings.new_password->text ().isEmpty ());
	ASSERT_TRUE (wallet->settings.retype_password->text ().isEmpty ());
	ASSERT_TRUE (wallet->import.clear_line->text ().isEmpty ());
}

/*
 * Create wallet adds a wallet with a new seed and shows it with its first account, as Use wallet would.
 * The new wallet has no password yet, so the status line warns about it.
 */
TEST (qt_wallet, create_wallet)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	// The wallet starts on the test system's wallet
	auto system_wallet = system.wallet (0);
	auto key = system_wallet->insert_deterministic ().value ();
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, node, system_wallet, key);
	wallet->start ();
	// Records every pick the wallet reports
	std::vector<selection> selections;
	wallet->selection_observer = [&selections] (nano::wallet_id const & wallet_id, nano::account const & account) {
		selections.push_back ({ wallet_id, account });
	};
	// Fills the wallets screen, which holds the button
	wallet->wallets_viewer.refresh ();

	// The button confirms the new wallet
	QTest::mouseClick (wallet->wallets_viewer.create_wallet, Qt::LeftButton);
	ASSERT_EQ ("New wallet was created", wallet->wallets_viewer.create_wallet->text ().toStdString ());

	// The new wallet is shown with its only account
	ASSERT_EQ (2, node.wallets.wallet_count ());
	ASSERT_NE (system_wallet, wallet->wallet_m);
	auto accounts = wallet->wallet_m->accounts ();
	ASSERT_EQ (1, accounts.size ());
	ASSERT_EQ (accounts.front (), wallet->account);

	// It has a seed of its own and no password yet
	ASSERT_NE (system_wallet->get_seed ().value (), wallet->wallet_m->get_seed ().value ());
	ASSERT_TRUE (wallet->active_status.active.contains (nano_qt::status_types::vulnerable));

	// It is reported and listed in bold
	ASSERT_EQ (1, selections.size ());
	ASSERT_EQ (wallet->wallet_m, node.wallets.open (selections.back ().wallet));
	ASSERT_EQ (2, wallet->wallets_viewer.model->rowCount ());
	ASSERT_TRUE (listed_in_bold (*wallet, selections.back ().wallet));
}

/*
 * Restore wallet from seed adds a wallet with the given seed and the accounts it has used, and shows it.
 * The wallet shown before keeps its seed and accounts, unlike with Import seed, which replaces them.
 * A seed must be 64 hex digits, so a mistyped one is refused instead of restoring a different wallet.
 */
TEST (qt_wallet, restore_wallet)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	// The wallet starts on the test system's wallet, whose seed must survive the restore
	auto system_wallet = system.wallet (0);
	auto key = system_wallet->insert_deterministic ().value ();
	auto system_seed = system_wallet->get_seed ().value ();
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, node, system_wallet, key);
	wallet->start ();
	// Fills the wallets screen, which holds the seed field and the button
	wallet->wallets_viewer.refresh ();

	// A seed missing digits is refused
	QTest::keyClicks (wallet->wallets_viewer.seed, "1234");
	QTest::mouseClick (wallet->wallets_viewer.restore_wallet, Qt::LeftButton);
	ASSERT_EQ ("Incorrect seed, length must be 64", wallet->wallets_viewer.restore_wallet->text ().toStdString ());

	// So is one with characters that are not hex digits, and neither adds a wallet
	wallet->wallets_viewer.seed->clear ();
	QTest::keyClicks (wallet->wallets_viewer.seed, std::string (64, 'z').c_str ());
	QTest::mouseClick (wallet->wallets_viewer.restore_wallet, Qt::LeftButton);
	ASSERT_EQ ("Incorrect seed. Only HEX characters allowed", wallet->wallets_viewer.restore_wallet->text ().toStdString ());
	ASSERT_EQ (1, node.wallets.wallet_count ());
	ASSERT_EQ (system_wallet, wallet->wallet_m);

	// A valid seed restores into a new wallet, shown with the first account of the seed
	auto seed = nano::keypair ().prv;
	wallet->wallets_viewer.seed->clear ();
	QTest::keyClicks (wallet->wallets_viewer.seed, seed.to_string ().c_str ());
	QTest::mouseClick (wallet->wallets_viewer.restore_wallet, Qt::LeftButton);
	ASSERT_EQ ("Wallet was restored", wallet->wallets_viewer.restore_wallet->text ().toStdString ());
	ASSERT_EQ (2, node.wallets.wallet_count ());
	ASSERT_NE (system_wallet, wallet->wallet_m);
	ASSERT_EQ (seed, wallet->wallet_m->get_seed ().value ());
	ASSERT_EQ (nano::pub_key (nano::deterministic_key (seed, 0)), wallet->account);
	ASSERT_TRUE (wallet->wallets_viewer.seed->text ().isEmpty ());

	// The wallet shown before keeps its seed and accounts
	ASSERT_EQ (system_seed, system_wallet->get_seed ().value ());
	ASSERT_TRUE (system_wallet->exists (key));
}

/*
 * When the wallet store has no room for another wallet, Create wallet and Restore wallet from seed say on the button which setting to raise.
 * The shown wallet stays, no pick is reported and the seed is left in its field.
 */
TEST (qt_wallet, create_wallet_table_limit)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	// The wallet starts on the test system's wallet
	auto system_wallet = system.wallet (0);
	auto key = system_wallet->insert_deterministic ().value ();
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, node, system_wallet, key);
	wallet->start ();
	// Records every pick the wallet reports
	std::vector<selection> selections;
	wallet->selection_observer = [&selections] (nano::wallet_id const & wallet_id, nano::account const & account) {
		selections.push_back ({ wallet_id, account });
	};
	// No other wallet fits into the store
	nano::test::fill_wallet_store (node.wallets);
	auto const count = node.wallets.wallet_count ();
	auto const reason = make_error_code (nano::error_wallet::wallet_lmdb_max_dbs).message ();

	// Creating one says why it fails
	QTest::mouseClick (wallet->wallets_viewer.create_wallet, Qt::LeftButton);
	ASSERT_EQ (reason, wallet->wallets_viewer.create_wallet->text ().toStdString ());

	// So does restoring one, which keeps the seed for another try
	auto const seed = nano::keypair ().prv;
	QTest::keyClicks (wallet->wallets_viewer.seed, seed.to_string ().c_str ());
	QTest::mouseClick (wallet->wallets_viewer.restore_wallet, Qt::LeftButton);
	ASSERT_EQ (reason, wallet->wallets_viewer.restore_wallet->text ().toStdString ());
	ASSERT_EQ (seed.to_string (), wallet->wallets_viewer.seed->text ().toStdString ());

	// Nothing was added or shown
	ASSERT_EQ (count, node.wallets.wallet_count ());
	ASSERT_EQ (system_wallet, wallet->wallet_m);
	ASSERT_EQ (key, wallet->account);
	ASSERT_TRUE (selections.empty ());
}

/*
 * When an export is not taken over, the import screen shows the reason on its button for a while and marks the password only if that is what was wrong.
 * The fields keep what was typed for another try. Each try starts without the marks of the one before, and one that works clears the fields.
 */
TEST (qt_wallet, import_failed)
{
	nano_qt::eventloop_processor processor;
	nano::test::system system (1);
	auto & node = *system.nodes[0];
	// The wallet starts on the test system's wallet
	auto system_wallet = system.wallet (0);
	auto key = system_wallet->insert_deterministic ().value ();
	auto wallet = std::make_shared<nano_qt::wallet> (*test_application, processor, node, system_wallet, key);
	wallet->start ();
	auto & screen = wallet->import;
	// The export of another wallet, which has a password of its own, and a file that is no export
	auto const exported_id = nano::random_wallet_id ();
	auto exported = node.wallets.create (exported_id).value ();
	nano::keypair const exported_key;
	ASSERT_TRUE (exported->insert_adhoc (exported_key.prv));
	ASSERT_TRUE (exported->rekey ("secret"));
	std::string json;
	exported->serialize_json (json);
	auto const directory = nano::unique_path ();
	std::filesystem::create_directories (directory);
	auto const export_file = directory / "export.json";
	std::ofstream{ export_file } << json;
	auto const garbage_file = directory / "garbage.json";
	std::ofstream{ garbage_file } << "not a wallet";
	// Fills in a file and a password and clicks Import
	auto import_file = [&screen] (std::filesystem::path const & file, std::string const & password) {
		screen.filename->setText (QString::fromStdString (file.string ()));
		screen.password->setText (QString::fromStdString (password));
		QTest::mouseClick (screen.perform, Qt::LeftButton);
	};
	// The timer that puts the button back, which the test runs out by hand
	auto * const restore = screen.perform->findChild<QTimer *> ();
	ASSERT_NE (nullptr, restore);
	// How a field looks when it is marked and when it is not
	std::string const marked = "QLineEdit { color: red }";
	std::string const unmarked = "QLineEdit { color: black }";

	// A file that is no export is reported as one, and the password is not blamed
	import_file (garbage_file, "secret");
	ASSERT_EQ (make_error_code (nano::error_wallet::wallet_import_failed).message (), screen.perform->text ().toStdString ());
	ASSERT_EQ (unmarked, screen.password->styleSheet ().toStdString ());
	ASSERT_TRUE (restore->isActive ());

	// A password that does not unlock the export is marked, and the reason stays although the button was about to be put back
	restore->start (0);
	import_file (export_file, "wrong");
	test_application->processEvents ();
	ASSERT_EQ (make_error_code (nano::error_wallet::invalid_password).message (), screen.perform->text ().toStdString ());
	ASSERT_EQ (marked, screen.password->styleSheet ().toStdString ());

	// Once its time is up the button is put back
	restore->start (0);
	ASSERT_TIMELY (5s, (test_application->processEvents (), screen.perform->text () == "Import"));

	// A file that is not there is marked itself, and the password no longer is
	import_file (directory / "missing.json", "secret");
	ASSERT_EQ (marked, screen.filename->styleSheet ().toStdString ());
	ASSERT_EQ (unmarked, screen.password->styleSheet ().toStdString ());

	// In a full store the reason is the lack of room, and both fields keep what was typed
	nano::test::fill_wallet_store (node.wallets);
	import_file (export_file, "secret");
	ASSERT_EQ (make_error_code (nano::error_wallet::wallet_lmdb_max_dbs).message (), screen.perform->text ().toStdString ());
	ASSERT_EQ (unmarked, screen.filename->styleSheet ().toStdString ());
	ASSERT_EQ (unmarked, screen.password->styleSheet ().toStdString ());
	ASSERT_FALSE (system_wallet->exists (exported_key.pub));

	// Once there is room a click alone imports the same file, puts the button back at once and clears both fields
	ASSERT_TRUE (node.wallets.destroy (exported_id));
	QTest::mouseClick (screen.perform, Qt::LeftButton);
	ASSERT_TRUE (system_wallet->exists (exported_key.pub));
	ASSERT_EQ ("Import", screen.perform->text ().toStdString ());
	ASSERT_TRUE (screen.filename->text ().isEmpty ());
	ASSERT_TRUE (screen.password->text ().isEmpty ());
}
