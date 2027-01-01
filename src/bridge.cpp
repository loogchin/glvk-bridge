#include "bridge.hpp"
#include <wayland-egl-backend.h>
#include <drm_fourcc.h>
#include <algorithm>
#include <cstring>
#include <unistd.h>
#include <vector>

namespace glvk {
namespace {

// bind wl_compositor บน event queue ของเราเอง เพื่อไม่แย่ง event ของเกม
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
    // queue ต้องมีชีวิตอยู่ตราบที่ proxy ยังใช้อยู่ จึงไม่ destroy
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
#define L(field, name) f.field = glProc<decltype(f.field)>(name); ok &= f.field != nullptr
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

// เก็บ state ของเกมทั้งหมดที่เราแตะ แล้วคืนใน destructor (ทุก return path)
struct StateGuard {
    GLint readFbo = 0, drawFbo = 0, texture = 0, defaultReadBuffer = 0;
    GLboolean scissor = GL_FALSE, srgb = GL_FALSE;
    bool desktop;
    StateGuard() : desktop(REAL(eglQueryAPI)() == EGL_OPENGL_API) {
        gl().GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
        gl().GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
        gl().GetIntegerv(GL_TEXTURE_BINDING_2D, &texture); // ของ active unit ปัจจุบัน
        scissor = gl().IsEnabled(GL_SCISSOR_TEST);
        if (desktop) srgb = gl().IsEnabled(GL_FRAMEBUFFER_SRGB);
        // GL_READ_BUFFER เป็น state ของ FBO แต่ละตัว ต้อง query ขณะ bind FBO 0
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
    query(dpy, DRM_FORMAT_ARGB8888, n, mods.data(), externalOnly.data(), &n);
    std::vector<uint64_t> out;
    for (EGLint i = 0; i < n; ++i)
        if (!externalOnly[i]) out.push_back(mods[i]); // external-only ใช้เป็น FBO ไม่ได้
    return out;
}

} // namespace

std::unique_ptr<Surface> createSurface(EGLDisplay dpy, wl_display* wl, EGLConfig cfg,
                                       wl_egl_window* win, const EGLint* attribs) {
    if (!win || win->version < 3 || !win->surface) return nullptr;
    // ตรวจ extension ก่อน "ยึด" หน้าต่าง ถ้าขาดให้ fallback เป็น EGL ปกติ
    const char* ext = REAL(eglQueryString)(dpy, EGL_EXTENSIONS);
    for (const char* need : {"EGL_EXT_image_dma_buf_import_modifiers",
                             "EGL_ANDROID_native_fence_sync", "EGL_KHR_fence_sync"}) {
        if (!ext || !std::strstr(ext, need)) { GLVK_LOG("missing %s, passthrough", need); return nullptr; }
    }
    wl_compositor* comp = compositorFor(wl);
    if (!comp) return nullptr;

    auto s = std::make_unique<Surface>();
    s->display = dpy;
    s->gameWindow = win;
    s->vk = VkBridge::create(wl, win->surface);
    if (!s->vk) { GLVK_LOG("Vulkan init failed, passthrough"); return nullptr; }

    s->dummySurface = wl_compositor_create_surface(comp);
    s->dummyWindow = wl_egl_window_create(s->dummySurface, std::max(win->width, 1), std::max(win->height, 1));
    s->egl = REAL(eglCreateWindowSurface)(dpy, cfg, reinterpret_cast<EGLNativeWindowType>(s->dummyWindow), attribs);
    if (s->egl == EGL_NO_SURFACE) return nullptr;
    GLVK_LOG("redirected wl_surface %p to Vulkan (%dx%d)",
             static_cast<void*>(win->surface), win->width, win->height);
    return s;
}

Surface::~Surface() {
    vk.reset(); // Vulkan ต้องจบก่อนเกมทำลาย wl_surface
    releaseGl();
    if (egl != EGL_NO_SURFACE) REAL(eglDestroySurface)(display, egl);
    if (dummyWindow) wl_egl_window_destroy(dummyWindow);
    if (dummySurface) wl_surface_destroy(dummySurface);
}

void Surface::releaseGl() {
    // ลบชื่อ GL ได้เฉพาะเมื่อ context เดิม current อยู่ (FBO ไม่ share ข้าม context)
    if (context != EGL_NO_CONTEXT && REAL(eglGetCurrentContext)() == context) {
        gl().DeleteFramebuffers(kSlots, fbos);
        gl().DeleteTextures(kSlots, textures);
    }
    auto destroy = glProc<PFNEGLDESTROYIMAGEKHRPROC>("eglDestroyImageKHR");
    for (auto& img : images) {
        if (img) destroy(display, img);
        img = EGL_NO_IMAGE_KHR;
    }
    std::memset(fbos, 0, sizeof fbos);
    std::memset(textures, 0, sizeof textures);
    context = EGL_NO_CONTEXT;
    width = height = 0;
}

// swap ก่อนเพื่อปล่อย back buffer แล้วค่อย resize: Mesa จึงใช้ขนาดใหม่ทันที
// surface ลับไม่มี role จึงไม่ขึ้นจอ, interval 0 กันการค้างรอ frame callback
void Surface::resizeDummy(int w, int h) {
    REAL(eglSwapInterval)(display, 0);
    REAL(eglSwapBuffers)(display, egl);
    realWindowResize(dummyWindow, w, h, 0, 0);
}

// เรียกภายใต้ StateGuard เท่านั้น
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
        if (dma[i].fd >= 0) close(dma[i].fd); // EGL ไม่ยึด fd
    }
    if (ok) { width = w; height = h; next = 0; }
    return ok;
}

void Surface::captureAndPresent() {
    if (broken || !gl().ok) return;
    const int winW = std::max(gameWindow->width, 1), winH = std::max(gameWindow->height, 1);

    // ขนาดจริงของภาพเฟรมนี้คือขนาดของ dummy surface (ก่อน resize)
    EGLint w = 0, h = 0;
    REAL(eglQuerySurface)(display, egl, EGL_WIDTH, &w);
    REAL(eglQuerySurface)(display, egl, EGL_HEIGHT, &h);
    if (w <= 0 || h <= 0) return;

    int fenceFd = -1;
    uint32_t slot = 0;
    {
        StateGuard guard;
        if (context != REAL(eglGetCurrentContext)() || w != width || h != height) {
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
        // 1:1 ไม่กลับแกน จึง resolve MSAA ได้ (กลับแกน Y ฝั่ง Vulkan)
        gl().BlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);

        EGLSyncKHR sync = gl().CreateSync(display, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr);
        gl().Flush(); // fd จะมีค่าก็ต่อเมื่อ flush แล้ว
        if (sync != EGL_NO_SYNC_KHR) {
            fenceFd = gl().DupFenceFd(display, sync);
            gl().DestroySync(display, sync);
        }
        if (fenceFd < 0) gl().Finish(); // fallback: รอฝั่ง CPU
    } // คืน state ของเกมก่อนเข้า Vulkan

    vk->present(slot, fenceFd, uint32_t(winW), uint32_t(winH));

    // สำรอง: ขนาดเปลี่ยนโดยไม่ผ่าน hook หรือ resize มาจาก thread อื่น
    if (winW != w || winH != h) resizeDummy(winW, winH);
    gameWindow->attached_width = winW;
    gameWindow->attached_height = winH;
}

} // namespace glvk
