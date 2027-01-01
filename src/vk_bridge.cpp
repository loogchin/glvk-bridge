#include "vk_bridge.hpp"
#include "common.hpp"
#include <algorithm>
#include <cstring>
#include <string>
#include <unistd.h>

namespace glvk {
namespace {

constexpr VkFormat kFormat = VK_FORMAT_B8G8R8A8_UNORM; // ตรงกับ DRM_FORMAT_ARGB8888
constexpr uint64_t kTimeoutNs = 1'000'000'000ull;

#define VKCHECK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { \
    GLVK_LOG("%s failed: %d (%s:%d)", #x, int(r_), __FILE__, __LINE__); return false; } } while (0)

const char* const kDeviceExts[] = {
    VK_KHR_SWAPCHAIN_EXTENSION_NAME,
    VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
    VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME,
    VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME,
    VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME,
    VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME,
    VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME,
};

void barrier(VkCommandBuffer cmd, VkImage image,
             VkImageLayout from, VkImageLayout to,
             VkAccessFlags srcAccess, VkAccessFlags dstAccess,
             VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage,
             uint32_t srcQ = VK_QUEUE_FAMILY_IGNORED, uint32_t dstQ = VK_QUEUE_FAMILY_IGNORED) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = srcAccess;
    b.dstAccessMask = dstAccess;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = srcQ;
    b.dstQueueFamilyIndex = dstQ;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

VkPresentModeKHR choosePresentMode(VkPhysicalDevice p, VkSurfaceKHR s) {
    VkPresentModeKHR want = VK_PRESENT_MODE_FIFO_KHR; // ค่าเริ่มต้น: pacing สม่ำเสมอ
    if (const char* e = std::getenv("GLVK_PRESENT_MODE")) {
        if (!std::strcmp(e, "mailbox")) want = VK_PRESENT_MODE_MAILBOX_KHR;
        else if (!std::strcmp(e, "immediate")) want = VK_PRESENT_MODE_IMMEDIATE_KHR;
    }
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(p, s, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(p, s, &n, modes.data());
    return std::find(modes.begin(), modes.end(), want) != modes.end() ? want : VK_PRESENT_MODE_FIFO_KHR;
}

} // namespace

std::unique_ptr<VkBridge> VkBridge::create(wl_display* d, wl_surface* s) {
    std::unique_ptr<VkBridge> b(new VkBridge);
    if (!b->init(d, s)) return nullptr;
    return b;
}

bool VkBridge::init(wl_display* dpy, wl_surface* surf) {
    const char* low = std::getenv("GLVK_LOW_LATENCY");
    lowLatency_ = !low || std::strcmp(low, "0");
    const char* exts[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME};
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "glvk-bridge";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = exts;
    VKCHECK(vkCreateInstance(&ici, nullptr, &instance_)); // implicit layers (MAKO) โหลดตรงนี้

    VkWaylandSurfaceCreateInfoKHR sci{VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR};
    sci.display = dpy;
    sci.surface = surf; // wl_surface ตัวจริงของเกม: มีแค่ Vulkan ที่ attach/commit buffer
    VKCHECK(vkCreateWaylandSurfaceKHR(instance_, &sci, nullptr, &surface_));
    return initDevice();
}

bool VkBridge::initDevice() {
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance_, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n);
    vkEnumeratePhysicalDevices(instance_, &n, devs.data());

    const char* forced = std::getenv("GLVK_DEVICE");
    for (uint32_t i = 0; i < n && !phys_; ++i) {
        if (forced && std::strtoul(forced, nullptr, 10) != i) continue;
        uint32_t ne = 0;
        vkEnumerateDeviceExtensionProperties(devs[i], nullptr, &ne, nullptr);
        std::vector<VkExtensionProperties> have(ne);
        vkEnumerateDeviceExtensionProperties(devs[i], nullptr, &ne, have.data());
        bool all = true;
        for (const char* want : kDeviceExts) {
            bool found = false;
            for (auto& e : have) found |= !std::strcmp(e.extensionName, want);
            if (!found) { GLVK_LOG("device %u lacks %s", i, want); all = false; }
        }
        if (!all) continue;
        uint32_t nq = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &nq, nullptr);
        std::vector<VkQueueFamilyProperties> q(nq);
        vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &nq, q.data());
        for (uint32_t f = 0; f < nq; ++f) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(devs[i], f, surface_, &present);
            if (present && (q[f].queueFlags & VK_QUEUE_GRAPHICS_BIT)) { // vkCmdBlitImage ต้องใช้ graphics
                phys_ = devs[i];
                family_ = f;
                break;
            }
        }
    }
    if (!phys_) { GLVK_LOG("no suitable Vulkan device"); return false; }

    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = family_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = uint32_t(std::size(kDeviceExts));
    dci.ppEnabledExtensionNames = kDeviceExts;
    VKCHECK(vkCreateDevice(phys_, &dci, nullptr, &device_));
    vkGetDeviceQueue(device_, family_, 0, &queue_);

