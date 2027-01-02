#pragma once
#include <vulkan/vulkan.h>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

struct wl_display;
struct wl_surface;
struct _XDisplay;

namespace glvk {

constexpr uint32_t kSlots = 2;

// DMA-BUF metadata exported by Vulkan for EGL import
struct DmaBufImage {
    int fd = -1;               // caller owns fd
    uint64_t modifier = 0;
    uint32_t offset = 0, stride = 0;
};

// OPAQUE_FD metadata exported by Vulkan for GLX import (GL_EXT_memory_object_fd / GL_EXT_semaphore_fd)
struct OpaqueImage {
    int memFd = -1;            // GL takes ownership on import
    int semFd = -1;            // GL takes ownership on import
    uint64_t allocSize = 0;
};

class VkBridge {
public:
    static std::unique_ptr<VkBridge> create(wl_display*, wl_surface*);
#ifdef GLVK_ENABLE_X11
    static std::unique_ptr<VkBridge> createXlib(_XDisplay*, unsigned long window,
                                                bool opaqueMode = false,
                                                const uint8_t* requiredUuid = nullptr);
#endif
    ~VkBridge();

    // DMA-BUF path (EGL on Wayland or X11)
    bool probeInterop(const std::vector<uint64_t>& eglModifiers, DmaBufImage& out);
    bool createShared(uint32_t w, uint32_t h, const std::vector<uint64_t>& eglModifiers,
                      DmaBufImage out[kSlots]);

    // OPAQUE_FD path (GLX on X11/XWayland)
    bool probeOpaque();
    bool createSharedOpaque(uint32_t w, uint32_t h, OpaqueImage out[kSlots]);

    // Wait until Vulkan finishes reading this slot (safe for GL to overwrite)
    bool waitSlot(uint32_t slot);
    // fenceFd = GL native sync fd (always takes ownership), -1 = GL already finished
    void present(uint32_t slot, int fenceFd, uint32_t winW, uint32_t winH);
    // Present in opaque-fd mode (reuses the slot's exported binary semaphore)
    void presentOpaque(uint32_t slot, uint32_t winW, uint32_t winH);

private:
    enum class SurfaceKind { Wayland, Xlib };

    struct Shared {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkSemaphore glDone = VK_NULL_HANDLE;
        VkSemaphore acquired = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
    };

    struct PresentJob {
        uint32_t slot = 0;
        int fenceFd = -1;
        uint32_t winW = 0, winH = 0;
        bool opaque = false;
    };

    bool initWayland(wl_display*, wl_surface*);
#ifdef GLVK_ENABLE_X11
    bool initXlib(_XDisplay*, unsigned long window, bool opaqueMode, const uint8_t* requiredUuid);
#endif
    bool initCommon();
    bool initDevice(const uint8_t* requiredUuid);
    std::vector<uint64_t> commonModifiers(const std::vector<uint64_t>& eglModifiers) const;
    bool createOneDmaBuf(uint32_t w, uint32_t h, const std::vector<uint64_t>& mods,
                         VkImage& outImg, VkDeviceMemory& outMem, DmaBufImage& outInfo) const;
    bool createOneOpaque(uint32_t w, uint32_t h, VkImage& outImg, VkDeviceMemory& outMem,
                         VkSemaphore& outSem, OpaqueImage& outInfo) const;
    bool createSwapchain(uint32_t w, uint32_t h, const char* reason);
    void destroyShared();
    bool initialRelease(uint32_t dstQueueFamily);
    void presentSync(uint32_t slot, int fenceFd, uint32_t winW, uint32_t winH, bool opaque);
    void presentLoop();
    void drainAsync();
    void flushStats(bool final);

    SurfaceKind kind_ = SurfaceKind::Wayland;
    bool opaqueMode_ = false;

    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice phys_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t family_ = 0;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkCommandPool pool_ = VK_NULL_HANDLE;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkExtent2D extent_{}, requested_{}, sharedExtent_{};
    VkPresentModeKHR activeMode_ = VK_PRESENT_MODE_FIFO_KHR;
    std::vector<VkImage> swapImages_;
    std::vector<VkSemaphore> renderDone_;   // one per swapchain image
    bool stale_ = true;
    const char* staleReason_ = "init";
    bool lowLatency_ = true;
    bool ignoreSuboptimal_ = true;
    bool loggedSuboptimal_ = false;

    // GLVK_ASYNC_PRESENT=1
    bool asyncPresent_ = false;
    std::thread presentThread_;
    std::mutex jobMutex_;
    std::condition_variable jobCv_;
    std::deque<PresentJob> jobs_;
    bool slotInFlight_[kSlots] = {};
    bool stopThread_ = false;

    // GLVK_STATS=1
    bool stats_ = false;
    std::mutex statsMutex_;
    std::chrono::steady_clock::time_point statsLastFrame_{}, statsWindowStart_{};
    std::vector<double> statsFrameMs_;
    double statsAcqMs_ = 0.0, statsPresMs_ = 0.0, statsPreWaitMs_ = 0.0, statsPostWaitMs_ = 0.0;
    uint64_t statsAcqCount_ = 0, statsPresCount_ = 0, statsPreWaitCount_ = 0, statsPostWaitCount_ = 0;

    Shared shared_[kSlots];

    PFN_vkGetMemoryFdKHR getMemoryFd_ = nullptr;
    PFN_vkGetSemaphoreFdKHR getSemaphoreFd_ = nullptr;
    PFN_vkImportSemaphoreFdKHR importSemaphoreFd_ = nullptr;
    PFN_vkGetImageDrmFormatModifierPropertiesEXT getImageModifier_ = nullptr;
};

} // namespace glvk
