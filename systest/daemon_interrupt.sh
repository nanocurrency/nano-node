#!/bin/bash
set -eux

# Test that the daemon handles SIGINT gracefully
# Starts a daemon, sends it SIGINT once it is running, and checks that it exits with 0

source "$(dirname "$0")/lib/common.sh"

DATADIR=$(new_datadir)
RUNTIME_INFO="$DATADIR/runtime_info.json"

# Start the node in daemon mode with ephemeral port
$NANO_NODE_EXE --daemon --network dev --data_path "$DATADIR" \
    --runtime_info_file "$RUNTIME_INFO" \
    --config node.peering_port=0 &
NODE_PID=$!
register_pid $NODE_PID

# Wait for runtime_info.json to appear (indicates node is ready)
wait_for_file "$RUNTIME_INFO" $NODE_PID

# Send an interrupt signal to the node process
interrupt_process $NODE_PID

# Check if the process has stopped using a timeout to avoid infinite waiting
if wait_for_exit $NODE_PID; then
    echo "Node stopped successfully"
else
    echo "Node did not stop as expected"
    exit 1
fi
