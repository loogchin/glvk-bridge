#include "bridge.hpp"
#include <wayland-egl-backend.h>
#include <dlfcn.h>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace glvk {

void* realDlsym(void* handle, const char* name) {
    using Fn = void* (*)(void*, const char*);
    static Fn fn = [] {
        void* p = dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34");
        if (!p) p = dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5"); // x86_64 glibc < 2.34
        if (!p) p = dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.0");   // i386 (32-bit) glibc < 2.34
        return reinterpret_cast<Fn>(p);
    }();
    return fn(handle, name);
}

void* realEglSym(const char* name) {
    static void* lib = [] {
        void* p = dlopen("libEGL.so.1", RTLD_NOW | RTLD_NOLOAD);
        return p ? p : dlopen("libEGL.so.1", RTLD_NOW | RTLD_GLOBAL);
    }();
    return lib ? realDlsym(lib, name) : nullptr;
}

void* realGlxSym(const char* name) {
    static void* libGl = [] {
        void* p = dlopen("libGL.so.1", RTLD_NOW | RTLD_NOLOAD);
        return p ? p : dlopen("libGL.so.1", RTLD_NOW | RTLD_GLOBAL);
    }();
    void* sym = libGl ? realDlsym(libGl, name) : nullptr;
    if (sym) return sym;
    static void* libGlx = [] {
        void* p = dlopen("libGLX.so.0", RTLD_NOW | RTLD_NOLOAD);
        return p ? p : dlopen("libGLX.so.0", RTLD_NOW | RTLD_GLOBAL);
    }();
    return libGlx ? realDlsym(libGlx, name) : nullptr;
}

void* realX11Sym(const char* name) {
    static void* lib = [] {
        void* p = dlopen("libX11.so.6", RTLD_NOW | RTLD_NOLOAD);
        return p ? p : dlopen("libX11.so.6", RTLD_NOW | RTLD_GLOBAL);
    }();
    return lib ? realDlsym(lib, name) : nullptr;
}

void realWindowResize(wl_egl_window* win, int w, int h, int dx, int dy) {
    static void* lib = dlopen("libwayland-egl.so.1", RTLD_NOW | RTLD_GLOBAL);
    static auto fn = reinterpret_cast<decltype(&::wl_egl_window_resize)>(
        lib ? realDlsym(lib, "wl_egl_window_resize") : nullptr);
    if (fn) fn(win, w, h, dx, dy);
}

