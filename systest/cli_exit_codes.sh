#!/bin/bash
set -eux

# Test that a few nano_node commands exit with 0 when they succeed and with 1 when their input is invalid
# Runs them with valid arguments, with a missing or invalid one, and with a node config that cannot be parsed

source "$(dirname "$0")/lib/common.sh"

DATADIR=$(new_datadir)

# commands that succeed exit with 0
$NANO_NODE_EXE --key_create --data_path $DATADIR > /dev/null
$NANO_NODE_EXE --generate_config node --data_path $DATADIR > /dev/null

# commands that print an error exit with 1, any other status such as a crash fails the test
expect_failure() {
    local status=0
    $NANO_NODE_EXE "$@" --data_path $DATADIR || status=$?
    if [ "$status" -ne 1 ]; then
        echo "FAIL: nano_node $* exited with $status, expected 1" >&2
        exit 1
    fi
}
expect_failure --key_expand
expect_failure --key_expand --key invalid
expect_failure --generate_config invalid

# a node config that cannot be parsed fails the commands that read it
echo "[node" > $DATADIR/config-node.toml
expect_failure --database_info

# a genesis block or account for the test network that cannot be read fails every command, whatever the network, and the error names the variable
# 5 is JSON but not a block, and hex but too short for an account
for variable in NANO_TEST_GENESIS_BLOCK NANO_TEST_GENESIS_PUB; do
    status=0
    message=$(env "$variable=5" $NANO_NODE_EXE --key_create 2>&1) || status=$?
    if [ "$status" -ne 1 ] || ! grep -q "Invalid $variable: 5" <<< "$message"; then
        echo "FAIL: $variable=5 exited with $status and printed: $message" >&2
        exit 1
    fi
done

# if it got this far then it is a pass
exit 0
