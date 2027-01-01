#pragma once
#include <vulkan/vulkan.h>
#include <cstdint>
#include <memory>
#include <vector>

struct wl_display;
struct wl_surface;

namespace glvk {

constexpr uint32_t kSlots = 2;

// รายละเอียด dma-buf ที่ Vulkan export ให้ EGL import
struct DmaBufImage {
    int fd = -1;               // ผู้เรียกเป็นเจ้าของ fd
    uint64_t modifier = 0;
    uint32_t offset = 0, stride = 0;
};

class VkBridge {
public:
    static std::unique_ptr<VkBridge> create(wl_display*, wl_surface*);
    ~VkBridge();

    // สร้าง shared images ใหม่ตามขนาดเกม; eglModifiers = modifier ที่ฝั่ง EGL import ได้
    bool createShared(uint32_t w, uint32_t h, const std::vector<uint64_t>& eglModifiers,
                      DmaBufImage out[kSlots]);
    // รอจน Vulkan อ่าน slot นี้เสร็จ (GL จึงเขียนทับได้อย่างปลอดภัย)
    bool waitSlot(uint32_t slot);
    // fenceFd = native fence ของ GL (รับ ownership เสมอ), -1 = GL เสร็จแล้ว
    void present(uint32_t slot, int fenceFd, uint32_t winW, uint32_t winH);

private:
    struct Shared {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkSemaphore glDone = VK_NULL_HANDLE;
        VkSemaphore acquired = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
    };

    bool init(wl_display*, wl_surface*);
    bool initDevice();
    bool createSwapchain(uint32_t w, uint32_t h);
    void destroyShared();
    bool initialRelease();

    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice phys_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t family_ = 0;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkCommandPool pool_ = VK_NULL_HANDLE;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkExtent2D extent_{}, requested_{}, sharedExtent_{};
    std::vector<VkImage> swapImages_;
    std::vector<VkSemaphore> renderDone_;   // หนึ่งตัวต่อ swapchain image
    bool stale_ = true;
    bool lowLatency_ = true;

    Shared shared_[kSlots];

    PFN_vkGetMemoryFdKHR getMemoryFd_ = nullptr;
    PFN_vkImportSemaphoreFdKHR importSemaphoreFd_ = nullptr;
    PFN_vkGetImageDrmFormatModifierPropertiesEXT getImageModifier_ = nullptr;
};

} // namespace glvk
