#include "vk_bridge.hpp"
#include "common.hpp"
#include <algorithm>
#include <cstring>
#include <unistd.h>

namespace glvk {
namespace {

constexpr uint64_t kAcquireTimeoutNs = 100'000'000ull;
constexpr uint64_t kFenceTimeoutNs = 1'000'000'000ull;

#define VKCHECK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { \
    GLVK_LOG("%s failed: %d (%s:%d)", #x, int(r_), __FILE__, __LINE__); return false; } } while (0)

const char* const kDeviceExts[] = {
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
    // ค่าเริ่มต้น: IMMEDIATE (fallback MAILBOX -> FIFO) เพื่อป้อน MAKO โดยไม่หน่วงจาก swapchain pacing
    VkPresentModeKHR want = VK_PRESENT_MODE_IMMEDIATE_KHR;
    if (const char* e = std::getenv("GLVK_PRESENT_MODE")) {
        if (!std::strcmp(e, "fifo")) want = VK_PRESENT_MODE_FIFO_KHR;
        else if (!std::strcmp(e, "mailbox")) want = VK_PRESENT_MODE_MAILBOX_KHR;
        else if (!std::strcmp(e, "immediate")) want = VK_PRESENT_MODE_IMMEDIATE_KHR;
    }
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(p, s, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(p, s, &n, modes.data());
    auto has = [&](VkPresentModeKHR m) {
        return std::find(modes.begin(), modes.end(), m) != modes.end();
    };
    if (has(want)) return want;
    if (want == VK_PRESENT_MODE_IMMEDIATE_KHR && has(VK_PRESENT_MODE_MAILBOX_KHR))
        return VK_PRESENT_MODE_MAILBOX_KHR;
    if (want == VK_PRESENT_MODE_MAILBOX_KHR && has(VK_PRESENT_MODE_IMMEDIATE_KHR))
        return VK_PRESENT_MODE_IMMEDIATE_KHR;
    return VK_PRESENT_MODE_FIFO_KHR;
}

} // namespace

std::unique_ptr<VkBridge> VkBridge::createWayland(wl_display* d, wl_surface* s,
                                                  const uint8_t* glUuid, bool glHasBgra8) {
    std::unique_ptr<VkBridge> b(new VkBridge);
    if (!b->initWayland(d, s, glUuid, glHasBgra8)) return nullptr;
    return b;
}

std::unique_ptr<VkBridge> VkBridge::createXlib(Display* d, Window w,
                                               const uint8_t* glUuid, bool glHasBgra8) {
    std::unique_ptr<VkBridge> b(new VkBridge);
    if (!b->initXlib(d, w, glUuid, glHasBgra8)) return nullptr;
    return b;
}

bool VkBridge::initWayland(wl_display* dpy, wl_surface* surf, const uint8_t* glUuid, bool glHasBgra8) {
    platform_ = Platform::Wayland;
    const char* low = std::getenv("GLVK_LOW_LATENCY");
    lowLatency_ = low && !std::strcmp(low, "1");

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
    return initDevice(glUuid, glHasBgra8);
}

bool VkBridge::initXlib(Display* dpy, Window win, const uint8_t* glUuid, bool glHasBgra8) {
    platform_ = Platform::Xlib;
    const char* low = std::getenv("GLVK_LOW_LATENCY");
    lowLatency_ = low && !std::strcmp(low, "1");

    const char* exts[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_XLIB_SURFACE_EXTENSION_NAME};
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "glvk-bridge";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = exts;
    VKCHECK(vkCreateInstance(&ici, nullptr, &instance_));

    VkXlibSurfaceCreateInfoKHR sci{VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR};
    sci.dpy = dpy;
    sci.window = win;
    VKCHECK(vkCreateXlibSurfaceKHR(instance_, &sci, nullptr, &surface_));
    return initDevice(glUuid, glHasBgra8);
}

bool VkBridge::initDevice(const uint8_t* glUuid, bool glHasBgra8) {
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance_, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n);
    vkEnumeratePhysicalDevices(instance_, &n, devs.data());

    const char* forced = std::getenv("GLVK_DEVICE");
    VkPhysicalDevice fallbackPhys = VK_NULL_HANDLE;
    uint32_t fallbackFam = 0;

    for (uint32_t i = 0; i < n; ++i) {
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

        // ตรวจว่า device รองรับ OPAQUE_FD semaphore export
        VkPhysicalDeviceExternalSemaphoreInfo esi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO};
        esi.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
        VkExternalSemaphoreProperties esp{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
        vkGetPhysicalDeviceExternalSemaphoreProperties(devs[i], &esi, &esp);
        if (!(esp.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT)) continue;

        uint32_t nq = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &nq, nullptr);
        std::vector<VkQueueFamilyProperties> q(nq);
        vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &nq, q.data());
        uint32_t fam = UINT32_MAX;
        for (uint32_t f = 0; f < nq; ++f) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(devs[i], f, surface_, &present);
            if (present && (q[f].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                fam = f;
                break;
            }
        }
        if (fam == UINT32_MAX) continue;

