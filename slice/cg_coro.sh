#!/bin/sh
# Task awaits task, or awaits just (bench_coro.cpp): instructions (Ir) and
# indirect branches (Bi) per child or await, under Callgrind: the difference
# between N and 3N, over 2N.
#
#   ./cg_coro.sh [CXX [N]]
#   CONFIGS="sym std1 std2 base s1 s12 s12t" ./cg_coro.sh g++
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

printf '%-28s %10s %6s\n' configuration Ir/child Bi/child
CONFIGS=${CONFIGS:-sym base s1 s12 s12t}
for c in $CONFIGS; do
  case $c in
    sym)  defs="-DCORO_SYM=1";               what="C++26-style, symmetric" ;;
    std1) defs="-DCORO_STD=1";               what="stdexec task, inline sch" ;;
    std2) defs="-DCORO_STD=2";               what="stdexec task, default" ;;
    awstd) defs="-DCORO_STD=2 -DCORO_AWAIT=1"; what="await just: stdexec task" ;;
    awth) defs="-DCORO_S1=1 -DCORO_S2=1 -DCORO_AWAIT=1"; what="await just: affine, DEFER" ;;
    awplain) defs="-DCORO_S1=1 -DCORO_S2=1 -DCORO_AWAIT=2"; what="await just: inline sch, DEFER" ;;
    opstd) defs="-DCORO_STD=2 -DCORO_AWAIT=3"; what="await hidden_inline: stdexec task" ;;
    opth) defs="-DCORO_S1=1 -DCORO_S2=1 -DCORO_AWAIT=3"; what="await hidden_inline: affine, DEFER" ;;
    foreign) defs="-DCORO_AWAIT=4";         what="foreign await, no records" ;;
    base) defs="";                           what="DEFER" ;;
    s1)   defs="-DCORO_S1=1";                what="DEFER +S1" ;;
    s12)  defs="-DCORO_S1=1 -DCORO_S2=1";    what="DEFER +S1+S2" ;;
    s12t) defs="-DCORO_S1=1 -DCORO_S2=1 -DTH_TAIL=1"; what="DEFER+T +S1+S2" ;;
  esac
  # Static, except for the run_loop: a static libstdc++ there calls a null
  # pthread_cond_signal. (Nothing in an await's loop goes through the PLT.)
  link=-static
  case $c in aw*|op*) link="" ;; esac
  "$CXX" -std=${STD:-c++26} -O2 -DNDEBUG ${link:-} -DTH_MODE=4 $defs ${DEFS:-} \
    -isystem "$STDEXEC" -I"$DIR" "$DIR/bench_coro.cpp" -o "$OUT/bench"
  for k in 1 3; do
    valgrind --tool=callgrind --branch-sim=yes --callgrind-out-file="$OUT/cg.$k" \
      "$OUT/bench" $((k * N)) >/dev/null 2>&1
  done
  set -- $(totals "$OUT/cg.1") $(totals "$OUT/cg.3")
  awk -v w="$what" -v n="$N" -v a="$1" -v b="$2" -v c="$3" -v e="$4" \
    'BEGIN { printf "%-28s %10.1f %6.2f\n", w, (c - a) / (2 * n), (e - b) / (2 * n) }'
done
