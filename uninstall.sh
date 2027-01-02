#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
PREFIX="${PREFIX:-$HOME/.local}"
CLEAN_BUILD=0

for arg in "$@"; do
  case "$arg" in
    --clean) CLEAN_BUILD=1 ;;
    -h|--help)
      echo "Usage: [PREFIX=/path] $0 [--clean]"
      echo "  --clean  also remove build/ and build32/ in the repo"
      exit 0
      ;;
    *) echo "Unknown option: $arg" >&2; exit 1 ;;
  esac
done

remove_so_dir() {
  local dir="$1" so="$1/libglvk.so"
  if [[ -f "$so" || -L "$so" ]]; then rm -f "$so"; echo "[uninstall] removed $so"; fi
  if [[ -d "$dir" ]] && [[ -z "$(ls -A "$dir")" ]]; then rmdir "$dir"; echo "[uninstall] removed $dir"; fi
}

WRAP="$PREFIX/bin/glvk-run"
if [[ -f "$WRAP" || -L "$WRAP" ]]; then rm -f "$WRAP"; echo "[uninstall] removed $WRAP"; fi
remove_so_dir "$PREFIX/lib/glvk"
remove_so_dir "$PREFIX/lib32/glvk"

if [[ "$CLEAN_BUILD" -eq 1 ]]; then
  for d in "$ROOT/build" "$ROOT/build32"; do
    if [[ -d "$d" ]]; then rm -rf "$d"; echo "[uninstall] removed $d"; fi
  done
fi
echo "[uninstall] done."
