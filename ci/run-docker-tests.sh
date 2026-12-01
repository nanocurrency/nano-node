#!/bin/bash
set -euo pipefail

if [[ $# -ne 1 || ! $1 =~ ^(core|rpc|system)$ ]]; then
    echo "Usage: $0 {core|rpc|system}" >&2
    exit 1
fi

echo "Running $1 tests in Docker"

# Run tests inside the pre-built Docker image
# --privileged: Required for core dump generation (writing to /proc/sys/kernel/core_pattern)
# --tmpfs: Provides fast RAM-based storage for test data (required by tests via NANO_APP_PATH)
# --network=host: Use host networking for IPC tests that connect to localhost
docker run --rm \
    --privileged \
    --network=host \
    --tmpfs /tmp:exec,size=4G \
    -e NANO_APP_PATH="/tmp" \
    -e NANO_BACKEND \
    -e NANO_TEST_DEADLINE_SCALE_FACTOR \
    nano-test:latest \
    bash -ec 'source ci/setup-core-dumps.sh; cd build; exec "../ci/run-$1-tests.sh"' bash "$1"
