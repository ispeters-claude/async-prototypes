#!/bin/sh
# The C binding's costs (bench_c.cpp): instructions (Ir) and indirect
# branches (Bi) per run of measured(), under Callgrind, as cg_defer.sh. The C
# files are separate translation units, with no link-time optimization, so
# C's calls into the binding stay calls.
#
#   ./cg_c.sh [CXX [CC [N]]]
set -eu
CXX=${1:-g++}
CC=${2:-gcc}
N=${3:-1000}
DIR=$(cd "$(dirname "$0")" && pwd)
STDEXEC=${STDEXEC:-$(ls -d "$DIR"/../build/*/_deps/stdexec_5afe072-src/include | head -1)}
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT

totals() {
  awk '/^events:/ { for (i = 2; i <= NF; i++) col[$i] = i - 1 }
       /^totals:/ { bi = $(col["Bi"] + 1); print $(col["Ir"] + 1), (bi == "" ? 0 : bi) }' "$1"
}

"$CC" -std=c11 -O2 -DNDEBUG -c "$DIR/c_gate.c" -o "$OUT/c_gate.o"
for f in th_c bench_c; do
  "$CXX" -std=c++26 -O2 -DNDEBUG -DTH_MODE=4 ${DEFS:-} -isystem "$STDEXEC" -I"$DIR" \
    -c "$DIR/$f.cpp" -o "$OUT/$f.o"
done
"$CXX" -static "$OUT/c_gate.o" "$OUT/th_c.o" "$OUT/bench_c.o" -o "$OUT/bench"
printf '%-16s %10s %6s\n' scenario Ir/run Bi/run
for s in ${SCENARIOS:-gate_alone c_gate_alone gate_handoff c_gate_handoff leaf c_leaf push c_push}; do
  for k in 1 3; do
    valgrind --tool=callgrind --branch-sim=yes --toggle-collect='*measured*' \
      --callgrind-out-file="$OUT/cg.$k" "$OUT/bench" "$s" $((k * N)) >/dev/null 2>&1
  done
  set -- $(totals "$OUT/cg.1") $(totals "$OUT/cg.3")
  awk -v s="$s" -v n="$N" -v a="$1" -v b="$2" -v c="$3" -v e="$4" \
    'BEGIN { printf "%-16s %10.1f %6.2f\n", s, (c - a) / (2 * n), (e - b) / (2 * n) }'
done
