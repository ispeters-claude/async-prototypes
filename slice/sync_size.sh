#!/bin/sh
# What being ready for an exception that never arrives costs synchronous
# code, in object size: the yardstick's stores compiled three ways.
#   usage: sync_size.sh [compiler]
set -eu
CXX=${1:-g++}
DIR=$(cd "$(dirname "$0")" && pwd)
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
build() { # name, flags...
    name=$1; shift
    "$CXX" -std=${STD:-c++26} -O2 -DNDEBUG "$@" -I"$DIR" -c "$DIR/sync_size.cpp" -o "$OUT/$name.o"
    size -A "$OUT/$name.o" | awk -v n="$name" \
        '/^\.text/{t+=$2} /^\.gcc_except_table/{e+=$2} /^\.eh_frame/{f+=$2}
         END{printf "%-28s %6d %6d %6d\n", n, t, e, f}'
}
printf "%-28s %6s %6s %6s\n" build text except eh_frame
build "calls may throw"
build "calls are noexcept" -DYARD_NOEXCEPT=noexcept
build "-fno-exceptions" -fno-exceptions
