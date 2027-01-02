#ifdef GLVK_ENABLE_X11
#include "glx_bridge.hpp"
#include "common.hpp"
#include "vk_bridge.hpp"
// Include X11/GLX after vk_bridge.hpp to avoid Status/Bool/None macro clashes with Vulkan.
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>
#include <GL/glxext.h>
#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <unistd.h>
#include <unordered_map>

namespace glvk {
namespace {

struct X11 {
    Display* (*OpenDisplay)(const char*);
    int (*CloseDisplay)(Display*);
    char* (*DisplayStr)(Display*);
    int (*Sync)(Display*, Bool);
    int (*Flush)(Display*);
    Status (*GetGeometry)(Display*, Drawable, Window*, int*, int*,
                          unsigned int*, unsigned int*, unsigned int*, unsigned int*);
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
        L(GetGeometry, "XGetGeometry"); L(CreateColormap, "XCreateColormap");
        L(FreeColormap, "XFreeColormap"); L(CreateWindow, "XCreateWindow");
        L(DestroyWindow, "XDestroyWindow"); L(ResizeWindow, "XResizeWindow");
        L(SetErrorHandler, "XSetErrorHandler"); L(Free, "XFree");
#undef L
        x.ok = ok;
        return x;
    }();
    return f;
}

struct Glx {
    Bool (*MakeCurrent)(Display*, GLXDrawable, GLXContext);
    Bool (*MakeContextCurrent)(Display*, GLXDrawable, GLXDrawable, GLXContext);
    void (*SwapBuffers)(Display*, GLXDrawable);
    GLXDrawable (*GetCurrentDrawable)();
    GLXDrawable (*GetCurrentReadDrawable)();
    GLXContext (*GetCurrentContext)();
    int (*QueryContext)(Display*, GLXContext, int, int*);
    GLXFBConfig* (*ChooseFBConfig)(Display*, int, const int*, int*);
    XVisualInfo* (*GetVisualFromFBConfig)(Display*, GLXFBConfig);
    void (*DestroyWindow)(Display*, GLXWindow);
    __GLXextFuncPtr (*GetProcAddressARB)(const GLubyte*);
    __GLXextFuncPtr (*GetProcAddress)(const GLubyte*);
    void (*SwapIntervalEXT)(Display*, GLXDrawable, int);
    int (*SwapIntervalMESA)(unsigned int);
    bool ok = false;
};

const Glx& glx() {
    static Glx f = [] {
        Glx g{};
        bool ok = true;
#define L(field, name) g.field = reinterpret_cast<decltype(g.field)>(realGlxSym(name)); ok &= g.field != nullptr
        L(MakeCurrent, "glXMakeCurrent");
        L(MakeContextCurrent, "glXMakeContextCurrent");
        L(SwapBuffers, "glXSwapBuffers");
        L(GetCurrentDrawable, "glXGetCurrentDrawable");
        L(GetCurrentReadDrawable, "glXGetCurrentReadDrawable");
        L(GetCurrentContext, "glXGetCurrentContext");
        L(QueryContext, "glXQueryContext");
        L(ChooseFBConfig, "glXChooseFBConfig");
        L(GetVisualFromFBConfig, "glXGetVisualFromFBConfig");
#undef L
        g.DestroyWindow = reinterpret_cast<decltype(g.DestroyWindow)>(realGlxSym("glXDestroyWindow"));
        g.GetProcAddressARB = reinterpret_cast<decltype(g.GetProcAddressARB)>(realGlxSym("glXGetProcAddressARB"));
        g.GetProcAddress = reinterpret_cast<decltype(g.GetProcAddress)>(realGlxSym("glXGetProcAddress"));
        auto proc = [&](const char* name) -> void* {
            if (g.GetProcAddressARB) return reinterpret_cast<void*>(g.GetProcAddressARB(reinterpret_cast<const GLubyte*>(name)));
            if (g.GetProcAddress) return reinterpret_cast<void*>(g.GetProcAddress(reinterpret_cast<const GLubyte*>(name)));
            return realGlxSym(name);
        };
        g.SwapIntervalEXT = reinterpret_cast<decltype(g.SwapIntervalEXT)>(proc("glXSwapIntervalEXT"));
        g.SwapIntervalMESA = reinterpret_cast<decltype(g.SwapIntervalMESA)>(proc("glXSwapIntervalMESA"));
        g.ok = ok && (g.GetProcAddressARB || g.GetProcAddress);
        return g;
    }();
    return f;
}

template <class F> F glxProc(const char* name) {
    if (glx().GetProcAddressARB)
        return reinterpret_cast<F>(glx().GetProcAddressARB(reinterpret_cast<const GLubyte*>(name)));
    if (glx().GetProcAddress)
        return reinterpret_cast<F>(glx().GetProcAddress(reinterpret_cast<const GLubyte*>(name)));
    return nullptr;
}

struct GlExt {
    decltype(&::glGetIntegerv) GetIntegerv;
    PFNGLGETSTRINGIPROC GetStringi;
    PFNGLGETUNSIGNEDBYTEI_VEXTPROC GetUnsignedBytei_vEXT;
    decltype(&::glIsEnabled) IsEnabled;
    decltype(&::glEnable) Enable;
    decltype(&::glDisable) Disable;
    decltype(&::glGenTextures) GenTextures;
    decltype(&::glBindTexture) BindTexture;
    decltype(&::glDeleteTextures) DeleteTextures;
    PFNGLGENFRAMEBUFFERSPROC GenFramebuffers;
    PFNGLBINDFRAMEBUFFERPROC BindFramebuffer;
    PFNGLDELETEFRAMEBUFFERSPROC DeleteFramebuffers;
    PFNGLFRAMEBUFFERTEXTURE2DPROC FramebufferTexture2D;
    PFNGLCHECKFRAMEBUFFERSTATUSPROC CheckFramebufferStatus;
    PFNGLBLITFRAMEBUFFERPROC BlitFramebuffer;
    decltype(&::glReadBuffer) ReadBuffer;
    decltype(&::glFlush) Flush;
    PFNGLCREATEMEMORYOBJECTSEXTPROC CreateMemoryObjectsEXT;
    PFNGLDELETEMEMORYOBJECTSEXTPROC DeleteMemoryObjectsEXT;
    PFNGLMEMORYOBJECTPARAMETERIVEXTPROC MemoryObjectParameterivEXT;
    PFNGLIMPORTMEMORYFDEXTPROC ImportMemoryFdEXT;
    PFNGLTEXSTORAGEMEM2DEXTPROC TexStorageMem2DEXT;
    PFNGLGENSEMAPHORESEXTPROC GenSemaphoresEXT;
    PFNGLDELETESEMAPHORESEXTPROC DeleteSemaphoresEXT;
    PFNGLIMPORTSEMAPHOREFDEXTPROC ImportSemaphoreFdEXT;
    PFNGLSIGNALSEMAPHOREEXTPROC SignalSemaphoreEXT;
    bool ok = false;
};

const GlExt& gl() {
    static GlExt g = [] {
        GlExt f{};
        bool ok = true;
#define L(field, name) do { \
    f.field = glxProc<decltype(f.field)>(name); \
    if (!f.field) { GLVK_LOG("missing GLX/GL proc: %s", name); ok = false; } \
} while (0)
        L(GetIntegerv, "glGetIntegerv"); L(GetStringi, "glGetStringi");
        L(GetUnsignedBytei_vEXT, "glGetUnsignedBytei_vEXT");
        L(IsEnabled, "glIsEnabled"); L(Enable, "glEnable"); L(Disable, "glDisable");
        L(GenTextures, "glGenTextures"); L(BindTexture, "glBindTexture");
        L(DeleteTextures, "glDeleteTextures"); L(GenFramebuffers, "glGenFramebuffers");
        L(BindFramebuffer, "glBindFramebuffer"); L(DeleteFramebuffers, "glDeleteFramebuffers");
        L(FramebufferTexture2D, "glFramebufferTexture2D");
        L(CheckFramebufferStatus, "glCheckFramebufferStatus");
        L(BlitFramebuffer, "glBlitFramebuffer"); L(ReadBuffer, "glReadBuffer");
        L(Flush, "glFlush");
        L(CreateMemoryObjectsEXT, "glCreateMemoryObjectsEXT");
        L(DeleteMemoryObjectsEXT, "glDeleteMemoryObjectsEXT");
        L(MemoryObjectParameterivEXT, "glMemoryObjectParameterivEXT");
        L(ImportMemoryFdEXT, "glImportMemoryFdEXT");
        L(TexStorageMem2DEXT, "glTexStorageMem2DEXT");
        L(GenSemaphoresEXT, "glGenSemaphoresEXT");
        L(DeleteSemaphoresEXT, "glDeleteSemaphoresEXT");
        L(ImportSemaphoreFdEXT, "glImportSemaphoreFdEXT");
        L(SignalSemaphoreEXT, "glSignalSemaphoreEXT");
#undef L
        f.ok = ok;
        return f;
    }();
    return g;
}

