#include "bridge.hpp"
#include <wayland-egl-backend.h>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <unistd.h>
#include <vector>

#ifndef GL_MAJOR_VERSION
#define GL_MAJOR_VERSION 0x821B
#endif
#ifndef GL_MINOR_VERSION
#define GL_MINOR_VERSION 0x821C
#endif
#ifndef GL_NUM_EXTENSIONS
#define GL_NUM_EXTENSIONS 0x821D
#endif
#ifndef GL_DOUBLEBUFFER
#define GL_DOUBLEBUFFER 0x0C32
#endif
#ifndef GL_SAMPLE_BUFFERS
#define GL_SAMPLE_BUFFERS 0x80A8
#endif
#ifndef GL_RGBA8
#define GL_RGBA8 0x8058
#endif
#ifndef GL_BGRA8_EXT
#define GL_BGRA8_EXT 0x93A1
#endif
#ifndef GL_HANDLE_TYPE_OPAQUE_FD_EXT
#define GL_HANDLE_TYPE_OPAQUE_FD_EXT 0x9586
#endif
#ifndef GL_DEDICATED_MEMORY_OBJECT_EXT
#define GL_DEDICATED_MEMORY_OBJECT_EXT 0x9581
#endif
#ifndef GL_DEVICE_UUID_EXT
#define GL_DEVICE_UUID_EXT 0x9597
#endif
#ifndef GL_UUID_SIZE_EXT
#define GL_UUID_SIZE_EXT 16
#endif
#ifndef GL_LAYOUT_GENERAL_EXT
#define GL_LAYOUT_GENERAL_EXT 0x958D
#endif

namespace glvk {
namespace {

using PFNGLCREATEMEMORYOBJECTSEXTPROC = void (APIENTRYP)(GLsizei, GLuint*);
using PFNGLDELETEMEMORYOBJECTSEXTPROC = void (APIENTRYP)(GLsizei, const GLuint*);
using PFNGLMEMORYOBJECTPARAMETERIVEXTPROC = void (APIENTRYP)(GLuint, GLenum, const GLint*);
using PFNGLIMPORTMEMORYFDEXTPROC = void (APIENTRYP)(GLuint, GLuint64, GLenum, GLint);
using PFNGLTEXSTORAGEMEM2DEXTPROC = void (APIENTRYP)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLuint, GLuint64);
using PFNGLGENSEMAPHORESEXTPROC = void (APIENTRYP)(GLsizei, GLuint*);
using PFNGLDELETESEMAPHORESEXTPROC = void (APIENTRYP)(GLsizei, const GLuint*);
using PFNGLIMPORTSEMAPHOREFDEXTPROC = void (APIENTRYP)(GLuint, GLenum, GLint);
using PFNGLWAITSEMAPHOREEXTPROC = void (APIENTRYP)(GLuint, GLuint, const GLuint*, GLuint, const GLuint*, const GLenum*);
using PFNGLSIGNALSEMAPHOREEXTPROC = void (APIENTRYP)(GLuint, GLuint, const GLuint*, GLuint, const GLuint*, const GLenum*);
using PFNGLGETUNSIGNEDBYTEI_VEXTPROC = void (APIENTRYP)(GLenum, GLuint, GLubyte*);

// ตัวจับ error X11 ชั่วคราว กัน Xlib abort เมื่อ query/destroy window ที่ถูกทำลายไปแล้ว
struct X11ErrorGuard {
    static inline bool failed = false;
    int (*prev)(Display*, XErrorEvent*) = nullptr;
    static int handler(Display*, XErrorEvent*) { failed = true; return 0; }
    X11ErrorGuard() { failed = false; prev = REAL_X11(XSetErrorHandler)(handler); }
    ~X11ErrorGuard() { REAL_X11(XSetErrorHandler)(prev); }
};

struct X11DisplayLock {
    Display* dpy;
    explicit X11DisplayLock(Display* d) : dpy(d) {
        if (dpy && REAL_X11(XLockDisplay)) REAL_X11(XLockDisplay)(dpy);
    }
    ~X11DisplayLock() {
        if (dpy && REAL_X11(XUnlockDisplay)) REAL_X11(XUnlockDisplay)(dpy);
    }
};

// bind wl_compositor บน event queue ของเราเอง เพื่อไม่แย่ง event ของเกม
wl_compositor* compositorFor(wl_display* dpy) {
    static wl_display* cachedDpy = nullptr;
    static wl_compositor* cached = nullptr;
    if (cached && cachedDpy == dpy) return cached;
    wl_event_queue* queue = wl_display_create_queue(dpy);
    auto* wrapper = static_cast<wl_display*>(wl_proxy_create_wrapper(dpy));
    wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(wrapper), queue);
    wl_registry* reg = wl_display_get_registry(wrapper);
    wl_proxy_wrapper_destroy(wrapper);
    wl_compositor* comp = nullptr;
    static const wl_registry_listener listener = {
        [](void* data, wl_registry* r, uint32_t name, const char* iface, uint32_t ver) {
            if (!std::strcmp(iface, "wl_compositor"))
                *static_cast<wl_compositor**>(data) = static_cast<wl_compositor*>(
                    wl_registry_bind(r, name, &wl_compositor_interface, std::min(ver, 4u)));
        },
        [](void*, wl_registry*, uint32_t) {}};
    wl_registry_add_listener(reg, &listener, &comp);
    wl_display_roundtrip_queue(dpy, queue);
    wl_registry_destroy(reg);
    // queue ต้องมีชีวิตอยู่ตราบที่ proxy ยังใช้อยู่ จึงไม่ destroy
    cachedDpy = dpy;
    return cached = comp;
}

