#!/bin/sh
# The misuse table (misuse.cpp): for each mistake and protocol, the first thing
# that catches it. In order: a compile error; a warning; at N = 1, the debug
# check (TH_CHECK_NODES), a wrong result, or a sanitizer; at N = 20,000, the
# stack's depth or a wrong result, optimized and not.
#
#   ./misuse.sh [CXX]
#   FLAGS=-Wno-unused-result ./misuse.sh g++     without [[nodiscard]]
set -u
CXX=${1:-g++}
DIR=$(cd "$(dirname "$0")" && pwd)
STDEXEC=${STDEXEC:-$(ls -d "$DIR"/../build/*/_deps/stdexec_5afe072-src/include | head -1)}
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
export ASAN_OPTIONS=detect_stack_use_after_return=0

build() { "$CXX" -std=c++26 "$@" ${FLAGS:-} -isystem "$STDEXEC" -I"$DIR" "$DIR/misuse.cpp"; }
field() { sed -n 's/.*depth=//p' "$1"; }

for m in ${MISTAKES:-0 11 12 13 21 22 23 24 31 32 41 42 43 51 61 63 64 71 72 73 74}; do
  for mode in ${MODES:-4 5}; do
    case $m.$mode in 7[123].4|74.5) continue ;; esac
    d="-DTH_MODE=$mode -DMISTAKE=$m"
    r=""
    if ! build -O2 -Wall -Wextra $d -DTH_CHECK_NODES -o "$OUT/p" 2>"$OUT/log"; then
      r="compile error"
    elif grep -E 'misuse.cpp.*warning' "$OUT/log" >/dev/null; then
      r="warning: $(sed -n 's/.*misuse.cpp.*warning:.*\[\(-W[^]]*\)\]$/\1/p' "$OUT/log" | sort -u | tr '\n' ' ')"
    fi
    n1=""; deep=""
    if [ "$r" != "compile error" ]; then
      "$OUT/p" 1 >"$OUT/1" 2>"$OUT/1e"; rc=$?
      if grep TH_CHECK_NODES "$OUT/1e" >/dev/null; then n1="debug check"
      elif [ $rc != 0 ]; then n1="crash"
      elif ! grep '^ok' "$OUT/1" >/dev/null; then n1="$(cut -d' ' -f1 "$OUT/1")"
      else
        build -O1 -fsanitize=address,undefined $d -o "$OUT/s" 2>/dev/null
        "$OUT/s" 1 >/dev/null 2>"$OUT/se" || true
        if grep -E 'AddressSanitizer|runtime error' "$OUT/se" >/dev/null; then n1="sanitizer"; else n1="nothing"; fi
      fi
      for o in 2 0; do # an optimizer may turn a nested call into a tail call
        build -O$o $d -o "$OUT/q" 2>/dev/null
        "$OUT/q" 20000 >"$OUT/2" 2>/dev/null; rc=$?
        if [ $rc != 0 ]; then x="crash"
        elif ! grep '^ok' "$OUT/2" >/dev/null; then x="$(cut -d' ' -f1 "$OUT/2")"
        elif [ "$(field "$OUT/2")" -gt 100000 ]; then x="grows"
        else x="flat"; fi
        deep="$deep-O$o $x  "
      done
    fi
    [ $mode = 4 ] && p=DEFER || p=SLOT
    printf '%-3s %-5s | %-32s | %-12s | %s\n' "$m" "$p" "${r:-compiles clean}" "$n1" "$deep"
  done
done
