// smoke test: GLX on X11 / XWayland (Y-flip pattern, resize, StateGuard, glGetError)
#include <X11/Xlib.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    int frames = 120;
    if (const char* env = std::getenv("SMOKE_FRAMES"))
        if (int v = std::atoi(env); v > 0) frames = v;

    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy) { std::puts("[smoke_glx] XOpenDisplay failed"); return 1; }
    int screen = DefaultScreen(dpy);
    const int fbAttrs[] = {
        GLX_X_RENDERABLE, True, GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT,
        GLX_RENDER_TYPE, GLX_RGBA_BIT, GLX_DOUBLEBUFFER, True,
        GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8, GLX_BLUE_SIZE, 8, GLX_ALPHA_SIZE, 8,
        None
    };
    int ncfg = 0;
    GLXFBConfig* cfgs = glXChooseFBConfig(dpy, screen, fbAttrs, &ncfg);
    if (!cfgs || ncfg < 1) { std::puts("[smoke_glx] no GLXFBConfig"); return 1; }
    XVisualInfo* vi = glXGetVisualFromFBConfig(dpy, cfgs[0]);
    Window root = RootWindow(dpy, screen);
    Colormap cm = XCreateColormap(dpy, root, vi->visual, AllocNone);
    XSetWindowAttributes swa{};
    swa.colormap = cm;
    swa.event_mask = StructureNotifyMask;

    int curW = 320, curH = 240;
    Window win = XCreateWindow(dpy, root, 0, 0, curW, curH, 0, vi->depth,
                               InputOutput, vi->visual, CWColormap | CWEventMask, &swa);
    XStoreName(dpy, win, "glvk_smoke_glx");
    XMapWindow(dpy, win);
    XSync(dpy, False);

    GLXContext ctx = glXCreateNewContext(dpy, cfgs[0], GLX_RGBA_TYPE, nullptr, True);
    XFree(vi);
    XFree(cfgs);
    if (!ctx || !glXMakeCurrent(dpy, win, ctx)) {
        std::puts("[smoke_glx] glXMakeCurrent failed");
        return 1;
    }

    auto genFbos = reinterpret_cast<PFNGLGENFRAMEBUFFERSPROC>(glXGetProcAddressARB(reinterpret_cast<const GLubyte*>("glGenFramebuffers")));
    auto bindFbo = reinterpret_cast<PFNGLBINDFRAMEBUFFERPROC>(glXGetProcAddressARB(reinterpret_cast<const GLubyte*>("glBindFramebuffer")));
    auto delFbos = reinterpret_cast<PFNGLDELETEFRAMEBUFFERSPROC>(glXGetProcAddressARB(reinterpret_cast<const GLubyte*>("glDeleteFramebuffers")));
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
            std::printf("[smoke_glx] resized to %dx%d at frame %d\n", curW, curH, i);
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
        glXSwapBuffers(dpy, win);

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
                std::printf("[smoke_glx] STATE MISMATCH frame=%d\n", i);
        }
        GLenum err = glGetError();
        if (err != GL_NO_ERROR) {
            ++glErrors;
            if (glErrors <= 5) std::printf("[smoke_glx] GL ERROR frame=%d err=0x%x\n", i, err);
        }
        if (i == 0 || i == frames / 2 || i == frames - 1)
            std::printf("[smoke_glx] frame %d/%d (%dx%d) glerr=0x%x\n", i, frames, curW, curH, err);
    }

    delFbos(1, &dummyFbo);
    glDeleteTextures(1, &dummyTex);
    glXMakeCurrent(dpy, None, nullptr);
    glXDestroyContext(dpy, ctx);
    XDestroyWindow(dpy, win);
    XFreeColormap(dpy, cm);
    XCloseDisplay(dpy);
    std::printf("done (state_mismatches=%d gl_errors=%d)\n", stateMismatches, glErrors);
    return (stateMismatches == 0 && glErrors == 0) ? 0 : 2;
}
