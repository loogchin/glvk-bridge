#pragma once
#include "common.hpp"
#include "vk_bridge.hpp"
#include <GL/glcorearb.h>
#include <vector>

namespace glvk {

enum class Backend { Egl, Glx };

// ตรวจสอบเวอร์ชัน GL >= 3.0 และ extension GL_EXT_memory_object_fd / GL_EXT_semaphore_fd
struct GlCaps {
    bool supported = false;
    bool hasBgra8 = false;
    bool hasUuid = false;
    uint8_t uuid[16] = {};
    int major = 0;
    int minor = 0;
};

GlCaps queryGlCaps(Backend backend);

// สถานะต่อหนึ่ง window surface ของเกม (รองรับทั้ง Wayland/EGL และ X11/GLX)
struct Surface {
    Backend backend = Backend::Egl;

    // EGL / Wayland state
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLConfig config = nullptr;
    std::vector<EGLint> attribs;
    wl_display* wlDisplay = nullptr;
    wl_egl_window* gameWindow = nullptr;   // ของเกม (อ่านขนาดอย่างเดียว)
    wl_surface* dummySurface = nullptr;    // surface ลับ ไม่มี role ไม่เคย commit
    wl_egl_window* dummyWindow = nullptr;
    EGLSurface egl = EGL_NO_SURFACE;       // handle ที่เกมได้รับ (ชี้ไป dummy)
    bool glChecked = false;

    // GLX / X11 state
    Display* xDisplay = nullptr;
    GLXDrawable glxDrawable = 0;
    Window xParent = 0;
    Window xChild = 0;                     // borderless override_redirect child window
    int childW = 0, childH = 0;

    std::unique_ptr<VkBridge> vk;

    // ทรัพยากร GL ผูกกับ context (kSlots = 4 ring buffer)
    void* context = nullptr;               // EGLContext หรือ GLXContext
    int width = 0, height = 0;
    GLenum glInternalFormat = GL_RGBA8;
    GLuint memObjs[kSlots] = {};
    GLuint textures[kSlots] = {};
    GLuint fbos[kSlots] = {};
    GLuint glDoneSems[kSlots] = {};
    GLuint vkDoneSems[kSlots] = {};
    uint64_t frameCounter = 0;
    bool broken = false;

    ~Surface();
    bool initVulkan(const GlCaps& caps);
    void captureAndPresent();
    void releaseGl();
    // ต้องเรียกบน thread ที่ EGL surface นี้ current อยู่
    void resizeDummy(int w, int h);

private:
    bool createGl(int w, int h);
};

std::unique_ptr<Surface> createEglSurface(EGLDisplay, wl_display*, EGLConfig,
                                          wl_egl_window*, const EGLint* attribs);
std::unique_ptr<Surface> createGlxSurface(Display* dpy, GLXDrawable drawable, Window parentWin);
void destroyX11ChildWindow(Display* dpy, Window win);

} // namespace glvk