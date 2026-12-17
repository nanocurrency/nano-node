#include <nano/node/ipc/ipc_config.hpp>
#include <nano/node/nodeconfig.hpp>
#include <nano/rpc_test/common.hpp>
#include <nano/store/ledger/confirmation_height.hpp>
#include <nano/store/ledger_store.hpp>
#include <nano/test_common/system.hpp>
#include <nano/test_common/testutil.hpp>

std::shared_ptr<nano::node> nano::test::add_ipc_enabled_node (nano::test::system & system, nano::node_config & node_config, nano::node_flags const & node_flags)
{
	node_config.ipc_config->transport_tcp.enabled = true;
	node_config.ipc_config->transport_tcp.port = system.get_available_port ();
	return system.add_node (node_config, node_flags);
}

std::shared_ptr<nano::node> nano::test::add_ipc_enabled_node (nano::test::system & system, nano::node_config & node_config)
{
	return add_ipc_enabled_node (system, node_config, nano::node_flags ());
}

std::shared_ptr<nano::node> nano::test::add_ipc_enabled_node (nano::test::system & system)
{
	nano::node_config node_config = system.default_config ();
	return add_ipc_enabled_node (system, node_config);
}

void nano::test::reset_confirmation_height (nano::store::ledger_store & store, nano::account const & account)
{
	auto transaction = store.tx_begin_write ();
	if (store.confirmation_height.get (transaction, account))
	{
		store.confirmation_height.del (transaction, account);
	}
}