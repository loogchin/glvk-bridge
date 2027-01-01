#include "bridge.hpp"
#include <wayland-egl-backend.h>
#include <dlfcn.h>
#include <cstring>
#include <mutex>
#include <unordered_map>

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
auto& gSurfaces = *new std::unordered_map<EGLSurface, std::shared_ptr<Surface>>;

void remember(EGLDisplay egl, void* native) {
    // แยก wl_display ออกจาก Display* ของ X11: ตัวแรกใน wl_proxy คือ interface pointer
    if (egl != EGL_NO_DISPLAY && native &&
        *static_cast<void**>(native) == static_cast<const void*>(&wl_display_interface)) {
        std::lock_guard lock(gLock);
        gDisplays[egl] = static_cast<wl_display*>(native);
    }
}

EGLSurface redirect(EGLDisplay dpy, EGLConfig cfg, void* window, const EGLint* attribs) {
    std::lock_guard lock(gLock);
    auto it = gDisplays.find(dpy);
    if (it == gDisplays.end() || std::getenv("GLVK_DISABLE")) return EGL_NO_SURFACE;
    auto s = createSurface(dpy, it->second, cfg, static_cast<wl_egl_window*>(window), attribs);
    if (!s) return EGL_NO_SURFACE;
    EGLSurface handle = s->egl;
    gSurfaces[handle] = std::move(s);
    return handle;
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

// shared_ptr ทำให้ surface ยังอยู่จนจบงาน แม้ thread อื่นสั่ง destroy
std::shared_ptr<Surface> find(EGLSurface surf) {
    std::lock_guard lock(gLock);
    auto it = gSurfaces.find(surf);
    return it == gSurfaces.end() ? nullptr : it->second;
}

// คืน true ถ้าเป็น surface ที่เราจัดการ (และ present แล้ว)
bool bridgedSwap(EGLDisplay dpy, EGLSurface surf) {
    auto s = find(surf);
    if (!s || s->display != dpy) return false;
    if (REAL(eglGetCurrentSurface)(EGL_DRAW) != surf) return false; // ให้ EGL จริงรายงาน error
    s->captureAndPresent();
    return true;
}

} // namespace
} // namespace glvk

using namespace glvk;

GLVK_EXPORT EGLDisplay EGLAPIENTRY eglGetDisplay(EGLNativeDisplayType native) {
    EGLDisplay d = REAL(eglGetDisplay)(native);
    remember(d, reinterpret_cast<void*>(native));
    return d;
}

GLVK_EXPORT EGLDisplay EGLAPIENTRY eglGetPlatformDisplay(EGLenum platform, void* native, const EGLAttrib* a) {
    EGLDisplay d = REAL(eglGetPlatformDisplay)(platform, native, a);
    if (platform == EGL_PLATFORM_WAYLAND_KHR) remember(d, native);
    return d;
}

GLVK_EXPORT EGLDisplay EGLAPIENTRY eglGetPlatformDisplayEXT(EGLenum platform, void* native, const EGLint* a) {
    auto fn = glProc<PFNEGLGETPLATFORMDISPLAYEXTPROC>("eglGetPlatformDisplayEXT");
    EGLDisplay d = fn ? fn(platform, native, a) : EGL_NO_DISPLAY;
    if (platform == EGL_PLATFORM_WAYLAND_KHR) remember(d, native);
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
    {
        std::lock_guard lock(gLock);
        auto it = gSurfaces.find(surf);
        if (it != gSurfaces.end() && it->second->display == dpy) {
            gSurfaces.erase(it); // ~Surface ทำลายทุกอย่างรวมถึง EGLSurface จริง
            return EGL_TRUE;
        }
    }
    return REAL(eglDestroySurface)(dpy, surf);
}

// ปรับ surface ลับพร้อมกับหน้าต่างของเกมทันที ก่อนเกมเริ่มวาดเฟรมขนาดใหม่
GLVK_EXPORT void wl_egl_window_resize(wl_egl_window* win, int w, int h, int dx, int dy) {
    const bool changed = win && (win->width != w || win->height != h);
    realWindowResize(win, w, h, dx, dy);
    if (!changed || w <= 0 || h <= 0) return;
    // เฉพาะ surface ที่ current บน thread นี้ กรณีอื่น captureAndPresent จัดการเอง
    auto s = find(REAL(eglGetCurrentSurface)(EGL_DRAW));
    if (s && s->gameWindow == win) s->resizeDummy(w, h);
}

GLVK_EXPORT EGLBoolean EGLAPIENTRY eglTerminate(EGLDisplay dpy) {
    {
        std::lock_guard lock(gLock);
        std::erase_if(gSurfaces, [&](auto& kv) { return kv.second->display == dpy; });
        gDisplays.erase(dpy);
    }
    return REAL(eglTerminate)(dpy);
}

namespace {
void* findHook(const char* name) {
    if (!name || (std::strncmp(name, "egl", 3) && std::strncmp(name, "wl_egl", 6))) return nullptr;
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
    // ไม่ hook extension ที่ driver ไม่มี
    return (hook && p) ? reinterpret_cast<__eglMustCastToProperFunctionPointerType>(hook) : p;
}

// SDL/GLFW โหลด libEGL ด้วย dlopen+dlsym จึงต้องดัก dlsym ด้วย
GLVK_EXPORT void* dlsym(void* handle, const char* name) noexcept {
    if (void* hook = findHook(name))
        if (realDlsym(handle, name)) return hook;
    return realDlsym(handle, name); // tail call: รักษา semantics ของ RTLD_NEXT
}