        if (!fallbackPhys) { fallbackPhys = devs[i]; fallbackFam = fam; }

        if (glUuid) {
            VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
            VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
            vkGetPhysicalDeviceProperties2(devs[i], &p2);
            if (std::memcmp(id.deviceUUID, glUuid, VK_UUID_SIZE) == 0) {
                phys_ = devs[i];
                family_ = fam;
                break;
            }
        } else {
            phys_ = devs[i];
            family_ = fam;
            break;
        }
    }
    if (!phys_) {
        if (glUuid && fallbackPhys) {
            GLVK_LOG("GL device UUID mismatch; using fallback Vulkan device");
        }
        phys_ = fallbackPhys;
        family_ = fallbackFam;
    }
    if (!phys_) { GLVK_LOG("no suitable Vulkan device"); return false; }

    // เลือก format คู่กันระหว่าง swapchain กับ shared texture (ลดการแปลงสีแฝงใน driver)
    uint32_t nf = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys_, surface_, &nf, nullptr);
    std::vector<VkSurfaceFormatKHR> sfmts(nf);
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys_, surface_, &nf, sfmts.data());
    bool hasRgba8 = false, hasBgra8 = false;
    for (const auto& sf : sfmts) {
        if (sf.colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) continue;
        if (sf.format == VK_FORMAT_R8G8B8A8_UNORM) hasRgba8 = true;
        if (sf.format == VK_FORMAT_B8G8R8A8_UNORM) hasBgra8 = true;
    }
    if (hasRgba8) {
        swapFormat_ = VK_FORMAT_R8G8B8A8_UNORM;
        sharedFormat_ = VK_FORMAT_R8G8B8A8_UNORM;
    } else if (hasBgra8 && glHasBgra8) {
        swapFormat_ = VK_FORMAT_B8G8R8A8_UNORM;
        sharedFormat_ = VK_FORMAT_B8G8R8A8_UNORM;
    } else if (hasBgra8) {
        swapFormat_ = VK_FORMAT_B8G8R8A8_UNORM;
        sharedFormat_ = VK_FORMAT_R8G8B8A8_UNORM;
    } else if (!sfmts.empty()) {
        swapFormat_ = sfmts[0].format;
        colorSpace_ = sfmts[0].colorSpace;
        sharedFormat_ = VK_FORMAT_R8G8B8A8_UNORM;
    }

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
    LOAD(getSemaphoreFd_, vkGetSemaphoreFdKHR);
