#!/bin/sh
# Measure gc-guard-check on CRuby ab4a5d7059 with the guards added by 33
# past fixes of missing RB_GC_GUARD removed (remove-guards.patch).
#
# Usage: evaluation/run.sh RUBY_REPO WORK_DIR
#
#   RUBY_REPO  A git repository of CRuby having the commit ab4a5d7059.
#   WORK_DIR   Where to put the sources (src), the build (build), the IR and
#              the reports (out), and the results (results). The sources and
#              the build are reused when present, so that a second run only
#              analyzes again.
#
# Environment:
#   LLVM_BIN   Directory of clang, opt and llvm-link
#              (default: /usr/lib/llvm-21/bin)
#   PLUGIN     Path to GCGuardCheck.so (default: build/GCGuardCheck.so)
#   CC         Compiler to configure CRuby with (default: clang)
#   JOBS       Parallel jobs (default: nproc)
#
# Writes results/eval-perfile.txt (each file alone), eval-normal.txt
# (linked) and eval-fresh.txt (linked, -gc-guard-check-fresh-only), each
# starting with the sites found and the reports at them.

set -eu

if [ $# -ne 2 ]; then
    sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//'
    exit 2
fi

BASE=ab4a5d7059
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
RUBY_REPO=$1
WORK=$(mkdir -p "$2" && cd "$2" && pwd)
SRC=$WORK/src
BUILD=$WORK/build
OUT=$WORK/out
RESULTS=$WORK/results
LLVM_BIN=${LLVM_BIN:-/usr/lib/llvm-21/bin}
PLUGIN=${PLUGIN:-$ROOT/build/GCGuardCheck.so}
JOBS=${JOBS:-$(nproc)}
export LLVM_BIN PLUGIN JOBS

[ -f "$PLUGIN" ] || { echo "plugin not found: $PLUGIN (run cmake --build build)" >&2; exit 1; }

# The sources: CRuby at BASE without the guards
if [ ! -f "$SRC/configure" ]; then
    if [ -e "$SRC" ]; then
        echo "$SRC exists but has no configure; remove it to start over" >&2
        exit 1
    fi
    mkdir "$SRC"
    git -C "$RUBY_REPO" archive "$BASE" | tar -x -C "$SRC"
    (cd "$SRC" && patch -p1 -s <"$HERE/remove-guards.patch" && ./autogen.sh)
fi

# The build, for the generated headers and the Makefiles of the extensions
if [ ! -x "$BUILD/ruby" ]; then
    mkdir -p "$BUILD"
    (cd "$BUILD" && "$SRC/configure" CC="${CC:-clang}" --disable-install-doc &&
        make -j"$JOBS")
fi

# Each file alone
"$ROOT/tool/run-cruby.sh" "$BUILD" "$OUT"

# The core linked, in both modes
"$ROOT/tool/run-cruby-linked.sh" "$OUT"
"$LLVM_BIN/opt" -load-pass-plugin="$PLUGIN" -passes=gc-guard-check \
    -disable-output "$OUT/core-linked.bc" | LC_ALL=C sort >"$OUT/core-normal.txt"

# Each extension linked, in both modes, grouped by the directory under ext/
# of the source of its IR
mkdir -p "$OUT/ext-linked"
: >"$OUT/ext-groups.txt"
for ll in "$OUT"/ext_*.ll; do
    [ -e "$ll" ] || continue
    src=$(sed -n 's/^source_filename = "\(.*\)"$/\1/p' "$ll" | head -n 1)
    dir=${src#*ext/}
    echo "$(dirname "$dir") $ll" >>"$OUT/ext-groups.txt"
done
: >"$OUT/ext-normal.txt"
: >"$OUT/ext-fresh.txt"
for group in $(cut -d' ' -f1 "$OUT/ext-groups.txt" | LC_ALL=C sort -u); do
    # Kept in the directories of the groups, so that ext/a_b and ext/a/b do
    # not meet
    bc=$OUT/ext-linked/$group.bc
    mkdir -p "$(dirname "$bc")"
    # shellcheck disable=SC2046
    if ! "$LLVM_BIN/llvm-link" $(awk -v g="$group" '$1 == g { print $2 }' "$OUT/ext-groups.txt") \
        -o "$bc" 2>"$bc.linkerr"; then
        echo "could not link ext/$group (see $bc.linkerr)" >&2
        continue
    fi
    "$LLVM_BIN/opt" -load-pass-plugin="$PLUGIN" -passes=gc-guard-check \
        -disable-output "$bc" >>"$OUT/ext-normal.txt"
    "$LLVM_BIN/opt" -load-pass-plugin="$PLUGIN" -passes=gc-guard-check \
        -gc-guard-check-fresh-only -disable-output "$bc" >>"$OUT/ext-fresh.txt"
done
LC_ALL=C sort -o "$OUT/ext-normal.txt" "$OUT/ext-normal.txt"
LC_ALL=C sort -o "$OUT/ext-fresh.txt" "$OUT/ext-fresh.txt"

# The reports against the sites
mkdir -p "$RESULTS"
evaluate() {
    name=$1
    shift
    python3 -I "$HERE/evaluate.py" "$SRC" "$HERE/oracle.tsv" "$@" >"$RESULTS/eval-$name.txt"
    echo "== $name"
    head -n 4 "$RESULTS/eval-$name.txt"
}
evaluate perfile "$OUT/reports.txt"
evaluate normal "$OUT/core-normal.txt" "$OUT/ext-normal.txt"
evaluate fresh "$OUT/core-fresh.txt" "$OUT/ext-fresh.txt"
