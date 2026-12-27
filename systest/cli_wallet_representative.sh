#!/bin/bash
set -euo pipefail

# Test that --wallet_representative_set changes a wallet's default representative, and fails for a wallet that does not exist
# Sets a new representative and reads it back, then tries an unknown wallet ID and checks that the existing wallet kept its representative

source "$(dirname "$0")/lib/common.sh"
datadir=$(new_datadir)
cli() {
    "$NANO_NODE_EXE" --network dev --data_path "$datadir" "$@"
}
representative_of() {
    cli --wallet_representative_get --wallet "$1" | sed -n 's/^Representative: //p' | tr -d '\r'
}

cli --initialize
wallet=$(cli --wallet_create | tr -d '\r')
before=$(representative_of "$wallet")

# Setting a representative replaces the one the wallet was created with.
representative=$(cli --key_create | sed -n 's/^Account: //p' | tr -d '\r')
cli --wallet_representative_set --wallet "$wallet" --account "$representative"
after=$(representative_of "$wallet")
if [ "$after" != "$representative" ] || [ "$after" = "$before" ]; then
    echo "FAIL: the wallet's representative is $after, expected $representative" >&2
    exit 1
fi

# A wallet id that no wallet has exits with 1 and says so.
unknown=0000000000000000000000000000000000000000000000000000000000000001
status=0
cli --wallet_representative_set --wallet "$unknown" --account "$before" 2> "$datadir/stderr.txt" || status=$?
if [ "$status" -ne 1 ]; then
    echo "FAIL: setting the representative of a missing wallet exited with $status, expected 1" >&2
    exit 1
fi
grep -q "Wallet not found" "$datadir/stderr.txt"

# The wallet that exists keeps the representative it was given.
if [ "$(representative_of "$wallet")" != "$representative" ]; then
    echo "FAIL: the wallet's representative changed" >&2
    exit 1
fi