bool glHasExt(const char* name) {
    GLint n = 0;
    gl().GetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; ++i) {
        const char* e = reinterpret_cast<const char*>(gl().GetStringi(GL_EXTENSIONS, GLuint(i)));
        if (e && !std::strcmp(e, name)) return true;
    }
    return false;
}

std::mutex gXErrLock;
bool gXErrTriggered = false;
int xErrHandler(Display*, XErrorEvent*) { gXErrTriggered = true; return 0; }

bool getWindowSize(Display* dpy, Window win, int& w, int& h) {
    std::lock_guard lock(gXErrLock);
    gXErrTriggered = false;
    auto old = x11().SetErrorHandler(xErrHandler);
    Window root = 0; int x = 0, y = 0;
    unsigned int uw = 0, uh = 0, bw = 0, depth = 0;
    Status st = x11().GetGeometry(dpy, win, &root, &x, &y, &uw, &uh, &bw, &depth);
    x11().Sync(dpy, False);
    x11().SetErrorHandler(old);
    if (!st || gXErrTriggered || uw == 0 || uh == 0) return false;
    w = int(uw); h = int(uh);
    return true;
}

struct GlxStateGuard {
    GLint readFbo = 0, drawFbo = 0, texture = 0, defaultReadBuffer = 0;
    GLboolean scissor = GL_FALSE, srgb = GL_FALSE;
    GlxStateGuard() {
        gl().GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
        gl().GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
        gl().GetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        scissor = gl().IsEnabled(GL_SCISSOR_TEST);
        srgb = gl().IsEnabled(GL_FRAMEBUFFER_SRGB);
        gl().BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        gl().GetIntegerv(GL_READ_BUFFER, &defaultReadBuffer);
    }
    ~GlxStateGuard() {
        gl().BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        gl().ReadBuffer(GLenum(defaultReadBuffer));
        gl().BindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(readFbo));
        gl().BindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(drawFbo));
        gl().BindTexture(GL_TEXTURE_2D, GLuint(texture));
        if (scissor) gl().Enable(GL_SCISSOR_TEST);
        if (srgb) gl().Enable(GL_FRAMEBUFFER_SRGB);
    }
};

