#!/usr/bin/env bash
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/build"
LOGDIR="/tmp/glvk_nested_x11_$(date +%Y%m%d_%H%M%S)"
mkdir -p "$LOGDIR"

cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=RelWithDebInfo -DGLVK_BUILD_TEST=ON || exit 1
cmake --build "$BUILD" -j || exit 1

SO="$BUILD/libglvk.so"
DISP=":${XTEST_DISPLAY:-99}"
SOCK="/tmp/.X11-unix/X${DISP#:}"
XPID=""
cleanup() {
  if [[ -n "$XPID" ]]; then
    kill "$XPID" 2>/dev/null || true
    wait "$XPID" 2>/dev/null || true
  fi
}
trap cleanup EXIT

run_case() {
  local name="$1"; shift
  local bin="$1"; shift
  local log="$LOGDIR/${name}.log"
  echo ""
  echo "=== CASE: $name ==="
  env "$@" LD_PRELOAD="$SO" "$bin" >"$log" 2>&1
  local rc=$?
  echo "exit=$rc log=$log"
  grep -E '\[glvk\]|\[smoke|done \(|Validation Error|VUID|ERROR|failed|MISMATCH|passthrough' "$log" | head -n 40
}

# 1) Test EGL-X11 directly on current XWayland too if requested (default: on)
if [[ "${TEST_XWAYLAND:-1}" == "1" && -x "$BUILD/glvk_smoke_egl_x11" ]]; then
  run_case "xwayland_egl_fifo_vvl" "$BUILD/glvk_smoke_egl_x11" \
    GLVK_PRESENT_MODE=fifo GLVK_STATS=1 VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation SMOKE_FRAMES=60
fi

# 2) Start simulated standalone X11 server (prefer Xephyr -glamor; fallback Xvfb)
SERVER=""
if command -v Xephyr >/dev/null 2>&1; then
  rm -f "$SOCK"
  if Xephyr -help 2>&1 | grep -q -- '-glamor'; then
    SERVER="Xephyr -glamor"
    echo ""
    echo "[nested_x11] starting: Xephyr $DISP -screen 800x600 -ac -noreset -glamor -br"
    Xephyr "$DISP" -screen 800x600 -ac -noreset -glamor -br >"$LOGDIR/xserver.log" 2>&1 &
  else
    SERVER="Xephyr"
    Xephyr "$DISP" -screen 800x600 -ac -noreset -br >"$LOGDIR/xserver.log" 2>&1 &
  fi
  XPID=$!
elif command -v Xvfb >/dev/null 2>&1; then
  rm -f "$SOCK"
  SERVER="Xvfb (software — expects safe passthrough fallback)"
  echo ""
  echo "[nested_x11] Xephyr not found, starting $SERVER"
  echo "             install GPU-accelerated nested Xorg: sudo pacman -S --needed xorg-server-xephyr"
  Xvfb "$DISP" -screen 0 800x600x24 -ac -noreset >"$LOGDIR/xserver.log" 2>&1 &
  XPID=$!
else
  echo ""
  echo "[nested_x11] Neither Xephyr nor Xvfb found."
  echo "Install on Arch/CachyOS: sudo pacman -S --needed xorg-server-xephyr"
  exit 0
fi

for _ in $(seq 1 50); do
  [[ -S "$SOCK" ]] && break
  if ! kill -0 "$XPID" 2>/dev/null; then
    echo "[nested_x11] $SERVER exited early! See $LOGDIR/xserver.log:"
    cat "$LOGDIR/xserver.log"
    exit 1
  fi
  sleep 0.1
done
if [[ ! -S "$SOCK" ]]; then
  echo "[nested_x11] timed out waiting for $SOCK"
  exit 1
fi
echo "[nested_x11] $SERVER ready on DISPLAY=$DISP (WAYLAND_DISPLAY unset)"

# 3) Run GLX & EGL-X11 against the standalone X11 server with WAYLAND_DISPLAY unset
if [[ -x "$BUILD/glvk_smoke_glx" ]]; then
  run_case "x11_glx_fifo_vvl" "$BUILD/glvk_smoke_glx" \
    DISPLAY="$DISP" WAYLAND_DISPLAY="" GLVK_PRESENT_MODE=fifo GLVK_STATS=1 \
    VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation SMOKE_FRAMES=60
  run_case "x11_glx_mailbox_async" "$BUILD/glvk_smoke_glx" \
    DISPLAY="$DISP" WAYLAND_DISPLAY="" GLVK_PRESENT_MODE=mailbox GLVK_LOW_LATENCY=0 \
    GLVK_ASYNC_PRESENT=1 GLVK_STATS=1 SMOKE_FRAMES=120
fi

if [[ -x "$BUILD/glvk_smoke_egl_x11" ]]; then
  run_case "x11_egl_fifo_vvl" "$BUILD/glvk_smoke_egl_x11" \
    DISPLAY="$DISP" WAYLAND_DISPLAY="" GLVK_PRESENT_MODE=fifo GLVK_STATS=1 \
    VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation SMOKE_FRAMES=60
  run_case "x11_egl_mailbox_async" "$BUILD/glvk_smoke_egl_x11" \
    DISPLAY="$DISP" WAYLAND_DISPLAY="" GLVK_PRESENT_MODE=mailbox GLVK_LOW_LATENCY=0 \
    GLVK_ASYNC_PRESENT=1 GLVK_STATS=1 SMOKE_FRAMES=120
fi

echo ""
echo "[nested_x11] full logs saved in: $LOGDIR"
