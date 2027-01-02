#!/usr/bin/env bash
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
LOGDIR="/tmp/glvk_all_$(date +%Y%m%d_%H%M%S)"
mkdir -p "$LOGDIR"

PASS=0
FAIL=0
SKIP=0
SUMMARY=()

record() {
  local status="$1" name="$2" note="$3"
  SUMMARY+=("$(printf "%-6s %-28s %s" "$status" "$name" "$note")")
  case "$status" in
    PASS) PASS=$((PASS+1)) ;;
    FAIL) FAIL=$((FAIL+1)) ;;
    SKIP) SKIP=$((SKIP+1)) ;;
  esac
}

echo "[all] installing 64-bit (+ 32-bit if multilib present)"
bash "$ROOT/install.sh" || { echo "[all] install failed"; exit 1; }

echo "[all] building 64-bit tests in build/"
cmake -S "$ROOT" -B "$ROOT/build" -DCMAKE_BUILD_TYPE=RelWithDebInfo -DGLVK_BUILD_TEST=ON || exit 1
cmake --build "$ROOT/build" -j || exit 1

HAVE_32_TESTS=0
if [[ -f /usr/lib32/pkgconfig/egl.pc && -f /usr/lib32/pkgconfig/wayland-egl.pc && -f /usr/lib32/pkgconfig/x11.pc ]]; then
  echo "[all] building 32-bit tests in build32/"
  if cmake -S "$ROOT" -B "$ROOT/build32" -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/i386.cmake" -DGLVK_BUILD_TEST=ON >"$LOGDIR/build32_cmake.log" 2>&1 \
     && cmake --build "$ROOT/build32" -j >"$LOGDIR/build32_make.log" 2>&1; then
    HAVE_32_TESTS=1
  else
    echo "[all] WARNING: 32-bit test binaries failed to build (see $LOGDIR/build32_*.log)"
    record SKIP "build32_tests" "missing lib32 test deps (see build32_*.log)"
  fi
else
  record SKIP "build32_tests" "missing /usr/lib32/pkgconfig/{egl,wayland-egl,x11}.pc"
fi

run_case() {
  local name="$1"; shift
  local bin="$1"; shift
  local log="$LOGDIR/${name}.log"
  if [[ ! -x "$bin" ]]; then
    record SKIP "$name" "binary missing"
    return
  fi
  echo ""
  echo "=== CASE: $name ==="
  env "$@" "$bin" >"$log" 2>&1
  local rc=$?
  local vvl_err=""
  if grep -qE 'Validation Error|VUID-' "$log"; then
    vvl_err="VVL_ERROR"
  fi
  local summary_line
  summary_line="$(grep -E 'done \(|\[glvk\] stats:' "$log" | tail -n 1 || true)"
  grep -E '\[glvk\]|\[smoke|done \(|Validation Error|VUID-|ERROR|failed|MISMATCH|mako-fg operation=context-open|wrong ELF' "$log" | head -n 25
  if [[ $rc -eq 0 && -z "$vvl_err" ]]; then
    record PASS "$name" "${summary_line:-ok}"
  else
    record FAIL "$name" "rc=$rc ${vvl_err} log=$log"
  fi
}

run_case_via_wrapper() {
  local name="$1"; shift
  local bin="$1"; shift
  local log="$LOGDIR/${name}.log"
  if [[ ! -x "$bin" || ! -x "$HOME/.local/bin/glvk-run" ]]; then
    record SKIP "$name" "binary or glvk-run missing"
    return
  fi
  echo ""
  echo "=== CASE: $name (via glvk-run) ==="
  local elf_info
  elf_info="$(file -L "$bin" 2>/dev/null || echo unknown)"
  echo "target: $elf_info"
  env "$@" "$HOME/.local/bin/glvk-run" "$bin" >"$log" 2>&1
  local rc=$?
  local bad=""
  if grep -qE 'wrong ELF class|Validation Error|VUID-' "$log"; then
    bad="ERR_MATCH"
  fi
  local summary_line
  summary_line="$(grep -E 'done \(|\[glvk\] stats:' "$log" | tail -n 1 || true)"
  grep -E '\[glvk\]|\[smoke|done \(|wrong ELF|ERROR|failed|MISMATCH' "$log" | head -n 25
  if [[ $rc -eq 0 && -z "$bad" ]]; then
    record PASS "$name" "${summary_line:-ok}"
  else
    record FAIL "$name" "rc=$rc ${bad} log=$log"
  fi
}