#undef LOAD

    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = family_;
    VKCHECK(vkCreateCommandPool(device_, &pci, nullptr, &pool_));

    for (auto& s : shared_) {
        VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VKCHECK(vkCreateSemaphore(device_, &sem, nullptr, &s.imageAvailable));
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

void VkBridge::startWorker() {
    std::lock_guard lock(mtx_);
    stop_ = false;
    if (!worker_.joinable()) {
        worker_ = std::thread(&VkBridge::workerLoop, this);
    }
}

void VkBridge::stopWorker() {
    {
        std::lock_guard lock(mtx_);
        stop_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

bool VkBridge::createShared(uint32_t w, uint32_t h, SharedExport out[kSlots]) {
    stopWorker();
    destroyShared();
    sharedExtent_ = {w, h};

    {
        std::lock_guard lock(mtx_);
        for (uint32_t i = 0; i < kSlots; ++i) {
            slotState_[i] = SlotState::Free;
            pendingGlDone_[i] = false;
            flipped_[i] = true;
        }
        latestReadySlot_.store(-1, std::memory_order_release);
        frameCounter_ = 0;
        targetW_ = w;
        targetH_ = h;
    }

    // ตรวจ external image capability สำหรับ OPAQUE_FD
    VkPhysicalDeviceExternalImageFormatInfo eifi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO};
    eifi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    VkPhysicalDeviceImageFormatInfo2 ifi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, &eifi};
    ifi.format = sharedFormat_;
    ifi.type = VK_IMAGE_TYPE_2D;
    ifi.tiling = VK_IMAGE_TILING_OPTIMAL;
    ifi.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkExternalImageFormatProperties eifp{VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 ifp{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, &eifp};
    VKCHECK(vkGetPhysicalDeviceImageFormatProperties2(phys_, &ifi, &ifp));
    if (!(eifp.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT)) {
        GLVK_LOG("shared format %d is not OPAQUE_FD exportable", int(sharedFormat_));
        return false;
    }

    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(phys_, &mp);

    for (uint32_t i = 0; i < kSlots; ++i) {
        // รีสร้าง imageAvailable และ fence (signaled) เพื่อความสะอาดหลัง resize
        if (shared_[i].imageAvailable) vkDestroySemaphore(device_, shared_[i].imageAvailable, nullptr);
        if (shared_[i].fence) vkDestroyFence(device_, shared_[i].fence, nullptr);
        VkSemaphoreCreateInfo asem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VKCHECK(vkCreateSemaphore(device_, &asem, nullptr, &shared_[i].imageAvailable));
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VKCHECK(vkCreateFence(device_, &fci, nullptr, &shared_[i].fence));

        VkExternalMemoryImageCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
        ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
        VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ext};
        ic.imageType = VK_IMAGE_TYPE_2D;
        ic.format = sharedFormat_;
        ic.extent = {w, h, 1};
        ic.mipLevels = ic.arrayLayers = 1;
        ic.samples = VK_SAMPLE_COUNT_1_BIT;
        ic.tiling = VK_IMAGE_TILING_OPTIMAL;
        ic.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        VKCHECK(vkCreateImage(device_, &ic, nullptr, &shared_[i].image));

        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(device_, shared_[i].image, &req);
        uint32_t type = UINT32_MAX;
        for (uint32_t t = 0; t < mp.memoryTypeCount; ++t) {
            if (!(req.memoryTypeBits & (1u << t))) continue;
            if (type == UINT32_MAX) type = t;
            if (mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) { type = t; break; }
        }
        VkMemoryDedicatedAllocateInfo ded{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        ded.image = shared_[i].image;
        VkExportMemoryAllocateInfo exp{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &ded};
        exp.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
        VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &exp};
        ma.allocationSize = req.size;
        ma.memoryTypeIndex = type;
        VKCHECK(vkAllocateMemory(device_, &ma, nullptr, &shared_[i].memory));
        VKCHECK(vkBindImageMemory(device_, shared_[i].image, shared_[i].memory, 0));

        VkMemoryGetFdInfoKHR mfi{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
        mfi.memory = shared_[i].memory;
        mfi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
        VKCHECK(getMemoryFd_(device_, &mfi, &out[i].memFd));
        out[i].memSize = req.size;

        VkExportSemaphoreCreateInfo esci{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
        esci.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
        VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &esci};
        VKCHECK(vkCreateSemaphore(device_, &sci, nullptr, &shared_[i].glDone));
        VKCHECK(vkCreateSemaphore(device_, &sci, nullptr, &shared_[i].vkDone));

        VkSemaphoreGetFdInfoKHR sfi{VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR};
        sfi.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
        sfi.semaphore = shared_[i].glDone;
        VKCHECK(getSemaphoreFd_(device_, &sfi, &out[i].glDoneFd));
        sfi.semaphore = shared_[i].vkDone;
        VKCHECK(getSemaphoreFd_(device_, &sfi, &out[i].vkDoneFd));
    }

    if (!initialRelease()) return false;
    startWorker();
    return true;
}

// UNDEFINED -> GENERAL แล้วยก ownership ให้ EXTERNAL (GL) พร้อม signal vkDone ครั้งเดียวตอนสร้าง
bool VkBridge::initialRelease() {
    VkCommandBuffer cmd = shared_[0].cmd;
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VKCHECK(vkBeginCommandBuffer(cmd, &bi));
    VkSemaphore sigs[kSlots];
    for (uint32_t i = 0; i < kSlots; ++i) {
        barrier(cmd, shared_[i].image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, 0,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                family_, VK_QUEUE_FAMILY_EXTERNAL);
        sigs[i] = shared_[i].vkDone;
    }
    VKCHECK(vkEndCommandBuffer(cmd));
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = kSlots;
    si.pSignalSemaphores = sigs;
    VKCHECK(vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE));
    VKCHECK(vkQueueWaitIdle(queue_));
    return true;
}

bool VkBridge::acquireGlSlot(uint32_t& outSlot, bool& outWaitGlDone) {
    std::lock_guard lock(mtx_);

    // ถ้ามี GL_READY ที่ worker ยังไม่ทันหยิบ ให้ recycle กลับเป็น FREE เพื่อไม่ให้คิวหลังบ้านสะสม
    const int prevReady = latestReadySlot_.load(std::memory_order_relaxed);
    if (prevReady >= 0) {
        latestReadySlot_.store(-1, std::memory_order_release);
        slotState_[prevReady] = SlotState::Free;
        pendingGlDone_[prevReady] = true; // GL เป็นผู้ signal glDone ของ slot นี้ไว้แล้ว
    }

    const uint32_t start = uint32_t(frameCounter_ % kSlots);
    uint32_t chosen = UINT32_MAX;
    for (uint32_t offset = 0; offset < kSlots; ++offset) {
        const uint32_t idx = (start + offset) % kSlots;
        if (slotState_[idx] == SlotState::Free) {
            chosen = idx;
            break;
        }
    }
    if (chosen == UINT32_MAX) return false;

    ++frameCounter_;
    outSlot = chosen;
    outWaitGlDone = pendingGlDone_[chosen];
    return true;
}

void VkBridge::publishGlSlot(uint32_t slot, uint32_t winW, uint32_t winH, bool alreadyFlipped) {
    {
        std::lock_guard lock(mtx_);
        const int prevReady = latestReadySlot_.load(std::memory_order_relaxed);
        if (prevReady >= 0 && prevReady != int(slot)) {
            slotState_[prevReady] = SlotState::Free;
            pendingGlDone_[prevReady] = true;
        }
        pendingGlDone_[slot] = false; // worker จะ consume glDone และ signal vkDone แทน
        flipped_[slot] = alreadyFlipped;
        slotState_[slot] = SlotState::GlReady;
        targetW_ = winW;
        targetH_ = winH;
        latestReadySlot_.store(int(slot), std::memory_order_release);
    }
    cv_.notify_one();
}

void VkBridge::workerLoop() {
    for (;;) {
        int slot = -1;
        uint32_t winW = 0, winH = 0;
        bool alreadyFlipped = true;
        {
            std::unique_lock lock(mtx_);
            cv_.wait(lock, [&] {
                return stop_ || latestReadySlot_.load(std::memory_order_acquire) >= 0;
            });
            if (stop_) break;

            slot = latestReadySlot_.load(std::memory_order_acquire);
            latestReadySlot_.store(-1, std::memory_order_release);
            slotState_[slot] = SlotState::VkInFlight;
            winW = targetW_;
            winH = targetH_;
            alreadyFlipped = flipped_[slot];
        }

        if (waitSlot(uint32_t(slot))) {
            presentSlot(uint32_t(slot), winW, winH, alreadyFlipped);
        }

        {
            std::lock_guard lock(mtx_);
            slotState_[slot] = SlotState::Free;
            if (stop_) break;
        }
    }
}

bool VkBridge::createSwapchain(uint32_t w, uint32_t h) {
    vkDeviceWaitIdle(device_);
    VkSurfaceCapabilitiesKHR caps;
    VKCHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys_, surface_, &caps));
    VkExtent2D ext = caps.currentExtent;
    if (ext.width == UINT32_MAX)
        ext = {std::clamp(w, caps.minImageExtent.width, caps.maxImageExtent.width),
               std::clamp(h, caps.minImageExtent.height, caps.maxImageExtent.height)};
    if (ext.width == 0 || ext.height == 0) return false;
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return false;

    // เผื่อ swapchain image อย่างน้อย 4-5 ใบ (MAKO frame-gen ถือ 2 ใบพร้อมกันเพื่อคำนวณ motion vectors)
    uint32_t imageCount = std::max(4u, caps.minImageCount + 2);
    if (caps.maxImageCount > 0) imageCount = std::min(imageCount, caps.maxImageCount);

    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = surface_;
    ci.minImageCount = imageCount;
    ci.imageFormat = swapFormat_;
    ci.imageColorSpace = colorSpace_;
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
    GLVK_LOG("swapchain (%s) %ux%u images=%u swapFmt=%d sharedFmt=%d presentMode=%d",
             platform_ == Platform::Xlib ? "xlib" : "wayland",
             ext.width, ext.height, n, int(swapFormat_), int(sharedFormat_), int(ci.presentMode));
    return true;
}

