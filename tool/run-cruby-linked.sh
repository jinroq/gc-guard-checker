#!/bin/sh
# Links the LLVM IR of the CRuby core written by tool/run-cruby.sh into one
# module and runs gc-guard-check on it with -gc-guard-check-fresh-only, so
# that the callers of a function in other files are seen.
#
# Usage: tool/run-cruby-linked.sh OUT
#
#   OUT        The output directory of tool/run-cruby.sh. The extensions
#              (ext_*.ll) are left out, as they are separate libraries.
#
# Environment:
#   LLVM_BIN   Directory of llvm-link and opt (default: /usr/lib/llvm-21/bin)
#   PLUGIN     Path to GCGuardCheck.so (default: build/GCGuardCheck.so)
#
# Writes OUT/core-linked.bc and the reports to OUT/core-fresh.txt.

set -eu

[ $# -eq 1 ] || { echo "usage: $0 OUT" >&2; exit 2; }
OUT=$1
ROOT=$(cd "$(dirname "$0")/.." && pwd)
LLVM_BIN=${LLVM_BIN:-/usr/lib/llvm-21/bin}
PLUGIN=${PLUGIN:-$ROOT/build/GCGuardCheck.so}

[ -f "$PLUGIN" ] || { echo "plugin not found: $PLUGIN (run cmake --build build)" >&2; exit 1; }

set --
for ll in "$OUT"/*.ll; do
    # Without a match, the pattern itself is left
    [ -e "$ll" ] || continue
    case $(basename "$ll") in
        ext_*) ;;
        *) set -- "$@" "$ll" ;;
    esac
done
[ $# -gt 0 ] || { echo "no IR in $OUT (run tool/run-cruby.sh first)" >&2; exit 1; }

"$LLVM_BIN/llvm-link" "$@" -o "$OUT/core-linked.bc"
"$LLVM_BIN/opt" -load-pass-plugin="$PLUGIN" -passes=gc-guard-check \
    -gc-guard-check-fresh-only -disable-output "$OUT/core-linked.bc" \
    >"$OUT/core-fresh.tmp"
sort "$OUT/core-fresh.tmp" >"$OUT/core-fresh.txt"
rm -f "$OUT/core-fresh.tmp"

echo "$(grep -c '^gc-guard-check' "$OUT/core-fresh.txt" || true) reports in $OUT/core-fresh.txt" >&2