struct GlxSurface {
    Display* gameDpy = nullptr;
    Display* vkDpy = nullptr;
    Window gameWin = 0;
    Window dummyWin = 0;
    Colormap dummyCm = 0;
    std::unique_ptr<VkBridge> vk;

    GLXContext context = nullptr;
    int width = 0, height = 0;
    GLuint memObjs[kSlots] = {};
    GLuint sems[kSlots] = {};
    GLuint textures[kSlots] = {};
    GLuint fbos[kSlots] = {};
    uint32_t next = 0;
    bool broken = false;
    bool interopChecked = false;
    bool interopOk = false;

    ~GlxSurface() {
        vk.reset();
        releaseGl();
        if (dummyWin && gameDpy) x11().DestroyWindow(gameDpy, dummyWin);
        if (dummyCm && gameDpy) x11().FreeColormap(gameDpy, dummyCm);
        if (vkDpy) x11().CloseDisplay(vkDpy);
    }

    void releaseGl() {
        if (context && glx().GetCurrentContext() == context && gl().ok) {
            gl().DeleteFramebuffers(kSlots, fbos);
            gl().DeleteTextures(kSlots, textures);
            gl().DeleteSemaphoresEXT(kSlots, sems);
            gl().DeleteMemoryObjectsEXT(kSlots, memObjs);
        }
        std::memset(fbos, 0, sizeof fbos);
        std::memset(textures, 0, sizeof textures);
        std::memset(sems, 0, sizeof sems);
        std::memset(memObjs, 0, sizeof memObjs);
        context = nullptr;
        width = height = 0;
    }

