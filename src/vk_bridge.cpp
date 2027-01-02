#include "vk_bridge.hpp"
#include "common.hpp"
#include <algorithm>
#include <cstring>
#include <string>
#include <unistd.h>

namespace glvk {
namespace {

constexpr VkFormat kFormat = VK_FORMAT_B8G8R8A8_UNORM;     // DRM_FORMAT_ARGB8888 (DMA-BUF)
constexpr VkFormat kOpaqueFormat = VK_FORMAT_R8G8B8A8_UNORM; // GL_RGBA8 (OPAQUE_FD)
constexpr uint64_t kTimeoutNs = 1'000'000'000ull;

#define VKCHECK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { \
    GLVK_LOG("%s failed: %d (%s:%d)", #x, int(r_), __FILE__, __LINE__); return false; } } while (0)

const char* const kDmaBufExts[] = {
    VK_KHR_SWAPCHAIN_EXTENSION_NAME,
    VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
    VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME,
    VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME,
    VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME,
    VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME,
    VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME,
};

const char* const kOpaqueExts[] = {
    VK_KHR_SWAPCHAIN_EXTENSION_NAME,
    VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
    VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME,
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
    VkPresentModeKHR want = VK_PRESENT_MODE_MAILBOX_KHR; // default: falls back to FIFO if unsupported by the driver
    if (const char* e = std::getenv("GLVK_PRESENT_MODE")) {
        if (!std::strcmp(e, "fifo")) want = VK_PRESENT_MODE_FIFO_KHR;
        else if (!std::strcmp(e, "mailbox")) want = VK_PRESENT_MODE_MAILBOX_KHR;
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
    if (!b->initWayland(d, s)) return nullptr;
    return b;
}

#ifdef GLVK_ENABLE_X11
std::unique_ptr<VkBridge> VkBridge::createXlib(_XDisplay* d, unsigned long window,
                                               bool opaqueMode, const uint8_t* requiredUuid) {
    std::unique_ptr<VkBridge> b(new VkBridge);
    if (!b->initXlib(d, window, opaqueMode, requiredUuid)) return nullptr;
    return b;
}
#endif

bool VkBridge::initCommon() {
    lowLatency_ = envFlag("GLVK_LOW_LATENCY", false);
    asyncPresent_ = envFlag("GLVK_ASYNC_PRESENT", true);
    ignoreSuboptimal_ = envFlag("GLVK_IGNORE_SUBOPTIMAL", true);
    stats_ = envFlag("GLVK_STATS", false);
    if (stats_) statsFrameMs_.reserve(256);
    return true;
}

bool VkBridge::initWayland(wl_display* dpy, wl_surface* surf) {
    kind_ = SurfaceKind::Wayland;
    opaqueMode_ = false;
    initCommon();

    const char* exts[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME};
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "glvk-bridge";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = exts;
    VKCHECK(vkCreateInstance(&ici, nullptr, &instance_));

    VkWaylandSurfaceCreateInfoKHR sci{VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR};
    sci.display = dpy;
    sci.surface = surf;
    VKCHECK(vkCreateWaylandSurfaceKHR(instance_, &sci, nullptr, &surface_));
    if (!initDevice(nullptr)) return false;

    if (asyncPresent_) presentThread_ = std::thread(&VkBridge::presentLoop, this);
    return true;
}

#ifdef GLVK_ENABLE_X11
bool VkBridge::initXlib(_XDisplay* dpy, unsigned long window, bool opaqueMode, const uint8_t* requiredUuid) {
    kind_ = SurfaceKind::Xlib;
    opaqueMode_ = opaqueMode;
    initCommon();

    const char* exts[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_XLIB_SURFACE_EXTENSION_NAME};
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = opaqueMode_ ? "glvk-glx-bridge" : "glvk-x11-bridge";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = exts;
    VKCHECK(vkCreateInstance(&ici, nullptr, &instance_));

    VkXlibSurfaceCreateInfoKHR sci{VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR};
    sci.dpy = dpy;
    sci.window = window;
    VKCHECK(vkCreateXlibSurfaceKHR(instance_, &sci, nullptr, &surface_));
    if (!initDevice(requiredUuid)) return false;

    if (asyncPresent_) presentThread_ = std::thread(&VkBridge::presentLoop, this);
    return true;
}
#endif

bool VkBridge::initDevice(const uint8_t* requiredUuid) {
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance_, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n);
    vkEnumeratePhysicalDevices(instance_, &n, devs.data());

    const char* const* wantExts = opaqueMode_ ? kOpaqueExts : kDmaBufExts;
    const uint32_t wantCount = opaqueMode_ ? uint32_t(std::size(kOpaqueExts)) : uint32_t(std::size(kDmaBufExts));

    const char* forced = std::getenv("GLVK_DEVICE");
    for (uint32_t i = 0; i < n && !phys_; ++i) {
        if (forced && std::strtoul(forced, nullptr, 10) != i) continue;

        if (requiredUuid) {
            VkPhysicalDeviceIDProperties idp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
            VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &idp};
            vkGetPhysicalDeviceProperties2(devs[i], &p2);
            if (std::memcmp(idp.deviceUUID, requiredUuid, VK_UUID_SIZE) != 0) continue;
        }

        uint32_t ne = 0;
        vkEnumerateDeviceExtensionProperties(devs[i], nullptr, &ne, nullptr);
        std::vector<VkExtensionProperties> have(ne);
        vkEnumerateDeviceExtensionProperties(devs[i], nullptr, &ne, have.data());
        bool all = true;
        for (uint32_t k = 0; k < wantCount; ++k) {
            bool found = false;
            for (auto& e : have) found |= !std::strcmp(e.extensionName, wantExts[k]);
            if (!found) { GLVK_LOG("device %u lacks %s", i, wantExts[k]); all = false; }
        }
        if (!all) continue;

        if (opaqueMode_) {
            VkFormatProperties fp{};
            vkGetPhysicalDeviceFormatProperties(devs[i], kOpaqueFormat, &fp);
            if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)) {
                GLVK_LOG("device %u lacks BLIT_SRC for R8G8B8A8_UNORM", i);
                continue;
            }
        }

