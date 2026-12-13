#!/bin/sh
# Builds ptx_check.cpp for nvptx64 (sm_70) in VARIANT and DEFER, and reports
# each function's call instructions. Needs Clang with CUDA support and CUDA's
# headers and libdevice (CUDA_PATH).
#
# As C++23: in C++26 libstdc++ 16 makes placement operator delete constexpr,
# which Clang's CUDA mode treats as host and device, and Clang 23's
# cuda_wrappers/new then redeclares it device-only, which is an error. The
# chain needs nothing from C++26.
#
#   CUDA_PATH=... ./ptx_check.sh [clang++]
set -eu
CXX=${1:-clang++}
DIR=$(cd "$(dirname "$0")" && pwd)
STDEXEC=${STDEXEC:-$(ls -d "$DIR"/../build/*/_deps/stdexec_5afe072-src/include | head -1)}
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
for m in 3 4; do
  mode=$(echo EAGER ERASED TYPED VARIANT DEFER | cut -d' ' -f$((m + 1)))
  "$CXX" -x cuda --cuda-device-only --cuda-gpu-arch=sm_70 --cuda-path="$CUDA_PATH" \
    -std=c++23 -O2 -fno-exceptions -fno-rtti -DTH_CONSTEXPR_ALL=1 -DTH_MODE=$m \
    -I"$DIR" -isystem "$STDEXEC" -S "$DIR/ptx_check.cpp" -o "$OUT/check.s"
  for f in device_entry device_erased; do
    awk -v f="$f" '$0 ~ "\\.func .*" f "\\(" { on = 1 } on && /^}/ { on = 0 } on' "$OUT/check.s" >"$OUT/$f.s"
    printf '%-8s %-14s %3d instructions, %d calls, %d through a register\n' "$mode" "$f" \
      "$(grep -cE '^\s+[a-z]' "$OUT/$f.s")" "$(grep -cE '^\s*call' "$OUT/$f.s")" \
      "$(grep -E '^\s*call' "$OUT/$f.s" | grep -c '%rd' || true)"
  done
done
