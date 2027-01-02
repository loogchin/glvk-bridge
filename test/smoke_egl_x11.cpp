// smoke test: EGL on X11/XWayland (EGL_PLATFORM_X11_KHR, dma-buf, Y-flip, resize, StateGuard, glGetError)
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    int frames = 120;
    if (const char* env = std::getenv("SMOKE_FRAMES"))
        if (int v = std::atoi(env); v > 0) frames = v;

    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy) { std::puts("[smoke_egl_x11] XOpenDisplay failed"); return 1; }

    EGLDisplay e = eglGetPlatformDisplay(EGL_PLATFORM_X11_KHR, dpy, nullptr);
    if (e == EGL_NO_DISPLAY || !eglInitialize(e, nullptr, nullptr)) {
        std::printf("[smoke_egl_x11] eglInitialize failed: 0x%x\n", eglGetError());
        return 1;
    }
    if (!eglBindAPI(EGL_OPENGL_API)) {
        std::puts("[smoke_egl_x11] eglBindAPI(GL) failed");
        return 1;
    }

    const EGLint ca[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    EGLConfig cfg = nullptr;
    EGLint ncfg = 0;
    if (!eglChooseConfig(e, ca, &cfg, 1, &ncfg) || ncfg < 1) {
        std::printf("[smoke_egl_x11] eglChooseConfig failed: 0x%x\n", eglGetError());
        return 1;
    }
    EGLint vid = 0;
    if (!eglGetConfigAttrib(e, cfg, EGL_NATIVE_VISUAL_ID, &vid)) {
        std::puts("[smoke_egl_x11] eglGetConfigAttrib(EGL_NATIVE_VISUAL_ID) failed");
        return 1;
    }
    XVisualInfo tmpl{}; tmpl.visualid = VisualID(vid);
    int nvi = 0;
    XVisualInfo* vi = XGetVisualInfo(dpy, VisualIDMask, &tmpl, &nvi);
    if (!vi || nvi < 1) { std::puts("[smoke_egl_x11] no matching XVisualInfo"); return 1; }

    Window root = RootWindow(dpy, vi->screen);
    Colormap cm = XCreateColormap(dpy, root, vi->visual, AllocNone);
    XSetWindowAttributes swa{};
    swa.colormap = cm;
    swa.event_mask = StructureNotifyMask;

    int curW = 320, curH = 240;
    Window win = XCreateWindow(dpy, root, 0, 0, curW, curH, 0, vi->depth,
                               InputOutput, vi->visual, CWColormap | CWEventMask, &swa);
    XFree(vi);
    XStoreName(dpy, win, "glvk_smoke_egl_x11");
    XMapWindow(dpy, win);
    XSync(dpy, False);

    const EGLint xa[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE};
    EGLContext ctx = eglCreateContext(e, cfg, EGL_NO_CONTEXT, xa);
    EGLSurface es = eglCreateWindowSurface(e, cfg, reinterpret_cast<EGLNativeWindowType>(win), nullptr);
    if (ctx == EGL_NO_CONTEXT || es == EGL_NO_SURFACE || !eglMakeCurrent(e, es, es, ctx)) {
        std::printf("[smoke_egl_x11] context/surface/makeCurrent failed: 0x%x\n", eglGetError());
        return 1;
    }
    eglSwapInterval(e, 0);

    auto genFbos = reinterpret_cast<PFNGLGENFRAMEBUFFERSPROC>(eglGetProcAddress("glGenFramebuffers"));
    auto bindFbo = reinterpret_cast<PFNGLBINDFRAMEBUFFERPROC>(eglGetProcAddress("glBindFramebuffer"));
    auto delFbos = reinterpret_cast<PFNGLDELETEFRAMEBUFFERSPROC>(eglGetProcAddress("glDeleteFramebuffers"));
    GLuint dummyFbo = 0, dummyTex = 0;
    genFbos(1, &dummyFbo);
    glGenTextures(1, &dummyTex);

    int stateMismatches = 0, glErrors = 0;
    for (int i = 0; i < frames; ++i) {
        while (XPending(dpy) > 0) {
            XEvent ev; XNextEvent(dpy, &ev);
            if (ev.type == ConfigureNotify && ev.xconfigure.width > 0 && ev.xconfigure.height > 0) {
                curW = ev.xconfigure.width; curH = ev.xconfigure.height;
            }
        }
        if (i == frames / 2) {
            curW = 400; curH = 300;
            XResizeWindow(dpy, win, curW, curH);
            XSync(dpy, False);
            std::printf("[smoke_egl_x11] resized to %dx%d at frame %d\n", curW, curH, i);
        }

        bindFbo(GL_FRAMEBUFFER, 0);
        glDisable(GL_SCISSOR_TEST);
        glViewport(0, 0, curW, curH);
        glClearColor(0.12f, 0.12f, 0.16f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, curW / 2, curH / 2); glClearColor(0.90f, 0.15f, 0.15f, 1.0f); glClear(GL_COLOR_BUFFER_BIT);
        glScissor(0, curH / 2, curW / 2, curH / 2); glClearColor(0.15f, 0.85f, 0.25f, 1.0f); glClear(GL_COLOR_BUFFER_BIT);
        glScissor(curW / 2, 0, curW / 2, curH / 2); glClearColor(0.15f, 0.35f, 0.95f, 1.0f); glClear(GL_COLOR_BUFFER_BIT);
        const int barX = (i * 7) % std::max(curW - 16, 1);
        glScissor(barX, 0, 16, curH); glClearColor(0.95f, 0.95f, 0.95f, 1.0f); glClear(GL_COLOR_BUFFER_BIT);

        bindFbo(GL_READ_FRAMEBUFFER, 0);
        glReadBuffer(GL_BACK);
        bindFbo(GL_DRAW_FRAMEBUFFER, dummyFbo);
        glBindTexture(GL_TEXTURE_2D, dummyTex);
        glEnable(GL_SCISSOR_TEST);
        glEnable(GL_FRAMEBUFFER_SRGB);
        EGLBoolean swapped = eglSwapBuffers(e, es);

        GLint gotDraw = -1, gotRead = -1, gotTex = -1, gotReadBuf = -1;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &gotDraw);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &gotRead);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &gotTex);
        glGetIntegerv(GL_READ_BUFFER, &gotReadBuf);
        GLboolean gotScissor = glIsEnabled(GL_SCISSOR_TEST);
        GLboolean gotSrgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
        if (gotDraw != GLint(dummyFbo) || gotRead != 0 || gotTex != GLint(dummyTex) ||
            gotScissor != GL_TRUE || gotSrgb != GL_TRUE || gotReadBuf != GL_BACK) {
            ++stateMismatches;
            if (stateMismatches <= 3)
                std::printf("[smoke_egl_x11] STATE MISMATCH frame=%d\n", i);
        }
        GLenum err = glGetError();
        if (err != GL_NO_ERROR) {
            ++glErrors;
            if (glErrors <= 5) std::printf("[smoke_egl_x11] GL ERROR frame=%d err=0x%x\n", i, err);
        }
        if (i == 0 || i == frames / 2 || i == frames - 1)
            std::printf("[smoke_egl_x11] frame %d/%d (%dx%d) swap=%d glerr=0x%x\n", i, frames, curW, curH, swapped, err);
    }

    delFbos(1, &dummyFbo);
    glDeleteTextures(1, &dummyTex);
    eglMakeCurrent(e, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(e, ctx);
    eglDestroySurface(e, es);
    eglTerminate(e);
    XDestroyWindow(dpy, win);
    XFreeColormap(dpy, cm);
    XCloseDisplay(dpy);
    std::printf("done (state_mismatches=%d gl_errors=%d)\n", stateMismatches, glErrors);
    return (stateMismatches == 0 && glErrors == 0) ? 0 : 2;
}