        uint32_t nq = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &nq, nullptr);
        std::vector<VkQueueFamilyProperties> q(nq);
        vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &nq, q.data());
        for (uint32_t f = 0; f < nq; ++f) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(devs[i], f, surface_, &present);
            if (present && (q[f].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                phys_ = devs[i];
                family_ = f;
                break;
            }
        }
    }
    if (!phys_) { GLVK_LOG("no suitable Vulkan device"); return false; }

    VkPhysicalDeviceProperties dp{};
    vkGetPhysicalDeviceProperties(phys_, &dp);
    GLVK_LOG("using Vulkan device: %s (queue family %u, wsi=%s, interop=%s, ll=%d, async=%d, ignoreSubopt=%d)",
             dp.deviceName, family_,
             kind_ == SurfaceKind::Wayland ? "wayland" : "xlib",
             opaqueMode_ ? "opaque-fd" : "dma-buf",
             int(lowLatency_), int(asyncPresent_), int(ignoreSuboptimal_));

    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = family_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = wantCount;
    dci.ppEnabledExtensionNames = wantExts;
    VKCHECK(vkCreateDevice(phys_, &dci, nullptr, &device_));
    vkGetDeviceQueue(device_, family_, 0, &queue_);

#define LOAD(member, name) member = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device_, #name)); \
    if (!member) { GLVK_LOG("missing device proc %s", #name); return false; }
    LOAD(getMemoryFd_, vkGetMemoryFdKHR);
    if (opaqueMode_) {
        LOAD(getSemaphoreFd_, vkGetSemaphoreFdKHR);
    } else {
        LOAD(importSemaphoreFd_, vkImportSemaphoreFdKHR);
        LOAD(getImageModifier_, vkGetImageDrmFormatModifierPropertiesEXT);
    }
#undef LOAD

    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = family_;
    VKCHECK(vkCreateCommandPool(device_, &pci, nullptr, &pool_));

    for (auto& s : shared_) {
        if (!opaqueMode_) {
            VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            VKCHECK(vkCreateSemaphore(device_, &sem, nullptr, &s.glDone));
        }
        VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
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

std::vector<uint64_t> VkBridge::commonModifiers(const std::vector<uint64_t>& eglMods) const {
    VkDrmFormatModifierPropertiesListEXT list{VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT};
    VkFormatProperties2 fp{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &list};
    vkGetPhysicalDeviceFormatProperties2(phys_, kFormat, &fp);
    if (list.drmFormatModifierCount == 0) return {};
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
    return mods;
}

bool VkBridge::createOneDmaBuf(uint32_t w, uint32_t h, const std::vector<uint64_t>& mods,
                               VkImage& outImg, VkDeviceMemory& outMem, DmaBufImage& outInfo) const {
    outImg = VK_NULL_HANDLE;
    outMem = VK_NULL_HANDLE;
    outInfo = {};
    auto cleanup = [&] {
        if (outInfo.fd >= 0) { close(outInfo.fd); outInfo.fd = -1; }
        if (outImg) { vkDestroyImage(device_, outImg, nullptr); outImg = VK_NULL_HANDLE; }
        if (outMem) { vkFreeMemory(device_, outMem, nullptr); outMem = VK_NULL_HANDLE; }
        return false;
    };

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
    if (VkResult r = vkCreateImage(device_, &ic, nullptr, &outImg); r != VK_SUCCESS) {
        GLVK_LOG("vkCreateImage(dma-buf %ux%u) failed: %d", w, h, int(r));
        return cleanup();
    }

    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, outImg, &req);
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(phys_, &mp);
    uint32_t type = UINT32_MAX;
    for (uint32_t t = 0; t < mp.memoryTypeCount; ++t) {
        if (!(req.memoryTypeBits & (1u << t))) continue;
        if (type == UINT32_MAX) type = t;
        if (mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) { type = t; break; }
    }
    if (type == UINT32_MAX) {
        GLVK_LOG("no compatible memory type for dma-buf image");
        return cleanup();
    }

    VkMemoryDedicatedAllocateInfo ded{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    ded.image = outImg;
    VkExportMemoryAllocateInfo exp{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &ded};
    exp.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &exp};
    ma.allocationSize = req.size;
    ma.memoryTypeIndex = type;
    if (VkResult r = vkAllocateMemory(device_, &ma, nullptr, &outMem); r != VK_SUCCESS) {
        GLVK_LOG("vkAllocateMemory(dma-buf) failed: %d", int(r));
        return cleanup();
    }
    if (VkResult r = vkBindImageMemory(device_, outImg, outMem, 0); r != VK_SUCCESS) {
        GLVK_LOG("vkBindImageMemory(dma-buf) failed: %d", int(r));
        return cleanup();
    }

    VkImageDrmFormatModifierPropertiesEXT chosen{VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES_EXT};
    if (VkResult r = getImageModifier_(device_, outImg, &chosen); r != VK_SUCCESS) {
        GLVK_LOG("vkGetImageDrmFormatModifierPropertiesEXT failed: %d", int(r));
        return cleanup();
    }
    VkImageSubresource sub{VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT, 0, 0};
    VkSubresourceLayout layout{};
    vkGetImageSubresourceLayout(device_, outImg, &sub, &layout);
    VkMemoryGetFdInfoKHR gi{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
    gi.memory = outMem;
    gi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    if (VkResult r = getMemoryFd_(device_, &gi, &outInfo.fd); r != VK_SUCCESS) {
        GLVK_LOG("vkGetMemoryFdKHR failed: %d", int(r));
        return cleanup();
    }
    outInfo.modifier = chosen.drmFormatModifier;
    outInfo.offset = uint32_t(layout.offset);
    outInfo.stride = uint32_t(layout.rowPitch);
    return true;
}

bool VkBridge::createOneOpaque(uint32_t w, uint32_t h, VkImage& outImg, VkDeviceMemory& outMem,
                               VkSemaphore& outSem, OpaqueImage& outInfo) const {
    outImg = VK_NULL_HANDLE;
    outMem = VK_NULL_HANDLE;
    outSem = VK_NULL_HANDLE;
    outInfo = {};
    auto cleanup = [&] {
        if (outInfo.memFd >= 0) { close(outInfo.memFd); outInfo.memFd = -1; }
        if (outInfo.semFd >= 0) { close(outInfo.semFd); outInfo.semFd = -1; }
        if (outSem) { vkDestroySemaphore(device_, outSem, nullptr); outSem = VK_NULL_HANDLE; }
        if (outImg) { vkDestroyImage(device_, outImg, nullptr); outImg = VK_NULL_HANDLE; }
        if (outMem) { vkFreeMemory(device_, outMem, nullptr); outMem = VK_NULL_HANDLE; }
        return false;
    };

    VkExternalMemoryImageCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
    ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ext};
    ic.imageType = VK_IMAGE_TYPE_2D;
    ic.format = kOpaqueFormat;
    ic.extent = {w, h, 1};
    ic.mipLevels = ic.arrayLayers = 1;
    ic.samples = VK_SAMPLE_COUNT_1_BIT;
    ic.tiling = VK_IMAGE_TILING_OPTIMAL;
    ic.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (VkResult r = vkCreateImage(device_, &ic, nullptr, &outImg); r != VK_SUCCESS) {
        GLVK_LOG("vkCreateImage(opaque %ux%u) failed: %d", w, h, int(r));
        return cleanup();
    }

    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, outImg, &req);
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(phys_, &mp);
    uint32_t type = UINT32_MAX;
    for (uint32_t t = 0; t < mp.memoryTypeCount; ++t) {
        if (!(req.memoryTypeBits & (1u << t))) continue;
        if (type == UINT32_MAX) type = t;
        if (mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) { type = t; break; }
    }
    if (type == UINT32_MAX) {
        GLVK_LOG("no compatible memory type for opaque image");
        return cleanup();
    }

    VkMemoryDedicatedAllocateInfo ded{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    ded.image = outImg;
    VkExportMemoryAllocateInfo exp{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &ded};
    exp.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &exp};
    ma.allocationSize = req.size;
    ma.memoryTypeIndex = type;
    if (VkResult r = vkAllocateMemory(device_, &ma, nullptr, &outMem); r != VK_SUCCESS) {
        GLVK_LOG("vkAllocateMemory(opaque) failed: %d", int(r));
        return cleanup();
    }
    if (VkResult r = vkBindImageMemory(device_, outImg, outMem, 0); r != VK_SUCCESS) {
        GLVK_LOG("vkBindImageMemory(opaque) failed: %d", int(r));
        return cleanup();
    }

    VkMemoryGetFdInfoKHR mgi{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
    mgi.memory = outMem;
    mgi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    if (VkResult r = getMemoryFd_(device_, &mgi, &outInfo.memFd); r != VK_SUCCESS) {
        GLVK_LOG("vkGetMemoryFdKHR(opaque) failed: %d", int(r));
        return cleanup();
    }
    outInfo.allocSize = req.size;

    VkExportSemaphoreCreateInfo esci{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
    esci.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
    VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &esci};
    if (VkResult r = vkCreateSemaphore(device_, &sci, nullptr, &outSem); r != VK_SUCCESS) {
        GLVK_LOG("vkCreateSemaphore(opaque) failed: %d", int(r));
        return cleanup();
    }
    VkSemaphoreGetFdInfoKHR sgi{VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR};
    sgi.semaphore = outSem;
    sgi.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
    if (VkResult r = getSemaphoreFd_(device_, &sgi, &outInfo.semFd); r != VK_SUCCESS) {
        GLVK_LOG("vkGetSemaphoreFdKHR(opaque) failed: %d", int(r));
        return cleanup();
    }
    return true;
}

bool VkBridge::probeInterop(const std::vector<uint64_t>& eglMods, DmaBufImage& out) {
    auto mods = commonModifiers(eglMods);
    if (mods.empty()) {
        GLVK_LOG("no common DRM format modifier (eglMods=%zu)", eglMods.size());
        return false;
    }
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    const bool ok = createOneDmaBuf(16, 16, mods, img, mem, out);
    if (img) vkDestroyImage(device_, img, nullptr);
    if (mem) vkFreeMemory(device_, mem, nullptr);
    return ok;
}

bool VkBridge::probeOpaque() {
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkSemaphore sem = VK_NULL_HANDLE;
    OpaqueImage info{};
    const bool ok = createOneOpaque(16, 16, img, mem, sem, info);
    if (info.memFd >= 0) close(info.memFd);
    if (info.semFd >= 0) close(info.semFd);
    if (sem) vkDestroySemaphore(device_, sem, nullptr);
    if (img) vkDestroyImage(device_, img, nullptr);
    if (mem) vkFreeMemory(device_, mem, nullptr);
    return ok;
}

void VkBridge::drainAsync() {
    if (!asyncPresent_) return;
    std::unique_lock lock(jobMutex_);
    jobCv_.wait(lock, [&] {
        if (!jobs_.empty()) return false;
        for (bool b : slotInFlight_) if (b) return false;
        return true;
    });
}

bool VkBridge::createShared(uint32_t w, uint32_t h, const std::vector<uint64_t>& eglMods,
                            DmaBufImage out[kSlots]) {
    drainAsync();
    destroyShared();
    for (uint32_t i = 0; i < kSlots; ++i) out[i] = {};
    sharedExtent_ = {w, h};

    auto mods = commonModifiers(eglMods);
    if (mods.empty()) { GLVK_LOG("no common DRM format modifier"); return false; }

    for (uint32_t i = 0; i < kSlots; ++i) {
        if (!createOneDmaBuf(w, h, mods, shared_[i].image, shared_[i].memory, out[i])) {
            for (uint32_t j = 0; j < i; ++j)
                if (out[j].fd >= 0) { close(out[j].fd); out[j].fd = -1; }
            destroyShared();
            return false;
        }
    }
    if (!initialRelease(VK_QUEUE_FAMILY_FOREIGN_EXT)) {
        for (uint32_t i = 0; i < kSlots; ++i)
            if (out[i].fd >= 0) { close(out[i].fd); out[i].fd = -1; }
        destroyShared();
        return false;
    }
    GLVK_LOG("shared dma-buf %ux%u modifier=0x%llx stride=%u offset=%u",
             w, h, static_cast<unsigned long long>(out[0].modifier), out[0].stride, out[0].offset);
    return true;
}

bool VkBridge::createSharedOpaque(uint32_t w, uint32_t h, OpaqueImage out[kSlots]) {
    drainAsync();
    destroyShared();
    for (uint32_t i = 0; i < kSlots; ++i) out[i] = {};
    sharedExtent_ = {w, h};

    for (uint32_t i = 0; i < kSlots; ++i) {
        if (!createOneOpaque(w, h, shared_[i].image, shared_[i].memory, shared_[i].glDone, out[i])) {
            for (uint32_t j = 0; j < i; ++j) {
                if (out[j].memFd >= 0) { close(out[j].memFd); out[j].memFd = -1; }
                if (out[j].semFd >= 0) { close(out[j].semFd); out[j].semFd = -1; }
            }
            destroyShared();
            return false;
        }
    }
    if (!initialRelease(VK_QUEUE_FAMILY_EXTERNAL)) {
        for (uint32_t i = 0; i < kSlots; ++i) {
            if (out[i].memFd >= 0) { close(out[i].memFd); out[i].memFd = -1; }
            if (out[i].semFd >= 0) { close(out[i].semFd); out[i].semFd = -1; }
        }
        destroyShared();
        return false;
    }
    GLVK_LOG("shared opaque-fd %ux%u allocSize=%llu",
             w, h, static_cast<unsigned long long>(out[0].allocSize));
    return true;
}

bool VkBridge::initialRelease(uint32_t dstQueueFamily) {
    VkCommandBuffer cmd = shared_[0].cmd;
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VKCHECK(vkBeginCommandBuffer(cmd, &bi));
    for (auto& s : shared_)
        barrier(cmd, s.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, 0,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                family_, dstQueueFamily);
    VKCHECK(vkEndCommandBuffer(cmd));
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    VKCHECK(vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE));
    VKCHECK(vkQueueWaitIdle(queue_));
    return true;
}

bool VkBridge::createSwapchain(uint32_t w, uint32_t h, const char* reason) {
    if (w == 0 || h == 0) return false;
    vkDeviceWaitIdle(device_);
    VkSurfaceCapabilitiesKHR caps{};
    VKCHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys_, surface_, &caps));
    VkExtent2D ext = caps.currentExtent;
    if (ext.width == UINT32_MAX)
        ext = {std::clamp(w, caps.minImageExtent.width, caps.maxImageExtent.width),
               std::clamp(h, caps.minImageExtent.height, caps.maxImageExtent.height)};
    if (ext.width == 0 || ext.height == 0) return false;
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        GLVK_LOG("swapchain surface lacks TRANSFER_DST usage (0x%x)", caps.supportedUsageFlags);
        return false;
    }

    uint32_t count = std::max(2u, caps.minImageCount);
    if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);

    activeMode_ = choosePresentMode(phys_, surface_);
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
    ci.presentMode = activeMode_;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = swapchain_;

    VkSwapchainKHR next = VK_NULL_HANDLE;
    VKCHECK(vkCreateSwapchainKHR(device_, &ci, nullptr, &next));
    if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = next;
    extent_ = ext;
    requested_ = {w, h};

    for (auto s : renderDone_) if (s) vkDestroySemaphore(device_, s, nullptr);
    uint32_t n = 0;
    vkGetSwapchainImagesKHR(device_, swapchain_, &n, nullptr);
    swapImages_.resize(n);
    vkGetSwapchainImagesKHR(device_, swapchain_, &n, swapImages_.data());
    renderDone_.assign(n, VK_NULL_HANDLE);
    VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (auto& s : renderDone_) VKCHECK(vkCreateSemaphore(device_, &sem, nullptr, &s));
    stale_ = false;
    loggedSuboptimal_ = false;
    GLVK_LOG("swapchain %ux%u images=%u presentMode=%d (reason=%s)",
             ext.width, ext.height, n, int(ci.presentMode), reason);
    return true;
}