SO64="$ROOT/build/libglvk.so"
# 64-bit VVL checks
run_case "x64_wl_gles3_vvl"  "$ROOT/build/glvk_smoke"         LD_PRELOAD="$SO64" GLVK_PRESENT_MODE=fifo GLVK_STATS=1 VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation SMOKE_FRAMES=60
run_case "x64_wl_gl_vvl"     "$ROOT/build/glvk_smoke_gl"      LD_PRELOAD="$SO64" GLVK_PRESENT_MODE=fifo GLVK_STATS=1 VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation SMOKE_FRAMES=60
run_case "x64_x11_glx_vvl"   "$ROOT/build/glvk_smoke_glx"     LD_PRELOAD="$SO64" GLVK_PRESENT_MODE=fifo GLVK_STATS=1 VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation SMOKE_FRAMES=60
run_case "x64_x11_egl_vvl"   "$ROOT/build/glvk_smoke_egl_x11" LD_PRELOAD="$SO64" GLVK_PRESENT_MODE=fifo GLVK_STATS=1 VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation SMOKE_FRAMES=60

# 64-bit MAKO checks (EGL-X11 + GLX)
if [[ -x "$HOME/.local/bin/mako-launch" && -n "${MAKO_PROFILE:-}" ]]; then
  for pair in "x64_mako_egl_x11:$ROOT/build/glvk_smoke_egl_x11" "x64_mako_glx:$ROOT/build/glvk_smoke_glx" "x64_mako_wl_gl:$ROOT/build/glvk_smoke_gl"; do
    cname="${pair%%:*}"
    cbin="${pair#*:}"
    if [[ ! -x "$cbin" ]]; then record SKIP "$cname" "binary missing"; continue; fi
    log="$LOGDIR/${cname}.log"
    echo ""
    echo "=== CASE: $cname (MAKO_PROFILE=$MAKO_PROFILE) ==="
    env SMOKE_FRAMES=180 GLVK_PRESENT_MODE=mailbox GLVK_LOW_LATENCY=0 GLVK_ASYNC_PRESENT=1 GLVK_STATS=1 \
      MAKO_PROFILE="$MAKO_PROFILE" "$HOME/.local/bin/mako-launch" env LD_PRELOAD="$SO64" "$cbin" >"$log" 2>&1
    rc=$?
    grep -E '\[glvk\]|\[smoke|done \(|mako-fg operation=context-open|MAKO Overlay enabled|ERROR|failed' "$log" | head -n 25
    if [[ $rc -eq 0 ]] && grep -q 'mako-fg operation=context-open' "$log"; then
      record PASS "$cname" "mako-fg active"
    else
      record FAIL "$cname" "rc=$rc log=$log"
    fi
  done
else
  record SKIP "x64_mako_*" "set MAKO_PROFILE=... to run MAKO checks"
fi

# 32-bit runtime checks via glvk-run
if [[ "$HAVE_32_TESTS" -eq 1 ]]; then
  run_case_via_wrapper "x32_wl_gles3" "$ROOT/build32/glvk_smoke"         GLVK_PRESENT_MODE=mailbox GLVK_LOW_LATENCY=0 GLVK_ASYNC_PRESENT=1 GLVK_STATS=1 SMOKE_FRAMES=60
  run_case_via_wrapper "x32_wl_gl"    "$ROOT/build32/glvk_smoke_gl"      GLVK_PRESENT_MODE=mailbox GLVK_LOW_LATENCY=0 GLVK_ASYNC_PRESENT=1 GLVK_STATS=1 SMOKE_FRAMES=60
  run_case_via_wrapper "x32_x11_glx"  "$ROOT/build32/glvk_smoke_glx"     GLVK_PRESENT_MODE=mailbox GLVK_LOW_LATENCY=0 GLVK_ASYNC_PRESENT=1 GLVK_STATS=1 SMOKE_FRAMES=60
  run_case_via_wrapper "x32_x11_egl"  "$ROOT/build32/glvk_smoke_egl_x11" GLVK_PRESENT_MODE=mailbox GLVK_LOW_LATENCY=0 GLVK_ASYNC_PRESENT=1 GLVK_STATS=1 SMOKE_FRAMES=60
fi

echo ""
echo "================ SUMMARY ================"
for line in "${SUMMARY[@]}"; do echo "$line"; done
echo "-----------------------------------------"
echo "PASS=$PASS FAIL=$FAIL SKIP=$SKIP"
echo "Logs: $LOGDIR"
exit $((FAIL > 0 ? 1 : 0))
