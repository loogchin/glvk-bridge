# glvk: GL/EGL/GLX -> Vulkan swapchain bridge (Wayland & X11/XWayland)

LD_PRELOAD library (C++20, CMake) ส่งภาพของเกม OpenGL/EGL/GLX บน Wayland และ
X11/XWayland ผ่าน `VkSwapchainKHR` ในโปรเซสเดียวกัน เพื่อให้ implicit layer อย่าง
MAKO Renderer (`mako-launch`) ดัก `vkQueuePresentKHR` ทำ frame generation ได้
โดยไม่ใช้ Zink/Gamescope

## สถาปัตยกรรม
- **Wayland + EGL** (`src/bridge.cpp`): dummy `wl_surface` (ไม่มี role) -> `dma-buf` + DRM modifier + `EGL_ANDROID_native_fence_sync` (`sync_fd`) -> `VK_KHR_wayland_surface`
- **X11/XWayland + EGL** (`src/bridge.cpp`): unmapped dummy X11 `Window` -> `dma-buf` + `sync_fd` -> `VK_KHR_xlib_surface` (แยก `Display*` สำหรับ Vulkan)
- **X11/XWayland + GLX** (`src/glx_bridge.cpp`): unmapped dummy X11 `Window` -> `OPAQUE_FD` (`GL_EXT_memory_object_fd` + `GL_EXT_semaphore_fd` + เช็ก UUID ตรงกัน) -> `VK_KHR_xlib_surface` (แชร์ binary semaphore ถาวร ไม่ต้อง import fd ทุกเฟรม)
- **Zero extra runtime `DT_NEEDED`**: โหลด `libX11.so.6`, `libGLX.so.0`, `libGL.so.1` ผ่าน `dlopen` แบบ lazy
- **Fallback ปลอดภัย**: probe interop 16×16 ก่อน redirect ทุกครั้ง หากไม่ผ่านจะคืนเป็น EGL/GLX ปกติ ไม่ค้างหน้าต่างว่าง

## Dependencies
Debian/Ubuntu:
`cmake g++ pkg-config libvulkan-dev libwayland-dev libwayland-egl-backend-dev libegl-dev libdrm-dev libgl-dev libx11-dev`

Arch / CachyOS:
`cmake vulkan-headers vulkan-icd-loader wayland libglvnd libdrm libx11`
(optional สำหรับ smoke test แบบมีหน้าต่าง: `wayland-protocols`)
(optional สำหรับ build 32-bit: `gcc-multilib lib32-vulkan-icd-loader lib32-wayland lib32-libglvnd lib32-libdrm lib32-libx11`)

## ติดตั้ง / ถอนการติดตั้ง
    # ติดตั้ง 64-bit (+ 32-bit อัตโนมัติถ้ามี multilib) และ wrapper ~/.local/bin/glvk-run
    ./install.sh

    # ถอนการติดตั้ง (เก็บ build/ ไว้)
    ./uninstall.sh

    # ถอนการติดตั้ง + ลบ build/ และ build32/
    ./uninstall.sh --clean

กำหนดปลายทางเองได้ด้วย `PREFIX=/path ./install.sh` และ `PREFIX=/path ./uninstall.sh`

ไฟล์ที่ติดตั้ง:
- `~/.local/lib/glvk/libglvk.so` (64-bit)
- `~/.local/lib32/glvk/libglvk.so` (32-bit, อัตโนมัติเมื่อพบ multilib pkg-config)
- `~/.local/bin/glvk-run` (เลือก 64/32-bit ตาม ELF header ของเกมอัตโนมัติ)

## ใช้งาน
ใช้งานได้ทันทีโดยไม่ต้องตั้ง `GLVK_*` (ค่าเริ่มต้นเป็น `mailbox`, `lowLatency=0`, `asyncPresent=1`, `ignoreSuboptimal=1`):

    glvk-run ./game
    mako-launch glvk-run ./game

ต้องสร้าง profile ใน `mako-ui` ให้ตรงกับชื่อ process ของเกม (หรือ override ด้วย `MAKO_PROFILE=...`)

