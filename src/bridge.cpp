#include "bridge.hpp"
#include <wayland-egl-backend.h>
#include <drm_fourcc.h>
#include <algorithm>
#include <cstring>
#include <unistd.h>
#include <vector>
#ifdef GLVK_ENABLE_X11
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#endif

namespace glvk {
namespace {

bool hasExt(const char* list, const char* name) {
    if (!list || !name) return false;
    const size_t len = std::strlen(name);
    for (const char* p = list; (p = std::strstr(p, name)) != nullptr; p += len) {
        const bool leftOk = (p == list || p[-1] == ' ');
        const bool rightOk = (p[len] == '\0' || p[len] == ' ');
        if (leftOk && rightOk) return true;
    }
    return false;
}

#ifdef GLVK_ENABLE_X11
struct X11 {
    Display* (*OpenDisplay)(const char*);
    int (*CloseDisplay)(Display*);
    char* (*DisplayStr)(Display*);
    int (*Sync)(Display*, Bool);
    int (*Flush)(Display*);
    Status (*GetGeometry)(Display*, Drawable, Window*, int*, int*,
                          unsigned int*, unsigned int*, unsigned int*, unsigned int*);
    XVisualInfo* (*GetVisualInfo)(Display*, long, XVisualInfo*, int*);
    Colormap (*CreateColormap)(Display*, Window, Visual*, int);
    int (*FreeColormap)(Display*, Colormap);
    Window (*CreateWindow)(Display*, Window, int, int, unsigned int, unsigned int,
                           unsigned int, int, unsigned int, Visual*, unsigned long, XSetWindowAttributes*);
    int (*DestroyWindow)(Display*, Window);
    int (*ResizeWindow)(Display*, Window, unsigned int, unsigned int);
    XErrorHandler (*SetErrorHandler)(XErrorHandler);
    int (*Free)(void*);
    bool ok = false;
};

const X11& x11() {
    static X11 f = [] {
        X11 x{};
        bool ok = true;
#define L(field, name) x.field = reinterpret_cast<decltype(x.field)>(realX11Sym(name)); ok &= x.field != nullptr
        L(OpenDisplay, "XOpenDisplay"); L(CloseDisplay, "XCloseDisplay");
        L(DisplayStr, "XDisplayString"); L(Sync, "XSync"); L(Flush, "XFlush");
        L(GetGeometry, "XGetGeometry"); L(GetVisualInfo, "XGetVisualInfo");
        L(CreateColormap, "XCreateColormap"); L(FreeColormap, "XFreeColormap");
        L(CreateWindow, "XCreateWindow"); L(DestroyWindow, "XDestroyWindow");
        L(ResizeWindow, "XResizeWindow"); L(SetErrorHandler, "XSetErrorHandler");
        L(Free, "XFree");
#undef L
        x.ok = ok;
        return x;
    }();
    return f;
}

bool xGetWindowSize(Display* dpy, Window win, int& w, int& h) {
    static bool errFlag = false;
    errFlag = false;
    auto old = x11().SetErrorHandler([](Display*, XErrorEvent*) -> int { errFlag = true; return 0; });
    Window root = 0; int x = 0, y = 0;
    unsigned int uw = 0, uh = 0, bw = 0, depth = 0;
    Status st = x11().GetGeometry(dpy, win, &root, &x, &y, &uw, &uh, &bw, &depth);
    x11().Sync(dpy, False);
    x11().SetErrorHandler(old);
    if (!st || errFlag || uw == 0 || uh == 0) return false;
    w = int(uw); h = int(uh);
    return true;
}
#endif

// Bind wl_compositor on a private event queue so we never steal app events
wl_compositor* compositorFor(wl_display* dpy) {
    static wl_display* cachedDpy = nullptr;
    static wl_compositor* cached = nullptr;
    if (cached && cachedDpy == dpy) return cached;
    wl_event_queue* queue = wl_display_create_queue(dpy);
    auto* wrapper = static_cast<wl_display*>(wl_proxy_create_wrapper(dpy));
    wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(wrapper), queue);
    wl_registry* reg = wl_display_get_registry(wrapper);
    wl_proxy_wrapper_destroy(wrapper);
    wl_compositor* comp = nullptr;
    static const wl_registry_listener listener = {
        [](void* data, wl_registry* r, uint32_t name, const char* iface, uint32_t ver) {
            if (!std::strcmp(iface, "wl_compositor"))
                *static_cast<wl_compositor**>(data) = static_cast<wl_compositor*>(
                    wl_registry_bind(r, name, &wl_compositor_interface, std::min(ver, 4u)));
        },
        [](void*, wl_registry*, uint32_t) {}};
    wl_registry_add_listener(reg, &listener, &comp);
    wl_display_roundtrip_queue(dpy, queue);
    wl_registry_destroy(reg);
    cachedDpy = dpy;
    return cached = comp;
}

struct Gl {
    PFNEGLCREATESYNCKHRPROC CreateSync;
    PFNEGLDESTROYSYNCKHRPROC DestroySync;
    PFNEGLDUPNATIVEFENCEFDANDROIDPROC DupFenceFd;
    PFNGLGETINTEGERVPROC GetIntegerv;
    PFNGLISENABLEDPROC IsEnabled;
    PFNGLENABLEPROC Enable;
    PFNGLDISABLEPROC Disable;
    PFNGLGENTEXTURESPROC GenTextures;
    PFNGLBINDTEXTUREPROC BindTexture;
    PFNGLDELETETEXTURESPROC DeleteTextures;
    PFNGLGENFRAMEBUFFERSPROC GenFramebuffers;
    PFNGLBINDFRAMEBUFFERPROC BindFramebuffer;
    PFNGLDELETEFRAMEBUFFERSPROC DeleteFramebuffers;
    PFNGLFRAMEBUFFERTEXTURE2DPROC FramebufferTexture2D;
    PFNGLCHECKFRAMEBUFFERSTATUSPROC CheckFramebufferStatus;
    PFNGLBLITFRAMEBUFFERPROC BlitFramebuffer;
    PFNGLREADBUFFERPROC ReadBuffer;
    PFNGLFLUSHPROC Flush;
    PFNGLFINISHPROC Finish;
    void (*ImageTargetTexture2D)(GLenum, void*);
    bool ok = false;
};

const Gl& gl() {
    static Gl g = [] {
        Gl f{};
        bool ok = true;
#define L(field, name) do { \
    f.field = glProc<decltype(f.field)>(name); \
    if (!f.field) { GLVK_LOG("missing GL/EGL proc: %s", name); ok = false; } \
} while (0)
        L(CreateSync, "eglCreateSyncKHR"); L(DestroySync, "eglDestroySyncKHR");
        L(DupFenceFd, "eglDupNativeFenceFDANDROID");
        L(GetIntegerv, "glGetIntegerv"); L(IsEnabled, "glIsEnabled");
        L(Enable, "glEnable"); L(Disable, "glDisable");
        L(GenTextures, "glGenTextures"); L(BindTexture, "glBindTexture");
        L(DeleteTextures, "glDeleteTextures"); L(GenFramebuffers, "glGenFramebuffers");
        L(BindFramebuffer, "glBindFramebuffer"); L(DeleteFramebuffers, "glDeleteFramebuffers");
        L(FramebufferTexture2D, "glFramebufferTexture2D");
        L(CheckFramebufferStatus, "glCheckFramebufferStatus");
        L(BlitFramebuffer, "glBlitFramebuffer"); L(ReadBuffer, "glReadBuffer");
        L(Flush, "glFlush"); L(Finish, "glFinish");
        L(ImageTargetTexture2D, "glEGLImageTargetTexture2DOES");
#undef L
        f.ok = ok;
        return f;
    }();
    return g;
}