bool VkBridge::waitSlot(uint32_t slot) {
    auto t0 = stats_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    if (asyncPresent_) {
        std::unique_lock lock(jobMutex_);
        jobCv_.wait(lock, [&] { return stopThread_ || !slotInFlight_[slot]; });
    }
    VkResult r = vkWaitForFences(device_, 1, &shared_[slot].fence, VK_TRUE, kTimeoutNs);
    if (stats_) {
        double dt = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::lock_guard lock(statsMutex_);
        statsPreWaitMs_ += dt;
        ++statsPreWaitCount_;
    }
    if (r != VK_SUCCESS) GLVK_LOG("waitSlot(%u) failed: %d", slot, int(r));
    return r == VK_SUCCESS;
}

void VkBridge::flushStats(bool final) {
    if (!stats_) return;
    std::lock_guard lock(statsMutex_);
    if (statsFrameMs_.size() < (final ? 10u : 1u)) return;
    std::vector<double> sorted = statsFrameMs_;
    std::sort(sorted.begin(), sorted.end());
    double sum = 0.0;
    for (double v : sorted) sum += v;
    const size_t n = sorted.size();
    const double avg = sum / double(n);
    const double fps = avg > 0.0 ? 1000.0 / avg : 0.0;
    auto pct = [&](double q) { return sorted[std::min(n - 1, size_t(q * double(n)))]; };
    const double acq = statsAcqCount_ ? statsAcqMs_ / double(statsAcqCount_) : 0.0;
    const double pres = statsPresCount_ ? statsPresMs_ / double(statsPresCount_) : 0.0;
    const double wPre = statsPreWaitCount_ ? statsPreWaitMs_ / double(statsPreWaitCount_) : 0.0;
    const double wPost = statsPostWaitCount_ ? statsPostWaitMs_ / double(statsPostWaitCount_) : 0.0;
    GLVK_LOG("stats: n=%zu fps=%.1f ft(ms) avg=%.2f p50=%.2f p95=%.2f p99=%.2f | acq=%.2f pres=%.2f wPre=%.2f wPost=%.2f (mode=%d ll=%d async=%d)",
             n, fps, avg, pct(0.50), pct(0.95), pct(0.99), acq, pres, wPre, wPost,
             int(activeMode_), int(lowLatency_), int(asyncPresent_));
    statsFrameMs_.clear();
    statsAcqMs_ = statsPresMs_ = statsPreWaitMs_ = statsPostWaitMs_ = 0.0;
    statsAcqCount_ = statsPresCount_ = statsPreWaitCount_ = statsPostWaitCount_ = 0;
    statsWindowStart_ = std::chrono::steady_clock::now();
}