struct Gl {
    PFNGLGETSTRINGPROC GetString;
    PFNGLGETSTRINGIPROC GetStringi;
    PFNGLGETINTEGERVPROC GetIntegerv;
    PFNGLGETBOOLEANVPROC GetBooleanv;
    PFNGLISENABLEDPROC IsEnabled;
    PFNGLENABLEPROC Enable;
    PFNGLDISABLEPROC Disable;
    void (APIENTRYP GenTextures)(GLsizei n, GLuint* textures);
    void (APIENTRYP BindTexture)(GLenum target, GLuint texture);
    void (APIENTRYP DeleteTextures)(GLsizei n, const GLuint* textures);
    PFNGLGENFRAMEBUFFERSPROC GenFramebuffers;
    PFNGLBINDFRAMEBUFFERPROC BindFramebuffer;
    PFNGLDELETEFRAMEBUFFERSPROC DeleteFramebuffers;
    PFNGLFRAMEBUFFERTEXTURE2DPROC FramebufferTexture2D;
    PFNGLCHECKFRAMEBUFFERSTATUSPROC CheckFramebufferStatus;
    PFNGLBLITFRAMEBUFFERPROC BlitFramebuffer;
    PFNGLREADBUFFERPROC ReadBuffer;
    PFNGLFLUSHPROC Flush;

    PFNGLCREATEMEMORYOBJECTSEXTPROC CreateMemoryObjectsEXT;
    PFNGLDELETEMEMORYOBJECTSEXTPROC DeleteMemoryObjectsEXT;
    PFNGLMEMORYOBJECTPARAMETERIVEXTPROC MemoryObjectParameterivEXT;
    PFNGLIMPORTMEMORYFDEXTPROC ImportMemoryFdEXT;
    PFNGLTEXSTORAGEMEM2DEXTPROC TexStorageMem2DEXT;
    PFNGLGENSEMAPHORESEXTPROC GenSemaphoresEXT;
    PFNGLDELETESEMAPHORESEXTPROC DeleteSemaphoresEXT;
    PFNGLIMPORTSEMAPHOREFDEXTPROC ImportSemaphoreFdEXT;
    PFNGLWAITSEMAPHOREEXTPROC WaitSemaphoreEXT;
    PFNGLSIGNALSEMAPHOREEXTPROC SignalSemaphoreEXT;
    PFNGLGETUNSIGNEDBYTEI_VEXTPROC GetUnsignedBytei_vEXT;

