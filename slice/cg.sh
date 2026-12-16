#!/bin/sh
# Instructions (Ir) and indirect branches (Bi) per call of each scenario,
# under Callgrind: the difference between N and 3N calls, over 2N.
#
#   ./cg.sh [CXX [N]]          e.g. ./cg.sh g++ 1000
#   CONFIGS="3:0 2:1:1" ./cg.sh  only these TH_MODE:SLICE_DEST[:TH_INLINE_RECEIVERS]
#                                (TH_MODE 4t: DEFER with TH_TAIL=1)
#   SCENARIOS="get_hit get_miss" ./cg.sh    only these
#
#   C26_ALLOC=1 ./cg.sh       the C++26 baselines allocate from the strand
#   DEFS="-DSLICE_NO_LIVE_FLAGS" ./cg.sh   more definitions or flags for the build
#   STD=c++23 ./cg.sh        the language standard (default c++26)
#
# The synchronous scenarios and the C++26 baselines (c26_*, tk_*, fn_*, ctl_*) don't depend
# on the configuration and run in the first one only. STDEXEC is stdexec's include directory at 5afe072;
# by default, the copy a CMake preset fetched under build/.
set -eu
CXX=${1:-g++}
N=${2:-1000}
DIR=$(cd "$(dirname "$0")" && pwd)
STDEXEC=${STDEXEC:-$(ls -d "$DIR"/../build/*/_deps/stdexec_5afe072-src/include | head -1)}
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
# VARIANT and TYPED in every destination design.
CONFIGS=${CONFIGS:-"3:0 3:1 3:2 3:3 2:0 2:1 2:2 2:3"}

totals() {  # Ir Bi from a Callgrind output file
  awk '/^events:/ { for (i = 2; i <= NF; i++) col[$i] = i - 1 }
       /^totals:/ { print $(col["Ir"] + 1), $(col["Bi"] + 1) }' "$1"
}

printf '%-8s %-7s %-4s %-26s %10s %6s\n' mode dest inl scenario Ir/call Bi/call
first=1
for c in $CONFIGS; do
  m=${c%%:*}; d=${c#*:}; i=0; tail=0
  case $d in *:*) i=${d#*:}; d=${d%%:*} ;; esac
  case $m in *t) m=${m%t}; tail=1 ;; esac
  mode=$(echo EAGER ERASED TYPED VARIANT DEFER SLOT | cut -d' ' -f$((m + 1)))
  [ $tail = 1 ] && mode=DEFER+T
  dest=$(echo CHAIN ONCE RECORD OUT | cut -d' ' -f$((d + 1)))
  # The callees in their own translation unit, without LTO.
  "$CXX" -std=${STD:-c++26} -O2 -DNDEBUG -static -DTH_MODE=$m -DSLICE_DEST=$d \
    -DTH_INLINE_RECEIVERS=$i -DTH_TAIL=$tail -DC26_ALLOC=${C26_ALLOC:-0} ${DEFS:-} -isystem "$STDEXEC" -I"$DIR" "$DIR/bench.cpp" "$DIR/stores.cpp" \
    "$DIR/bench_c26.cpp" "$DIR/c26_stores.cpp" -o "$OUT/bench"
  for s in ${SCENARIOS:-$("$OUT/bench" list)}; do
    case $s in sync_*|c26_*|tk_*|fn_*|ctl_*) [ $first = 1 ] || continue ;; esac
    for k in 1 3; do
      valgrind --tool=callgrind --branch-sim=yes \
        --callgrind-out-file="$OUT/cg.$k" "$OUT/bench" "$s" $((k * N)) \
        >/dev/null 2>&1
    done
    set -- $(totals "$OUT/cg.1") $(totals "$OUT/cg.3")
    awk -v m="$mode" -v d="$dest" -v i="$i" -v s="$s" -v n="$N" \
        -v a="$1" -v b="$2" -v c="$3" -v e="$4" \
      'BEGIN { printf "%-8s %-7s %-4s %-26s %10.1f %6.2f\n", m, d, i, s, (c - a) / (2 * n), (e - b) / (2 * n) }'
  done
  first=0
done
