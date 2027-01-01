# glvk: GL/EGL -> Vulkan swapchain bridge (Wayland)[cite: 1]

## Build[cite: 1]
Debian/Ubuntu: `cmake g++ pkg-config libvulkan-dev libwayland-dev libwayland-egl-backend-dev libegl-dev libdrm-dev libgl-dev`[cite: 1]  
Arch: `cmake vulkan-headers vulkan-icd-loader wayland libglvnd libdrm`[cite: 1]

    cmake -S . -B build && cmake --build build -j[cite: 1]

## Usage[cite: 1]
    ~/.local/bin/mako-launch env LD_PRELOAD=$PWD/build/libglvk.so SDL_VIDEODRIVER=wayland ./game[cite: 1]

You must create a profile in `mako-ui` matching the game's process name[cite: 1].  
Test without MAKO first: `LD_PRELOAD=... ./game`[cite: 1]

| Variable | Description |
|---|---|
| `GLVK_DISABLE=1` | Disable the bridge[cite: 1] |
| `GLVK_PRESENT_MODE` | `fifo` (default), `mailbox`, `immediate`[cite: 1] |
| `GLVK_DEVICE=N` | Select Vulkan device[cite: 1] |
| `GLVK_LOW_LATENCY=0` | Disable waiting for the GPU after present (higher FPS when both CPU and GPU are heavily loaded, at the cost of higher latency)[cite: 1] |

## Per-frame flow[cite: 1]
1. The game renders into the back buffer of a dummy `wl_surface` (no role, not committed)[cite: 1].
2. `eglSwapBuffers`: wait for a free slot -> blit FB0 to a dma-buf -> create a native fence -> restore GL state[cite: 1].
3. Vulkan: acquire -> import `sync_fd` -> acquire ownership from `FOREIGN` -> blit (flip Y axis) -> present[cite: 1].

## GL state that must be restored for the game[cite: 1]
- READ / DRAW framebuffer bindings[cite: 1]
- `GL_READ_BUFFER` of FBO 0 (per-FBO state)[cite: 1]
- `GL_TEXTURE_BINDING_2D` of the active unit[cite: 1]
- `GL_SCISSOR_TEST` and `GL_FRAMEBUFFER_SRGB` (affect blitting)[cite: 1]
- Do not call `glGetError`, as it will swallow the game's errors[cite: 1]
- FBOs are not shared across contexts: recreate them when the context changes[cite: 1]

## Limitations[cite: 1]
- Only for games using EGL + Wayland (GLX / XWayland are not supported)[cite: 1]
- Requires GL >= 3.0 or GLES >= 3.0[cite: 1]
- 32-bit games must be built as 32-bit[cite: 1]
- Does not handle conditional rendering left active across a swap[cite: 1]
- The game's `eglSwapInterval` has no effect on the present mode[cite: 1]
- If interop fails after redirection, the window will be blank (check `[glvk]` logs)[cite: 1]
- Other preloads that hook `dlsym` (such as certain overlays) may conflict[cite: 1]
