#!/bin/bash
set -euo pipefail

ci_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
cd "$scratch"

export COREDUMP_DIR="$PWD/cores"
mkdir -p "$COREDUMP_DIR/core-archive.99" bin
touch "$COREDUMP_DIR/core-notes.txt" "$COREDUMP_DIR/core-.4" "$COREDUMP_DIR/core-bad.1x"
ln -s core-notes.txt "$COREDUMP_DIR/core-link.12"
touch "$COREDUMP_DIR/core-first.10" "$COREDUMP_DIR/core-last.20"

# Fail removal of the first real dump while allowing the rest to proceed
cat > bin/rm <<'SH'
#!/bin/sh
if [ "$1" = "$COREDUMP_DIR/core-first.10" ]; then exit 1; fi
exec /bin/rm "$@"
SH
chmod +x bin/rm
ln -s /usr/bin/true bin/gdb
ln -s /usr/bin/true bin/lldb
if PATH="$PWD/bin:$PATH" "$ci_dir/show-core-dumps.sh" ./first > report.log 2>&1; then
    echo "Expected the removal failure to fail the report" >&2
    exit 1
fi

grep -Fq "Could not remove $COREDUMP_DIR/core-first.10" report.log
test -f "$COREDUMP_DIR/core-first.10"
test ! -e "$COREDUMP_DIR/core-last.20"
test -d "$COREDUMP_DIR/core-archive.99"
test -f "$COREDUMP_DIR/core-notes.txt"
test -f "$COREDUMP_DIR/core-.4"
test -f "$COREDUMP_DIR/core-bad.1x"
test -L "$COREDUMP_DIR/core-link.12"