// Save every GL state we touch and restore it in the destructor on all paths
struct StateGuard {
    GLint readFbo = 0, drawFbo = 0, texture = 0, defaultReadBuffer = 0;
    GLboolean scissor = GL_FALSE, srgb = GL_FALSE;
    bool desktop;
    StateGuard() : desktop(REAL(eglQueryAPI)() == EGL_OPENGL_API) {
        gl().GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
        gl().GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
        gl().GetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        scissor = gl().IsEnabled(GL_SCISSOR_TEST);
        if (desktop) srgb = gl().IsEnabled(GL_FRAMEBUFFER_SRGB);
        gl().BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        gl().GetIntegerv(GL_READ_BUFFER, &defaultReadBuffer);
    }
    ~StateGuard() {
        gl().BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        gl().ReadBuffer(GLenum(defaultReadBuffer));
        gl().BindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(readFbo));
        gl().BindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(drawFbo));
        gl().BindTexture(GL_TEXTURE_2D, GLuint(texture));
        if (scissor) gl().Enable(GL_SCISSOR_TEST);
        if (srgb) gl().Enable(GL_FRAMEBUFFER_SRGB);
    }
};

std::vector<uint64_t> eglModifiers(EGLDisplay dpy) {
    auto query = glProc<PFNEGLQUERYDMABUFMODIFIERSEXTPROC>("eglQueryDmaBufModifiersEXT");
    if (!query) return {};
    EGLint n = 0;
    if (!query(dpy, DRM_FORMAT_ARGB8888, 0, nullptr, nullptr, &n) || n <= 0) return {};
    std::vector<EGLuint64KHR> mods(n);
    std::vector<EGLBoolean> externalOnly(n);
    if (!query(dpy, DRM_FORMAT_ARGB8888, n, mods.data(), externalOnly.data(), &n)) return {};
    std::vector<uint64_t> out;
    for (EGLint i = 0; i < n; ++i)
        if (!externalOnly[i]) out.push_back(mods[i]);
    return out;
}

