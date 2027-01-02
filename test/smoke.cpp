// smoke test: verifies xdg_toplevel, Y-flip pattern, resize, StateGuard, glGetError (GLES3 or Desktop GL)
#include <wayland-client.h>
#include <wayland-egl.h>
#include <EGL/egl.h>
#ifdef GLVK_SMOKE_DESKTOP_GL
#include <GL/gl.h>
#include <GL/glext.h>
#else
#include <GLES3/gl3.h>
#endif
#if GLVK_SMOKE_XDG
#include "xdg-shell-client-protocol.h"
#endif
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static wl_compositor* gComp = nullptr;
#if GLVK_SMOKE_XDG
static xdg_wm_base* gWm = nullptr;
static bool gConfigured = false;
static bool gClosed = false;
static int gPendingW = 0, gPendingH = 0;

static void wmPing(void*, xdg_wm_base* wm, uint32_t serial) {
    xdg_wm_base_pong(wm, serial);
}
static const xdg_wm_base_listener gWmListener = { wmPing };

static void xdgSurfConfigure(void*, xdg_surface* s, uint32_t serial) {
    xdg_surface_ack_configure(s, serial);
    gConfigured = true;
}
static const xdg_surface_listener gXdgSurfListener = { xdgSurfConfigure };

static void toplevelConfigure(void*, xdg_toplevel*, int32_t w, int32_t h, wl_array*) {
    if (w > 0 && h > 0) { gPendingW = w; gPendingH = h; }
}
static void toplevelClose(void*, xdg_toplevel*) { gClosed = true; }
static const xdg_toplevel_listener gToplevelListener = { toplevelConfigure, toplevelClose };
#endif

static void regAdd(void*, wl_registry* r, uint32_t n, const char* iface, uint32_t ver) {
    if (!std::strcmp(iface, "wl_compositor"))
        gComp = static_cast<wl_compositor*>(wl_registry_bind(r, n, &wl_compositor_interface, std::min(ver, 4u)));
#if GLVK_SMOKE_XDG
    else if (!std::strcmp(iface, "xdg_wm_base")) {
        gWm = static_cast<xdg_wm_base*>(wl_registry_bind(r, n, &xdg_wm_base_interface, 1));
        xdg_wm_base_add_listener(gWm, &gWmListener, nullptr);
    }
#endif
}
static void regRem(void*, wl_registry*, uint32_t) {}

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
#ifdef GLVK_SMOKE_DESKTOP_GL
    std::puts("[smoke] mode=DesktopGL");
#else
    std::puts("[smoke] mode=GLES3");
#endif
    int frames = GLVK_SMOKE_XDG ? 120 : 16;
    if (const char* env = std::getenv("SMOKE_FRAMES"))
        if (int v = std::atoi(env); v > 0) frames = v;

    wl_display* d = wl_display_connect(nullptr);
    if (!d) { std::puts("wl_display_connect failed"); return 1; }
    static const wl_registry_listener rl{regAdd, regRem};
    wl_registry* reg = wl_display_get_registry(d);
    wl_registry_add_listener(reg, &rl, nullptr);
    wl_display_roundtrip(d);
    wl_registry_destroy(reg);
    if (!gComp) { std::puts("missing wl_compositor"); return 1; }

    wl_surface* s = wl_compositor_create_surface(gComp);
#if GLVK_SMOKE_XDG
    xdg_surface* xs = nullptr;
    xdg_toplevel* xt = nullptr;
    if (gWm) {
        xs = xdg_wm_base_get_xdg_surface(gWm, s);
        xdg_surface_add_listener(xs, &gXdgSurfListener, nullptr);
        xt = xdg_surface_get_toplevel(xs);
        xdg_toplevel_add_listener(xt, &gToplevelListener, nullptr);
        xdg_toplevel_set_title(xt, "glvk_smoke");
        wl_surface_commit(s);
        while (!gConfigured && !gClosed)
            if (wl_display_dispatch(d) < 0) break;
    } else {
        std::puts("[smoke] warning: missing xdg_wm_base, running without role");
    }
#endif

    EGLDisplay e = eglGetDisplay(reinterpret_cast<EGLNativeDisplayType>(d));
    if (e == EGL_NO_DISPLAY || !eglInitialize(e, nullptr, nullptr)) {
        std::printf("eglInitialize failed: 0x%x\n", eglGetError());
        return 1;
    }

#ifdef GLVK_SMOKE_DESKTOP_GL
    if (!eglBindAPI(EGL_OPENGL_API)) { std::puts("eglBindAPI(GL) failed"); return 1; }
    EGLint ca[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE};
    EGLint xa[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE};