namespace {

std::mutex gLock;
// ไม่ delete ตอน exit โดยตั้งใจ: ลำดับ static destructor เทียบกับ driver ไม่แน่นอน
auto& gDisplays = *new std::unordered_map<EGLDisplay, wl_display*>;
auto& gEglSurfaces = *new std::unordered_map<EGLSurface, std::shared_ptr<Surface>>;
auto& gEglBypassRemap = *new std::unordered_map<EGLSurface, EGLSurface>;
auto& gEglReverseRemap = *new std::unordered_map<EGLSurface, EGLSurface>;

auto& gGlxWindows = *new std::unordered_map<GLXDrawable, Window>;
auto& gGlxSurfaces = *new std::unordered_map<GLXDrawable, std::shared_ptr<Surface>>;
auto& gGlxBypass = *new std::unordered_set<GLXDrawable>;

void rememberEglDisplay(EGLDisplay egl, void* native) {
    // แยก wl_display ออกจาก Display* ของ X11: ตัวแรกใน wl_proxy คือ interface pointer
    if (egl != EGL_NO_DISPLAY && native &&
        *static_cast<void**>(native) == static_cast<const void*>(&wl_display_interface)) {
        std::lock_guard lock(gLock);
        gDisplays[egl] = static_cast<wl_display*>(native);
    }
}

EGLSurface redirectEgl(EGLDisplay dpy, EGLConfig cfg, void* window, const EGLint* attribs) {
    std::lock_guard lock(gLock);
    auto it = gDisplays.find(dpy);
    if (it == gDisplays.end() || isDisabled()) return EGL_NO_SURFACE;
    auto s = createEglSurface(dpy, it->second, cfg, static_cast<wl_egl_window*>(window), attribs);
    if (!s) return EGL_NO_SURFACE;
    EGLSurface handle = s->egl;
    gEglSurfaces[handle] = std::move(s);
    return handle;
}

EGLSurface redirectEglPlatform(EGLDisplay dpy, EGLConfig cfg, void* window, const EGLAttrib* attribs) {
    EGLint ints[64];
    int n = 0;
    for (; attribs && attribs[n] != EGL_NONE && n < 62; n += 2) {
        ints[n] = EGLint(attribs[n]);
        ints[n + 1] = EGLint(attribs[n + 1]);
    }
    ints[n] = EGL_NONE;
    return redirectEgl(dpy, cfg, window, ints);
}

std::shared_ptr<Surface> findEgl(EGLSurface surf) {
    std::lock_guard lock(gLock);
    auto it = gEglSurfaces.find(surf);
    return it == gEglSurfaces.end() ? nullptr : it->second;
}

EGLSurface remapEgl(EGLSurface surf) {
    std::lock_guard lock(gLock);
    auto it = gEglBypassRemap.find(surf);
    return it == gEglBypassRemap.end() ? surf : it->second;
}

EGLSurface reverseRemapEgl(EGLSurface surf) {
    std::lock_guard lock(gLock);
    auto it = gEglReverseRemap.find(surf);
    return it == gEglReverseRemap.end() ? surf : it->second;
}

// fallback สำหรับ EGL เมื่อ context < 3.0 หรือขาด extension: คืน surface จริงให้ Wayland ทันที
void bypassEglSurface(EGLDisplay dpy, EGLSurface dummyHandle, EGLContext ctx) {
    std::shared_ptr<Surface> s;
    {
        std::lock_guard lock(gLock);
        auto it = gEglSurfaces.find(dummyHandle);
        if (it == gEglSurfaces.end()) return;
        s = it->second;
    }

    EGLSurface realSurf = REAL_EGL(eglCreateWindowSurface)(
        dpy, s->config, reinterpret_cast<EGLNativeWindowType>(s->gameWindow),
        s->attribs.empty() ? nullptr : s->attribs.data());
    if (realSurf == EGL_NO_SURFACE) return;

    EGLSurface curDraw = REAL_EGL(eglGetCurrentSurface)(EGL_DRAW);
    EGLSurface curRead = REAL_EGL(eglGetCurrentSurface)(EGL_READ);
    if (curDraw == dummyHandle || curRead == dummyHandle) {
        REAL_EGL(eglMakeCurrent)(dpy,
                                 curDraw == dummyHandle ? realSurf : curDraw,
                                 curRead == dummyHandle ? realSurf : curRead,
                                 ctx);
    }

    {
        std::lock_guard lock(gLock);
        gEglSurfaces.erase(dummyHandle);
        gEglBypassRemap[dummyHandle] = realSurf;
        gEglReverseRemap[realSurf] = dummyHandle;
    }
    GLVK_LOG("bypassed EGLSurface %p -> native %p", dummyHandle, realSurf);
}

bool bridgedEglSwap(EGLDisplay dpy, EGLSurface surf) {
    auto s = findEgl(surf);
    if (!s || s->display != dpy) return false;
    if (REAL_EGL(eglGetCurrentSurface)(EGL_DRAW) != surf) return false; // ให้ EGL จริงรายงาน error
    s->captureAndPresent();
    if (s->broken) {
        bypassEglSurface(dpy, surf, REAL_EGL(eglGetCurrentContext)());
        return false;
    }
    return true;
}

std::shared_ptr<Surface> getOrCreateGlxSurface(Display* dpy, GLXDrawable drawable, bool& shouldBypass) {
    shouldBypass = false;
    Window parentWin = 0;
    {
        std::lock_guard lock(gLock);
        if (gGlxBypass.count(drawable)) {
            shouldBypass = true;
            return nullptr;
        }
        auto it = gGlxSurfaces.find(drawable);
        if (it != gGlxSurfaces.end()) return it->second;
        auto wit = gGlxWindows.find(drawable);
        parentWin = (wit != gGlxWindows.end()) ? wit->second : static_cast<Window>(drawable);
    }

    auto s = createGlxSurface(dpy, drawable, parentWin);
    std::lock_guard lock(gLock);
    if (!s) {
        gGlxBypass.insert(drawable);
        shouldBypass = true;
        return nullptr;
    }
    // ตรวจอีกครั้งเผื่อ thread อื่นสร้างไปแล้วระหว่างที่เราสร้างอยู่
    auto it = gGlxSurfaces.find(drawable);
    if (it != gGlxSurfaces.end()) return it->second;
    gGlxSurfaces[drawable] = std::move(s);
    return gGlxSurfaces[drawable];
}

} // namespace
} // namespace glvk