    bool coreOk = false;
    bool interopOk = false;
};

template <class F>
F loadProc(Backend backend, const char* name) {
    return backend == Backend::Glx ? glxGlProc<F>(name) : eglGlProc<F>(name);
}

Gl loadGlTable(Backend backend) {
    Gl f{};
    bool core = true;
    bool interop = true;
#define LC(field, name) f.field = loadProc<decltype(f.field)>(backend, name); core &= f.field != nullptr
#define LI(field, name) f.field = loadProc<decltype(f.field)>(backend, name); interop &= f.field != nullptr
    LC(GetString, "glGetString");
    f.GetStringi = loadProc<PFNGLGETSTRINGIPROC>(backend, "glGetStringi");
    LC(GetIntegerv, "glGetIntegerv");
    LC(GetBooleanv, "glGetBooleanv");
    LC(IsEnabled, "glIsEnabled");
    LC(Enable, "glEnable");
    LC(Disable, "glDisable");
    LC(GenTextures, "glGenTextures");
    LC(BindTexture, "glBindTexture");
    LC(DeleteTextures, "glDeleteTextures");
    LC(GenFramebuffers, "glGenFramebuffers");
    LC(BindFramebuffer, "glBindFramebuffer");
    LC(DeleteFramebuffers, "glDeleteFramebuffers");
    LC(FramebufferTexture2D, "glFramebufferTexture2D");
    LC(CheckFramebufferStatus, "glCheckFramebufferStatus");
    LC(BlitFramebuffer, "glBlitFramebuffer");
    LC(ReadBuffer, "glReadBuffer");
    LC(Flush, "glFlush");

    LI(CreateMemoryObjectsEXT, "glCreateMemoryObjectsEXT");
    LI(DeleteMemoryObjectsEXT, "glDeleteMemoryObjectsEXT");
    LI(MemoryObjectParameterivEXT, "glMemoryObjectParameterivEXT");
    LI(ImportMemoryFdEXT, "glImportMemoryFdEXT");
    LI(TexStorageMem2DEXT, "glTexStorageMem2DEXT");
    LI(GenSemaphoresEXT, "glGenSemaphoresEXT");
    LI(DeleteSemaphoresEXT, "glDeleteSemaphoresEXT");
    LI(ImportSemaphoreFdEXT, "glImportSemaphoreFdEXT");
    LI(WaitSemaphoreEXT, "glWaitSemaphoreEXT");
    LI(SignalSemaphoreEXT, "glSignalSemaphoreEXT");
    f.GetUnsignedBytei_vEXT = loadProc<PFNGLGETUNSIGNEDBYTEI_VEXTPROC>(backend, "glGetUnsignedBytei_vEXT");
#undef LC
#undef LI
    f.coreOk = core;
    f.interopOk = core && interop;
    return f;
}

const Gl& gl(Backend backend) {
    if (backend == Backend::Glx) {
        static const Gl g = loadGlTable(Backend::Glx);
        return g;
    }
    static const Gl e = loadGlTable(Backend::Egl);
    return e;
}

bool parseGlVersionString(const char* ver, int& major, int& minor) {
    if (!ver) return false;
    while (*ver && !std::isdigit(static_cast<unsigned char>(*ver))) ++ver;
    if (!*ver) return false;
    char* end = nullptr;
    major = int(std::strtol(ver, &end, 10));
    if (end && *end == '.') minor = int(std::strtol(end + 1, nullptr, 10));
    return major > 0;
}

// เก็บ state ของเกมทั้งหมดที่เราแตะ แล้วคืนใน destructor (ทุก return path) โดยไม่เรียก glGetError
struct StateGuard {
    const Gl& fn;
    GLint readFbo = 0, drawFbo = 0, texture = 0, defaultReadBuffer = 0;
    GLboolean scissor = GL_FALSE, srgb = GL_FALSE;
    bool hasSrgb = false;

