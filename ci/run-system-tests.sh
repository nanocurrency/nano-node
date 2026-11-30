#!/bin/bash
set -euo pipefail

script_dir=$(dirname "${BASH_SOURCE[0]}")
source "${script_dir}/test-common.sh"

NANO_SYSTEST_DIR="${1:-$script_dir/..}/systest"
TEST_TIMEOUT=${TEST_TIMEOUT:-300s}

echo "Running systests from: ${NANO_SYSTEST_DIR}"

# The caller runs this script from the build directory
export NANO_NODE_EXE="./nano_node${exe_suffix}"
export NANO_RPC_EXE="./nano_rpc${exe_suffix}"

# The Windows wallet gets its Qt libraries at install time
if [[ -z $exe_suffix && -x ./nano_wallet ]]; then
    export NANO_WALLET_EXE=./nano_wallet
fi

# Enable core dumps for this process
if [ -n "${COREDUMP_DIR-}" ]; then
    ulimit -c unlimited
fi

shopt -s nullglob
scripts=("${NANO_SYSTEST_DIR}"/*.sh)
if (( ${#scripts[@]} == 0 )); then
    echo "::error::No system tests found in ${NANO_SYSTEST_DIR}" >&2
    exit 1
fi

overall_status=0
for script in "${scripts[@]}"; do
    name=${script##*/}

    echo "::group::Running: $name"

    status=0
    timeout "$TEST_TIMEOUT" "$script" > "${name}.log" 2>&1 || status=$?
    cat "${name}.log"

    if [ -n "${COREDUMP_DIR-}" ]; then
        "${script_dir}/show-core-dumps.sh" "${NANO_NODE_EXE}" || echo "::warning::Could not analyze core dumps after $name" >&2
    fi

    echo "::endgroup::"

    if [ $status -eq 0 ]; then
        echo "Passed: $name"
    elif [ $status -eq 124 ]; then
        echo "::error::Systest timed out: $name"
        overall_status=1
    else
        echo "::error::Systest failed: $name ($status)"
        overall_status=1
    fi
done

if [ $overall_status -eq 0 ]; then
    echo "All systests passed"
else
    echo "::error::Some systests failed"
    exit 1
fi
