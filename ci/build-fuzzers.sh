#!/bin/bash
set -euox pipefail

NANO_TEST=ON \
NANO_FUZZER_TEST=ON \
NANO_NETWORK=dev \
$(dirname "$BASH_SOURCE")/build.sh fuzzers