    explicit StateGuard(Backend backend)
        : fn(gl(backend)),
          hasSrgb(backend == Backend::Glx || REAL_EGL(eglQueryAPI)() == EGL_OPENGL_API) {
        fn.GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
        fn.GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
        fn.GetIntegerv(GL_TEXTURE_BINDING_2D, &texture); // ของ active unit ปัจจุบัน
        scissor = fn.IsEnabled(GL_SCISSOR_TEST);
        if (hasSrgb) srgb = fn.IsEnabled(GL_FRAMEBUFFER_SRGB);
        // GL_READ_BUFFER เป็น state ของ FBO แต่ละตัว ต้อง query ขณะ bind FBO 0
        fn.BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        fn.GetIntegerv(GL_READ_BUFFER, &defaultReadBuffer);
    }
    ~StateGuard() {
        fn.BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        fn.ReadBuffer(GLenum(defaultReadBuffer));
        fn.BindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(readFbo));
        fn.BindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(drawFbo));
        fn.BindTexture(GL_TEXTURE_2D, GLuint(texture));
        if (scissor) fn.Enable(GL_SCISSOR_TEST);
        else fn.Disable(GL_SCISSOR_TEST);
        if (hasSrgb) {
            if (srgb) fn.Enable(GL_FRAMEBUFFER_SRGB);
            else fn.Disable(GL_FRAMEBUFFER_SRGB);
        }
    }
};

} // namespace

GlCaps queryGlCaps(Backend backend) {
    GlCaps caps{};
    const Gl& fn = gl(backend);
    if (!fn.interopOk) return caps;

    const char* verStr = reinterpret_cast<const char*>(fn.GetString(GL_VERSION));
    if (!parseGlVersionString(verStr, caps.major, caps.minor) || caps.major < 3) {
        GLVK_LOG("GL version '%s' < 3.0, auto-bypassing to native driver", verStr ? verStr : "null");
        return caps;
    }

    // GL >= 3.0: สามารถใช้ GL_MAJOR_VERSION และ glGetStringi ได้โดยไม่เกิด GL_INVALID_ENUM
    GLint maj = 0, min = 0;
    fn.GetIntegerv(GL_MAJOR_VERSION, &maj);
    fn.GetIntegerv(GL_MINOR_VERSION, &min);
    if (maj < 3) {
        GLVK_LOG("GL_MAJOR_VERSION=%d < 3, auto-bypassing", maj);
        return caps;
    }
    caps.major = maj;
    caps.minor = min;

    bool hasMemObj = false, hasMemObjFd = false;
    bool hasSem = false, hasSemFd = false;

    if (fn.GetStringi) {
        GLint numExt = 0;
        fn.GetIntegerv(GL_NUM_EXTENSIONS, &numExt);
        for (GLint i = 0; i < numExt; ++i) {
            const char* ext = reinterpret_cast<const char*>(fn.GetStringi(GL_EXTENSIONS, GLuint(i)));
            if (!ext) continue;
            if (!std::strcmp(ext, "GL_EXT_memory_object")) hasMemObj = true;
            else if (!std::strcmp(ext, "GL_EXT_memory_object_fd")) hasMemObjFd = true;
            else if (!std::strcmp(ext, "GL_EXT_semaphore")) hasSem = true;
            else if (!std::strcmp(ext, "GL_EXT_semaphore_fd")) hasSemFd = true;
            else if (!std::strcmp(ext, "GL_EXT_texture_format_BGRA8888")) caps.hasBgra8 = true;
        }
    } else {
        const char* exts = reinterpret_cast<const char*>(fn.GetString(GL_EXTENSIONS));
        if (exts) {
            hasMemObj = std::strstr(exts, "GL_EXT_memory_object") != nullptr;
            hasMemObjFd = std::strstr(exts, "GL_EXT_memory_object_fd") != nullptr;
            hasSem = std::strstr(exts, "GL_EXT_semaphore") != nullptr;
            hasSemFd = std::strstr(exts, "GL_EXT_semaphore_fd") != nullptr;
            caps.hasBgra8 = std::strstr(exts, "GL_EXT_texture_format_BGRA8888") != nullptr;
        }
    }

    if (!hasMemObj || !hasMemObjFd || !hasSem || !hasSemFd) {
        GLVK_LOG("missing interop extensions (mem=%d mem_fd=%d sem=%d sem_fd=%d), auto-bypassing",
                 hasMemObj, hasMemObjFd, hasSem, hasSemFd);
        return caps;
    }

    if (fn.GetUnsignedBytei_vEXT) {
        fn.GetUnsignedBytei_vEXT(GL_DEVICE_UUID_EXT, 0, caps.uuid);
        for (uint8_t b : caps.uuid) {
            if (b != 0) { caps.hasUuid = true; break; }
        }
    }

    caps.supported = true;
    return caps;
}