#else
    if (!eglBindAPI(EGL_OPENGL_ES_API)) { std::puts("eglBindAPI(GLES) failed"); return 1; }
    EGLint ca[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE};
    EGLint xa[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
#endif

    EGLConfig cfg = nullptr;
    EGLint n = 0;
    if (!eglChooseConfig(e, ca, &cfg, 1, &n) || n < 1) {
        std::printf("eglChooseConfig failed: 0x%x\n", eglGetError());
        return 1;
    }
    EGLContext ctx = eglCreateContext(e, cfg, EGL_NO_CONTEXT, xa);
    if (ctx == EGL_NO_CONTEXT) {
        std::printf("eglCreateContext failed: 0x%x\n", eglGetError());
        return 1;
    }

    int curW = 320, curH = 240;
    wl_egl_window* w = wl_egl_window_create(s, curW, curH);
    EGLSurface es = eglCreateWindowSurface(e, cfg, reinterpret_cast<EGLNativeWindowType>(w), nullptr);
    if (es == EGL_NO_SURFACE || !eglMakeCurrent(e, es, es, ctx)) {
        std::printf("surface/makeCurrent failed: 0x%x\n", eglGetError());
        return 1;
    }
    eglSwapInterval(e, 0);

#ifdef GLVK_SMOKE_DESKTOP_GL
    auto genFbos = reinterpret_cast<PFNGLGENFRAMEBUFFERSPROC>(eglGetProcAddress("glGenFramebuffers"));
    auto bindFbo = reinterpret_cast<PFNGLBINDFRAMEBUFFERPROC>(eglGetProcAddress("glBindFramebuffer"));
    auto delFbos = reinterpret_cast<PFNGLDELETEFRAMEBUFFERSPROC>(eglGetProcAddress("glDeleteFramebuffers"));
    auto readBuf = glReadBuffer;
#else
    auto genFbos = glGenFramebuffers;
    auto bindFbo = glBindFramebuffer;
    auto delFbos = glDeleteFramebuffers;
    auto readBuf = glReadBuffer;
#endif
    GLuint dummyFbo = 0, dummyTex = 0;
    genFbos(1, &dummyFbo);
    glGenTextures(1, &dummyTex);

    int stateMismatches = 0;
    int glErrors = 0;

    for (int i = 0; i < frames; ++i) {
#if GLVK_SMOKE_XDG
        wl_display_dispatch_pending(d);
        if (gClosed) break;
        if (gPendingW > 0 && gPendingH > 0 && (gPendingW != curW || gPendingH != curH)) {
            curW = gPendingW; curH = gPendingH;
            gPendingW = gPendingH = 0;
            wl_egl_window_resize(w, curW, curH, 0, 0);
        }
#endif
        if (i == frames / 2) {
            curW = 400; curH = 300;
            wl_egl_window_resize(w, curW, curH, 0, 0);
            std::printf("[smoke] resized to %dx%d at frame %d\n", curW, curH, i);
        }

        // Draw asymmetric pattern to verify Y-flip and resize dimensions:
        // GL origin (0,0) = bottom-left (red); top-left (green); bottom-right (blue)
        bindFbo(GL_FRAMEBUFFER, 0);
        glDisable(GL_SCISSOR_TEST);
        glViewport(0, 0, curW, curH);
        glClearColor(0.12f, 0.12f, 0.16f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, curW / 2, curH / 2);
        glClearColor(0.90f, 0.15f, 0.15f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        glScissor(0, curH / 2, curW / 2, curH / 2);
        glClearColor(0.15f, 0.85f, 0.25f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        glScissor(curW / 2, 0, curW / 2, curH / 2);
        glClearColor(0.15f, 0.35f, 0.95f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        const int barX = (i * 7) % std::max(curW - 16, 1);
        glScissor(barX, 0, 16, curH);
        glClearColor(0.95f, 0.95f, 0.95f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        // Set tricky GL state before swap to test StateGuard restoration
        bindFbo(GL_READ_FRAMEBUFFER, 0);
        readBuf(GL_BACK);
        bindFbo(GL_DRAW_FRAMEBUFFER, dummyFbo);
        glBindTexture(GL_TEXTURE_2D, dummyTex);
        glEnable(GL_SCISSOR_TEST);
#ifdef GLVK_SMOKE_DESKTOP_GL
        glEnable(GL_FRAMEBUFFER_SRGB);
#endif
        EGLBoolean swapped = eglSwapBuffers(e, es);
        wl_display_flush(d);

        GLint gotDraw = -1, gotRead = -1, gotTex = -1, gotReadBuf = -1;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &gotDraw);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &gotRead);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &gotTex);
        glGetIntegerv(GL_READ_BUFFER, &gotReadBuf);
        GLboolean gotScissor = glIsEnabled(GL_SCISSOR_TEST);
#ifdef GLVK_SMOKE_DESKTOP_GL
        GLboolean gotSrgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
#endif
        bool badState = (gotDraw != GLint(dummyFbo)) || (gotRead != 0) ||
                        (gotTex != GLint(dummyTex)) || (gotScissor != GL_TRUE) ||
                        (gotReadBuf != GL_BACK);
#ifdef GLVK_SMOKE_DESKTOP_GL
        badState |= (gotSrgb != GL_TRUE);
#endif
        if (badState) {
            ++stateMismatches;
            if (stateMismatches <= 3)
                std::printf("[smoke] STATE MISMATCH frame=%d draw=%d read=%d tex=%d scissor=%d readBuf=0x%x\n",
                            i, gotDraw, gotRead, gotTex, int(gotScissor), gotReadBuf);
        }

        GLenum err = glGetError();
        if (err != GL_NO_ERROR) {
            ++glErrors;
            if (glErrors <= 5) std::printf("[smoke] GL ERROR frame=%d err=0x%x\n", i, err);
        }
        if (i == 0 || i == frames / 2 || i == frames - 1)
            std::printf("[smoke] frame %d/%d (%dx%d) swap=%d glerr=0x%x\n", i, frames, curW, curH, swapped, err);
    }

    delFbos(1, &dummyFbo);
    glDeleteTextures(1, &dummyTex);
    eglMakeCurrent(e, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(e, ctx);
    eglDestroySurface(e, es);
    eglTerminate(e);
    wl_egl_window_destroy(w);
#if GLVK_SMOKE_XDG
    if (xt) xdg_toplevel_destroy(xt);
    if (xs) xdg_surface_destroy(xs);
    if (gWm) xdg_wm_base_destroy(gWm);
#endif
    wl_surface_destroy(s);
    wl_display_disconnect(d);

    std::printf("done (state_mismatches=%d gl_errors=%d)\n", stateMismatches, glErrors);
    return (stateMismatches == 0 && glErrors == 0) ? 0 : 2;
}
