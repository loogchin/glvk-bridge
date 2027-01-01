#pragma once
#include <wayland-client.h>
#include <wayland-egl.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <X11/Xlib.h>
#include <GL/glx.h>
#include <GL/glxext.h>
#include <dlfcn.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define GLVK_LOG(...) do { std::fprintf(stderr, "[glvk] " __VA_ARGS__); std::fputc('\n', stderr); } while (0)
#define GLVK_EXPORT extern "C" __attribute__((visibility("default")))

namespace glvk {

// dlsym ตัวจริง (ข้าม hook ของเราเอง)
void* realDlsym(void* handle, const char* name);
// ฟังก์ชัน EGL ตัวจริงจาก libEGL.so.1
void* realEglSym(const char* name);
// ฟังก์ชัน GLX ตัวจริงจาก libGL.so.1 / libGLX.so.0
void* realGlxSym(const char* name);
// ฟังก์ชัน X11 ตัวจริงจาก libX11.so.6
void* realX11Sym(const char* name);
// wl_egl_window_resize ตัวจริง (เรา hook ชื่อเดียวกันอยู่)
void realWindowResize(wl_egl_window*, int w, int h, int dx, int dy);

template <class F> F realEgl(const char* name) { return reinterpret_cast<F>(realEglSym(name)); }
template <class F> F realGlx(const char* name) { return reinterpret_cast<F>(realGlxSym(name)); }
template <class F> F realX11(const char* name) { return reinterpret_cast<F>(realX11Sym(name)); }

// resolve ครั้งเดียวต่อจุดเรียก ไม่ dlsym ซ้ำทุกเฟรม
#define REAL_EGL(fn) ([] { static const auto p_ = ::glvk::realEgl<decltype(&::fn)>(#fn); return p_; }())
#define REAL_GLX(fn) ([] { static const auto p_ = ::glvk::realGlx<decltype(&::fn)>(#fn); return p_; }())
#define REAL_X11(fn) ([] { static const auto p_ = ::glvk::realX11<decltype(&::fn)>(#fn); return p_; }())

// resolve GL / extension ผ่าน EGL หรือ GLX
template <class F> F eglGlProc(const char* name) {
    auto fn = REAL_EGL(eglGetProcAddress);
    void* p = fn ? reinterpret_cast<void*>(fn(name)) : nullptr;
    if (!p) p = realDlsym(RTLD_DEFAULT, name);
    return reinterpret_cast<F>(p);
}

template <class F> F glxGlProc(const char* name) {
    auto fn = REAL_GLX(glXGetProcAddressARB);
    void* p = fn ? reinterpret_cast<void*>(fn(reinterpret_cast<const GLubyte*>(name))) : nullptr;
    if (!p) p = realDlsym(RTLD_DEFAULT, name);
    return reinterpret_cast<F>(p);
}

inline bool isDisabled() {
    const char* d = std::getenv("GLVK_DISABLE");
    return d && *d && std::strcmp(d, "0") != 0;
}

} // namespace glvk