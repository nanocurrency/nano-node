#!/bin/bash
set -euo pipefail

if [ "$#" -ne 1 ]; then
    echo "Usage: $0 <test-name>" >&2
    exit 1
fi

exec "$(dirname "${BASH_SOURCE[0]}")/run-tests.sh" slow_test "--gtest_filter=flamegraph.$1"
