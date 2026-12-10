"""Read-only MCP server exposing a nano node's RPC to LLM clients."""

import statistics
from typing import Any

from mcp.server.mcpserver import MCPServer
from mcp.server.mcpserver.exceptions import ToolError
from mcp.types import ToolAnnotations

from nano_mcp import units
from nano_mcp.rpc import READ_ONLY_ACTIONS, NodeRpc, RpcError

INSTRUCTIONS = """\
Read-only access to a nano (XNO) node. Nothing here can send funds, touch wallets or change node state.
Amounts from the node are raw strings (1 XNO = 10^30 raw); every raw amount in a result has an exact
'<field>_xno' sibling (a map of raw amounts gets a '<field>_xno' map), so use that instead of converting
yourself. Use validate_account and convert_units rather than doing checksum or big integer arithmetic by hand.
Start with node_status for an overview and diagnose_sync when the node seems behind or stuck."""

READ_ONLY = ToolAnnotations(read_only_hint=True, destructive_hint=False, idempotent_hint=True, open_world_hint=True)
LOCAL = ToolAnnotations(read_only_hint=True, destructive_hint=False, idempotent_hint=True, open_world_hint=False)

MAX_STATS_ENTRIES = 500
MAX_LIST_COUNT = 500

# Actions whose 'count' bounds how many entries the node walks and returns
COUNTED_ACTIONS = frozenset(
    {
        "account_history",
        "accounts_receivable",
        "chain",
        "delegators",
        "frontiers",
        "receivable",
        "representatives",
        "successors",
        "unchecked",
        "unchecked_keys",
    }
)


def _empty_if_blank(value: Any) -> Any:
    # boost property_tree serialises an empty child as "" instead of {} or []
    return {} if value == "" else value