#define LOAD(member, name) member = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device_, #name)); \
    if (!member) return false
    LOAD(getMemoryFd_, vkGetMemoryFdKHR);
    LOAD(importSemaphoreFd_, vkImportSemaphoreFdKHR);
    LOAD(getImageModifier_, vkGetImageDrmFormatModifierPropertiesEXT);
#undef LOAD

    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = family_;
    VKCHECK(vkCreateCommandPool(device_, &pci, nullptr, &pool_));

    for (auto& s : shared_) {
        VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VKCHECK(vkCreateSemaphore(device_, &sem, nullptr, &s.glDone));
        VKCHECK(vkCreateSemaphore(device_, &sem, nullptr, &s.acquired));
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VKCHECK(vkCreateFence(device_, &fci, nullptr, &s.fence));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = pool_;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        VKCHECK(vkAllocateCommandBuffers(device_, &ai, &s.cmd));
    }
    return true;
}

bool VkBridge::createShared(uint32_t w, uint32_t h, const std::vector<uint64_t>& eglMods,
                            DmaBufImage out[kSlots]) {
    destroyShared();
    sharedExtent_ = {w, h};

    // หา modifier ที่ใช้ได้ทั้ง Vulkan และ EGL (เอาเฉพาะ single-plane)
    VkDrmFormatModifierPropertiesListEXT list{VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT};
    VkFormatProperties2 fp{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &list};
    vkGetPhysicalDeviceFormatProperties2(phys_, kFormat, &fp);
    std::vector<VkDrmFormatModifierPropertiesEXT> props(list.drmFormatModifierCount);
    list.pDrmFormatModifierProperties = props.data();
    vkGetPhysicalDeviceFormatProperties2(phys_, kFormat, &fp);
    std::vector<uint64_t> mods;
    for (auto& p : props) {
        if (p.drmFormatModifierPlaneCount == 1 &&
            (p.drmFormatModifierTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) &&
            std::find(eglMods.begin(), eglMods.end(), p.drmFormatModifier) != eglMods.end())
            mods.push_back(p.drmFormatModifier);
    }
    if (mods.empty()) { GLVK_LOG("no common DRM format modifier"); return false; }

    for (uint32_t i = 0; i < kSlots; ++i) {
        VkImageDrmFormatModifierListCreateInfoEXT ml{VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT};
        ml.drmFormatModifierCount = uint32_t(mods.size());
        ml.pDrmFormatModifiers = mods.data();
        VkExternalMemoryImageCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, &ml};
        ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ext};
        ic.imageType = VK_IMAGE_TYPE_2D;
        ic.format = kFormat;
        ic.extent = {w, h, 1};
        ic.mipLevels = ic.arrayLayers = 1;
        ic.samples = VK_SAMPLE_COUNT_1_BIT;
        ic.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
        ic.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        VKCHECK(vkCreateImage(device_, &ic, nullptr, &shared_[i].image));

        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(device_, shared_[i].image, &req);
        VkPhysicalDeviceMemoryProperties mp;
        vkGetPhysicalDeviceMemoryProperties(phys_, &mp);
        uint32_t type = UINT32_MAX;
        for (uint32_t t = 0; t < mp.memoryTypeCount; ++t) {
            if (!(req.memoryTypeBits & (1u << t))) continue;
            if (type == UINT32_MAX) type = t;
            if (mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) { type = t; break; }
        }
        VkMemoryDedicatedAllocateInfo ded{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        ded.image = shared_[i].image;
        VkExportMemoryAllocateInfo exp{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &ded};
        exp.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &exp};
        ma.allocationSize = req.size;
        ma.memoryTypeIndex = type;
        VKCHECK(vkAllocateMemory(device_, &ma, nullptr, &shared_[i].memory));
        VKCHECK(vkBindImageMemory(device_, shared_[i].image, shared_[i].memory, 0));

        VkImageDrmFormatModifierPropertiesEXT chosen{VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES_EXT};
        VKCHECK(getImageModifier_(device_, shared_[i].image, &chosen));
        VkImageSubresource sub{VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT, 0, 0};
        VkSubresourceLayout layout;
        vkGetImageSubresourceLayout(device_, shared_[i].image, &sub, &layout);
        VkMemoryGetFdInfoKHR gi{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
        gi.memory = shared_[i].memory;
        gi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        VKCHECK(getMemoryFd_(device_, &gi, &out[i].fd));
        out[i].modifier = chosen.drmFormatModifier;
        out[i].offset = uint32_t(layout.offset);
        out[i].stride = uint32_t(layout.rowPitch);
    }
    return initialRelease();
}