| ตัวแปร | ค่าเริ่มต้น | ความหมาย |
|---|---|---|
| `GLVK_DISABLE` | `0` | ตั้ง `1` เพื่อปิด bridge ทั้งหมด |
| `GLVK_NO_X11` | `0` | ตั้ง `1` เพื่อปิดทั้ง EGL-X11 และ GLX |
| `GLVK_NO_GLX` | `0` | ตั้ง `1` เพื่อปิดเฉพาะ GLX |
| `GLVK_PRESENT_MODE` | `mailbox` | `fifo`, `mailbox`, `immediate` (fallback เป็น `fifo` ถ้า driver ไม่รองรับ) |
| `GLVK_DEVICE` | auto | เลือก Vulkan physical device ลำดับ `N` |
| `GLVK_LOW_LATENCY` | `0` | `1` = รอ GPU หลัง present, `0` = ไม่รอ (FPS สูงขึ้นมากเมื่อ CPU/GPU หนักทั้งคู่) |
| `GLVK_ASYNC_PRESENT` | `1` | `1` = ย้าย `vkAcquire`/`vkQueueSubmit`/`vkQueuePresentKHR` ไป worker thread |
| `GLVK_IGNORE_SUBOPTIMAL` | `1` | `1` = ไม่สร้าง swapchain ใหม่เมื่อได้ `VK_SUBOPTIMAL_KHR` หากขนาดยังไม่เปลี่ยน |
| `GLVK_STATS` | `0` | `1` = พิมพ์ FPS, frametime `avg/p50/p95/p99`, `acq`, `pres`, `wPre`, `wPost` ทุก 120 เฟรมหรือ 2 วินาที |
| `GLVK_TRACE` | `0` | `1` = log ราย call ของ GLX hook สำหรับ debug |

## ผลทดสอบจริง (RX 6600 XT / RADV NAVI23 / labwc / VVL 1.4.370.0)
- `scripts/test_all.sh`: **`PASS=11 FAIL=0 SKIP=0`** (64-bit + VVL, 64-bit + MAKO 5.9.0, 32-bit ผ่าน `glvk-run` ครบทั้ง Wayland GLES3/GL และ XWayland GLX/EGL)
- ทดสอบค่าเริ่มต้น zero-env (`mailbox, ll=0, async=1, ignoreSubopt=1`) + VVL: ผ่านทั้ง `glvk_smoke_gl`, `glvk_smoke_glx`, `glvk_smoke_egl_x11`, และ `build32/glvk_smoke_glx` (`state_mismatches=0 gl_errors=0`)
- **Minecraft + Sodium (~26,680 draws @ 1920×1080, Wayland)** + MAKO 5.9.0 (`MAKO FG V1.35`, `outputs=3`):
  - `fifo, ll=1, async=0` (+MAKO): `59.9 fps` (`ft avg=16.70 ms, pres=12.53 ms`)
  - `mailbox, ll=0, async=0` (+MAKO): `58.0–64.0 fps` (`ft avg=17.2–15.6 ms, pres=12.5–11.2 ms`)
  - `immediate, ll=0, async=0` (ไม่มี MAKO): `80.9–111.0 fps` (`ft avg=12.4–9.0 ms, pres=0.02 ms`)
  - `mailbox, ll=0, async=1, ignoreSubopt=1` (+MAKO): `72.4–105.1 fps` (`ft avg=13.8–9.5 ms, pres=13.6–9.5 ms, wPre=1.4–3.4 ms`, สร้าง `mako-fg` 1920×1080 ครั้งเดียว)
- **XWayland GLX (`opaque-fd`)**: `glxgears` + MAKO 5.9.0 ได้ `256.9 fps` (`p50=3.89 ms, p99=3.90 ms`), Minecraft 26.4.1 (`SDL_VIDEODRIVER=x11`, Iris + Sodium + shaderpack) + MAKO 5.9.0 รันและปิดเกมได้ปกติ
- **Standalone `Xephyr` (no DRI3 / software)**: GLX fallback เป็น passthrough ปลอดภัย, EGL-X11 ใช้ `llvmpipe` linear `dma-buf` (`modifier=0x0`) ผ่าน `state_mismatches=0 gl_errors=0`

## สคริปต์ทดสอบ
- `scripts/test_all.sh`: รันชุดตรวจสอบรวม 64-bit + 32-bit + MAKO + VVL
- `scripts/test_on_hw.sh`: smoke test Wayland (GLES3 + Desktop GL)
- `scripts/test_x11.sh`: smoke test GLX + Wayland regression
- `scripts/test_nested_x11.sh`: smoke test EGL-X11 + nested `Xephyr`
- `scripts/bench.sh`: เทียบ `passthrough` กับ `fifo`/`mailbox`/`immediate` × `GLVK_LOW_LATENCY=1/0`

## ข้อจำกัด
- ต้องการ GL >= 3.0 หรือ GLES >= 3.0
- เกมบน bare-metal Xorg (นอก XWayland) ใช้เส้นทาง `xlib` ชุดเดียวกับ XWayland แต่ยังไม่ได้ทดสอบบน session Xorg จริง (`Xephyr -glamor` มีบั๊ก `vpnprintf` ของ `xorg-server`)
- ไม่จัดการ conditional rendering ที่ค้างข้าม swap
- `eglSwapInterval` / `glXSwapIntervalEXT` ของเกมไม่มีผลต่อ present mode
- preload อื่นที่ hook `dlsym` (เช่น overlay บางตัว) อาจชนกัน

## AI Disclosure

This project was developed with AI (LLM) assistance for design, coding, debugging, and documentation. All builds and runtime tests were executed on real hardware by the maintainer.
