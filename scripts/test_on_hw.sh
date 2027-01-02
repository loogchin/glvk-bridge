#!/usr/bin/env bash
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/build"
LOGDIR="/tmp/glvk_test_$(date +%Y%m%d_%H%M%S)"
mkdir -p "$LOGDIR"

echo "[test] building in $BUILD"
cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=RelWithDebInfo -DGLVK_BUILD_TEST=ON || exit 1
cmake --build "$BUILD" -j || exit 1

SO="$BUILD/libglvk.so"

run_case() {
  local name="$1"; shift
  local bin="$1"; shift
  local log="$LOGDIR/${name}.log"
  echo ""
  echo "=== CASE: $name ==="
  env "$@" LD_PRELOAD="$SO" "$bin" >"$log" 2>&1
  local rc=$?
  echo "exit=$rc log=$log"
  grep -E '\[glvk\]|\[smoke\]|done \(|Validation Error|ERROR|failed|MISMATCH' "$log" | head -n 40
}

if [[ -x "$BUILD/glvk_smoke" ]]; then
  run_case "gles3_passthrough" "$BUILD/glvk_smoke" GLVK_DISABLE=1 SMOKE_FRAMES=30
  run_case "gles3_fifo_vvl"    "$BUILD/glvk_smoke" GLVK_PRESENT_MODE=fifo VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation SMOKE_FRAMES=60
  run_case "gles3_imm_ll0"     "$BUILD/glvk_smoke" GLVK_PRESENT_MODE=immediate GLVK_LOW_LATENCY=0 SMOKE_FRAMES=60
fi

if [[ -x "$BUILD/glvk_smoke_gl" ]]; then
  run_case "gl_fifo_vvl"       "$BUILD/glvk_smoke_gl" GLVK_PRESENT_MODE=fifo VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation SMOKE_FRAMES=60
fi

echo ""
echo "[test] full logs saved in: $LOGDIR"