using namespace glvk;

// ===================== EGL / Wayland Hooks =====================

GLVK_EXPORT EGLDisplay EGLAPIENTRY eglGetDisplay(EGLNativeDisplayType native) {
    EGLDisplay d = REAL_EGL(eglGetDisplay)(native);
    rememberEglDisplay(d, reinterpret_cast<void*>(native));
    return d;
}

GLVK_EXPORT EGLDisplay EGLAPIENTRY eglGetPlatformDisplay(EGLenum platform, void* native, const EGLAttrib* a) {
    EGLDisplay d = REAL_EGL(eglGetPlatformDisplay)(platform, native, a);
    if (platform == EGL_PLATFORM_WAYLAND_KHR) rememberEglDisplay(d, native);
    return d;
}

GLVK_EXPORT EGLDisplay EGLAPIENTRY eglGetPlatformDisplayEXT(EGLenum platform, void* native, const EGLint* a) {
    auto fn = eglGlProc<PFNEGLGETPLATFORMDISPLAYEXTPROC>("eglGetPlatformDisplayEXT");
    EGLDisplay d = fn ? fn(platform, native, a) : EGL_NO_DISPLAY;
    if (platform == EGL_PLATFORM_WAYLAND_KHR) rememberEglDisplay(d, native);
    return d;
}

GLVK_EXPORT EGLSurface EGLAPIENTRY eglCreateWindowSurface(EGLDisplay dpy, EGLConfig cfg,
                                                          EGLNativeWindowType win, const EGLint* a) {
    EGLSurface s = redirectEgl(dpy, cfg, reinterpret_cast<void*>(win), a);
    return s != EGL_NO_SURFACE ? s : REAL_EGL(eglCreateWindowSurface)(dpy, cfg, win, a);
}

GLVK_EXPORT EGLSurface EGLAPIENTRY eglCreatePlatformWindowSurface(EGLDisplay dpy, EGLConfig cfg,
                                                                  void* win, const EGLAttrib* a) {
    EGLSurface s = redirectEglPlatform(dpy, cfg, win, a);
    return s != EGL_NO_SURFACE ? s : REAL_EGL(eglCreatePlatformWindowSurface)(dpy, cfg, win, a);
}

GLVK_EXPORT EGLSurface EGLAPIENTRY eglCreatePlatformWindowSurfaceEXT(EGLDisplay dpy, EGLConfig cfg,
                                                                     void* win, const EGLint* a) {
    EGLSurface s = redirectEgl(dpy, cfg, win, a);
    if (s != EGL_NO_SURFACE) return s;
    auto fn = eglGlProc<PFNEGLCREATEPLATFORMWINDOWSURFACEEXTPROC>("eglCreatePlatformWindowSurfaceEXT");
    return fn ? fn(dpy, cfg, win, a) : EGL_NO_SURFACE;
}

GLVK_EXPORT EGLBoolean EGLAPIENTRY eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx) {
    EGLSurface realDraw = remapEgl(draw);
    EGLSurface realRead = remapEgl(read);
    EGLBoolean ok = REAL_EGL(eglMakeCurrent)(dpy, realDraw, realRead, ctx);
    if (!ok || ctx == EGL_NO_CONTEXT) return ok;

    auto s = findEgl(realDraw);
    if (s && s->display == dpy && !s->glChecked) {
        GlCaps caps = queryGlCaps(Backend::Egl);
        s->glChecked = true;
        if (!caps.supported || !s->initVulkan(caps)) {
            bypassEglSurface(dpy, realDraw, ctx);
        }
    }
    return ok;
}

GLVK_EXPORT EGLSurface EGLAPIENTRY eglGetCurrentSurface(EGLint readdraw) {
    return reverseRemapEgl(REAL_EGL(eglGetCurrentSurface)(readdraw));
}

GLVK_EXPORT EGLBoolean EGLAPIENTRY eglQuerySurface(EGLDisplay dpy, EGLSurface surf, EGLint attr, EGLint* val) {
    return REAL_EGL(eglQuerySurface)(dpy, remapEgl(surf), attr, val);
}

GLVK_EXPORT EGLBoolean EGLAPIENTRY eglSurfaceAttrib(EGLDisplay dpy, EGLSurface surf, EGLint attr, EGLint val) {
    return REAL_EGL(eglSurfaceAttrib)(dpy, remapEgl(surf), attr, val);
}

