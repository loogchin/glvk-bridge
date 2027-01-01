#pragma once
#include "common.hpp"
#include "vk_bridge.hpp"
#include <GL/glcorearb.h>

namespace glvk {

// สถานะต่อหนึ่ง window surface ของเกม
struct Surface {
    EGLDisplay display = EGL_NO_DISPLAY;
    wl_egl_window* gameWindow = nullptr;      // ของเกม (อ่านขนาดอย่างเดียว)
    wl_surface* dummySurface = nullptr;       // surface ลับ ไม่มี role ไม่เคย commit
    wl_egl_window* dummyWindow = nullptr;
    EGLSurface egl = EGL_NO_SURFACE;          // handle ที่เกมได้รับ (ชี้ไป dummy)
    std::unique_ptr<VkBridge> vk;

    // ทรัพยากร GL ผูกกับ context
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
    // ต้องเรียกบน thread ที่ surface นี้ current อยู่
    void resizeDummy(int w, int h);

private:
    bool createGl(int w, int h);
};

std::unique_ptr<Surface> createSurface(EGLDisplay, wl_display*, EGLConfig,
                                       wl_egl_window*, const EGLint* attribs);

} // namespace glvk