// UNDEFINED -> GENERAL แล้วยก ownership ให้ FOREIGN (GL) ครั้งเดียวตอนสร้าง
bool VkBridge::initialRelease() {
    VkCommandBuffer cmd = shared_[0].cmd;
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VKCHECK(vkBeginCommandBuffer(cmd, &bi));
    for (auto& s : shared_)
        barrier(cmd, s.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, 0,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                family_, VK_QUEUE_FAMILY_FOREIGN_EXT);
    VKCHECK(vkEndCommandBuffer(cmd));
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    VKCHECK(vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE));
    VKCHECK(vkQueueWaitIdle(queue_));
    return true;
}

bool VkBridge::createSwapchain(uint32_t w, uint32_t h) {
    vkDeviceWaitIdle(device_);
    VkSurfaceCapabilitiesKHR caps;
    VKCHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys_, surface_, &caps));
    // Wayland: currentExtent = 0xFFFFFFFF แปลว่า client กำหนดขนาดเอง
    VkExtent2D ext = caps.currentExtent;
    if (ext.width == UINT32_MAX)
        ext = {std::clamp(w, caps.minImageExtent.width, caps.maxImageExtent.width),
               std::clamp(h, caps.minImageExtent.height, caps.maxImageExtent.height)};
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return false;

    uint32_t count = std::max(2u, caps.minImageCount);
    if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);

    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = surface_;
    ci.minImageCount = count;
    ci.imageFormat = kFormat;
    ci.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    ci.imageExtent = ext;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                    (caps.supportedUsageFlags & (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
        ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
    ci.presentMode = choosePresentMode(phys_, surface_);
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = swapchain_;

    VkSwapchainKHR next = VK_NULL_HANDLE;
    VKCHECK(vkCreateSwapchainKHR(device_, &ci, nullptr, &next));
    if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = next;
    extent_ = ext;
    requested_ = {w, h};

    for (auto s : renderDone_) vkDestroySemaphore(device_, s, nullptr);
    uint32_t n = 0;
    vkGetSwapchainImagesKHR(device_, swapchain_, &n, nullptr);
    swapImages_.resize(n);
    vkGetSwapchainImagesKHR(device_, swapchain_, &n, swapImages_.data());
    renderDone_.assign(n, VK_NULL_HANDLE);
    VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (auto& s : renderDone_) VKCHECK(vkCreateSemaphore(device_, &sem, nullptr, &s));
    stale_ = false;
    GLVK_LOG("swapchain %ux%u images=%u presentMode=%d", ext.width, ext.height, n, int(ci.presentMode));
    return true;
}

bool VkBridge::waitSlot(uint32_t slot) {
    return vkWaitForFences(device_, 1, &shared_[slot].fence, VK_TRUE, kTimeoutNs) == VK_SUCCESS;
}

void VkBridge::present(uint32_t slot, int fenceFd, uint32_t winW, uint32_t winH) {
    Shared& s = shared_[slot];
    auto drop = [&] { if (fenceFd >= 0) close(fenceFd); };

    uint32_t index = 0;
    VkResult r = VK_ERROR_OUT_OF_DATE_KHR;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (stale_ || requested_.width != winW || requested_.height != winH)
            if (!createSwapchain(winW, winH)) return drop();
        // timeout สั้น: หน้าต่างถูกบังอยู่ compositor อาจไม่คืน image
        r = vkAcquireNextImageKHR(device_, swapchain_, 100'000'000ull, s.acquired, VK_NULL_HANDLE, &index);
        if (r != VK_ERROR_OUT_OF_DATE_KHR) break;
        stale_ = true;
    }
    if (r == VK_SUBOPTIMAL_KHR) stale_ = true;       // ใช้เฟรมนี้ แล้วค่อยสร้างใหม่
    else if (r != VK_SUCCESS) return drop();         // timeout / error: ข้ามเฟรม

    // import native fence ของ GL เป็น binary semaphore (ชั่วคราว, ใช้ครั้งเดียว)
    VkImportSemaphoreFdInfoKHR imp{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR};
    imp.semaphore = s.glDone;
    imp.flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT;
    imp.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
    imp.fd = fenceFd; // -1 ถือว่า signaled แล้วตามสเปก SYNC_FD
    if (importSemaphoreFd_(device_, &imp) != VK_SUCCESS) {
        GLVK_LOG("vkImportSemaphoreFdKHR failed");
        stale_ = true; // ทิ้ง image ที่ acquire มาโดยสร้าง swapchain ใหม่
        // semaphore นี้มี signal ค้างอยู่ ใช้ซ้ำไม่ได้ ต้องสร้างใหม่
        vkDeviceWaitIdle(device_);
        vkDestroySemaphore(device_, s.acquired, nullptr);
        VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        vkCreateSemaphore(device_, &sem, nullptr, &s.acquired);
        return drop();
    }
    // import สำเร็จ: Vulkan เป็นเจ้าของ fd แล้ว ห้าม close

    VkImage dst = swapImages_[index];
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(s.cmd, &bi);
    constexpr auto T = VK_PIPELINE_STAGE_TRANSFER_BIT;
    barrier(s.cmd, s.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            0, VK_ACCESS_TRANSFER_READ_BIT, T, T, VK_QUEUE_FAMILY_FOREIGN_EXT, family_);
    barrier(s.cmd, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            0, VK_ACCESS_TRANSFER_WRITE_BIT, T, T);

    VkImageBlit blit{};
    blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    // กลับแกน Y: แถว 0 ของ GL คือด้านล่างของภาพ
    blit.srcOffsets[0] = {0, int32_t(sharedExtent_.height), 0};
    blit.srcOffsets[1] = {int32_t(sharedExtent_.width), 0, 1};
    blit.dstOffsets[1] = {int32_t(extent_.width), int32_t(extent_.height), 1};
    vkCmdBlitImage(s.cmd, s.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

    barrier(s.cmd, s.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
            VK_ACCESS_TRANSFER_READ_BIT, 0, T, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            family_, VK_QUEUE_FAMILY_FOREIGN_EXT);
    barrier(s.cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_ACCESS_TRANSFER_WRITE_BIT, 0, T, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    vkEndCommandBuffer(s.cmd);

    const VkSemaphore waits[] = {s.glDone, s.acquired};
    const VkPipelineStageFlags stages[] = {T, T};
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 2;
    si.pWaitSemaphores = waits;
    si.pWaitDstStageMask = stages;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &s.cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &renderDone_[index];
    vkResetFences(device_, 1, &s.fence);
    if (vkQueueSubmit(queue_, 1, &si, s.fence) != VK_SUCCESS) {
        GLVK_LOG("vkQueueSubmit failed (device lost?)");
        return;
    }

    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &renderDone_[index];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain_;
    pi.pImageIndices = &index;
    r = vkQueuePresentKHR(queue_, &pi); // <- MAKO ดักตรงนี้
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) stale_ = true;
    else if (r != VK_SUCCESS) GLVK_LOG("vkQueuePresentKHR: %d", int(r));

    // รอหลัง present: เกมเริ่มอ่าน input ของเฟรมถัดไปเมื่อ GPU ทำเฟรมนี้เสร็จแล้ว
    if (lowLatency_) vkWaitForFences(device_, 1, &s.fence, VK_TRUE, kTimeoutNs);
}

void VkBridge::destroyShared() {
    if (!device_) return;
    vkDeviceWaitIdle(device_);
    for (auto& s : shared_) {
        if (s.image) vkDestroyImage(device_, s.image, nullptr);
        if (s.memory) vkFreeMemory(device_, s.memory, nullptr);
        s.image = VK_NULL_HANDLE;
        s.memory = VK_NULL_HANDLE;
    }
}

VkBridge::~VkBridge() {
    if (device_) {
        destroyShared();
        if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        for (auto s : renderDone_) vkDestroySemaphore(device_, s, nullptr);
        for (auto& s : shared_) {
            vkDestroySemaphore(device_, s.glDone, nullptr);
            vkDestroySemaphore(device_, s.acquired, nullptr);
            vkDestroyFence(device_, s.fence, nullptr);
        }
        if (pool_) vkDestroyCommandPool(device_, pool_, nullptr);
        vkDestroyDevice(device_, nullptr);
    }
    if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
    if (instance_) vkDestroyInstance(instance_, nullptr);
}

} // namespace glvk
