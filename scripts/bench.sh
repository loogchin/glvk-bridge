#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SO="$ROOT/build/libglvk.so"
BIN="$ROOT/build/glvk_smoke_gl"
FRAMES="${BENCH_FRAMES:-300}"
if [[ ! -x "$BIN" ]]; then BIN="$ROOT/build/glvk_smoke"; fi
if [[ ! -f "$SO" || ! -x "$BIN" ]]; then
  echo "Build first: cmake --build $ROOT/build -j" >&2
  exit 1
fi

run_one() {
  local label="$1" mode="$2" ll="$3" disable="$4"
  local t0 t1 ms fps stat
  t0="$(date +%s%N)"
  if [[ -n "${BENCH_MAKO_PROFILE:-}" ]]; then
    stat="$(~/.local/bin/mako-launch env MAKO_PROFILE="$BENCH_MAKO_PROFILE" \
      GLVK_DISABLE="$disable" GLVK_PRESENT_MODE="$mode" GLVK_LOW_LATENCY="$ll" \
      GLVK_STATS=1 SMOKE_FRAMES="$FRAMES" LD_PRELOAD="$SO" "$BIN" 2>&1 \
      | grep '\[glvk\] stats:' | tail -n 1 || true)"
  else
    stat="$(env GLVK_DISABLE="$disable" GLVK_PRESENT_MODE="$mode" GLVK_LOW_LATENCY="$ll" \
      GLVK_STATS=1 SMOKE_FRAMES="$FRAMES" LD_PRELOAD="$SO" "$BIN" 2>&1 \
      | grep '\[glvk\] stats:' | tail -n 1 || true)"
  fi
  t1="$(date +%s%N)"
  ms="$(( (t1 - t0) / 1000000 ))"
  fps="$(awk -v f="$FRAMES" -v m="$ms" 'BEGIN { printf "%.1f", (m > 0 ? f * 1000.0 / m : 0) }')"
  printf "%-18s wall=%6dms (%6s fps) | %s\n" "$label" "$ms" "$fps" "${stat:-passthrough}"
}

echo "Benchmarking $(basename "$BIN") ($FRAMES frames) — note: synthetic light load"
echo "For real GPU/CPU load, run your game with: GLVK_STATS=1 LD_PRELOAD=$SO ./game"
echo ""
run_one "passthrough"   "fifo"      "1" "1"
run_one "fifo_ll1"      "fifo"      "1" "0"
run_one "fifo_ll0"      "fifo"      "0" "0"
run_one "mailbox_ll1"   "mailbox"   "1" "0"
run_one "mailbox_ll0"   "mailbox"   "0" "0"
run_one "immediate_ll1" "immediate" "1" "0"
run_one "immediate_ll0" "immediate" "0" "0"