void destroyX11ChildWindow(Display* dpy, Window win) {
    if (!dpy || !win) return;
    X11DisplayLock lock(dpy);
    X11ErrorGuard guard;
    REAL_X11(XDestroyWindow)(dpy, win);
    REAL_X11(XFlush)(dpy);
}

std::unique_ptr<Surface> createEglSurface(EGLDisplay dpy, wl_display* wl, EGLConfig cfg,
                                          wl_egl_window* win, const EGLint* attribs) {
    if (!win || win->version < 3 || !win->surface) return nullptr;
    wl_compositor* comp = compositorFor(wl);
    if (!comp) return nullptr;

    auto s = std::make_unique<Surface>();
    s->backend = Backend::Egl;
    s->display = dpy;
    s->config = cfg;
    s->wlDisplay = wl;
    s->gameWindow = win;
    if (attribs) {
        for (const EGLint* p = attribs; *p != EGL_NONE; p += 2) {
            s->attribs.push_back(p[0]);
            s->attribs.push_back(p[1]);
        }
    }
    s->attribs.push_back(EGL_NONE);

    s->dummySurface = wl_compositor_create_surface(comp);
    s->dummyWindow = wl_egl_window_create(s->dummySurface, std::max(win->width, 1), std::max(win->height, 1));
    s->egl = REAL_EGL(eglCreateWindowSurface)(dpy, cfg, reinterpret_cast<EGLNativeWindowType>(s->dummyWindow), attribs);
    if (s->egl == EGL_NO_SURFACE) return nullptr;

    GLVK_LOG("redirected wl_surface %p via dummy EGLSurface (%dx%d)",
             static_cast<void*>(win->surface), win->width, win->height);
    return s;
}

