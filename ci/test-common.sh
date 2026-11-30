#!/usr/bin/env bash

# Executable suffix in the build directory
case "$(uname -s)" in
    Linux*|Darwin*) exe_suffix='' ;;
    CYGWIN*|MINGW*|MSYS*) exe_suffix='.exe' ;;
    *) echo "Unsupported test platform: $(uname -s)" >&2; return 1 ;;
esac
