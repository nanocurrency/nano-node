#!/bin/bash
set -euo pipefail

# Test that --wallet_remove takes an account out of a wallet, and fails when the wallet does not hold it or is protected by a password that is not given
# Runs it on a wallet without a password and on one with a password, and checks with --wallet_list whether the account is still there

source "$(dirname "$0")/lib/common.sh"
datadir=$(new_datadir)
cli() {
    "$NANO_NODE_EXE" --network dev --data_path "$datadir" "$@"
}

cli --initialize
wallet=$(cli --wallet_create | tr -d '\r')
account=$(cli --account_create --wallet "$wallet" | sed -n 's/^Account: //p' | tr -d '\r')
listing=$(cli --wallet_list)
grep -q "$account" <<< "$listing"

# Removing the account takes it out of the wallet, which is still listed.
cli --wallet_remove --wallet "$wallet" --account "$account"
listing=$(cli --wallet_list)
grep -q "Wallet ID: $wallet" <<< "$listing"
if grep -q "$account" <<< "$listing"; then
    echo "FAIL: the removed account is still listed" >&2
    exit 1
fi

# Removing an account the wallet does not hold exits with 1 and says so.
status=0
cli --wallet_remove --wallet "$wallet" --account "$account" 2> "$datadir/stderr.txt" || status=$?
if [ "$status" -ne 1 ]; then
    echo "FAIL: removing a missing account exited with $status, expected 1" >&2
    exit 1
fi
grep -q "Account not found in wallet" "$datadir/stderr.txt"

# A wallet with a password of its own keeps its accounts until the password is given.
protected_wallet=$(cli --wallet_create --password secret | tr -d '\r')
protected_account=$(cli --account_create --wallet "$protected_wallet" --password secret | sed -n 's/^Account: //p' | tr -d '\r')
status=0
cli --wallet_remove --wallet "$protected_wallet" --account "$protected_account" 2> "$datadir/stderr.txt" || status=$?
if [ "$status" -ne 1 ]; then
    echo "FAIL: removing an account without the wallet's password exited with $status, expected 1" >&2
    exit 1
fi
grep -q "Invalid password" "$datadir/stderr.txt"
listing=$(cli --wallet_list)
grep -q "$protected_account" <<< "$listing"

cli --wallet_remove --wallet "$protected_wallet" --account "$protected_account" --password secret
listing=$(cli --wallet_list)
if grep -q "$protected_account" <<< "$listing"; then
    echo "FAIL: the account removed with the wallet's password is still listed" >&2
    exit 1
fi
