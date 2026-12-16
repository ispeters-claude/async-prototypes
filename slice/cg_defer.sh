#!/bin/sh
# Instructions (Ir) and indirect branches (Bi) per run of bench_defer's
# measured() in each scenario, under Callgrind: the difference between N and
# 3N runs, over 2N, counting only inside measured().
#
#   ./cg_defer.sh [CXX [N]]
#   CONFIGS="0 3 4 4t" SCENARIOS="rt4 gate_alone gate_handoff stop_tree any_stop" ./cg_defer.sh g++
#   LINK= DEFS=-DTH_GATE_RELEASE=1 ./cg_defer.sh g++   (dynamic: a static
#                                   libstdc++ calls a null pthread_cond_signal)
set -eu
CXX=${1:-g++}
N=${2:-1000}
DIR=$(cd "$(dirname "$0")" && pwd)
STDEXEC=${STDEXEC:-$(ls -d "$DIR"/../build/*/_deps/stdexec_5afe072-src/include | head -1)}
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT

totals() {
  awk '/^events:/ { for (i = 2; i <= NF; i++) col[$i] = i - 1 }
       /^totals:/ { bi = $(col["Bi"] + 1); print $(col["Ir"] + 1), (bi == "" ? 0 : bi) }' "$1"
}

printf '%-8s %-14s %10s %6s\n' mode scenario Ir/run Bi/run
CONFIGS=${CONFIGS:-0 3 4 4t}
for c in $CONFIGS; do
  m=${c%t}; tail=0
  [ "$c" != "$m" ] && tail=1
  mode=$(echo EAGER ERASED TYPED VARIANT DEFER SLOT | cut -d' ' -f$((m + 1)))
  [ $tail = 1 ] && mode=DEFER+T
  "$CXX" -std=${STD:-c++26} -O2 -DNDEBUG ${LINK--static} -DTH_MODE=$m -DTH_TAIL=$tail ${DEFS:-} \
    -isystem "$STDEXEC" -I"$DIR" "$DIR/bench_defer.cpp" -o "$OUT/bench"
  for s in ${SCENARIOS:-rt4 gate_alone gate_handoff}; do
    for k in 1 3; do
      valgrind --tool=callgrind --branch-sim=yes --toggle-collect='*measured*' \
        --callgrind-out-file="$OUT/cg.$k" "$OUT/bench" "$s" $((k * N)) >/dev/null 2>&1
    done
    set -- $(totals "$OUT/cg.1") $(totals "$OUT/cg.3")
    awk -v m="$mode" -v s="$s" -v n="$N" -v a="$1" -v b="$2" -v c="$3" -v e="$4" \
      'BEGIN { printf "%-8s %-14s %10.1f %6.2f\n", m, s, (c - a) / (2 * n), (e - b) / (2 * n) }'
  done
done