    void setDummySwapInterval0() {
        if (glx().SwapIntervalEXT) glx().SwapIntervalEXT(gameDpy, dummyWin, 0);
        else if (glx().SwapIntervalMESA) glx().SwapIntervalMESA(0);
    }

    void resizeDummy(int w, int h) {
        setDummySwapInterval0();
        glx().SwapBuffers(gameDpy, dummyWin);
        x11().ResizeWindow(gameDpy, dummyWin, unsigned(w), unsigned(h));
        x11().Flush(gameDpy);
    }

    bool createGl(int w, int h) {
        releaseGl();
        OpaqueImage op[kSlots];
        if (!vk->createSharedOpaque(uint32_t(w), uint32_t(h), op)) return false;

        context = glx().GetCurrentContext();
        gl().CreateMemoryObjectsEXT(kSlots, memObjs);
        gl().GenSemaphoresEXT(kSlots, sems);
        gl().GenTextures(kSlots, textures);
        gl().GenFramebuffers(kSlots, fbos);

        bool ok = true;
        for (uint32_t i = 0; i < kSlots; ++i) {
            GLint dedicated = GL_TRUE;
            gl().MemoryObjectParameterivEXT(memObjs[i], GL_DEDICATED_MEMORY_OBJECT_EXT, &dedicated);
            gl().ImportMemoryFdEXT(memObjs[i], op[i].allocSize, GL_HANDLE_TYPE_OPAQUE_FD_EXT, op[i].memFd);
            op[i].memFd = -1; // GL takes ownership
            gl().ImportSemaphoreFdEXT(sems[i], GL_HANDLE_TYPE_OPAQUE_FD_EXT, op[i].semFd);
            op[i].semFd = -1; // GL takes ownership

            gl().BindTexture(GL_TEXTURE_2D, textures[i]);
            gl().TexStorageMem2DEXT(GL_TEXTURE_2D, 1, GL_RGBA8, w, h, memObjs[i], 0);
            gl().BindFramebuffer(GL_DRAW_FRAMEBUFFER, fbos[i]);
            gl().FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[i], 0);
            if (gl().CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) ok = false;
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

    void captureAndPresent() {
        if (broken) return;
        GLXContext curCtx = glx().GetCurrentContext();
        if (!curCtx) return;

        int winW = 0, winH = 0;
        if (!getWindowSize(vkDpy, gameWin, winW, winH)) return;

        int dummyW = 0, dummyH = 0;
        if (!getWindowSize(gameDpy, dummyWin, dummyW, dummyH)) return;

        if (!interopChecked) {
            interopChecked = true;
            interopOk = gl().ok &&
                        glHasExt("GL_EXT_memory_object") &&
                        glHasExt("GL_EXT_memory_object_fd") &&
                        glHasExt("GL_EXT_semaphore") &&
                        glHasExt("GL_EXT_semaphore_fd");
            if (!interopOk) {
                GLVK_LOG("GLX surface lacks EXT_memory_object_fd/EXT_semaphore_fd; staying blank");
                broken = true;
                return;
            }
        }

        uint32_t slot = 0;
        {
            GlxStateGuard guard;
            if (context != curCtx || dummyW != width || dummyH != height) {
                if (!createGl(dummyW, dummyH)) {
                    GLVK_LOG("GLX opaque-fd interop failed; this surface will stay blank");
                    broken = true;
                    return;
                }
            }
            slot = next;
            next = (next + 1) % kSlots;
            if (!vk->waitSlot(slot)) return;

            GLint isDouble = 1;
            gl().GetIntegerv(GL_DOUBLEBUFFER, &isDouble);
            gl().BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
            gl().ReadBuffer(isDouble ? GL_BACK : GL_FRONT);
            gl().BindFramebuffer(GL_DRAW_FRAMEBUFFER, fbos[slot]);
            gl().Disable(GL_SCISSOR_TEST);
            gl().Disable(GL_FRAMEBUFFER_SRGB);
            gl().BlitFramebuffer(0, 0, dummyW, dummyH, 0, 0, dummyW, dummyH, GL_COLOR_BUFFER_BIT, GL_NEAREST);

            GLenum dstLayout = GL_LAYOUT_GENERAL_EXT;
            gl().SignalSemaphoreEXT(sems[slot], 0, nullptr, 1, &textures[slot], &dstLayout);
            gl().Flush();
        }

        vk->presentOpaque(slot, uint32_t(winW), uint32_t(winH));

        if (winW != dummyW || winH != dummyH) resizeDummy(winW, winH);
    }
};

std::mutex gGlxLock;
auto& gGlxSurfaces = *new std::unordered_map<Window, std::shared_ptr<GlxSurface>>;
auto& gDummyToReal = *new std::unordered_map<Window, Window>;

bool glxTrace() { return envFlag("GLVK_TRACE", false); }

bool glxDisabled() {
    return envFlag("GLVK_DISABLE", false) || envFlag("GLVK_NO_X11", false) || envFlag("GLVK_NO_GLX", false);
}

std::shared_ptr<GlxSurface> findByReal(Window win) {
    std::lock_guard lock(gGlxLock);
    auto it = gGlxSurfaces.find(win);
    return it == gGlxSurfaces.end() ? nullptr : it->second;
}

std::shared_ptr<GlxSurface> takeByReal(Display* dpy, Window win) {
    std::shared_ptr<GlxSurface> dead;
    std::lock_guard lock(gGlxLock);
    auto it = gGlxSurfaces.find(win);
    if (it != gGlxSurfaces.end() && it->second->gameDpy == dpy) {
        dead = std::move(it->second);
        gDummyToReal.erase(dead->dummyWin);
        gGlxSurfaces.erase(it);
    }
    return dead;
}

Window realFromDummy(Window d) {
    std::lock_guard lock(gGlxLock);
    auto it = gDummyToReal.find(d);
    return it == gDummyToReal.end() ? d : it->second;
}

// Probe GLX UUID + extensions + Vulkan opaque-fd export BEFORE redirecting the window
std::shared_ptr<GlxSurface> ensureGlxSurface(Display* dpy, Window gameWin, GLXContext ctx) {
    if (!dpy || !gameWin || !ctx || glxDisabled() || !x11().ok || !glx().ok) return nullptr;
    {
        std::lock_guard lock(gGlxLock);
        if (auto it = gGlxSurfaces.find(gameWin); it != gGlxSurfaces.end()) return it->second;
        if (gDummyToReal.find(gameWin) != gDummyToReal.end()) return nullptr;
    }

    int winW = 0, winH = 0;
    x11().Sync(dpy, False);
    if (!getWindowSize(dpy, gameWin, winW, winH)) return nullptr;

    // Resolve matching GLXFBConfig & Visual for the dummy unmapped Window
    int fbid = 0;
    if (glx().QueryContext(dpy, ctx, GLX_FBCONFIG_ID, &fbid) != Success || fbid == 0) {
        GLVK_LOG("glXQueryContext(GLX_FBCONFIG_ID) failed, passthrough");
        return nullptr;
    }
    const int fbAttrs[] = {GLX_FBCONFIG_ID, fbid, None};
    int ncfg = 0;
    GLXFBConfig* cfgs = glx().ChooseFBConfig(dpy, DefaultScreen(dpy), fbAttrs, &ncfg);
    if (!cfgs || ncfg < 1) {
        if (cfgs) x11().Free(cfgs);
        return nullptr;
    }
    XVisualInfo* vi = glx().GetVisualFromFBConfig(dpy, cfgs[0]);
    x11().Free(cfgs);
    if (!vi) return nullptr;

    Window root = RootWindow(dpy, vi->screen);
    Colormap cm = x11().CreateColormap(dpy, root, vi->visual, AllocNone);
    XSetWindowAttributes swa{};
    swa.colormap = cm;
    swa.border_pixel = 0;
    Window dummy = x11().CreateWindow(dpy, root, 0, 0, unsigned(winW), unsigned(winH),
                                      0, vi->depth, InputOutput, vi->visual,
                                      CWColormap | CWBorderPixel, &swa);
    x11().Free(vi);
    if (!dummy) { x11().FreeColormap(dpy, cm); return nullptr; }
    x11().Sync(dpy, False);

    // Temporarily bind dummy to query GL device UUID and extensions before creating VkBridge
    if (!glx().MakeCurrent(dpy, dummy, ctx)) {
        x11().DestroyWindow(dpy, dummy);
        x11().FreeColormap(dpy, cm);
        return nullptr;
    }
    if (!gl().ok || !glHasExt("GL_EXT_memory_object") || !glHasExt("GL_EXT_memory_object_fd") ||
        !glHasExt("GL_EXT_semaphore") || !glHasExt("GL_EXT_semaphore_fd")) {
        GLVK_LOG("GLX context lacks opaque-fd extensions, passthrough");
        x11().DestroyWindow(dpy, dummy);
        x11().FreeColormap(dpy, cm);
        return nullptr;
    }

    GLint numUuids = 0;
    gl().GetIntegerv(GL_NUM_DEVICE_UUIDS_EXT, &numUuids);
    if (numUuids < 1) {
        GLVK_LOG("GLX context returned 0 device UUIDs, passthrough");
        x11().DestroyWindow(dpy, dummy);
        x11().FreeColormap(dpy, cm);
        return nullptr;
    }
    uint8_t glUuid[VK_UUID_SIZE]{};
    gl().GetUnsignedBytei_vEXT(GL_DEVICE_UUID_EXT, 0, glUuid);

    Display* vkDpy = x11().OpenDisplay(x11().DisplayStr(dpy));
    if (!vkDpy) {
        x11().DestroyWindow(dpy, dummy);
        x11().FreeColormap(dpy, cm);
        return nullptr;
    }
    auto vk = VkBridge::createXlib(vkDpy, gameWin, true, glUuid);
    if (!vk || !vk->probeOpaque()) {
        GLVK_LOG("GLX Vulkan opaque-fd probe failed, passthrough");
        vk.reset();
        x11().CloseDisplay(vkDpy);
        x11().DestroyWindow(dpy, dummy);
        x11().FreeColormap(dpy, cm);
        return nullptr;
    }

    auto s = std::make_shared<GlxSurface>();
    s->gameDpy = dpy;
    s->vkDpy = vkDpy;
    s->gameWin = gameWin;
    s->dummyWin = dummy;
    s->dummyCm = cm;
    s->vk = std::move(vk);
    s->interopChecked = true;
    s->interopOk = true;
    s->setDummySwapInterval0();

    {
        std::lock_guard lock(gGlxLock);
        gGlxSurfaces[gameWin] = s;
        gDummyToReal[dummy] = gameWin;
    }
    GLVK_LOG("redirected X11 window 0x%lx (GLX) to Vulkan (%dx%d, opaque-fd)", gameWin, winW, winH);
    return s;
}

} // namespace
} // namespace glvk

