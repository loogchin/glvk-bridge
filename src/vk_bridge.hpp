#pragma once
#include <vulkan/vulkan.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

struct wl_display;
struct wl_surface;
typedef struct _XDisplay Display;
typedef unsigned long Window;

namespace glvk {

constexpr uint32_t kSlots = 4; // 4-slot ring buffer สำหรับจับคู่กับ swapchain ที่ลึกขึ้นเมื่อใช้ frame-gen

// ข้อมูล memory + semaphore fd ที่ Vulkan export ให้ GL import ผ่าน OPAQUE_FD
struct SharedExport {
    int memFd = -1;
    uint64_t memSize = 0;
    int glDoneFd = -1;
    int vkDoneFd = -1;
};

class VkBridge {
public:
    static std::unique_ptr<VkBridge> createWayland(wl_display* dpy, wl_surface* surf,
                                                   const uint8_t* glUuid, bool glHasBgra8);
    static std::unique_ptr<VkBridge> createXlib(Display* dpy, Window win,
                                                const uint8_t* glUuid, bool glHasBgra8);
    ~VkBridge();

    // เลือก format คู่กันระหว่าง GL กับ Vulkan swapchain
    bool useBgra8() const { return sharedFormat_ == VK_FORMAT_B8G8R8A8_UNORM; }

    // หยุด worker ชั่วคราว, สร้าง shared images + semaphores ใหม่, แล้วเริ่ม worker ใหม่
    bool createShared(uint32_t w, uint32_t h, SharedExport out[kSlots]);

    // เรียกจาก OpenGL thread เท่านั้น: ขอ slot ที่ FREE แบบ non-blocking (recycle GL_READY เก่าถ้ามี)
    bool acquireGlSlot(uint32_t& outSlot, bool& outWaitGlDone);

    // เรียกจาก OpenGL thread เท่านั้น: ประกาศ slot เป็น latest GL_READY แล้วปลุก worker thread
    void publishGlSlot(uint32_t slot, uint32_t winW, uint32_t winH, bool alreadyFlipped);

private:
    enum class Platform { Wayland, Xlib };
    enum class SlotState : uint8_t { Free, GlReady, VkInFlight };

    bool initWayland(wl_display* dpy, wl_surface* surf, const uint8_t* glUuid, bool glHasBgra8);
    bool initXlib(Display* dpy, Window win, const uint8_t* glUuid, bool glHasBgra8);
    bool initDevice(const uint8_t* glUuid, bool glHasBgra8);
    bool createSwapchain(uint32_t w, uint32_t h);
    void destroyShared();
    bool initialRelease();
    bool waitSlot(uint32_t slot);
    void drainGlDone(uint32_t slot);
    void presentSlot(uint32_t slot, uint32_t winW, uint32_t winH, bool alreadyFlipped);
    void startWorker();
    void stopWorker();
    void workerLoop();

    struct Shared {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkSemaphore glDone = VK_NULL_HANDLE;
        VkSemaphore vkDone = VK_NULL_HANDLE;
        VkSemaphore imageAvailable = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
    };

    Platform platform_ = Platform::Wayland;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice phys_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t family_ = 0;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkCommandPool pool_ = VK_NULL_HANDLE;

    VkFormat swapFormat_ = VK_FORMAT_B8G8R8A8_UNORM;
    VkFormat sharedFormat_ = VK_FORMAT_R8G8B8A8_UNORM;
    VkColorSpaceKHR colorSpace_ = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkExtent2D extent_{}, requested_{}, sharedExtent_{};
    std::vector<VkImage> swapImages_;
    std::vector<VkSemaphore> renderDone_; // หนึ่งตัวต่อ swapchain image (ไม่มี fence ผูกกับ imageIndex)
    bool stale_ = true;
    bool lowLatency_ = false;

    Shared shared_[kSlots];

    // Ring-buffer & background worker synchronization
    std::mutex mtx_;
    std::condition_variable cv_;
    std::thread worker_;
    bool stop_ = false;
    SlotState slotState_[kSlots] = {SlotState::Free, SlotState::Free, SlotState::Free, SlotState::Free};
    bool pendingGlDone_[kSlots] = {};
    bool flipped_[kSlots] = {};
    std::atomic<int> latestReadySlot_{-1};
    uint64_t frameCounter_ = 0;
    uint32_t targetW_ = 0;
    uint32_t targetH_ = 0;

    PFN_vkGetMemoryFdKHR getMemoryFd_ = nullptr;
    PFN_vkGetSemaphoreFdKHR getSemaphoreFd_ = nullptr;
};

} // namespace glvk