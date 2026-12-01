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

# A system test can start several executables from the same build directory
export COREDUMP_DIR="$PWD/symbols"
mkdir "$COREDUMP_DIR"
cat > fixture.c <<'C'
int marker(void) { return 0; }
int main(void) { return marker(); }
C
cc -g -O0 -Dmarker=node_frame fixture.c -o nano_node
cc -g -O0 -Dmarker=rpc_frame fixture.c -o nano_rpc
dump=symbols/core-nano_rpc.99
case "$(uname -s)" in
    Darwin)
        lldb --batch -o 'breakpoint set -n rpc_frame' -o run -o "process save-core -s stack $dump" ./nano_rpc
        ;;
    Linux)
        gdb -quiet -batch -ex 'break rpc_frame' -ex run -ex "generate-core-file $dump" ./nano_rpc
        ;;
esac
test -s "$dump"
"$ci_dir/show-core-dumps.sh" ./nano_node > backtrace.log 2>&1 || { cat backtrace.log; exit 1; }
grep -Eq '(frame #0:|^#0[[:space:]]).*rpc_frame' backtrace.log || { cat backtrace.log; exit 1; }
test ! -e "$dump"
