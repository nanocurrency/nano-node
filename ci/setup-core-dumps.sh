#!/bin/bash
set -eo pipefail

source "$(dirname "${BASH_SOURCE[0]}")/test-common.sh"
DEFAULT_COREDUMP_DIR="/cores"

prepare_core_dumps() {
    local -a core_dumps
    sudo mkdir -p "${DEFAULT_COREDUMP_DIR}"
    sudo chmod a+w "${DEFAULT_COREDUMP_DIR}"
    collect_core_dumps "$DEFAULT_COREDUMP_DIR"
    if (( ${#core_dumps[@]} )); then
        rm -f "${core_dumps[@]}"
    fi
    ulimit -c unlimited
}

case "$(uname -s)" in
    Linux*)
        prepare_core_dumps
        # %f is the executable's filename even when the crashing thread has been renamed
        echo "${DEFAULT_COREDUMP_DIR}/core-%f.%p" | sudo tee /proc/sys/kernel/core_pattern

        export COREDUMP_DIR=${DEFAULT_COREDUMP_DIR}

        echo "Core dumps enabled (Linux)"
        ;;
    Darwin*)
        prepare_core_dumps
        sudo sysctl kern.corefile="${DEFAULT_COREDUMP_DIR}/core-%N.%P"

        export COREDUMP_DIR=${DEFAULT_COREDUMP_DIR}

        echo "Core dumps enabled (macOS)"
        ;;
    CYGWIN*|MINGW32*|MSYS*|MINGW*)
        # TODO: Support core dumps on Windows
        echo "Core dumps not supported on Windows"
        ;;
    *)
        echo "Unknown OS"
        exit 1
        ;;
esac

# Persist COREDUMP_DIR for subsequent GitHub Actions steps
if [ -n "${GITHUB_ENV-}" ]; then
    echo "COREDUMP_DIR=${COREDUMP_DIR-}" >> "${GITHUB_ENV}"
fi