void VkBridge::present(uint32_t slot, int fenceFd, uint32_t winW, uint32_t winH) {
    if (!asyncPresent_) {
        presentSync(slot, fenceFd, winW, winH, false);
        return;
    }
    {
        std::lock_guard lock(jobMutex_);
        slotInFlight_[slot] = true;
        jobs_.push_back({slot, fenceFd, winW, winH, false});
    }
    jobCv_.notify_one();
}

void VkBridge::presentOpaque(uint32_t slot, uint32_t winW, uint32_t winH) {
    if (!asyncPresent_) {
        presentSync(slot, -1, winW, winH, true);
        return;
    }
    {
        std::lock_guard lock(jobMutex_);
        slotInFlight_[slot] = true;
        jobs_.push_back({slot, -1, winW, winH, true});
    }
    jobCv_.notify_one();
}

void VkBridge::presentLoop() {
    for (;;) {
        PresentJob job;
        {
            std::unique_lock lock(jobMutex_);
            jobCv_.wait(lock, [&] { return stopThread_ || !jobs_.empty(); });
            if (jobs_.empty()) break;
            job = jobs_.front();
            jobs_.pop_front();
        }
        presentSync(job.slot, job.fenceFd, job.winW, job.winH, job.opaque);
        {
            std::lock_guard lock(jobMutex_);
            slotInFlight_[job.slot] = false;
        }
        jobCv_.notify_all();
    }
}

