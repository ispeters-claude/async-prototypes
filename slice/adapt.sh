#!/bin/sh
# Instructions and indirect branches per call of adapt_bench's scenarios,
# under Callgrind, as cg.sh counts them.
#
#   ./adapt.sh [CXX [N]]
#   MODE=4 ./adapt.sh g++       TAIL (Robert Leahy's GCC); VARIANT by default
set -eu
CXX=${1:-g++}
N=${2:-1000}
DIR=$(cd "$(dirname "$0")" && pwd)
STDEXEC=${STDEXEC:-$(ls -d "$DIR"/../build/*/_deps/stdexec_5afe072-src/include | head -1)}
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
totals() {
  awk '/^events:/ { for (i = 2; i <= NF; i++) col[$i] = i - 1 }
       /^totals:/ { print $(col["Ir"] + 1), $(col["Bi"] + 1) }' "$1"
}
"$CXX" -std=c++23 -O2 -DNDEBUG -static -DTH_MODE=${MODE:-3} -DTH_INLINE_RECEIVERS=${INLINE:-0} ${DEFS:-} \
  -isystem "$STDEXEC" -I"$DIR" "$DIR/adapt_bench.cpp" -o "$OUT/bench"
printf '%-18s %10s %6s\n' scenario Ir/call Bi/call
for s in fn_native fn_adapted fn_native_int fn_adapted_int root_native_int root_adapted_int; do
  for k in 1 3; do
    valgrind --tool=callgrind --branch-sim=yes --callgrind-out-file="$OUT/cg.$k" \
      "$OUT/bench" "$s" $((k * N)) >/dev/null 2>&1
  done
  set -- $(totals "$OUT/cg.1") $(totals "$OUT/cg.3")
  awk -v s="$s" -v n="$N" -v a="$1" -v b="$2" -v c="$3" -v e="$4" \
    'BEGIN { printf "%-18s %10.1f %6.2f\n", s, (c - a) / (2 * n), (e - b) / (2 * n) }'
done
