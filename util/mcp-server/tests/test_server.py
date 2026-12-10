import json

import httpx
import pytest
from mcp import Client

from nano_mcp.rpc import READ_ONLY_ACTIONS, NodeRpc
from nano_mcp.server import create_server

GENESIS_ACCOUNT = "nano_3t6k35gi95xu6tergt6p69ck76ogmitsa8mnijtpxm9fkcm736xtoncuohr3"
XNO = 10**30


@pytest.fixture
def anyio_backend():
    return "asyncio"


class FakeNode:
    """Canned RPC responses keyed by action, recording every request the server sends."""

    def __init__(self, responses):
        self.responses = responses
        self.requests = []

    def handler(self, request: httpx.Request) -> httpx.Response:
        body = json.loads(request.content)
        self.requests.append(body)
        response = self.responses.get(body["action"], {"error": "Unknown command"})
        return httpx.Response(200, json=response(body) if callable(response) else response)


HEALTHY = {
    "version": {"node_vendor": "Nano V28.0", "protocol_version": "21"},
    "block_count": {"count": "1000000", "unchecked": "5", "cemented": "999990"},
    "uptime": {"seconds": "3600"},
    "peers": {"peers": {f"[::ffff:10.0.0.{i}]:7075": "21" for i in range(20)}},
    "election_statistics": {"total": "10", "aec_utilization_percentage": "2.00"},
    "bootstrap_status": {"priorities": "0", "blocking": "0"},
    "confirmation_quorum": {
        "quorum_delta": str(40_000_000 * XNO),
        "online_weight_quorum_percent": "67",
        "online_weight_minimum": str(60_000_000 * XNO),
        "online_stake_total": str(60_000_000 * XNO),
        "trended_stake_total": str(60_000_000 * XNO),
        "peers_stake_total": str(55_000_000 * XNO),
    },
    "telemetry": {"metrics": [{"block_count": "1000000", "cemented_count": "999990"}, {"block_count": "1000010", "cemented_count": "1000000"}]},
}


def make_client(responses, **kwargs):
    node = FakeNode(responses)
    rpc = NodeRpc("http://node.test", transport=httpx.MockTransport(node.handler))
    return node, Client(create_server(rpc), **kwargs)


@pytest.mark.anyio
async def test_all_tools_are_read_only():
    _, client = make_client({})
    async with client:
        tools = (await client.list_tools()).tools
    assert len(tools) == 15
    for tool in tools:
        assert tool.annotations.read_only_hint is True, tool.name
        assert tool.annotations.destructive_hint is False, tool.name


@pytest.mark.anyio
async def test_diagnose_sync_healthy():
    node, client = make_client(HEALTHY)
    async with client:
        result = await client.call_tool("diagnose_sync")
    assert not result.is_error
    data = result.structured_content
    assert data["findings"] == ["No problems detected."]
    assert data["network"]["block_lag_vs_median"] == 5
    assert data["quorum"]["quorum_delta_xno"] == "40000000"
    assert {"action": "telemetry", "raw": "true"} in node.requests


@pytest.mark.anyio
async def test_diagnose_sync_behind_and_isolated():
    responses = dict(HEALTHY)
    responses["block_count"] = {"count": "500000", "unchecked": "200000", "cemented": "400000"}
    responses["peers"] = {"peers": ""}
    responses["confirmation_quorum"] = {**HEALTHY["confirmation_quorum"], "peers_stake_total": "0"}
    _, client = make_client(responses)
    async with client:
        findings = (await client.call_tool("diagnose_sync")).structured_content["findings"]
    assert len(findings) == 5
    assert any("blocks behind" in f for f in findings)
    assert any("Only 0 peers" in f for f in findings)
    assert any("below quorum" in f for f in findings)


