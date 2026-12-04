#!/usr/bin/env bash

###################################################################################################

code_inspect()
{
    local SOURCE_ROOT_PATH=$1
    if [[ $SOURCE_ROOT_PATH == "" ]]; then
        echo "Missing the source code path" >&2
        return 1
    fi

    if [[ $(grep -rlP "^\s*assert \(" $SOURCE_ROOT_PATH/nano) ]]; then
        echo "Using assert is not permitted. Use debug_assert instead." >&2
        return 1
    fi

    local NODE_INCLUDES
    NODE_INCLUDES=$(grep -rlP "^\s*#\s*include\s*[<\"]nano/node/" $SOURCE_ROOT_PATH/nano/lib $SOURCE_ROOT_PATH/nano/store $SOURCE_ROOT_PATH/nano/secure || true)
    if [[ $NODE_INCLUDES ]]; then
        echo "Including nano/node is not permitted in nano/lib, nano/store and nano/secure. Offending files:" >&2
        echo "$NODE_INCLUDES" >&2
        return 1
    fi

    return 0
}

###################################################################################################