GLVK_EXPORT EGLBoolean EGLAPIENTRY eglSwapBuffers(EGLDisplay dpy, EGLSurface surf) {
    EGLSurface target = remapEgl(surf);
    return bridgedEglSwap(dpy, target) ? EGL_TRUE : REAL_EGL(eglSwapBuffers)(dpy, target);
}

static EGLBoolean swapDamage(const char* name, EGLDisplay dpy, EGLSurface surf, const EGLint* r, EGLint n) {
    EGLSurface target = remapEgl(surf);
    if (bridgedEglSwap(dpy, target)) return EGL_TRUE;
    auto fn = eglGlProc<PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC>(name);
    return fn ? fn(dpy, target, const_cast<EGLint*>(r), n) : REAL_EGL(eglSwapBuffers)(dpy, target);
}

GLVK_EXPORT EGLBoolean EGLAPIENTRY eglSwapBuffersWithDamageKHR(EGLDisplay d, EGLSurface s, const EGLint* r, EGLint n) {
    return swapDamage("eglSwapBuffersWithDamageKHR", d, s, r, n);
}

GLVK_EXPORT EGLBoolean EGLAPIENTRY eglSwapBuffersWithDamageEXT(EGLDisplay d, EGLSurface s, const EGLint* r, EGLint n) {
    return swapDamage("eglSwapBuffersWithDamageEXT", d, s, r, n);
}

GLVK_EXPORT EGLBoolean EGLAPIENTRY eglDestroySurface(EGLDisplay dpy, EGLSurface surf) {
    {
        std::lock_guard lock(gLock);
        auto it = gEglSurfaces.find(surf);
        if (it != gEglSurfaces.end() && it->second->display == dpy) {
            gEglSurfaces.erase(it); // ~Surface ทำลายทุกอย่างรวมถึง EGLSurface จริง
            return EGL_TRUE;
        }
        auto rit = gEglBypassRemap.find(surf);
        if (rit != gEglBypassRemap.end()) {
            EGLSurface realSurf = rit->second;
            gEglBypassRemap.erase(rit);
            gEglReverseRemap.erase(realSurf);
            return REAL_EGL(eglDestroySurface)(dpy, realSurf);
        }
    }
    return REAL_EGL(eglDestroySurface)(dpy, surf);
}

// ปรับ surface ลับพร้อมกับหน้าต่างของเกมทันที ก่อนเกมเริ่มวาดเฟรมขนาดใหม่
GLVK_EXPORT void wl_egl_window_resize(wl_egl_window* win, int w, int h, int dx, int dy) {
    const bool changed = win && (win->width != w || win->height != h);
    realWindowResize(win, w, h, dx, dy);
    if (!changed || w <= 0 || h <= 0) return;
    auto s = findEgl(REAL_EGL(eglGetCurrentSurface)(EGL_DRAW));
    if (s && s->gameWindow == win) s->resizeDummy(w, h);
}

GLVK_EXPORT EGLBoolean EGLAPIENTRY eglTerminate(EGLDisplay dpy) {
    {
        std::lock_guard lock(gLock);
        std::erase_if(gEglSurfaces, [&](auto& kv) { return kv.second->display == dpy; });
        gDisplays.erase(dpy);
    }
    return REAL_EGL(eglTerminate)(dpy);
}

// ===================== GLX / X11 Hooks =====================

GLVK_EXPORT GLXWindow glXCreateWindow(Display* dpy, GLXFBConfig config, Window win, const int* attribList) {
    GLXWindow ret = REAL_GLX(glXCreateWindow)(dpy, config, win, attribList);
    if (ret) {
        std::lock_guard lock(gLock);
        gGlxWindows[ret] = win;
    }
    return ret;
}

GLVK_EXPORT void glXDestroyWindow(Display* dpy, GLXWindow win) {
    {
        std::lock_guard lock(gLock);
        gGlxWindows.erase(win);
        gGlxSurfaces.erase(win);
        gGlxBypass.erase(win);
    }
    REAL_GLX(glXDestroyWindow)(dpy, win);
}

GLVK_EXPORT int XDestroyWindow(Display* dpy, Window w) {
    // ทำลาย VkBridge และ child window ก่อนที่ XDestroyWindow จะทำลาย parent
    std::shared_ptr<Surface> toDestroy;
    {
        std::lock_guard lock(gLock);
        for (auto it = gGlxSurfaces.begin(); it != gGlxSurfaces.end();) {
            if (it->second->xDisplay == dpy && it->second->xParent == w) {
                toDestroy = std::move(it->second);
                gGlxBypass.erase(it->first);
                it = gGlxSurfaces.erase(it);
                break;
            } else {
                ++it;
            }
        }
    }
    toDestroy.reset();
    return REAL_X11(XDestroyWindow)(dpy, w);
}