std::unique_ptr<Surface> createGlxSurface(Display* dpy, GLXDrawable drawable, Window parentWin) {
    if (!dpy || !drawable || !parentWin) return nullptr;

    GlCaps caps = queryGlCaps(Backend::Glx);
    if (!caps.supported) return nullptr;

    unsigned int w = 0, h = 0, bw = 0, depth = 0;
    int x = 0, y = 0;
    Window root = 0;
    Window child = 0;
    {
        X11DisplayLock lock(dpy);
        X11ErrorGuard guard;
        if (!REAL_X11(XGetGeometry)(dpy, parentWin, &root, &x, &y, &w, &h, &bw, &depth) || guard.failed) {
            return nullptr; // ไม่ใช่ Window (เช่น GLXPbuffer / GLXPixmap)
        }
        w = std::max(w, 1u);
        h = std::max(h, 1u);

        XSetWindowAttributes swa{};
        swa.override_redirect = True;
        swa.background_pixmap = 0; // None: กัน X11 เคลียร์พื้นหลังจนกระพริบ
        swa.border_pixel = 0;
        swa.bit_gravity = NorthWestGravity;
        swa.event_mask = 0;
        swa.do_not_propagate_mask = 0;
        const unsigned long mask =
            CWOverrideRedirect | CWBackPixmap | CWBorderPixel | CWBitGravity | CWEventMask | CWDontPropagate;

        child = REAL_X11(XCreateWindow)(dpy, parentWin, 0, 0, w, h, 0,
                                        CopyFromParent, InputOutput, CopyFromParent, mask, &swa);
        if (!child || guard.failed) return nullptr;
        REAL_X11(XMapRaised)(dpy, child);
        REAL_X11(XFlush)(dpy);
    }

    auto s = std::make_unique<Surface>();
    s->backend = Backend::Glx;
    s->xDisplay = dpy;
    s->glxDrawable = drawable;
    s->xParent = parentWin;
    s->xChild = child;
    s->childW = int(w);
    s->childH = int(h);
    s->glChecked = true;

    if (!s->initVulkan(caps)) {
        return nullptr; // ~Surface() จะทำลาย xChild ให้
    }

    GLVK_LOG("redirected GLX window 0x%lx -> Vulkan child 0x%lx (%ux%u)",
             parentWin, child, w, h);
    return s;
}

bool Surface::initVulkan(const GlCaps& caps) {
    if (vk) return true;
    const uint8_t* uuid = caps.hasUuid ? caps.uuid : nullptr;
    if (backend == Backend::Glx) {
        vk = VkBridge::createXlib(xDisplay, xChild, uuid, caps.hasBgra8);
    } else {
        vk = VkBridge::createWayland(wlDisplay, gameWindow->surface, uuid, caps.hasBgra8);
    }
    if (!vk) {
        GLVK_LOG("Vulkan init failed");
        return false;
    }
    glInternalFormat = vk->useBgra8() ? GL_BGRA8_EXT : GL_RGBA8;
    return true;
}

Surface::~Surface() {
    vk.reset(); // หยุด worker thread และจบ Vulkan ก่อนทำลาย GL / wl_surface / X11 child window
    releaseGl();
    if (backend == Backend::Egl) {
        if (egl != EGL_NO_SURFACE) REAL_EGL(eglDestroySurface)(display, egl);
        if (dummyWindow) wl_egl_window_destroy(dummyWindow);
        if (dummySurface) wl_surface_destroy(dummySurface);
    } else {
        destroyX11ChildWindow(xDisplay, xChild);
        xChild = 0;
    }
}

void Surface::releaseGl() {
    void* curCtx = (backend == Backend::Glx)
        ? reinterpret_cast<void*>(REAL_GLX(glXGetCurrentContext)())
        : reinterpret_cast<void*>(REAL_EGL(eglGetCurrentContext)());

    const Gl& fn = gl(backend);
    if (context && curCtx == context && fn.interopOk) {
        fn.DeleteFramebuffers(kSlots, fbos);
        fn.DeleteTextures(kSlots, textures);
        fn.DeleteMemoryObjectsEXT(kSlots, memObjs);
        fn.DeleteSemaphoresEXT(kSlots, glDoneSems);
        fn.DeleteSemaphoresEXT(kSlots, vkDoneSems);
    }
    std::memset(fbos, 0, sizeof fbos);
    std::memset(textures, 0, sizeof textures);
    std::memset(memObjs, 0, sizeof memObjs);
    std::memset(glDoneSems, 0, sizeof glDoneSems);
    std::memset(vkDoneSems, 0, sizeof vkDoneSems);
    context = nullptr;
    width = height = 0;
}

// swap ก่อนเพื่อปล่อย back buffer แล้วค่อย resize: Mesa จึงใช้ขนาดใหม่ทันที
// surface ลับไม่มี role จึงไม่ขึ้นจอ, interval 0 กันการค้างรอ frame callback
void Surface::resizeDummy(int w, int h) {
    if (backend != Backend::Egl) return;
    REAL_EGL(eglSwapInterval)(display, 0);
    REAL_EGL(eglSwapBuffers)(display, egl);
    realWindowResize(dummyWindow, w, h, 0, 0);
}