bool checkAndProbeEglDmaBuf(EGLDisplay dpy, VkBridge& vk, const std::vector<uint64_t>& mods, uint64_t& outMod) {
    auto createImage = glProc<PFNEGLCREATEIMAGEKHRPROC>("eglCreateImageKHR");
    auto destroyImage = glProc<PFNEGLDESTROYIMAGEKHRPROC>("eglDestroyImageKHR");
    DmaBufImage probe{};
    if (!vk.probeInterop(mods, probe)) {
        GLVK_LOG("Vulkan dma-buf export probe failed, passthrough");
        return false;
    }
    const EGLint pa[] = {
        EGL_WIDTH, 16, EGL_HEIGHT, 16,
        EGL_LINUX_DRM_FOURCC_EXT, EGLint(DRM_FORMAT_ARGB8888),
        EGL_DMA_BUF_PLANE0_FD_EXT, probe.fd,
        EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGLint(probe.offset),
        EGL_DMA_BUF_PLANE0_PITCH_EXT, EGLint(probe.stride),
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGLint(probe.modifier & 0xffffffffu),
        EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGLint(probe.modifier >> 32),
        EGL_NONE};
    EGLImageKHR probeImg = createImage(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, pa);
    close(probe.fd);
    if (probeImg == EGL_NO_IMAGE_KHR) {
        GLVK_LOG("EGL dma-buf import probe failed (mod=0x%llx), passthrough",
                 static_cast<unsigned long long>(probe.modifier));
        return false;
    }
    destroyImage(dpy, probeImg);
    outMod = probe.modifier;
    return true;
}