bool VkBridge::waitSlot(uint32_t slot) {
    for (;;) {
        VkResult r = vkWaitForFences(device_, 1, &shared_[slot].fence, VK_TRUE, kAcquireTimeoutNs);
        if (r == VK_SUCCESS) return true;
        if (r != VK_TIMEOUT) return false;
        std::lock_guard lock(mtx_);
        if (stop_) return false;
    }
}

// รักษา state ของ binary semaphore pair เมื่อข้ามเฟรมโดยไม่ present
void VkBridge::drainGlDone(uint32_t slot) {
    Shared& s = shared_[slot];
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &s.glDone;
    si.pWaitDstStageMask = &stage;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &s.vkDone;
    vkResetFences(device_, 1, &s.fence);
    if (vkQueueSubmit(queue_, 1, &si, s.fence) != VK_SUCCESS) {
        GLVK_LOG("drainGlDone vkQueueSubmit failed");
    }
}

void VkBridge::presentSlot(uint32_t slot, uint32_t winW, uint32_t winH, bool alreadyFlipped) {
    Shared& s = shared_[slot];

    uint32_t imageIndex = 0;
    VkResult r = VK_ERROR_OUT_OF_DATE_KHR;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (stale_ || requested_.width != winW || requested_.height != winH)
            if (!createSwapchain(winW, winH)) return drainGlDone(slot);
        // ใช้ imageAvailable ประจำ slot (เฉพาะ worker thread) และไม่บล็อกด้วย fence
        r = vkAcquireNextImageKHR(device_, swapchain_, kAcquireTimeoutNs, s.imageAvailable, VK_NULL_HANDLE, &imageIndex);
        if (r != VK_ERROR_OUT_OF_DATE_KHR) break;
        stale_ = true;
    }
    if (r == VK_SUBOPTIMAL_KHR) stale_ = true;
    else if (r != VK_SUCCESS) return drainGlDone(slot);

    VkImage dst = swapImages_[imageIndex];
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(s.cmd, &bi);

    constexpr auto T = VK_PIPELINE_STAGE_TRANSFER_BIT;
    barrier(s.cmd, s.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            0, VK_ACCESS_TRANSFER_READ_BIT, T, T, VK_QUEUE_FAMILY_EXTERNAL, family_);
    barrier(s.cmd, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            0, VK_ACCESS_TRANSFER_WRITE_BIT, T, T);

    if (alreadyFlipped && sharedFormat_ == swapFormat_ &&
        sharedExtent_.width == extent_.width && sharedExtent_.height == extent_.height) {
        VkImageCopy copy{};
        copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.extent = {extent_.width, extent_.height, 1};
        vkCmdCopyImage(s.cmd, s.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    } else {
        VkImageBlit blit{};
        blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        if (alreadyFlipped) {
            blit.srcOffsets[0] = {0, 0, 0};
            blit.srcOffsets[1] = {int32_t(sharedExtent_.width), int32_t(sharedExtent_.height), 1};
        } else {
            blit.srcOffsets[0] = {0, int32_t(sharedExtent_.height), 0};
            blit.srcOffsets[1] = {int32_t(sharedExtent_.width), 0, 1};
        }
        blit.dstOffsets[1] = {int32_t(extent_.width), int32_t(extent_.height), 1};
        vkCmdBlitImage(s.cmd, s.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
    }

    barrier(s.cmd, s.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
            VK_ACCESS_TRANSFER_READ_BIT, 0, T, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            family_, VK_QUEUE_FAMILY_EXTERNAL);
    barrier(s.cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_ACCESS_TRANSFER_WRITE_BIT, 0, T, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    vkEndCommandBuffer(s.cmd);

    const VkSemaphore waits[] = {s.glDone, s.imageAvailable};
    const VkPipelineStageFlags stages[] = {T, T};
    const VkSemaphore signals[] = {renderDone_[imageIndex], s.vkDone};
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 2;
    si.pWaitSemaphores = waits;
    si.pWaitDstStageMask = stages;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &s.cmd;
    si.signalSemaphoreCount = 2;
    si.pSignalSemaphores = signals;
    vkResetFences(device_, 1, &s.fence);
    if (vkQueueSubmit(queue_, 1, &si, s.fence) != VK_SUCCESS) {
        GLVK_LOG("vkQueueSubmit failed (device lost?)");
        return;
    }

    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &renderDone_[imageIndex];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain_;
    pi.pImageIndices = &imageIndex;
    r = vkQueuePresentKHR(queue_, &pi);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) stale_ = true;
    else if (r != VK_SUCCESS) GLVK_LOG("vkQueuePresentKHR: %d", int(r));

    if (lowLatency_) vkWaitForFences(device_, 1, &s.fence, VK_TRUE, kFenceTimeoutNs);
}

void VkBridge::destroyShared() {
    if (!device_) return;
    vkDeviceWaitIdle(device_);
    for (auto& s : shared_) {
        if (s.glDone) vkDestroySemaphore(device_, s.glDone, nullptr);
        if (s.vkDone) vkDestroySemaphore(device_, s.vkDone, nullptr);
        if (s.image) vkDestroyImage(device_, s.image, nullptr);
        if (s.memory) vkFreeMemory(device_, s.memory, nullptr);
        s.glDone = VK_NULL_HANDLE;
        s.vkDone = VK_NULL_HANDLE;
        s.image = VK_NULL_HANDLE;
        s.memory = VK_NULL_HANDLE;
    }
}

VkBridge::~VkBridge() {
    stopWorker();
    if (device_) {
        destroyShared();
        if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        for (auto s : renderDone_) vkDestroySemaphore(device_, s, nullptr);
        for (auto& s : shared_) {
            if (s.imageAvailable) vkDestroySemaphore(device_, s.imageAvailable, nullptr);
            if (s.fence) vkDestroyFence(device_, s.fence, nullptr);
        }
        if (pool_) vkDestroyCommandPool(device_, pool_, nullptr);
        vkDestroyDevice(device_, nullptr);
    }
    if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
    if (instance_) vkDestroyInstance(instance_, nullptr);
}

} // namespace glvk