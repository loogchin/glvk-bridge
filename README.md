# Mako-opengl-bridge 
glvk: GL/EGL -> Vulkan swapchain bridge (Wayland)

## Build
Debian/Ubuntu: `cmake g++ pkg-config libvulkan-dev libwayland-dev libwayland-egl-backend-dev libegl-dev libdrm-dev libgl-dev`
Arch: `cmake vulkan-headers vulkan-icd-loader wayland libglvnd libdrm`

    cmake -S . -B build && cmake --build build -j

## Usage
    ~/.local/bin/mako-launch env LD_PRELOAD=$PWD/build/libglvk.so SDL_VIDEODRIVER=wayland ./game

You must create a profile in `mako-ui` matching the game's process name.  
Test without MAKO first: `LD_PRELOAD=... ./game`

| Variable | Description |
|---|---|
| `GLVK_DISABLE=1` | Disable the bridge |
| `GLVK_PRESENT_MODE` | `fifo` (default), `mailbox`, `immediate`|
| `GLVK_DEVICE=N` | Select Vulkan device |
| `GLVK_LOW_LATENCY=0` | Disable waiting for the GPU after present (higher FPS when both CPU and GPU are heavily loaded, at the cost of higher latency) |

## Per-frame flow
1. The game renders into the back buffer of a dummy `wl_surface` (no role, not committed).
2. `eglSwapBuffers`: wait for a free slot -> blit FB0 to a dma-buf -> create a native fence -> restore GL state.
3. Vulkan: acquire -> import `sync_fd` -> acquire ownership from `FOREIGN` -> blit (flip Y axis) -> present.

## GL state that must be restored for the game
- READ / DRAW framebuffer bindings
- `GL_READ_BUFFER` of FBO 0 (per-FBO state)
- `GL_TEXTURE_BINDING_2D` of the active unit
- `GL_SCISSOR_TEST` and `GL_FRAMEBUFFER_SRGB` (affect blitting)
- Do not call `glGetError`, as it will swallow the game's errors
- FBOs are not shared across contexts: recreate them when the context changes

## Limitations
- Only for games using EGL + Wayland (GLX / XWayland are not supported)
- Requires GL >= 3.0 or GLES >= 3.0
- 32-bit games must be built as 32-bit
- Does not handle conditional rendering left active across a swap
- The game's `eglSwapInterval` has no effect on the present mode
- If interop fails after redirection, the window will be blank (check `[glvk]` logs)
- Other preloads that hook `dlsym` (such as certain overlays) may conflict

## ""Ai generated project""