bool checkEglInteropCaps(EGLDisplay dpy, std::vector<uint64_t>& outMods) {
    const char* ext = REAL(eglQueryString)(dpy, EGL_EXTENSIONS);
    for (const char* need : {"EGL_KHR_image_base",
                             "EGL_EXT_image_dma_buf_import",
                             "EGL_EXT_image_dma_buf_import_modifiers",
                             "EGL_ANDROID_native_fence_sync",
                             "EGL_KHR_fence_sync"}) {
        if (!hasExt(ext, need)) { GLVK_LOG("missing %s, passthrough", need); return false; }
    }
    auto queryMods = glProc<PFNEGLQUERYDMABUFMODIFIERSEXTPROC>("eglQueryDmaBufModifiersEXT");
    auto createImage = glProc<PFNEGLCREATEIMAGEKHRPROC>("eglCreateImageKHR");
    auto destroyImage = glProc<PFNEGLDESTROYIMAGEKHRPROC>("eglDestroyImageKHR");
    auto createSync = glProc<PFNEGLCREATESYNCKHRPROC>("eglCreateSyncKHR");
    auto destroySync = glProc<PFNEGLDESTROYSYNCKHRPROC>("eglDestroySyncKHR");
    auto dupFence = glProc<PFNEGLDUPNATIVEFENCEFDANDROIDPROC>("eglDupNativeFenceFDANDROID");
    if (!queryMods || !createImage || !destroyImage || !createSync || !destroySync || !dupFence) {
        GLVK_LOG("missing EGL interop entry points, passthrough");
        return false;
    }
    outMods = eglModifiers(dpy);
    if (outMods.empty()) {
        GLVK_LOG("no EGL dma-buf modifiers for ARGB8888, passthrough");
        return false;
    }
    return true;
}

} // namespace

std::unique_ptr<Surface> createSurface(EGLDisplay dpy, wl_display* wl, EGLConfig cfg,
                                       wl_egl_window* win, const EGLint* attribs) {
    if (!win || win->version < 3 || !win->surface) return nullptr;
    std::vector<uint64_t> mods;
    if (!checkEglInteropCaps(dpy, mods)) return nullptr;

    wl_compositor* comp = compositorFor(wl);
    if (!comp) return nullptr;

    auto s = std::make_unique<Surface>();
    s->display = dpy;
    s->gameWindow = win;
    s->vk = VkBridge::create(wl, win->surface);
    if (!s->vk) { GLVK_LOG("Vulkan init failed, passthrough"); return nullptr; }

    uint64_t probeMod = 0;
    if (!checkAndProbeEglDmaBuf(dpy, *s->vk, mods, probeMod)) return nullptr;

    s->dummySurface = wl_compositor_create_surface(comp);
    s->dummyWindow = wl_egl_window_create(s->dummySurface, std::max(win->width, 1), std::max(win->height, 1));
    s->egl = REAL(eglCreateWindowSurface)(dpy, cfg, reinterpret_cast<EGLNativeWindowType>(s->dummyWindow), attribs);
    if (s->egl == EGL_NO_SURFACE) return nullptr;
    GLVK_LOG("redirected wl_surface %p to Vulkan (%dx%d, probe mod=0x%llx)",
             static_cast<void*>(win->surface), win->width, win->height,
             static_cast<unsigned long long>(probeMod));
    return s;
}

