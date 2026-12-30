#!/bin/bash
source "$(dirname "$BASH_SOURCE")/lib/common.sh"

if [ -z "${NANO_WALLET_EXE-}" ]; then
    echo "Skipped: NANO_WALLET_EXE is not set"
    exit 0
fi

DATADIR=$(new_datadir)

# Help must finish before Qt tries to load a graphical platform plugin.
QT_QPA_PLATFORM=nano_missing_platform DISPLAY= "$NANO_WALLET_EXE" --help > "$DATADIR/stdout" 2> "$DATADIR/stderr"

grep -q '^Command line options:' "$DATADIR/stdout"
grep -q -- '--help' "$DATADIR/stdout"
[ ! -s "$DATADIR/stderr" ]

echo "PASS"
