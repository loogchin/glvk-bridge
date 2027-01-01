#pragma once
#include <wayland-client.h>
#include <wayland-egl.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <cstdio>
#include <cstdlib>

#define GLVK_LOG(...) do { std::fprintf(stderr, "[glvk] " __VA_ARGS__); std::fputc('\n', stderr); } while (0)
#define GLVK_EXPORT extern "C" __attribute__((visibility("default")))

namespace glvk {

// dlsym ตัวจริง (ข้าม hook ของเราเอง)
void* realDlsym(void* handle, const char* name);
// ฟังก์ชัน EGL ตัวจริงจาก libEGL.so.1
void* realEglSym(const char* name);
// wl_egl_window_resize ตัวจริง (เรา hook ชื่อเดียวกันอยู่)
void realWindowResize(wl_egl_window*, int w, int h, int dx, int dy);

template <class F> F real(const char* name) { return reinterpret_cast<F>(realEglSym(name)); }
// resolve ครั้งเดียวต่อจุดเรียก ไม่ dlsym ซ้ำทุกเฟรม
#define REAL(fn) ([] { static const auto p_ = ::glvk::real<decltype(&::fn)>(#fn); return p_; }())

// ฟังก์ชัน GL / extension
template <class F> F glProc(const char* name) {
    return reinterpret_cast<F>(REAL(eglGetProcAddress)(name));
}

} // namespace glvk