#ifdef GLVK_ENABLE_X11
std::unique_ptr<Surface> createSurfaceX11(EGLDisplay dpy, _XDisplay* xDpy, EGLConfig cfg,
                                          unsigned long xWin, const EGLint* attribs) {
    if (!xDpy || !xWin || !x11().ok) return nullptr;
    std::vector<uint64_t> mods;
    if (!checkEglInteropCaps(dpy, mods)) return nullptr;

    int winW = 0, winH = 0;
    x11().Sync(xDpy, False);
    if (!xGetWindowSize(xDpy, xWin, winW, winH)) return nullptr;

    Display* vkDpy = x11().OpenDisplay(x11().DisplayStr(xDpy));
    if (!vkDpy) { GLVK_LOG("XOpenDisplay failed, passthrough"); return nullptr; }

    auto s = std::make_unique<Surface>();
    s->display = dpy;
    s->isX11 = true;
    s->xGameDpy = xDpy;
    s->xVkDpy = vkDpy;
    s->gameXWin = xWin;
    s->vk = VkBridge::createXlib(vkDpy, xWin, false, nullptr);
    if (!s->vk) { GLVK_LOG("Vulkan Xlib init failed, passthrough"); return nullptr; }

    uint64_t probeMod = 0;
    if (!checkAndProbeEglDmaBuf(dpy, *s->vk, mods, probeMod)) return nullptr;

    EGLint vid = 0;
    if (!REAL(eglGetConfigAttrib)(dpy, cfg, EGL_NATIVE_VISUAL_ID, &vid)) return nullptr;
    XVisualInfo tmpl{}; tmpl.visualid = VisualID(vid);
    int nvi = 0;
    XVisualInfo* vi = x11().GetVisualInfo(xDpy, VisualIDMask, &tmpl, &nvi);
    if (!vi || nvi < 1) return nullptr;
    Window root = RootWindow(xDpy, vi->screen);
    Colormap cm = x11().CreateColormap(xDpy, root, vi->visual, AllocNone);
    XSetWindowAttributes swa{};
    swa.colormap = cm;
    swa.border_pixel = 0;
    Window dummy = x11().CreateWindow(xDpy, root, 0, 0, unsigned(winW), unsigned(winH),
                                      0, vi->depth, InputOutput, vi->visual,
                                      CWColormap | CWBorderPixel, &swa);
    x11().Free(vi);
    if (!dummy) { x11().FreeColormap(xDpy, cm); return nullptr; }
    x11().Sync(xDpy, False);

    s->dummyXWin = dummy;
    s->dummyColormap = cm;
    s->egl = REAL(eglCreateWindowSurface)(dpy, cfg, reinterpret_cast<EGLNativeWindowType>(dummy), attribs);
    if (s->egl == EGL_NO_SURFACE) return nullptr;
    GLVK_LOG("redirected X11 window 0x%lx (EGL) to Vulkan (%dx%d, probe mod=0x%llx)",
             xWin, winW, winH, static_cast<unsigned long long>(probeMod));
    return s;
}
#endif

Surface::~Surface() {
    vk.reset(); // Vulkan must finish before the app destroys wl_surface / X11 Window
    releaseGl();
    if (egl != EGL_NO_SURFACE) REAL(eglDestroySurface)(display, egl);
#ifdef GLVK_ENABLE_X11
    if (isX11) {
        if (dummyXWin && xGameDpy) x11().DestroyWindow(xGameDpy, dummyXWin);
        if (dummyColormap && xGameDpy) x11().FreeColormap(xGameDpy, dummyColormap);
        if (xVkDpy) x11().CloseDisplay(xVkDpy);
        return;
    }
#endif
    if (dummyWindow) wl_egl_window_destroy(dummyWindow);
    if (dummySurface) wl_surface_destroy(dummySurface);
}

void Surface::releaseGl() {
    if (context != EGL_NO_CONTEXT && REAL(eglGetCurrentContext)() == context) {
        gl().DeleteFramebuffers(kSlots, fbos);
        gl().DeleteTextures(kSlots, textures);
    }
    auto destroy = glProc<PFNEGLDESTROYIMAGEKHRPROC>("eglDestroyImageKHR");
    for (auto& img : images) {
        if (img && destroy) destroy(display, img);
        img = EGL_NO_IMAGE_KHR;
    }
    std::memset(fbos, 0, sizeof fbos);
    std::memset(textures, 0, sizeof textures);
    context = EGL_NO_CONTEXT;
    width = height = 0;
}

void Surface::resizeDummy(int w, int h) {
    REAL(eglSwapInterval)(display, 0);
    REAL(eglSwapBuffers)(display, egl);
#ifdef GLVK_ENABLE_X11
    if (isX11) {
        x11().ResizeWindow(xGameDpy, dummyXWin, unsigned(w), unsigned(h));
        x11().Flush(xGameDpy);
        return;
    }
#endif
    realWindowResize(dummyWindow, w, h, 0, 0);
}

