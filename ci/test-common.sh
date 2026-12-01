#!/usr/bin/env bash

# Executable suffix in the build directory
case "$(uname -s)" in
    Linux*|Darwin*) exe_suffix='' ;;
    CYGWIN*|MINGW*|MSYS*) exe_suffix='.exe' ;;
    *) echo "Unsupported test platform: $(uname -s)" >&2; return 1 ;;
esac

# Populate core_dumps with regular files named core-<process>.<pid> by the CI kernel settings
collect_core_dumps() {
    local file
    core_dumps=()
    for file in "$1"/core-*.*; do
        if [[ -f $file && ! -L $file && ${file##*/} =~ ^core-.+\.[0-9]+$ ]]; then
            core_dumps+=("$file")
        fi
    done
}