using namespace glvk;

GLVK_EXPORT Bool glXMakeCurrent(Display* dpy, GLXDrawable draw, GLXContext ctx) {
    if (!glx().ok) return False;
    if (glxTrace()) GLVK_LOG("trace: glXMakeCurrent(dpy=%p, draw=0x%lx, ctx=%p)", (void*)dpy, (unsigned long)draw, (void*)ctx);
    if (!draw || !ctx || glxDisabled()) return glx().MakeCurrent(dpy, draw, ctx);
    auto s = ensureGlxSurface(dpy, draw, ctx);
    if (!s) return glx().MakeCurrent(dpy, draw, ctx);
    Bool ok = glx().MakeCurrent(dpy, s->dummyWin, ctx);
    if (glxTrace()) GLVK_LOG("trace: glXMakeCurrent -> dummy=0x%lx ok=%d", (unsigned long)s->dummyWin, int(ok));
    return ok;
}

GLVK_EXPORT Bool glXMakeContextCurrent(Display* dpy, GLXDrawable draw, GLXDrawable read, GLXContext ctx) {
    if (!glx().ok) return False;
    if (glxTrace()) GLVK_LOG("trace: glXMakeContextCurrent(dpy=%p, draw=0x%lx, read=0x%lx, ctx=%p)", (void*)dpy, (unsigned long)draw, (unsigned long)read, (void*)ctx);
    if (!draw || !ctx || glxDisabled()) return glx().MakeContextCurrent(dpy, draw, read, ctx);
    auto s = ensureGlxSurface(dpy, draw, ctx);
    if (!s) return glx().MakeContextCurrent(dpy, draw, read, ctx);
    GLXDrawable mappedRead = (read == draw) ? s->dummyWin : read;
    Bool ok = glx().MakeContextCurrent(dpy, s->dummyWin, mappedRead, ctx);
    if (glxTrace()) GLVK_LOG("trace: glXMakeContextCurrent -> dummy=0x%lx ok=%d", (unsigned long)s->dummyWin, int(ok));
    return ok;
}