GLVK_EXPORT void glXSwapBuffers(Display* dpy, GLXDrawable drawable) {
    if (isDisabled() || !dpy || !drawable) {
        REAL_GLX(glXSwapBuffers)(dpy, drawable);
        return;
    }

    bool shouldBypass = false;
    auto s = getOrCreateGlxSurface(dpy, drawable, shouldBypass);
    if (shouldBypass || !s) {
        REAL_GLX(glXSwapBuffers)(dpy, drawable);
        return;
    }

    s->captureAndPresent();
    if (s->broken) {
        {
            std::lock_guard lock(gLock);
            gGlxSurfaces.erase(drawable);
            gGlxBypass.insert(drawable);
        }
        s.reset();
        REAL_GLX(glXSwapBuffers)(dpy, drawable);
        return;
    }
    // ข้าม real glXSwapBuffers เพื่อไม่ให้ X11 และ Vulkan แย่ง drawable กันจนกระพริบ
}

// ===================== Symbol Interception =====================

namespace {
void* findHook(const char* name) {
    if (!name) return nullptr;
    const bool isEgl = !std::strncmp(name, "egl", 3);
    const bool isWl = !isEgl && !std::strncmp(name, "wl_egl", 6);
    const bool isGlx = !isEgl && !isWl && !std::strncmp(name, "glX", 3);
    const bool isX11 = !isEgl && !isWl && !isGlx && !std::strcmp(name, "XDestroyWindow");
    if (!isEgl && !isWl && !isGlx && !isX11) return nullptr;

#define H(fn) if (!std::strcmp(name, #fn)) return reinterpret_cast<void*>(&::fn)
    if (isEgl) {
        H(eglGetDisplay); H(eglGetPlatformDisplay); H(eglGetPlatformDisplayEXT);
        H(eglCreateWindowSurface); H(eglCreatePlatformWindowSurface); H(eglCreatePlatformWindowSurfaceEXT);
        H(eglMakeCurrent); H(eglGetCurrentSurface); H(eglQuerySurface); H(eglSurfaceAttrib);
        H(eglSwapBuffers); H(eglSwapBuffersWithDamageKHR); H(eglSwapBuffersWithDamageEXT);
        H(eglDestroySurface); H(eglTerminate); H(eglGetProcAddress);
    } else if (isWl) {
        H(wl_egl_window_resize);
    } else if (isGlx) {
        H(glXSwapBuffers); H(glXGetProcAddress); H(glXGetProcAddressARB);
        H(glXCreateWindow); H(glXDestroyWindow);
    } else if (isX11) {
        H(XDestroyWindow);
    }
#undef H
    return nullptr;
}
} // namespace

GLVK_EXPORT __eglMustCastToProperFunctionPointerType EGLAPIENTRY eglGetProcAddress(const char* name) {
    auto p = REAL_EGL(eglGetProcAddress)(name);
    void* hook = findHook(name);
    return (hook && p) ? reinterpret_cast<__eglMustCastToProperFunctionPointerType>(hook) : p;
}

GLVK_EXPORT __GLXextFuncPtr glXGetProcAddress(const GLubyte* procName) {
    auto p = REAL_GLX(glXGetProcAddress)(procName);
    void* hook = findHook(reinterpret_cast<const char*>(procName));
    return (hook && p) ? reinterpret_cast<__GLXextFuncPtr>(hook) : p;
}

GLVK_EXPORT __GLXextFuncPtr glXGetProcAddressARB(const GLubyte* procName) {
    auto p = REAL_GLX(glXGetProcAddressARB)(procName);
    void* hook = findHook(reinterpret_cast<const char*>(procName));
    return (hook && p) ? reinterpret_cast<__GLXextFuncPtr>(hook) : p;
}

// SDL/GLFW/Wine โหลด libEGL / libGL ด้วย dlopen+dlsym จึงต้องดัก dlsym ด้วย
GLVK_EXPORT void* dlsym(void* handle, const char* name) noexcept {
    if (handle != RTLD_NEXT) {
        if (void* hook = findHook(name))
            if (realDlsym(handle, name)) return hook;
    }
    return realDlsym(handle, name); // tail call: รักษา semantics ของ RTLD_NEXT
}
