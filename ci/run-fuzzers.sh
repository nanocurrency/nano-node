#!/bin/bash
set -euo pipefail

# Fuzzes every fuzz target for a short time, all at once, from the build directory.
# Fails when a target reports a finding, and leaves each target's log and the inputs
# behind its findings in fuzz/reports.

script_dir=$(dirname "${BASH_SOURCE[0]}")
dictionary="${script_dir}/../nano/fuzzer_test/messages.dict"

# Seconds each target fuzzes for
duration=${FUZZ_DURATION:-300}

seeds=fuzz/seeds
reports=fuzz/reports

rm -rf fuzz
mkdir -p "${reports}"

./fuzz_seeds "${seeds}"

targets=()
pids=()

# Starts a target in the background on a corpus of its own, which takes the inputs it finds, with any further arguments passed on to it
start() {
    local target=$1
    shift
    local corpus="fuzz/corpus/${target}"
    mkdir -p "${corpus}"

    # An input that runs for longer than the timeout counts as a finding; libFuzzer's default is longer than the whole run
    "./${target}" \
        -max_total_time="${duration}" \
        -timeout=30 \
        -print_final_stats=1 \
        -artifact_prefix="${reports}/${target}-" \
        "${corpus}" \
        "$@" > "${reports}/${target}.log" 2>&1 &

    targets+=("${target}")
    pids+=($!)
}

# The message and vote targets start from the seeds; a corpus directory after the first is only read
start fuzz_messages -dict="${dictionary}" -max_len=66000 "${seeds}/fuzz_messages"
start fuzz_vote -dict="${dictionary}" "${seeds}/fuzz_vote"
start fuzz_bignum
start fuzz_endpoint_parsing

status=0
for i in "${!targets[@]}"; do
    target=${targets[$i]}
    log="${reports}/${target}.log"
    if wait "${pids[$i]}"; then
        echo "::group::${target}"
        grep -E '^(Done|stat::)' "${log}" || true
        echo "::endgroup::"
    else
        echo "::error::Fuzz target failed: ${target}"
        tail -n 100 "${log}"
        status=1
    fi
done

exit "${status}"
