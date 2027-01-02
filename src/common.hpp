#pragma once
#include <wayland-client.h>
#include <wayland-egl.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define GLVK_LOG(...) do { std::fprintf(stderr, "[glvk] " __VA_ARGS__); std::fputc('\n', stderr); } while (0)
#define GLVK_EXPORT extern "C" __attribute__((visibility("default")))

namespace glvk {

// Real dlsym (bypasses our hook)
void* realDlsym(void* handle, const char* name);
// Symbol lookup in the underlying libraries
void* realEglSym(const char* name);
void* realX11Sym(const char* name);
void* realGlxSym(const char* name);
// Real wl_egl_window_resize (we interpose the same symbol name)
void realWindowResize(wl_egl_window*, int w, int h, int dx, int dy);

inline bool envFlag(const char* name, bool def) {
    const char* e = std::getenv(name);
    if (!e || !e[0]) return def;
    return std::strcmp(e, "0") != 0;
}

template <class F> F real(const char* name) { return reinterpret_cast<F>(realEglSym(name)); }
// Resolve once per call site instead of calling dlsym every frame
#define REAL(fn) ([] { static const auto p_ = ::glvk::real<decltype(&::fn)>(#fn); return p_; }())

// GL / EGL extension entry point
template <class F> F glProc(const char* name) {
    return reinterpret_cast<F>(REAL(eglGetProcAddress)(name));
}

} // namespace glvk