void VkBridge::presentSync(uint32_t slot, int fenceFd, uint32_t winW, uint32_t winH, bool opaque) {
    Shared& s = shared_[slot];
    auto drop = [&] { if (!opaque && fenceFd >= 0) close(fenceFd); };

    uint32_t index = 0;
    VkResult r = VK_ERROR_OUT_OF_DATE_KHR;
    for (int attempt = 0; attempt < 2; ++attempt) {
        const bool resized = (requested_.width != winW || requested_.height != winH);
        if (stale_ || resized) {
            const char* reason = resized ? "resize" : staleReason_;
            if (!createSwapchain(winW, winH, reason)) return drop();
        }
        auto ta = stats_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        r = vkAcquireNextImageKHR(device_, swapchain_, 100'000'000ull, s.acquired, VK_NULL_HANDLE, &index);
        if (stats_) {
            double dt = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ta).count();
            std::lock_guard lock(statsMutex_);
            statsAcqMs_ += dt;
            ++statsAcqCount_;
        }
        if (r != VK_ERROR_OUT_OF_DATE_KHR) break;
        stale_ = true;
        staleReason_ = "acquire OUT_OF_DATE";
    }
    if (r == VK_SUBOPTIMAL_KHR) {
        if (!ignoreSuboptimal_) {
            stale_ = true;
            staleReason_ = "acquire SUBOPTIMAL";
        } else if (!loggedSuboptimal_) {
            loggedSuboptimal_ = true;
            GLVK_LOG("ignoring acquire SUBOPTIMAL (set GLVK_IGNORE_SUBOPTIMAL=0 to recreate)");
        }
    } else if (r != VK_SUCCESS) {
        if (r != VK_TIMEOUT) GLVK_LOG("vkAcquireNextImageKHR: %d", int(r));
        return drop();
    }

    if (!opaque) {
        VkImportSemaphoreFdInfoKHR imp{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR};
        imp.semaphore = s.glDone;
        imp.flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT;
        imp.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
        imp.fd = fenceFd;
        if (importSemaphoreFd_(device_, &imp) != VK_SUCCESS) {
            GLVK_LOG("vkImportSemaphoreFdKHR failed");
            stale_ = true;
            staleReason_ = "import failed";
            vkDeviceWaitIdle(device_);
            vkDestroySemaphore(device_, s.acquired, nullptr);
            VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            vkCreateSemaphore(device_, &sem, nullptr, &s.acquired);
            return drop();
        }
    }

    const uint32_t extQ = opaque ? VK_QUEUE_FAMILY_EXTERNAL : VK_QUEUE_FAMILY_FOREIGN_EXT;
    VkImage dst = swapImages_[index];
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(s.cmd, &bi);
    constexpr auto T = VK_PIPELINE_STAGE_TRANSFER_BIT;
    barrier(s.cmd, s.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            0, VK_ACCESS_TRANSFER_READ_BIT, T, T, extQ, family_);
    barrier(s.cmd, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            0, VK_ACCESS_TRANSFER_WRITE_BIT, T, T);

    VkImageBlit blit{};
    blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[0] = {0, int32_t(sharedExtent_.height), 0};
    blit.srcOffsets[1] = {int32_t(sharedExtent_.width), 0, 1};
    blit.dstOffsets[1] = {int32_t(extent_.width), int32_t(extent_.height), 1};
    vkCmdBlitImage(s.cmd, s.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

    barrier(s.cmd, s.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
            VK_ACCESS_TRANSFER_READ_BIT, 0, T, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            family_, extQ);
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
    if (VkResult sr = vkQueueSubmit(queue_, 1, &si, s.fence); sr != VK_SUCCESS) {
        GLVK_LOG("vkQueueSubmit failed: %d (device lost?)", int(sr));
        vkDestroyFence(device_, s.fence, nullptr);
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        vkCreateFence(device_, &fci, nullptr, &s.fence);
        stale_ = true;
        staleReason_ = "submit failed";
        return;
    }

    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &renderDone_[index];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain_;
    pi.pImageIndices = &index;
    auto tp = stats_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    r = vkQueuePresentKHR(queue_, &pi); // <- intercepted by MAKO
    if (stats_) {
        double dt = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tp).count();
        std::lock_guard lock(statsMutex_);
        statsPresMs_ += dt;
        ++statsPresCount_;
    }
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        stale_ = true;
        staleReason_ = "present OUT_OF_DATE";
    } else if (r == VK_SUBOPTIMAL_KHR) {
        if (!ignoreSuboptimal_) {
            stale_ = true;
            staleReason_ = "present SUBOPTIMAL";
        } else if (!loggedSuboptimal_) {
            loggedSuboptimal_ = true;
            GLVK_LOG("ignoring present SUBOPTIMAL (set GLVK_IGNORE_SUBOPTIMAL=0 to recreate)");
        }
    } else if (r != VK_SUCCESS) {
        GLVK_LOG("vkQueuePresentKHR: %d", int(r));
    }

    if (lowLatency_) {
        auto tw = stats_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        vkWaitForFences(device_, 1, &s.fence, VK_TRUE, kTimeoutNs);
        if (stats_) {
            double dt = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tw).count();
            std::lock_guard lock(statsMutex_);
            statsPostWaitMs_ += dt;
            ++statsPostWaitCount_;
        }
    }

    if (stats_) {
        auto now = std::chrono::steady_clock::now();
        bool doFlush = false;
        {
            std::lock_guard lock(statsMutex_);
            if (statsLastFrame_.time_since_epoch().count() > 0) {
                double dt = std::chrono::duration<double, std::milli>(now - statsLastFrame_).count();
                statsFrameMs_.push_back(dt);
            } else {
                statsWindowStart_ = now;
            }
            statsLastFrame_ = now;
            double elapsed = std::chrono::duration<double>(now - statsWindowStart_).count();
            doFlush = (statsFrameMs_.size() >= 120 || elapsed >= 2.0);
        }
        if (doFlush) flushStats(false);
    }
}

