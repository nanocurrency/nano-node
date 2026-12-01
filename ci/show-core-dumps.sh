#!/bin/bash
set -euo pipefail

source "$(dirname "${BASH_SOURCE[0]}")/test-common.sh"
# Callers outside the build directory can pass the path to one of its executables
build_dir=$(dirname "${1:-.}")

echo "Analyzing core dumps..."

if [ -z "${COREDUMP_DIR-}" ]; then
    echo "COREDUMP_DIR environment variable is not set."
    exit 1
fi

echo "Core dump location: ${COREDUMP_DIR}"

analyze_core_dump() {
    local core_dump=$1

    case "$(uname)" in
        Darwin)
            lldb --batch -c "$core_dump" -o "thread backtrace all"
            ;;
        Linux)
            local name=${core_dump##*/core-}
            local executable="$build_dir/${name%.*}"
            local files=(-c "$core_dump")
            # GDB needs the matching build executable to resolve local symbols on older runners
            if [[ -f $executable && -x $executable ]]; then
                files+=(-se "$executable")
            fi
            gdb -quiet -batch "${files[@]}" -ex "thread apply all bt full"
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
    if ! analyze_core_dump "$core_dump"; then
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
