#include "bridge.hpp"
#include "glx_bridge.hpp"
#include <wayland-egl-backend.h>
#include <dlfcn.h>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace glvk {

void* realDlsym(void* handle, const char* name) {
    using Fn = void* (*)(void*, const char*);
    static Fn fn = [] {
        void* p = dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34");
        if (!p) p = dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");
        return reinterpret_cast<Fn>(p);
    }();
    return fn(handle, name);
}

void* realEglSym(const char* name) {
    static void* lib = dlopen("libEGL.so.1", RTLD_NOW | RTLD_GLOBAL);
    return lib ? realDlsym(lib, name) : nullptr;
}

void* realX11Sym(const char* name) {
    static void* lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_GLOBAL);
    return lib ? realDlsym(lib, name) : nullptr;
}

void* realGlxSym(const char* name) {
    static void* libGlx = dlopen("libGLX.so.0", RTLD_NOW | RTLD_GLOBAL);
    if (libGlx)
        if (void* p = realDlsym(libGlx, name)) return p;
    static void* libGl = dlopen("libGL.so.1", RTLD_NOW | RTLD_GLOBAL);
    return libGl ? realDlsym(libGl, name) : nullptr;
}

void realWindowResize(wl_egl_window* win, int w, int h, int dx, int dy) {
    static void* lib = dlopen("libwayland-egl.so.1", RTLD_NOW | RTLD_GLOBAL);
    static auto fn = reinterpret_cast<decltype(&::wl_egl_window_resize)>(
        lib ? realDlsym(lib, "wl_egl_window_resize") : nullptr);
    if (fn) fn(win, w, h, dx, dy);
}

namespace {

std::mutex gLock;
auto& gDisplays = *new std::unordered_map<EGLDisplay, wl_display*>;
auto& gX11Displays = *new std::unordered_map<EGLDisplay, _XDisplay*>;
auto& gSurfaces = *new std::unordered_map<EGLSurface, std::shared_ptr<Surface>>;

bool isDisabled() { return envFlag("GLVK_DISABLE", false); }
bool x11Disabled() { return isDisabled() || envFlag("GLVK_NO_X11", false); }

void remember(EGLDisplay egl, void* native, EGLenum platform = 0) {
    if (egl == EGL_NO_DISPLAY || !native) return;
    if (platform == EGL_PLATFORM_WAYLAND_KHR ||
        (platform == 0 && *static_cast<void**>(native) == static_cast<const void*>(&wl_display_interface))) {
        std::lock_guard lock(gLock);
        gDisplays[egl] = static_cast<wl_display*>(native);
        return;
    }
#ifdef GLVK_ENABLE_X11
    if (platform == EGL_PLATFORM_X11_KHR ||
        (platform == 0 && *static_cast<void**>(native) != static_cast<const void*>(&wl_display_interface))) {
        std::lock_guard lock(gLock);
        gX11Displays[egl] = static_cast<_XDisplay*>(native);
    }
#endif
}

EGLSurface redirect(EGLDisplay dpy, EGLConfig cfg, void* window, const EGLint* attribs) {
    std::lock_guard lock(gLock);
    if (isDisabled()) return EGL_NO_SURFACE;
    if (auto it = gDisplays.find(dpy); it != gDisplays.end()) {
        auto s = createSurface(dpy, it->second, cfg, static_cast<wl_egl_window*>(window), attribs);
        if (!s) return EGL_NO_SURFACE;
        EGLSurface handle = s->egl;
        gSurfaces[handle] = std::move(s);
        return handle;
    }
#ifdef GLVK_ENABLE_X11
    if (!x11Disabled()) {
        if (auto it = gX11Displays.find(dpy); it != gX11Displays.end()) {
            auto s = createSurfaceX11(dpy, it->second, cfg, reinterpret_cast<unsigned long>(window), attribs);
            if (!s) return EGL_NO_SURFACE;
            EGLSurface handle = s->egl;
            gSurfaces[handle] = std::move(s);
            return handle;
        }
    }
#endif
    return EGL_NO_SURFACE;
}

EGLSurface redirectPlatform(EGLDisplay dpy, EGLConfig cfg, void* window, const EGLAttrib* attribs) {
    EGLint ints[64];
    int n = 0;
    for (; attribs && attribs[n] != EGL_NONE && n < 62; n += 2) {
        ints[n] = EGLint(attribs[n]);
        ints[n + 1] = EGLint(attribs[n + 1]);
    }
    ints[n] = EGL_NONE;
    return redirect(dpy, cfg, window, ints);
}

std::shared_ptr<Surface> find(EGLSurface surf) {
    std::lock_guard lock(gLock);
    auto it = gSurfaces.find(surf);
    return it == gSurfaces.end() ? nullptr : it->second;
}

bool bridgedSwap(EGLDisplay dpy, EGLSurface surf) {
    auto s = find(surf);
    if (!s || s->display != dpy) return false;
    if (REAL(eglGetCurrentSurface)(EGL_DRAW) != surf) return false;
    s->captureAndPresent();
    return true;
}

} // namespace
} // namespace glvk

