#!/bin/bash
set -euo pipefail

if [[ -z ${1:-} ]]; then
    echo "Usage: $0 <target> [arguments...]" >&2
    exit 1
fi

script_dir=$(dirname "${BASH_SOURCE[0]}")
source "${script_dir}/test-common.sh"
target=$1
shift
executable="./${target}${exe_suffix}"
echo "Running tests for target: ${target}"

# Enable core dumps for this process, unless the caller expects crashes
if [ -n "${NANO_DISABLE_CORE_DUMPS-}" ]; then
    ulimit -c 0
elif [ -n "${COREDUMP_DIR-}" ]; then
    ulimit -c unlimited
fi

if "${executable}" "$@"; then
    exit 0
else
    status=$?
fi

echo "::error::Test failed: ${target}"
if [[ -n ${COREDUMP_DIR:-} ]]; then
    "${script_dir}/show-core-dumps.sh" "${executable}" || echo "::warning::Could not analyze core dumps for ${target}" >&2
fi
exit "$status"
