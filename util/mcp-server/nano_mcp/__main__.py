import argparse
import logging

from nano_mcp.rpc import NodeRpc
from nano_mcp.server import create_server


def main() -> None:
    parser = argparse.ArgumentParser(prog="nano-mcp", description="Read-only MCP server for a nano node")
    parser.add_argument("--transport", choices=["stdio", "streamable-http"], default="stdio")
    parser.add_argument("--host", default="127.0.0.1", help="bind address for streamable-http")
    parser.add_argument("--port", type=int, default=8000, help="port for streamable-http")
    args = parser.parse_args()

    # httpx logs every request at INFO, which drowns out anything useful in the client's server log
    logging.getLogger("httpx").setLevel(logging.WARNING)
    server = create_server(NodeRpc.from_env())
    if args.transport == "stdio":
        server.run("stdio")
    else:
        server.run("streamable-http", host=args.host, port=args.port)


if __name__ == "__main__":
    main()
