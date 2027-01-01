// smoke test: สร้าง EGL window บน wl_surface แล้ว swap 8 เฟรม
#include <wayland-client.h>
#include <wayland-egl.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <cstdio>
#include <cstring>
static wl_compositor* comp;
static void add(void*, wl_registry* r, uint32_t n, const char* i, uint32_t) {
    if (!std::strcmp(i, "wl_compositor")) comp = (wl_compositor*)wl_registry_bind(r, n, &wl_compositor_interface, 4);
}
static void rem(void*, wl_registry*, uint32_t) {}
int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    wl_display* d = wl_display_connect(nullptr);
    if (!d) return 1;
    static const wl_registry_listener l{add, rem};
    wl_registry_add_listener(wl_display_get_registry(d), &l, nullptr);
    wl_display_roundtrip(d);
    wl_surface* s = wl_compositor_create_surface(comp);
    EGLDisplay e = eglGetDisplay((EGLNativeDisplayType)d);
    eglInitialize(e, nullptr, nullptr);
    EGLint ca[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE};
    EGLConfig c; EGLint n; eglChooseConfig(e, ca, &c, 1, &n);
    EGLint xa[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLContext ctx = eglCreateContext(e, c, EGL_NO_CONTEXT, xa);
    wl_egl_window* w = wl_egl_window_create(s, 320, 240);
    EGLSurface es = eglCreateWindowSurface(e, c, (EGLNativeWindowType)w, nullptr);
    eglMakeCurrent(e, es, es, ctx);
    eglSwapInterval(e, 0); // surface ไม่มี role จึงไม่มี frame callback
    for (int i = 0; i < 8; ++i) {
        if (i == 4) wl_egl_window_resize(w, 400, 300, 0, 0);
        glClearColor(i / 8.f, 0.3f, 0.5f, 1); glClear(GL_COLOR_BUFFER_BIT);
        std::printf("frame %d swap=%d glerr=0x%x\n", i, eglSwapBuffers(e, es), glGetError());
    }
    eglDestroySurface(e, es); eglTerminate(e);
    wl_egl_window_destroy(w); wl_surface_destroy(s); wl_display_disconnect(d);
    puts("done");
}
