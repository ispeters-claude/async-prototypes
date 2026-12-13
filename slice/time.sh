#!/bin/sh
# Nanoseconds per call of every scenario, by configuration: the best of seven
# runs of N calls (bench time). On a shared machine, read the ratios.
#
#   ./time.sh [CXX [N]]
#   CONFIGS="3:0 3:2:1" ./time.sh clang++ 1000000   TH_MODE:SLICE_DEST[:TH_INLINE_RECEIVERS]
set -eu
CXX=${1:-g++}
N=${2:-1000000}
DIR=$(cd "$(dirname "$0")" && pwd)
STDEXEC=${STDEXEC:-$(ls -d "$DIR"/../build/*/_deps/stdexec_5afe072-src/include | head -1)}
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
CONFIGS=${CONFIGS:-"3:0 3:1 3:2 3:3"}
for c in $CONFIGS; do
  m=${c%%:*}; d=${c#*:}; i=0
  case $d in *:*) i=${d#*:}; d=${d%%:*} ;; esac
  "$CXX" -std=${STD:-c++26} -O2 -DNDEBUG -DTH_MODE=$m -DSLICE_DEST=$d -DTH_INLINE_RECEIVERS=$i -DC26_ALLOC=${C26_ALLOC:-0} \
    -isystem "$STDEXEC" -I"$DIR" "$DIR/bench.cpp" "$DIR/stores.cpp" \
    "$DIR/bench_c26.cpp" "$DIR/c26_stores.cpp" -o "$OUT/bench"
  echo "== $c"
  "$OUT/bench" time "$N"
done
