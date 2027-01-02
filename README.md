# glvk: GL/EGL/GLX -> Vulkan Swapchain Bridge (Wayland & X11/XWayland)

An `LD_PRELOAD` library (C++20, CMake) that forwards OpenGL/EGL/GLX frames on Wayland and X11/XWayland through an in-process `VkSwapchainKHR`, allowing implicit Vulkan layers such as MAKO Renderer (`mako-launch`) to intercept `vkQueuePresentKHR` for frame generation without Zink or Gamescope.

## Architecture
- **Wayland + EGL** (`src/bridge.cpp`): roleless dummy `wl_surface` -> `dma-buf` with DRM modifiers + `EGL_ANDROID_native_fence_sync` (`sync_fd`) -> `VK_KHR_wayland_surface`
- **X11/XWayland + EGL** (`src/bridge.cpp`): unmapped dummy X11 `Window` -> `dma-buf` + `sync_fd` -> `VK_KHR_xlib_surface` (dedicated Vulkan `Display*`)
- **X11/XWayland + GLX** (`src/glx_bridge.cpp`): unmapped dummy X11 `Window` -> `OPAQUE_FD` (`GL_EXT_memory_object_fd` + `GL_EXT_semaphore_fd` + matching device UUID) -> `VK_KHR_xlib_surface`
- **Zero extra runtime `DT_NEEDED` dependencies**: `libX11.so.6`, `libGLX.so.0`, and `libGL.so.1` are loaded lazily via `dlopen`
- **Safe fallback**: runs a 16x16 interop probe before redirecting; falls back to native EGL/GLX passthrough on failure

## Dependencies
Debian/Ubuntu: `cmake g++ pkg-config libvulkan-dev libwayland-dev libwayland-egl-backend-dev libegl-dev libdrm-dev libgl-dev libx11-dev`

Arch / CachyOS: `cmake vulkan-headers vulkan-icd-loader wayland libglvnd libdrm libx11`
- Optional (windowed Wayland tests): `wayland-protocols`
- Optional (32-bit builds): `gcc-multilib lib32-vulkan-icd-loader lib32-wayland lib32-libglvnd lib32-libdrm lib32-libx11`

## Install / Uninstall
```sh
./install.sh            # build & install 64-bit (+ 32-bit if multilib present) and ~/.local/bin/glvk-run
./uninstall.sh          # uninstall binaries/libraries (keeps build/ directories)
./uninstall.sh --clean  # uninstall and remove build/ and build32/
```
Custom prefix: `PREFIX=/path ./install.sh` and `PREFIX=/path ./uninstall.sh`.

## Usage
Works out of the box with zero `GLVK_*` environment variables (`mailbox`, `lowLatency=0`, `asyncPresent=1`, `ignoreSuboptimal=1`):
```sh
glvk-run ./game
mako-launch glvk-run ./game
```
For MAKO, create a profile in `mako-ui` matching the game process name (or override with `MAKO_PROFILE=...`).

| Variable | Default | Description |
|---|---|---|
| `GLVK_DISABLE` | `0` | Set to `1` to disable the bridge |
| `GLVK_NO_X11` | `0` | Set to `1` to disable EGL-X11 and GLX |
| `GLVK_NO_GLX` | `0` | Set to `1` to disable GLX only |
| `GLVK_PRESENT_MODE` | `mailbox` | `fifo`, `mailbox`, or `immediate` (falls back to `fifo` if unsupported) |
| `GLVK_DEVICE` | auto | Select Vulkan physical device index `N` |
| `GLVK_LOW_LATENCY` | `0` | `1` = wait for GPU fence after present, `0` = overlap CPU/GPU work |
| `GLVK_ASYNC_PRESENT` | `1` | `1` = run `vkAcquire`/`vkQueueSubmit`/`vkQueuePresentKHR` on a worker thread |
| `GLVK_IGNORE_SUBOPTIMAL` | `1` | `1` = skip swapchain recreation on `VK_SUBOPTIMAL_KHR` at same size |
| `GLVK_STATS` | `0` | `1` = log FPS, frametime `avg/p50/p95/p99`, `acq`, `pres`, `wPre`, `wPost` |
| `GLVK_TRACE` | `0` | `1` = log individual GLX hook calls for debugging |

## Verified Hardware Results (RX 6600 XT / RADV NAVI23 / labwc / VVL 1.4.370.0)
- `scripts/test_all.sh`: `PASS=11 FAIL=0 SKIP=0` (64-bit + VVL, 64-bit + MAKO 5.9.0, 32-bit via `glvk-run` across Wayland GLES3/GL and XWayland GLX/EGL)
- Zero-env defaults (`mailbox, ll=0, async=1, ignoreSubopt=1`) + VVL: passed `glvk_smoke_gl`, `glvk_smoke_glx`, `glvk_smoke_egl_x11`, and `build32/glvk_smoke_glx` (`state_mismatches=0 gl_errors=0`)
- Minecraft + Sodium (~26,680 draws @ 1920x1080, Wayland) + MAKO 5.9.0 (`outputs=3`): `59.9 fps` (`fifo ll=1 async=0`) -> `72.4-105.1 fps` (`mailbox ll=0 async=1 ignoreSubopt=1`)
- XWayland GLX: `glxgears` + MAKO 5.9.0 at `256.9 fps` (`p50=3.89 ms`); Minecraft 26.4.1 (`SDL_VIDEODRIVER=x11`, Iris + Sodium) + MAKO 5.9.0 ran and exited cleanly
- Standalone `Xephyr` (no DRI3): GLX fell back safely to passthrough; EGL-X11 ran with `llvmpipe` linear `dma-buf` (`modifier=0x0`)

## Limitations
- Requires OpenGL >= 3.0 or OpenGL ES >= 3.0
- Bare-metal Xorg GPU sessions (outside XWayland) share the `xlib` code path but have not been tested on a standalone Xorg session
- Does not handle conditional rendering left active across swap; game swap intervals do not override Vulkan present mode
- Other `LD_PRELOAD` libraries that hook `dlsym` may conflict

## AI Disclosure
This project was developed with AI (LLM) assistance for design, coding, debugging, and documentation. All builds and runtime tests were executed on real hardware by the maintainer.
