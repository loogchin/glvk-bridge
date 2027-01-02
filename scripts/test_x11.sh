#!/usr/bin/env bash
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/build"
LOGDIR="/tmp/glvk_x11_$(date +%Y%m%d_%H%M%S)"
mkdir -p "$LOGDIR"

cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=RelWithDebInfo -DGLVK_BUILD_TEST=ON || exit 1
cmake --build "$BUILD" -j || exit 1

SO="$BUILD/libglvk.so"
echo ""
echo "=== DT_NEEDED check (should NOT include libX11/libGL/libGLX) ==="
readelf -d "$SO" | grep NEEDED

run_case() {
  local name="$1"; shift
  local bin="$1"; shift
  local log="$LOGDIR/${name}.log"
  echo ""
  echo "=== CASE: $name ==="
  env "$@" LD_PRELOAD="$SO" "$bin" >"$log" 2>&1
  local rc=$?
  echo "exit=$rc log=$log"
  grep -E '\[glvk\]|\[smoke|done \(|Validation Error|VUID|ERROR|failed|MISMATCH' "$log" | head -n 40
}

if [[ -x "$BUILD/glvk_smoke_glx" ]]; then
  run_case "glx_fifo_vvl"     "$BUILD/glvk_smoke_glx" GLVK_PRESENT_MODE=fifo GLVK_STATS=1 VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation SMOKE_FRAMES=60
  run_case "glx_mailbox_async" "$BUILD/glvk_smoke_glx" GLVK_PRESENT_MODE=mailbox GLVK_LOW_LATENCY=0 GLVK_ASYNC_PRESENT=1 GLVK_STATS=1 SMOKE_FRAMES=120
fi
if [[ -x "$BUILD/glvk_smoke_gl" ]]; then
  run_case "wayland_gl_regress" "$BUILD/glvk_smoke_gl" GLVK_PRESENT_MODE=mailbox GLVK_LOW_LATENCY=0 GLVK_ASYNC_PRESENT=1 GLVK_STATS=1 SMOKE_FRAMES=60
fi

echo ""
echo "[test_x11] logs saved in: $LOGDIR"