// เรียกภายใต้ StateGuard เท่านั้น
bool Surface::createGl(int w, int h) {
    releaseGl();
    const Gl& fn = gl(backend);
    if (!fn.interopOk || !vk) return false;

    SharedExport exp[kSlots];
    bool ok = vk->createShared(uint32_t(w), uint32_t(h), exp);
    context = (backend == Backend::Glx)
        ? reinterpret_cast<void*>(REAL_GLX(glXGetCurrentContext)())
        : reinterpret_cast<void*>(REAL_EGL(eglGetCurrentContext)());

    if (ok) {
        fn.CreateMemoryObjectsEXT(kSlots, memObjs);
        fn.GenTextures(kSlots, textures);
        fn.GenFramebuffers(kSlots, fbos);
        fn.GenSemaphoresEXT(kSlots, glDoneSems);
        fn.GenSemaphoresEXT(kSlots, vkDoneSems);
    }

    for (uint32_t i = 0; i < kSlots; ++i) {
        if (ok) {
            const GLint dedicated = GL_TRUE;
            fn.MemoryObjectParameterivEXT(memObjs[i], GL_DEDICATED_MEMORY_OBJECT_EXT, &dedicated);
            fn.ImportMemoryFdEXT(memObjs[i], exp[i].memSize, GL_HANDLE_TYPE_OPAQUE_FD_EXT, exp[i].memFd);
            exp[i].memFd = -1; // GL รับ ownership ของ fd แล้ว

            fn.BindTexture(GL_TEXTURE_2D, textures[i]);
            fn.TexStorageMem2DEXT(GL_TEXTURE_2D, 1, glInternalFormat, w, h, memObjs[i], 0);
            fn.BindFramebuffer(GL_DRAW_FRAMEBUFFER, fbos[i]);
            fn.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[i], 0);
            ok = fn.CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        }
        if (ok) {
            fn.ImportSemaphoreFdEXT(glDoneSems[i], GL_HANDLE_TYPE_OPAQUE_FD_EXT, exp[i].glDoneFd);
            exp[i].glDoneFd = -1;
            fn.ImportSemaphoreFdEXT(vkDoneSems[i], GL_HANDLE_TYPE_OPAQUE_FD_EXT, exp[i].vkDoneFd);
            exp[i].vkDoneFd = -1;
        }
        if (exp[i].memFd >= 0) close(exp[i].memFd);
        if (exp[i].glDoneFd >= 0) close(exp[i].glDoneFd);
        if (exp[i].vkDoneFd >= 0) close(exp[i].vkDoneFd);
    }

    if (ok) {
        width = w;
        height = h;
        frameCounter = 0;
    } else {
        releaseGl();
    }
    return ok;
}