GLVK_EXPORT void glXSwapBuffers(Display* dpy, GLXDrawable draw) {
    if (!glx().ok) return;
    auto s = findByReal(draw);
    if (s) {
        GLXDrawable cur = glx().GetCurrentDrawable();
        if (s->gameDpy == dpy && cur == s->dummyWin) {
            if (glxTrace()) GLVK_LOG("trace: glXSwapBuffers(draw=0x%lx) -> bridge", (unsigned long)draw);
            s->captureAndPresent();
            return;
        }
        GLVK_LOG("WARN: glXSwapBuffers(0x%lx) fallback! gameDpy=%p dpy=%p curDraw=0x%lx dummy=0x%lx",
                 (unsigned long)draw, (void*)s->gameDpy, (void*)dpy, (unsigned long)cur, (unsigned long)s->dummyWin);
    }
    glx().SwapBuffers(dpy, draw);
}

GLVK_EXPORT void glXSwapIntervalEXT(Display* dpy, GLXDrawable drawable, int interval) {
    if (glxTrace()) GLVK_LOG("trace: glXSwapIntervalEXT(dpy=%p, draw=0x%lx, interval=%d)", (void*)dpy, (unsigned long)drawable, interval);
    if (findByReal(drawable)) return; // do not forward swap interval to an unbound gameWin
    if (glx().SwapIntervalEXT) glx().SwapIntervalEXT(dpy, drawable, interval);
}