@pytest.mark.anyio
async def test_account_summary_canonicalises_and_annotates():
    responses = {"account_info": {"balance": str(3 * XNO // 2), "weight": "0", "receivable": "1"}}
    node, client = make_client(responses)
    async with client:
        result = await client.call_tool("account_summary", {"account": "xrb_" + GENESIS_ACCOUNT[5:]})
    assert result.structured_content["balance_xno"] == "1.5"
    assert result.structured_content["receivable_xno"] == "0.000000000000000000000000000001"
    assert node.requests[0]["account"] == GENESIS_ACCOUNT
    assert node.requests[0]["include_confirmed"] == "true"


@pytest.mark.anyio
async def test_invalid_account_never_reaches_node():
    node, client = make_client({})
    async with client:
        result = await client.call_tool("account_summary", {"account": GENESIS_ACCOUNT[:-1] + "4"})
    assert result.is_error
    assert "checksum" in result.content[0].text
    assert node.requests == []


@pytest.mark.anyio
async def test_rpc_call_rejects_control_and_wallet_actions():
    node, client = make_client({})
    async with client:
        for action in ["send", "stop", "wallet_export", "key_create", "process", "block_confirm", "bootstrap_priorities"]:
            result = await client.call_tool("rpc_call", {"action": action, "params": {}})
            assert result.is_error, action
            assert "allowlist" in result.content[0].text
        result = await client.call_tool("rpc_call", {"action": "stats", "params": {"type": "objects"}})
        assert result.is_error
    assert node.requests == []


@pytest.mark.anyio
async def test_rpc_call_forwards_allowed_action():
    node, client = make_client({"delegators_count": {"count": "42"}})
    async with client:
        result = await client.call_tool("rpc_call", {"action": "delegators_count", "params": {"account": GENESIS_ACCOUNT, "action": "send"}})
    assert result.structured_content == {"count": "42"}
    assert node.requests == [{"action": "delegators_count", "account": GENESIS_ACCOUNT}]


@pytest.mark.anyio
async def test_node_error_is_reported():
    _, client = make_client({"block_info": {"error": "Block not found"}})
    async with client:
        result = await client.call_tool("block_info", {"hash": "A" * 64})
    assert result.is_error
    assert "Block not found" in result.content[0].text


@pytest.mark.anyio
async def test_representatives_online_sorted_with_share():
    responses = {
        "representatives_online": {"representatives": {"nano_a": {"weight": str(10 * XNO)}, "nano_b": {"weight": str(30 * XNO)}}},
        "confirmation_quorum": {"online_stake_total": str(40 * XNO)},
    }
    _, client = make_client(responses)
    async with client:
        data = (await client.call_tool("representatives_online", {"top": 5})).structured_content
    assert [r["account"] for r in data["representatives"]] == ["nano_b", "nano_a"]
    assert data["representatives"][0]["online_share_percent"] == 75.0
    assert data["representatives"][0]["weight_xno"] == "30"


@pytest.mark.anyio
async def test_convert_units_is_local():
    node, client = make_client({})
    async with client:
        data = (await client.call_tool("convert_units", {"amount": "0.1", "unit": "xno"})).structured_content
        bad = await client.call_tool("convert_units", {"amount": "1e-31", "unit": "xno"})
    assert data == {"raw": str(XNO // 10), "xno": "0.1"}
    assert bad.is_error
    assert node.requests == []


def test_allowlist_excludes_everything_control_gated():
    # Mirrors create_rpc_control_impls in nano/rpc/rpc_dispatcher.cpp plus wallet/key/mutating actions
    forbidden = {
        "account_create", "account_move", "account_remove", "account_representative_set", "accounts_create",
        "block_create", "block_confirm", "bootstrap", "bootstrap_any", "bootstrap_lazy", "bootstrap_reset",
        "bootstrap_priorities", "database_txn_tracker", "deterministic_key", "epoch_upgrade", "keepalive",
        "key_create", "key_expand", "ledger", "node_id", "node_id_delete", "password_change", "password_enter",
        "populate_backlog", "process", "receive", "receive_minimum_set", "republish", "search_receivable",
        "search_receivable_all", "send", "sign", "stats_clear", "stop", "unchecked_clear", "unopened",
        "wallet_create", "wallet_destroy", "wallet_export", "wallet_seed", "wallet_unlock", "work_generate",
    }  # fmt: skip
    assert not forbidden & READ_ONLY_ACTIONS
    assert not any(a.startswith(("wallet_", "work_peer", "password")) for a in READ_ONLY_ACTIONS)


@pytest.mark.anyio
async def test_rpc_call_caps_count():
    node, client = make_client({"unchecked": {"blocks": ""}, "frontiers": {"frontiers": ""}, "version": {}})
    async with client:
        await client.call_tool("rpc_call", {"action": "unchecked", "params": {}})
        await client.call_tool("rpc_call", {"action": "frontiers", "params": {"account": GENESIS_ACCOUNT, "count": 4294967295}})
        await client.call_tool("rpc_call", {"action": "version", "params": {}})
        bad = await client.call_tool("rpc_call", {"action": "chain", "params": {"block": "A" * 64, "count": "lots"}})
    assert bad.is_error
    assert node.requests == [
        {"action": "unchecked", "count": "500"},
        {"action": "frontiers", "account": GENESIS_ACCOUNT, "count": "500"},
        {"action": "version"},
    ]