void Surface::captureAndPresent() {
    if (broken) return;
    const Gl& fn = gl(backend);
    if (!fn.interopOk) { broken = true; return; }

    int w = 0, h = 0, winW = 0, winH = 0;

    if (backend == Backend::Egl) {
        if (!glChecked) {
            GlCaps caps = queryGlCaps(Backend::Egl);
            glChecked = true;
            if (!caps.supported || !initVulkan(caps)) {
                broken = true;
                return;
            }
        }
        winW = std::max(gameWindow->width, 1);
        winH = std::max(gameWindow->height, 1);
        EGLint qw = 0, qh = 0;
        REAL_EGL(eglQuerySurface)(display, egl, EGL_WIDTH, &qw);
        REAL_EGL(eglQuerySurface)(display, egl, EGL_HEIGHT, &qh);
        w = qw;
        h = qh;
    } else {
        unsigned int gw = 0, gh = 0, bw = 0, depth = 0;
        int gx = 0, gy = 0;
        Window root = 0;
        {
            X11DisplayLock lock(xDisplay);
            X11ErrorGuard guard;
            if (!REAL_X11(XGetGeometry)(xDisplay, xParent, &root, &gx, &gy, &gw, &gh, &bw, &depth) || guard.failed)
                return;
            if (int(gw) != childW || int(gh) != childH) {
                childW = std::max(int(gw), 1);
                childH = std::max(int(gh), 1);
                REAL_X11(XResizeWindow)(xDisplay, xChild, static_cast<unsigned int>(childW), static_cast<unsigned int>(childH));
                REAL_X11(XFlush)(xDisplay);
            }
        }
        w = winW = std::max(int(gw), 1);
        h = winH = std::max(int(gh), 1);
    }

    if (w <= 0 || h <= 0 || !vk) return;

    void* curCtx = (backend == Backend::Glx)
        ? reinterpret_cast<void*>(REAL_GLX(glXGetCurrentContext)())
        : reinterpret_cast<void*>(REAL_EGL(eglGetCurrentContext)());
    if (!curCtx) return;

    {
        StateGuard guard(backend);
        if (context != curCtx || w != width || h != height) {
            if (!createGl(w, h)) {
                GLVK_LOG("OPAQUE_FD interop setup failed; surface disabled");
                broken = true;
                return;
            }
        }

        uint32_t slotIndex = 0;
        bool waitGlDone = false;
        if (!vk->acquireGlSlot(slotIndex, waitGlDone)) return;

        // รอแบบ async บน GPU (ถ้า slot ถูก recycle จาก GL_READY เก่า ให้ consume glDone ตัวเดิมแทน)
        const GLenum layout = GL_LAYOUT_GENERAL_EXT;
        fn.WaitSemaphoreEXT(waitGlDone ? glDoneSems[slotIndex] : vkDoneSems[slotIndex],
                            0, nullptr, 1, &textures[slotIndex], &layout);

        fn.BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        // รองรับทั้ง double-buffered (GL_BACK) และ single-buffered (GL_FRONT)
        GLboolean doubleBuf = GL_TRUE;
        if (guard.hasSrgb) fn.GetBooleanv(GL_DOUBLEBUFFER, &doubleBuf);
        fn.ReadBuffer((!doubleBuf || guard.defaultReadBuffer == GL_FRONT) ? GL_FRONT : GL_BACK);

        // ใน OpenGL ES 3.0 การ flip Y บน multisampled default FBO ผิด spec
        bool alreadyFlipped = true;
        if (backend == Backend::Egl && !guard.hasSrgb) {
            GLint sampleBuffers = 0;
            fn.GetIntegerv(GL_SAMPLE_BUFFERS, &sampleBuffers);
            if (sampleBuffers > 0) alreadyFlipped = false;
        }

        fn.BindFramebuffer(GL_DRAW_FRAMEBUFFER, fbos[slotIndex]);
        fn.Disable(GL_SCISSOR_TEST);
        if (guard.hasSrgb) fn.Disable(GL_FRAMEBUFFER_SRGB);

        if (alreadyFlipped) {
            // กลับแกน Y ใน OpenGL ทันที เพื่อให้อีกฝั่งใช้ vkCmdCopyImage 1-pass ได้
            fn.BlitFramebuffer(0, 0, w, h, 0, h, w, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        } else {
            fn.BlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }

        fn.SignalSemaphoreEXT(glDoneSems[slotIndex], 0, nullptr, 1, &textures[slotIndex], &layout);
        fn.Flush();

        // ส่งต่อให้ worker thread แบบ non-blocking แล้วคืนควบคุมให้เกมทันที
        vk->publishGlSlot(slotIndex, uint32_t(winW), uint32_t(winH), alreadyFlipped);
    }

    if (backend == Backend::Egl) {
        if (winW != w || winH != h) resizeDummy(winW, winH);
        gameWindow->attached_width = winW;
        gameWindow->attached_height = winH;
    }
}

} // namespace glvk