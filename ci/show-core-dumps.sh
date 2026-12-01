#!/bin/bash
set -euo pipefail

source "$(dirname "${BASH_SOURCE[0]}")/test-common.sh"
EXECUTABLE=${1-}

echo "Analyzing core dumps..."

if [ -z "${COREDUMP_DIR-}" ]; then
    echo "COREDUMP_DIR environment variable is not set."
    exit 1
fi

if [ -z "${EXECUTABLE}" ]; then
    echo "Usage: $0 <executable>"
    exit 1
fi

echo "Core dump location: ${COREDUMP_DIR}"
echo "Executable: ${EXECUTABLE}"

analyze_core_dump() {
    local core_dump=$1
    local executable=$2

    case "$(uname)" in
        Darwin)
            # macOS, use lldb
            echo "Using lldb for analysis..."
            lldb "${executable}" -c "$core_dump" --batch -o "thread backtrace all" -o "quit"
            ;;
        Linux)
            # Linux, use gdb
            echo "Using gdb for analysis..."
            gdb -quiet -batch -ex "thread apply all bt full" -ex "quit" "${executable}" "$core_dump"
            ;;
        *)
            echo "Unsupported OS."
            return 1
            ;;
    esac
}

# List core dump files
echo "::group::Core dump files"
ls -al "${COREDUMP_DIR}"
echo "::endgroup::"

collect_core_dumps "$COREDUMP_DIR"
if (( ${#core_dumps[@]} == 0 )); then
    echo "No core dump file found."
    exit 0
fi

status=0
for core_dump in "${core_dumps[@]}"; do
    echo "::group::Analyzing core dump: $core_dump"
    if ! analyze_core_dump "$core_dump" "${EXECUTABLE}"; then
        echo "::warning::Debugger failed for $core_dump" >&2
        status=1
    fi
    # Reclaim runner disk space after each backtrace attempt
    if ! rm "$core_dump"; then
        echo "::warning::Could not remove $core_dump" >&2
        status=1
    fi
    echo "::endgroup::"
done
exit "$status"