bool Surface::createGl(int w, int h) {
    releaseGl();
    DmaBufImage dma[kSlots];
    bool ok = vk->createShared(uint32_t(w), uint32_t(h), eglModifiers(display), dma);
    auto createImage = glProc<PFNEGLCREATEIMAGEKHRPROC>("eglCreateImageKHR");
    context = REAL(eglGetCurrentContext)();
    if (ok) {
        gl().GenTextures(kSlots, textures);
        gl().GenFramebuffers(kSlots, fbos);
    }
    for (uint32_t i = 0; i < kSlots; ++i) {
        if (ok) {
            const EGLint a[] = {
                EGL_WIDTH, w, EGL_HEIGHT, h,
                EGL_LINUX_DRM_FOURCC_EXT, EGLint(DRM_FORMAT_ARGB8888),
                EGL_DMA_BUF_PLANE0_FD_EXT, dma[i].fd,
                EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGLint(dma[i].offset),
                EGL_DMA_BUF_PLANE0_PITCH_EXT, EGLint(dma[i].stride),
                EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGLint(dma[i].modifier & 0xffffffffu),
                EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGLint(dma[i].modifier >> 32),
                EGL_NONE};
            images[i] = createImage(display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, a);
            ok = images[i] != EGL_NO_IMAGE_KHR;
        }
        if (ok) {
            gl().BindTexture(GL_TEXTURE_2D, textures[i]);
            gl().ImageTargetTexture2D(GL_TEXTURE_2D, images[i]);
            gl().BindFramebuffer(GL_DRAW_FRAMEBUFFER, fbos[i]);
            gl().FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[i], 0);
            ok = gl().CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        }
        if (dma[i].fd >= 0) close(dma[i].fd);
    }
    if (ok) {
        width = w;
        height = h;
        next = 0;
    } else {
        releaseGl();
    }
    return ok;
}

void Surface::captureAndPresent() {
    if (broken) return;
    EGLContext curCtx = REAL(eglGetCurrentContext)();
    if (curCtx == EGL_NO_CONTEXT) return;
    if (!gl().ok) {
        broken = true;
        return;
    }

    int winW = 1, winH = 1;
#ifdef GLVK_ENABLE_X11
    if (isX11) {
        if (!xGetWindowSize(xVkDpy, gameXWin, winW, winH)) return;
    } else
#endif
    {
        winW = std::max(gameWindow->width, 1);
        winH = std::max(gameWindow->height, 1);
    }

    EGLint w = 0, h = 0;
    REAL(eglQuerySurface)(display, egl, EGL_WIDTH, &w);
    REAL(eglQuerySurface)(display, egl, EGL_HEIGHT, &h);
    if (w <= 0 || h <= 0) return;

    int fenceFd = -1;
    uint32_t slot = 0;
    {
        StateGuard guard;
        if (context != curCtx || w != width || h != height) {
            if (!createGl(w, h)) {
                GLVK_LOG("dma-buf interop failed; this surface will stay blank");
                broken = true;
                return;
            }
        }
        slot = next;
        next = (next + 1) % kSlots;
        if (!vk->waitSlot(slot)) return;

        gl().BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        gl().ReadBuffer(GL_BACK);
        gl().BindFramebuffer(GL_DRAW_FRAMEBUFFER, fbos[slot]);
        gl().Disable(GL_SCISSOR_TEST);
        if (guard.desktop) gl().Disable(GL_FRAMEBUFFER_SRGB);
        gl().BlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);

        EGLSyncKHR sync = gl().CreateSync(display, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr);
        gl().Flush();
        if (sync != EGL_NO_SYNC_KHR) {
            fenceFd = gl().DupFenceFd(display, sync);
            gl().DestroySync(display, sync);
        }
        if (fenceFd < 0) gl().Finish();
    }

    vk->present(slot, fenceFd, uint32_t(winW), uint32_t(winH));

    if (winW != w || winH != h) resizeDummy(winW, winH);
    if (!isX11 && gameWindow) {
        gameWindow->attached_width = winW;
        gameWindow->attached_height = winH;
    }
}

} // namespace glvk
