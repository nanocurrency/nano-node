# nano-mcp

A read-only [Model Context Protocol](https://modelcontextprotocol.io) server for the nano node. It lets an MCP client such as Claude Code or Claude Desktop inspect a node over its JSON RPC: diagnose sync problems, look up accounts and blocks, and read peer, election and stats data.

It runs as a separate process next to the node and needs no changes to the node itself.

## Read-only guarantee

The server can't send funds, open or modify wallets, generate keys or work, or change node state. Every RPC goes through an allowlist in `nano_mcp/rpc.py`, which excludes:

- every action the node gates behind `enable_control` (see `create_rpc_control_impls` in `nano/rpc/rpc_dispatcher.cpp`)
- all wallet, key, signing and work actions
- actions that mutate state even though they aren't control-gated, such as `process`, `republish`, `block_confirm`, `bootstrap*` and `keepalive`
- `stats` with `type=objects`, which the node also treats as control-only

Run the node with `enable_control = false` as well, so you have a second layer of protection.

## Tools

| Tool | Purpose |
|---|---|
| `node_status` | Version, block counts, uptime, peer count, elections, bootstrap |
| `diagnose_sync` | Compares the local ledger with peer telemetry, then reports lag, unchecked backlog, peer shortage, missing quorum weight and election saturation |
| `account_summary` | Balance, receivable, representative and weight (confirmed and unconfirmed) |
| `account_history` | Paged block history of an account |
| `block_info` | Block contents and confirmation status |
| `receivable` | Unreceived incoming sends, largest first |
| `representatives_online` | Voting representatives with their share of online stake |
| `peers` | Connected peers |
| `telemetry` | Local telemetry, or per-peer telemetry |
| `confirmation_quorum` | Online, trended and peered weight against the quorum |
| `active_elections` | Election counts by bucket, utilisation and ages |
| `node_stats` | Stats counters, samples or database stats, with a substring filter |
| `convert_units` | Exact XNO ↔ raw conversion, done locally |
| `validate_account` | Address format and checksum check, done locally |
| `rpc_call` | Any other read-only RPC action on the allowlist |

The server adds an exact `<field>_xno` value next to every raw amount it returns (and a `<field>_xno` map next to maps of raw amounts, such as `delegators`), so the model never has to do 128-bit arithmetic. It validates account addresses and block hashes before they reach the node, and `rpc_call` caps `count` at 500 for actions that list entries.

## Install

Requires Python 3.10+.

```sh
cd util/mcp-server
pip install .
```

## Configure

| Environment variable | Default | Meaning |
|---|---|---|
| `NANO_RPC_URL` | `http://[::1]:7076` | Node RPC endpoint. The node binds RPC to IPv6 loopback by default, so `127.0.0.1` only works if `rpc.address` is changed |
| `NANO_RPC_HEADERS` | none | JSON object of extra HTTP headers, for example an API key for a hosted RPC |
| `NANO_RPC_TIMEOUT` | `15` | Request timeout in seconds |

The node RPC must be enabled (`rpc.enable = true` in `config-node.toml`).

### Claude Code

```sh
claude mcp add nano --env NANO_RPC_URL=http://[::1]:7076 -- nano-mcp
```

### Claude Desktop and other stdio clients

```json
{
  "mcpServers": {
    "nano": {
      "command": "nano-mcp",
      "env": { "NANO_RPC_URL": "http://[::1]:7076" }
    }
  }
}
```

### Streamable HTTP

```sh
nano-mcp --transport streamable-http --host 127.0.0.1 --port 8000
```

The server is then available at `http://127.0.0.1:8000/mcp`. It has no authentication, so keep it on loopback or put it behind an authenticating proxy.

## Development

```sh
pip install -e ".[test]"
pytest -p anyio tests
```

The tests use an in-process MCP client and a mocked RPC transport, so they don't need a running node.
