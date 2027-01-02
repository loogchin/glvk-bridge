#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
PREFIX="${PREFIX:-$HOME/.local}"
WITH_32="${WITH_32:-auto}"

echo "[install] building 64-bit Release -> $PREFIX/lib/glvk/libglvk.so"
cmake -S "$ROOT" -B "$ROOT/build" -DCMAKE_BUILD_TYPE=Release
cmake --build "$ROOT/build" -j
install -Dm755 "$ROOT/build/libglvk.so" "$PREFIX/lib/glvk/libglvk.so"

build_32=0
if [[ "$WITH_32" == "1" ]]; then
  build_32=1
elif [[ "$WITH_32" == "auto" ]]; then
  if [[ -f /usr/lib32/pkgconfig/egl.pc && -f /usr/lib32/pkgconfig/wayland-egl.pc ]]; then
    build_32=1
  else
    echo "[install] skipping 32-bit (missing /usr/lib32/pkgconfig/egl.pc or wayland-egl.pc)"
    echo "          Arch: sudo pacman -S --needed gcc-multilib lib32-vulkan-icd-loader lib32-wayland lib32-libglvnd lib32-libdrm"
  fi
fi

if [[ "$build_32" -eq 1 ]]; then
  echo "[install] building 32-bit Release -> $PREFIX/lib32/glvk/libglvk.so"
  cmake -S "$ROOT" -B "$ROOT/build32" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/i386.cmake"
  cmake --build "$ROOT/build32" -j
  install -Dm755 "$ROOT/build32/libglvk.so" "$PREFIX/lib32/glvk/libglvk.so"
fi

cat <<WRAP > "$PREFIX/bin/glvk-run"
#!/usr/bin/env bash
set -euo pipefail
if [[ \$# -lt 1 ]]; then
  echo "Usage: glvk-run <game> [args...]" >&2
  exit 1
fi
LIB64="$PREFIX/lib/glvk/libglvk.so"
LIB32="$PREFIX/lib32/glvk/libglvk.so"
TARGET="\$1"
SO="\$LIB64"
if command -v file >/dev/null 2>&1; then
  resolved="\$(command -v "\$TARGET" 2>/dev/null || echo "\$TARGET")"
  if [[ -e "\$resolved" ]] && file -L "\$resolved" | grep -q 'ELF 32-bit'; then
    SO="\$LIB32"
  fi
fi
if [[ ! -f "\$SO" ]]; then
  echo "glvk-run: missing \$SO (run scripts/install.sh with 32-bit deps if launching a 32-bit game)" >&2
  exit 1
fi
export SDL_VIDEODRIVER="\${SDL_VIDEODRIVER:-wayland}"
export LD_PRELOAD="\${SO}\${LD_PRELOAD:+:\$LD_PRELOAD}"
exec "\$@"
WRAP
chmod +x "$PREFIX/bin/glvk-run"
echo "[install] installed wrapper: $PREFIX/bin/glvk-run"
echo "Usage: mako-launch glvk-run ./game"
