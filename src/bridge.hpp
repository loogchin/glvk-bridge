#pragma once
#include "common.hpp"
#include "vk_bridge.hpp"
#include <GL/glcorearb.h>

namespace glvk {

// Per-window state for EGL on Wayland or X11/XWayland
struct Surface {
    EGLDisplay display = EGL_NO_DISPLAY;
    bool isX11 = false;

    // Wayland
    wl_egl_window* gameWindow = nullptr;      // owned by app (read size only)
    wl_surface* dummySurface = nullptr;       // hidden surface with no role, never committed
    wl_egl_window* dummyWindow = nullptr;

    // X11 / XWayland
    _XDisplay* xGameDpy = nullptr;            // app Display (GL thread only)
    _XDisplay* xVkDpy = nullptr;              // dedicated Display for Vulkan (thread-safe)
    unsigned long gameXWin = 0;
    unsigned long dummyXWin = 0;
    unsigned long dummyColormap = 0;

    EGLSurface egl = EGL_NO_SURFACE;          // handle returned to app (backed by dummy)
    std::unique_ptr<VkBridge> vk;

    // GL resources bound to context
    EGLContext context = EGL_NO_CONTEXT;
    int width = 0, height = 0;
    EGLImageKHR images[kSlots] = {};
    GLuint textures[kSlots] = {};
    GLuint fbos[kSlots] = {};
    uint32_t next = 0;
    bool broken = false;

    ~Surface();
    void captureAndPresent();
    void releaseGl();
    // must be called on the thread where this surface is current
    void resizeDummy(int w, int h);

private:
    bool createGl(int w, int h);
};

std::unique_ptr<Surface> createSurface(EGLDisplay, wl_display*, EGLConfig,
                                       wl_egl_window*, const EGLint* attribs);
#ifdef GLVK_ENABLE_X11
std::unique_ptr<Surface> createSurfaceX11(EGLDisplay, _XDisplay*, EGLConfig,
                                          unsigned long xWin, const EGLint* attribs);
#endif

} // namespace glvk