using namespace glvk;

GLVK_EXPORT EGLDisplay EGLAPIENTRY eglGetDisplay(EGLNativeDisplayType native) {
    EGLDisplay d = REAL(eglGetDisplay)(native);
    remember(d, reinterpret_cast<void*>(native), 0);
    return d;
}

GLVK_EXPORT EGLDisplay EGLAPIENTRY eglGetPlatformDisplay(EGLenum platform, void* native, const EGLAttrib* a) {
    EGLDisplay d = REAL(eglGetPlatformDisplay)(platform, native, a);
    if (platform == EGL_PLATFORM_WAYLAND_KHR || platform == EGL_PLATFORM_X11_KHR)
        remember(d, native, platform);
    return d;
}

GLVK_EXPORT EGLDisplay EGLAPIENTRY eglGetPlatformDisplayEXT(EGLenum platform, void* native, const EGLint* a) {
    auto fn = glProc<PFNEGLGETPLATFORMDISPLAYEXTPROC>("eglGetPlatformDisplayEXT");
    EGLDisplay d = fn ? fn(platform, native, a) : EGL_NO_DISPLAY;
    if (platform == EGL_PLATFORM_WAYLAND_KHR || platform == EGL_PLATFORM_X11_KHR)
        remember(d, native, platform);
    return d;
}

GLVK_EXPORT EGLSurface EGLAPIENTRY eglCreateWindowSurface(EGLDisplay dpy, EGLConfig cfg,
                                                          EGLNativeWindowType win, const EGLint* a) {
    EGLSurface s = redirect(dpy, cfg, reinterpret_cast<void*>(win), a);
    return s != EGL_NO_SURFACE ? s : REAL(eglCreateWindowSurface)(dpy, cfg, win, a);
}

GLVK_EXPORT EGLSurface EGLAPIENTRY eglCreatePlatformWindowSurface(EGLDisplay dpy, EGLConfig cfg,
                                                                  void* win, const EGLAttrib* a) {
    EGLSurface s = redirectPlatform(dpy, cfg, win, a);
    return s != EGL_NO_SURFACE ? s : REAL(eglCreatePlatformWindowSurface)(dpy, cfg, win, a);
}

GLVK_EXPORT EGLSurface EGLAPIENTRY eglCreatePlatformWindowSurfaceEXT(EGLDisplay dpy, EGLConfig cfg,
                                                                     void* win, const EGLint* a) {
    EGLSurface s = redirect(dpy, cfg, win, a);
    if (s != EGL_NO_SURFACE) return s;
    auto fn = glProc<PFNEGLCREATEPLATFORMWINDOWSURFACEEXTPROC>("eglCreatePlatformWindowSurfaceEXT");
    return fn ? fn(dpy, cfg, win, a) : EGL_NO_SURFACE;
}

GLVK_EXPORT EGLBoolean EGLAPIENTRY eglSwapBuffers(EGLDisplay dpy, EGLSurface surf) {
    return bridgedSwap(dpy, surf) ? EGL_TRUE : REAL(eglSwapBuffers)(dpy, surf);
}