void VkBridge::destroyShared() {
    if (!device_) return;
    vkDeviceWaitIdle(device_);
    for (auto& s : shared_) {
        if (s.image) vkDestroyImage(device_, s.image, nullptr);
        if (s.memory) vkFreeMemory(device_, s.memory, nullptr);
        s.image = VK_NULL_HANDLE;
        s.memory = VK_NULL_HANDLE;
        if (opaqueMode_ && s.glDone) {
            vkDestroySemaphore(device_, s.glDone, nullptr);
            s.glDone = VK_NULL_HANDLE;
        }
    }
}

VkBridge::~VkBridge() {
    if (asyncPresent_ && presentThread_.joinable()) {
        {
            std::lock_guard lock(jobMutex_);
            stopThread_ = true;
        }
        jobCv_.notify_all();
        presentThread_.join();
    }
    flushStats(true);
    if (device_) {
        destroyShared();
        if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        for (auto s : renderDone_) if (s) vkDestroySemaphore(device_, s, nullptr);
        for (auto& s : shared_) {
            if (s.glDone) vkDestroySemaphore(device_, s.glDone, nullptr);
            if (s.acquired) vkDestroySemaphore(device_, s.acquired, nullptr);
            if (s.fence) vkDestroyFence(device_, s.fence, nullptr);
        }
        if (pool_) vkDestroyCommandPool(device_, pool_, nullptr);
        vkDestroyDevice(device_, nullptr);
    }
    if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
    if (instance_) vkDestroyInstance(instance_, nullptr);
}

} // namespace glvk
