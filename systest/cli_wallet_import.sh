#!/bin/bash
set -euo pipefail

source "$(dirname "$0")/lib/common.sh"
datadir=$(new_datadir)
cli() {
    "$NANO_NODE_EXE" --network dev --data_path "$datadir" "$@"
}
rpc() {
    cli --debug_rpc <<< "$1"
}

cli --initialize
seed=1111111111111111111111111111111111111111111111111111111111111111
source_wallet=$(cli --wallet_create --seed "$seed")
destination=$(cli --wallet_create --seed "$seed")
original=$(rpc "{\"action\":\"account_list\",\"wallet\":\"$destination\"}" | jq -er '.accounts[0]')
additional=$(rpc "{\"action\":\"account_create\",\"wallet\":\"$source_wallet\",\"work\":false}" | jq -er '.account')
rpc "{\"action\":\"wallet_export\",\"wallet\":\"$source_wallet\"}" | jq -er '.json' > "$datadir/backup.json"

# Both wallets own the first seed account. The backup also holds a second account.
cli --wallet_import --wallet "$destination" --file "$datadir/backup.json"
rpc "{\"action\":\"wallet_info\",\"wallet\":\"$destination\"}" | jq -e '.deterministic_count == "1" and .adhoc_count == "1"' > /dev/null

# Replacing the seed clears its derived account while retaining the additional imported key.
rpc "{\"action\":\"wallet_change_seed\",\"wallet\":\"$destination\",\"seed\":\"2222222222222222222222222222222222222222222222222222222222222222\"}" | jq -e '.success == ""' > /dev/null
rpc "{\"action\":\"wallet_contains\",\"wallet\":\"$destination\",\"account\":\"$original\"}" | jq -e '.exists == "0"' > /dev/null
rpc "{\"action\":\"wallet_contains\",\"wallet\":\"$destination\",\"account\":\"$additional\"}" | jq -e '.exists == "1"' > /dev/null

# A file that is no wallet export is refused.
echo "not a wallet" > "$datadir/garbage.json"
status=0
cli --wallet_import --wallet "$destination" --file "$datadir/garbage.json" 2> /dev/null || status=$?
if [ "$status" -ne 1 ]; then
    echo "FAIL: importing a file that is no export exited with $status, expected 1" >&2
    exit 1
fi

# Forced into a wallet that does not exist, it is refused as well and the message says why.
created=3333333333333333333333333333333333333333333333333333333333333333
status=0
message=$(cli --wallet_import --force true --wallet "$created" --file "$datadir/garbage.json" 2>&1 > /dev/null) || status=$?
if [ "$status" -ne 1 ] || ! grep -q "Failed to import wallet" <<< "$message"; then
    echo "FAIL: forcing the import of a file that is no export exited with $status and printed: $message" >&2
    exit 1
fi
wallets=$(cli --wallet_list)
if grep -q "$created" <<< "$wallets"; then
    echo "FAIL: forcing the import of a file that is no export created a wallet" >&2
    exit 1
fi

# The backup forced into the same wallet creates it with the accounts the backup holds.
cli --wallet_import --force true --wallet "$created" --file "$datadir/backup.json"
rpc "{\"action\":\"wallet_contains\",\"wallet\":\"$created\",\"account\":\"$additional\"}" | jq -e '.exists == "1"' > /dev/null