static EGLBoolean swapDamage(const char* name, EGLDisplay dpy, EGLSurface surf, const EGLint* r, EGLint n) {
    if (bridgedSwap(dpy, surf)) return EGL_TRUE;
    auto fn = glProc<PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC>(name);
    return fn ? fn(dpy, surf, const_cast<EGLint*>(r), n) : REAL(eglSwapBuffers)(dpy, surf);
}

GLVK_EXPORT EGLBoolean EGLAPIENTRY eglSwapBuffersWithDamageKHR(EGLDisplay d, EGLSurface s, const EGLint* r, EGLint n) {
    return swapDamage("eglSwapBuffersWithDamageKHR", d, s, r, n);
}
GLVK_EXPORT EGLBoolean EGLAPIENTRY eglSwapBuffersWithDamageEXT(EGLDisplay d, EGLSurface s, const EGLint* r, EGLint n) {
    return swapDamage("eglSwapBuffersWithDamageEXT", d, s, r, n);
}

GLVK_EXPORT EGLBoolean EGLAPIENTRY eglDestroySurface(EGLDisplay dpy, EGLSurface surf) {
    std::shared_ptr<Surface> dead;
    {
        std::lock_guard lock(gLock);
        auto it = gSurfaces.find(surf);
        if (it != gSurfaces.end() && it->second->display == dpy) {
            dead = std::move(it->second);
            gSurfaces.erase(it);
        }
    }
    if (dead) return EGL_TRUE;
    return REAL(eglDestroySurface)(dpy, surf);
}

GLVK_EXPORT void wl_egl_window_resize(wl_egl_window* win, int w, int h, int dx, int dy) {
    const bool changed = win && (win->width != w || win->height != h);
    realWindowResize(win, w, h, dx, dy);
    if (!changed || w <= 0 || h <= 0) return;
    auto s = find(REAL(eglGetCurrentSurface)(EGL_DRAW));
    if (s && !s->isX11 && s->gameWindow == win) s->resizeDummy(w, h);
}

GLVK_EXPORT EGLBoolean EGLAPIENTRY eglTerminate(EGLDisplay dpy) {
    std::vector<std::shared_ptr<Surface>> dead;
    {
        std::lock_guard lock(gLock);
        for (auto it = gSurfaces.begin(); it != gSurfaces.end(); ) {
            if (it->second->display == dpy) {
                dead.push_back(std::move(it->second));
                it = gSurfaces.erase(it);
            } else {
                ++it;
            }
        }
        gDisplays.erase(dpy);
        gX11Displays.erase(dpy);
    }
    dead.clear();
    return REAL(eglTerminate)(dpy);
}

namespace {
void* findHook(const char* name) {
    if (!name) return nullptr;
#ifdef GLVK_ENABLE_X11
    if (void* p = findGlxHook(name)) return p;
#endif
    if (std::strncmp(name, "egl", 3) && std::strncmp(name, "wl_egl", 6)) return nullptr;
#define H(fn) if (!std::strcmp(name, #fn)) return reinterpret_cast<void*>(&::fn)
    H(eglGetDisplay); H(eglGetPlatformDisplay); H(eglGetPlatformDisplayEXT);
    H(eglCreateWindowSurface); H(eglCreatePlatformWindowSurface); H(eglCreatePlatformWindowSurfaceEXT);
    H(eglSwapBuffers); H(eglSwapBuffersWithDamageKHR); H(eglSwapBuffersWithDamageEXT);
    H(eglDestroySurface); H(eglTerminate); H(eglGetProcAddress);
    H(wl_egl_window_resize);
#undef H
    return nullptr;
}
} // namespace

GLVK_EXPORT __eglMustCastToProperFunctionPointerType EGLAPIENTRY eglGetProcAddress(const char* name) {
    auto p = REAL(eglGetProcAddress)(name);
    void* hook = findHook(name);
    return (hook && p) ? reinterpret_cast<__eglMustCastToProperFunctionPointerType>(hook) : p;
}

GLVK_EXPORT void* dlsym(void* handle, const char* name) noexcept {
    if (void* hook = findHook(name))
        if (realDlsym(handle, name)) return hook;
    return realDlsym(handle, name);
}