GLVK_EXPORT void glXDestroyWindow(Display* dpy, GLXWindow win) {
    if (glxTrace()) GLVK_LOG("trace: glXDestroyWindow(dpy=%p, win=0x%lx)", (void*)dpy, (unsigned long)win);
    auto dead = takeByReal(dpy, win);
    dead.reset();
    if (glx().DestroyWindow) glx().DestroyWindow(dpy, win);
}

GLVK_EXPORT GLXDrawable glXGetCurrentDrawable() {
    if (!glx().ok) return 0;
    return realFromDummy(glx().GetCurrentDrawable());
}

GLVK_EXPORT GLXDrawable glXGetCurrentReadDrawable() {
    if (!glx().ok) return 0;
    return realFromDummy(glx().GetCurrentReadDrawable());
}

GLVK_EXPORT int XDestroyWindow(Display* dpy, Window w) {
    if (glxTrace()) GLVK_LOG("trace: XDestroyWindow(dpy=%p, win=0x%lx)", (void*)dpy, (unsigned long)w);
    auto dead = takeByReal(dpy, w);
    dead.reset(); // Destroy VkBridge/VkSurfaceKHR BEFORE the X11 Window is destroyed
    return x11().ok ? x11().DestroyWindow(dpy, w) : 0;
}

GLVK_EXPORT __GLXextFuncPtr glXGetProcAddressARB(const GLubyte* procName) {
    auto fn = glx().GetProcAddressARB ? glx().GetProcAddressARB(procName) : nullptr;
    if (void* hook = findGlxHook(reinterpret_cast<const char*>(procName)))
        return fn ? reinterpret_cast<__GLXextFuncPtr>(hook) : nullptr;
    return fn;
}

GLVK_EXPORT __GLXextFuncPtr glXGetProcAddress(const GLubyte* procName) {
    auto fn = glx().GetProcAddress ? glx().GetProcAddress(procName) : nullptr;
    if (void* hook = findGlxHook(reinterpret_cast<const char*>(procName)))
        return fn ? reinterpret_cast<__GLXextFuncPtr>(hook) : nullptr;
    return fn;
}

namespace glvk {
void* findGlxHook(const char* name) {
    if (!name) return nullptr;
    if (std::strncmp(name, "glX", 3) && std::strcmp(name, "XDestroyWindow")) return nullptr;
#define H(fn) if (!std::strcmp(name, #fn)) return reinterpret_cast<void*>(&::fn)
    H(glXMakeCurrent); H(glXMakeContextCurrent); H(glXSwapBuffers);
    H(glXGetCurrentDrawable); H(glXGetCurrentReadDrawable);
    H(glXSwapIntervalEXT); H(glXDestroyWindow);
    H(glXGetProcAddressARB); H(glXGetProcAddress);
    H(XDestroyWindow);
#undef H
    return nullptr;
}
} // namespace glvk
#endif