def create_server(rpc: NodeRpc) -> MCPServer:
    server = MCPServer("nano-node", instructions=INSTRUCTIONS)

    async def call(action: str, **params: Any) -> dict[str, Any]:
        try:
            return units.annotate_amounts(await rpc.call(action, **params), action)
        except RpcError as e:
            raise ToolError(str(e)) from e

    def account_arg(address: str) -> str:
        try:
            return units.check_account(address)
        except ValueError as e:
            raise ToolError(f"invalid account '{address}': {e}") from e

    def hash_arg(value: str) -> str:
        try:
            return units.check_hash(value)
        except ValueError as e:
            raise ToolError(str(e)) from e

    @server.tool(annotations=READ_ONLY)
    async def node_status() -> dict[str, Any]:
        """Overview of the node: version, block counts, uptime, peer count, active elections and bootstrap state."""
        version = await call("version")
        counts = await call("block_count")
        uptime = await call("uptime")
        peers = _empty_if_blank((await call("peers")).get("peers", {}))
        elections = await call("election_statistics")
        bootstrap = await call("bootstrap_status")
        return {
            "version": version,
            "block_count": counts,
            "uptime_seconds": int(uptime.get("seconds", 0)),
            "peer_count": len(peers),
            "elections": elections,
            "bootstrap": bootstrap,
        }

    @server.tool(annotations=READ_ONLY)
    async def diagnose_sync() -> dict[str, Any]:
        """Compare this node's ledger against telemetry from its peers and report whether it is behind,
        stuck on unchecked blocks, short of peers or missing voting weight, with the raw numbers used."""
        local = await call("block_count")
        peers = _empty_if_blank((await call("peers")).get("peers", {}))
        quorum = await call("confirmation_quorum")
        elections = await call("election_statistics")
        bootstrap = await call("bootstrap_status")
        metrics = _empty_if_blank((await call("telemetry", raw=True)).get("metrics", []))

        local_count = int(local["count"])
        local_cemented = int(local["cemented"])
        unchecked = int(local["unchecked"])
        findings: list[str] = []

        network: dict[str, Any] = {"peers_reporting": len(metrics)}
        if metrics:
            block_counts = [int(m["block_count"]) for m in metrics]
            cemented_counts = [int(m["cemented_count"]) for m in metrics]
            network.update(
                {
                    "median_block_count": int(statistics.median(block_counts)),
                    "max_block_count": max(block_counts),
                    "median_cemented_count": int(statistics.median(cemented_counts)),
                    "max_cemented_count": max(cemented_counts),
                }
            )
            block_lag = network["median_block_count"] - local_count
            cemented_lag = network["median_cemented_count"] - local_cemented
            network["block_lag_vs_median"] = block_lag
            network["cemented_lag_vs_median"] = cemented_lag
            if block_lag > 1000:
                findings.append(f"Ledger is {block_lag} blocks behind the peer median; bootstrap is still catching up.")
            if cemented_lag > 1000:
                findings.append(f"Cementing is {cemented_lag} blocks behind the peer median; confirmation is lagging.")
        else:
            findings.append("No peer telemetry yet, so network comparison is unavailable.")

        if len(peers) < 10:
            findings.append(f"Only {len(peers)} peers connected; check that the peering port is reachable.")
        if unchecked > 100_000:
            findings.append(f"{unchecked} unchecked blocks are waiting on dependencies.")
        if int(quorum["peers_stake_total"]) < int(quorum["quorum_delta"]):
            findings.append("Weight of representatives this node hears from is below quorum delta; elections cannot confirm.")
        if float(elections.get("aec_utilization_percentage", 0)) > 90:
            findings.append("Active election container is nearly full; elections are saturated.")
        if not findings:
            findings.append("No problems detected.")

        return {
            "findings": findings,
            "local": local,
            "network": network,
            "peer_count": len(peers),
            "quorum": quorum,
            "elections": elections,
            "bootstrap": bootstrap,
        }

    @server.tool(annotations=READ_ONLY)
    async def account_summary(account: str) -> dict[str, Any]:
        """Balance, receivable, representative, weight and block count of an account (confirmed and unconfirmed)."""
        return await call(
            "account_info",
            account=account_arg(account),
            representative=True,
            weight=True,
            receivable=True,
            include_confirmed=True,
        )

    @server.tool(annotations=READ_ONLY)
    async def account_history(account: str, count: int = 20, head: str | None = None, offset: int | None = None, reverse: bool = False) -> dict[str, Any]:
        """Blocks of an account, newest first. Pass the returned 'previous' hash as head to page further back,
        or reverse=True to walk forward from the open block."""
        return await call(
            "account_history",
            account=account_arg(account),
            count=max(1, min(count, MAX_LIST_COUNT)),
            head=hash_arg(head) if head else None,
            offset=offset,
            reverse=reverse or None,
        )

    @server.tool(annotations=READ_ONLY)
    async def block_info(hash: str) -> dict[str, Any]:
        """Contents and confirmation status of a block by hash."""
        return await call("block_info", hash=hash_arg(hash), json_block=True, include_linked_account=True)

    @server.tool(annotations=READ_ONLY)
    async def receivable(account: str, count: int = 20, threshold_xno: str | None = None) -> dict[str, Any]:
        """Incoming sends an account has not received yet, largest first, with their source accounts."""
        try:
            threshold = units.xno_to_raw(threshold_xno) if threshold_xno else None
        except ValueError as e:
            raise ToolError(str(e)) from e
        result = await call(
            "receivable",
            account=account_arg(account),
            count=max(1, min(count, MAX_LIST_COUNT)),
            threshold=threshold,
            source=True,
            sorting=True,
        )
        result["blocks"] = _empty_if_blank(result.get("blocks", {}))
        return result

    @server.tool(annotations=READ_ONLY)
    async def representatives_online(top: int = 25) -> dict[str, Any]:
        """Representatives currently voting, ordered by weight, with their share of online stake."""
        reps = _empty_if_blank((await call("representatives_online", weight=True)).get("representatives", {}))
        quorum = await call("confirmation_quorum")
        online = int(quorum["online_stake_total"]) or 1
        ordered = sorted(reps.items(), key=lambda item: int(item[1]["weight"]), reverse=True)
        return {
            "total_online": len(ordered),
            "online_stake_total_xno": quorum["online_stake_total_xno"],
            "representatives": [
                {
                    "account": account,
                    "weight_xno": info["weight_xno"],
                    "online_share_percent": round(int(info["weight"]) * 100 / online, 3),
                }
                for account, info in ordered[: max(1, top)]
            ],
        }

    @server.tool(annotations=READ_ONLY)
    async def peers(details: bool = False) -> dict[str, Any]:
        """Connected peers with protocol version, and node id and connection type when details=True."""
        result = _empty_if_blank((await call("peers", peer_details=details)).get("peers", {}))
        return {"count": len(result), "peers": result}

    @server.tool(annotations=READ_ONLY)
    async def telemetry(per_peer: bool = False) -> dict[str, Any]:
        """Telemetry for this node, or the latest telemetry reported by every peer when per_peer=True."""
        result = await call("telemetry", raw=per_peer or None)
        if per_peer:
            result["metrics"] = _empty_if_blank(result.get("metrics", []))
        return result

    @server.tool(annotations=READ_ONLY)
    async def confirmation_quorum(peer_details: bool = False) -> dict[str, Any]:
        """Online, trended and observed voting weight against the quorum needed to confirm blocks."""
        return await call("confirmation_quorum", peer_details=peer_details)

    @server.tool(annotations=READ_ONLY)
    async def active_elections(include_roots: bool = False) -> dict[str, Any]:
        """Elections in progress by scheduler bucket, container utilisation and ages in milliseconds.
        include_roots adds the qualified roots of unconfirmed elections."""
        stats = await call("election_statistics")
        active = await call("confirmation_active")
        result = {"statistics": stats, "unconfirmed": int(active["unconfirmed"]), "confirmed": int(active["confirmed"])}
        if include_roots:
            result["roots"] = _empty_if_blank(active.get("confirmations", []))
        return result

    @server.tool(annotations=READ_ONLY)
    async def node_stats(type: str = "counters", filter: str | None = None) -> dict[str, Any]:
        """Internal node statistics. type is 'counters', 'samples' or 'database'. filter keeps only counter
        and sample entries whose type or detail contains the given text (case insensitive)."""
        result = await call("stats", type=type)
        entries = _empty_if_blank(result.get("entries", []))
        if isinstance(entries, list):
            if filter:
                needle = filter.lower()
                entries = [e for e in entries if needle in str(e.get("type", "")).lower() or needle in str(e.get("detail", "")).lower()]
            result["truncated"] = len(entries) > MAX_STATS_ENTRIES
            result["entries"] = entries[:MAX_STATS_ENTRIES]
        return result

    @server.tool(annotations=LOCAL)
    def convert_units(amount: str, unit: str = "xno") -> dict[str, str]:
        """Exact conversion between XNO and raw. unit is the unit of the given amount: 'xno' or 'raw'."""
        try:
            if unit.lower() == "raw":
                return {"raw": str(int(amount)), "xno": units.raw_to_xno(amount)}
            if unit.lower() in ("xno", "nano"):
                raw = units.xno_to_raw(amount)
                return {"raw": raw, "xno": units.raw_to_xno(raw)}
        except ValueError as e:
            raise ToolError(str(e)) from e
        raise ToolError("unit must be 'xno' or 'raw'")

    @server.tool(annotations=LOCAL)
    def validate_account(address: str) -> dict[str, Any]:
        """Check an account address's format and checksum and return its canonical form and public key."""
        try:
            public_key = units.decode_account(address)
        except ValueError as e:
            return {"valid": False, "error": str(e)}
        return {"valid": True, "account": units.encode_account(public_key), "public_key": public_key.hex().upper()}

    @server.tool(
        annotations=READ_ONLY,
        description="Call any read-only node RPC action directly, for anything the other tools do not cover. "
        "params are the action's request fields without 'action'. 'count' is capped at " + str(MAX_LIST_COUNT) + " and defaults to that "
        "for actions that list entries. Allowed actions: " + ", ".join(sorted(READ_ONLY_ACTIONS)),
    )
    async def rpc_call(action: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
        params = dict(params or {})
        params.pop("action", None)
        if action in COUNTED_ACTIONS:
            # Several of these default to an unbounded count and would walk the whole ledger or unchecked table
            try:
                count = int(params.get("count", MAX_LIST_COUNT))
            except (TypeError, ValueError) as e:
                raise ToolError(f"count must be an integer, got {params['count']!r}") from e
            params["count"] = max(1, min(count, MAX_LIST_COUNT))
        return await call(action, **params)

    return server
