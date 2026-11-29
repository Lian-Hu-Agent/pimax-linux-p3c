// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
//
// Implicit Vulkan layer for the Pimax Crystal.
//
// The Crystal has two LCD panels mounted 180 degrees to each other. SteamVR's
// Linux direct-mode compositor applies one shared warp and ignores per-eye
// rotation, so the right eye is presented upside down. This layer runs only in
// vrcompositor and rotates the right half of the final presented image by 180
// degrees, using one temporary image and two nearest-filter blits. It never
// waits on the CPU, so the added latency is one small GPU pass.
//
// Kill switch: PIMAX_LAYER_DISABLE=1. The layer is a no-op in every process
// whose executable is not vrcompositor.

#include <vulkan/vk_layer.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <unistd.h>

namespace {

constexpr const char *kLogPath = "/tmp/pimax_layer.log";

std::mutex g_logMutex;
bool g_loggedActive = false;

void logLine(const char *fmt, ...) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    FILE *f = std::fopen(kLogPath, "a");
    if (!f) {
        return;
    }
    std::va_list args;
    va_start(args, fmt);
    std::vfprintf(f, fmt, args);
    va_end(args);
    std::fputc('\n', f);
    std::fclose(f);
}

bool isCompositorProcess() {
    if (const char *disable = std::getenv("PIMAX_LAYER_DISABLE")) {
        if (disable[0] == '1') {
            return false;
        }
    }
    char path[4096] = {};
    const ssize_t n = ::readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (n <= 0) {
        return false;
    }
    const std::string exe(path);
    const auto slash = exe.find_last_of('/');
    const std::string base = slash == std::string::npos ? exe : exe.substr(slash + 1);
    return base == "vrcompositor";
}

// ---------------------------------------------------------------------------
// Dispatch
// ---------------------------------------------------------------------------

PFN_vkGetInstanceProcAddr g_nextGIPA = nullptr;
PFN_vkGetDeviceProcAddr g_nextGDPA = nullptr;
VkInstance g_instance = VK_NULL_HANDLE;
VkPhysicalDeviceMemoryProperties g_memoryProperties{};
bool g_haveMemoryProperties = false;
bool g_active = false;

PFN_vkGetDeviceQueue g_getDeviceQueue = nullptr;
PFN_vkCreateSwapchainKHR g_createSwapchain = nullptr;
PFN_vkDestroySwapchainKHR g_destroySwapchain = nullptr;
PFN_vkGetSwapchainImagesKHR g_getSwapchainImages = nullptr;
PFN_vkQueuePresentKHR g_queuePresent = nullptr;
PFN_vkCreateImage g_createImage = nullptr;
PFN_vkDestroyImage g_destroyImage = nullptr;
PFN_vkGetImageMemoryRequirements g_getImageMemoryRequirements = nullptr;
PFN_vkAllocateMemory g_allocateMemory = nullptr;
PFN_vkFreeMemory g_freeMemory = nullptr;
PFN_vkBindImageMemory g_bindImageMemory = nullptr;
PFN_vkCreateCommandPool g_createCommandPool = nullptr;
PFN_vkDestroyCommandPool g_destroyCommandPool = nullptr;
PFN_vkAllocateCommandBuffers g_allocateCommandBuffers = nullptr;
PFN_vkResetCommandBuffer g_resetCommandBuffer = nullptr;
PFN_vkBeginCommandBuffer g_beginCommandBuffer = nullptr;
PFN_vkEndCommandBuffer g_endCommandBuffer = nullptr;
PFN_vkCmdPipelineBarrier g_cmdPipelineBarrier = nullptr;
PFN_vkCmdBlitImage g_cmdBlitImage = nullptr;
PFN_vkCmdClearColorImage g_cmdClearColorImage = nullptr;
PFN_vkQueueSubmit g_queueSubmit = nullptr;
PFN_vkCreateSemaphore g_createSemaphore = nullptr;
PFN_vkDestroySemaphore g_destroySemaphore = nullptr;

std::map<VkQueue, uint32_t> g_queueFamilies;

struct SwapchainInfo {
    VkDevice device = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{0, 0};
    std::vector<VkImage> images;

    VkImage tempImage = VK_NULL_HANDLE;
    VkDeviceMemory tempMemory = VK_NULL_HANDLE;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    VkSemaphore signalSemaphore = VK_NULL_HANDLE;
    bool tempInitialized = false;
    bool usable = false;
    bool logged = false;
    uint64_t frames = 0;
};

std::map<VkSwapchainKHR, SwapchainInfo> g_swapchains;

bool isHmdExtent(const VkExtent2D &extent) {
    // The Crystal presents a single 5760x2880 display; the mirror window is a
    // normal desktop-sized swapchain. Match the large, wide HMD surface.
    return extent.width >= 4000 && extent.height >= 2000 && extent.width > extent.height;
}

void cacheDeviceFunctions(VkDevice device) {
    if (!g_nextGDPA) {
        return;
    }
    auto get = [device](const char *name) {
        return g_nextGDPA(device, name);
    };
    g_getDeviceQueue = reinterpret_cast<PFN_vkGetDeviceQueue>(get("vkGetDeviceQueue"));
    g_createSwapchain = reinterpret_cast<PFN_vkCreateSwapchainKHR>(get("vkCreateSwapchainKHR"));
    g_destroySwapchain = reinterpret_cast<PFN_vkDestroySwapchainKHR>(get("vkDestroySwapchainKHR"));
    g_getSwapchainImages = reinterpret_cast<PFN_vkGetSwapchainImagesKHR>(get("vkGetSwapchainImagesKHR"));
    g_queuePresent = reinterpret_cast<PFN_vkQueuePresentKHR>(get("vkQueuePresentKHR"));
    g_createImage = reinterpret_cast<PFN_vkCreateImage>(get("vkCreateImage"));
    g_destroyImage = reinterpret_cast<PFN_vkDestroyImage>(get("vkDestroyImage"));
    g_getImageMemoryRequirements = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(get("vkGetImageMemoryRequirements"));
    g_allocateMemory = reinterpret_cast<PFN_vkAllocateMemory>(get("vkAllocateMemory"));
    g_freeMemory = reinterpret_cast<PFN_vkFreeMemory>(get("vkFreeMemory"));
    g_bindImageMemory = reinterpret_cast<PFN_vkBindImageMemory>(get("vkBindImageMemory"));
    g_createCommandPool = reinterpret_cast<PFN_vkCreateCommandPool>(get("vkCreateCommandPool"));
    g_destroyCommandPool = reinterpret_cast<PFN_vkDestroyCommandPool>(get("vkDestroyCommandPool"));
    g_allocateCommandBuffers = reinterpret_cast<PFN_vkAllocateCommandBuffers>(get("vkAllocateCommandBuffers"));
    g_resetCommandBuffer = reinterpret_cast<PFN_vkResetCommandBuffer>(get("vkResetCommandBuffer"));
    g_beginCommandBuffer = reinterpret_cast<PFN_vkBeginCommandBuffer>(get("vkBeginCommandBuffer"));
    g_endCommandBuffer = reinterpret_cast<PFN_vkEndCommandBuffer>(get("vkEndCommandBuffer"));
    g_cmdPipelineBarrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(get("vkCmdPipelineBarrier"));
    g_cmdBlitImage = reinterpret_cast<PFN_vkCmdBlitImage>(get("vkCmdBlitImage"));
    g_cmdClearColorImage = reinterpret_cast<PFN_vkCmdClearColorImage>(get("vkCmdClearColorImage"));
    g_queueSubmit = reinterpret_cast<PFN_vkQueueSubmit>(get("vkQueueSubmit"));
    g_createSemaphore = reinterpret_cast<PFN_vkCreateSemaphore>(get("vkCreateSemaphore"));
    g_destroySemaphore = reinterpret_cast<PFN_vkDestroySemaphore>(get("vkDestroySemaphore"));
}

VKAPI_ATTR VkResult VKAPI_CALL layerCreateInstance(const VkInstanceCreateInfo *createInfo,
                                                   const VkAllocationCallbacks *allocator,
                                                   VkInstance *instance);

VKAPI_ATTR VkResult VKAPI_CALL layerCreateDevice(VkPhysicalDevice physicalDevice,
                                                 const VkDeviceCreateInfo *createInfo,
                                                 const VkAllocationCallbacks *allocator,
                                                 VkDevice *device);

VKAPI_ATTR VkResult VKAPI_CALL layerCreateSwapchain(VkDevice device,
                                                    const VkSwapchainCreateInfoKHR *createInfo,
                                                    const VkAllocationCallbacks *allocator,
                                                    VkSwapchainKHR *swapchain);
VKAPI_ATTR void VKAPI_CALL layerDestroySwapchain(VkDevice device, VkSwapchainKHR swapchain,
                                                 const VkAllocationCallbacks *allocator);
VKAPI_ATTR VkResult VKAPI_CALL layerGetSwapchainImages(VkDevice device,
                                                       VkSwapchainKHR swapchain,
                                                       uint32_t *count, VkImage *images);
VKAPI_ATTR VkResult VKAPI_CALL layerQueuePresent(VkQueue queue,
                                                 const VkPresentInfoKHR *presentInfo);
VKAPI_ATTR void VKAPI_CALL layerGetDeviceQueue(VkDevice device, uint32_t family,
                                               uint32_t index, VkQueue *queue);

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL layerGetDeviceProcAddr(VkDevice device,
                                                                const char *name);

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL layerGetInstanceProcAddr(VkInstance instance,
                                                                  const char *name) {
    if (name == nullptr) {
        return nullptr;
    }
    if (std::strcmp(name, "vkCreateInstance") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(layerCreateInstance);
    }
    if (std::strcmp(name, "vkGetInstanceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(layerGetInstanceProcAddr);
    }
    if (std::strcmp(name, "vkCreateDevice") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(layerCreateDevice);
    }
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(layerGetDeviceProcAddr);
    }
    if (!g_active) {
        return g_nextGIPA ? g_nextGIPA(instance, name) : nullptr;
    }
    if (std::strcmp(name, "vkGetDeviceQueue") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(layerGetDeviceQueue);
    }
    if (std::strcmp(name, "vkCreateSwapchainKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(layerCreateSwapchain);
    }
    if (std::strcmp(name, "vkDestroySwapchainKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(layerDestroySwapchain);
    }
    if (std::strcmp(name, "vkGetSwapchainImagesKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(layerGetSwapchainImages);
    }
    if (std::strcmp(name, "vkQueuePresentKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(layerQueuePresent);
    }
    return g_nextGIPA ? g_nextGIPA(instance, name) : nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL layerGetDeviceProcAddr(VkDevice device,
                                                                const char *name) {
    if (name == nullptr) {
        return nullptr;
    }
    if (!g_active || !g_nextGDPA) {
        return g_nextGDPA ? g_nextGDPA(device, name) : nullptr;
    }
    if (std::strcmp(name, "vkGetDeviceQueue") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(layerGetDeviceQueue);
    }
    if (std::strcmp(name, "vkCreateSwapchainKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(layerCreateSwapchain);
    }
    if (std::strcmp(name, "vkDestroySwapchainKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(layerDestroySwapchain);
    }
    if (std::strcmp(name, "vkGetSwapchainImagesKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(layerGetSwapchainImages);
    }
    if (std::strcmp(name, "vkQueuePresentKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(layerQueuePresent);
    }
    return g_nextGDPA(device, name);
}

VKAPI_ATTR VkResult VKAPI_CALL layerCreateInstance(const VkInstanceCreateInfo *createInfo,
                                                   const VkAllocationCallbacks *allocator,
                                                   VkInstance *instance) {
    logLine("pimax layer: createInstance entry");
    auto *chain = const_cast<VkLayerInstanceCreateInfo *>(
        reinterpret_cast<const VkLayerInstanceCreateInfo *>(createInfo->pNext));
    while (chain && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO &&
                      chain->function == VK_LAYER_LINK_INFO)) {
        chain = const_cast<VkLayerInstanceCreateInfo *>(
            reinterpret_cast<const VkLayerInstanceCreateInfo *>(chain->pNext));
    }
    if (!chain || !chain->u.pLayerInfo) {
        logLine("pimax layer: no layer link info in instance chain");
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    g_nextGIPA = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
    const auto nextCreate = reinterpret_cast<PFN_vkCreateInstance>(
        g_nextGIPA(nullptr, "vkCreateInstance"));
    if (!nextCreate) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    const VkResult result = nextCreate(createInfo, allocator, instance);
    logLine("pimax layer: createInstance next result=%d", static_cast<int>(result));
    if (result == VK_SUCCESS && instance) {
        g_instance = *instance;
        g_nextGDPA = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
            g_nextGIPA(*instance, "vkGetDeviceProcAddr"));
        g_active = isCompositorProcess();
        if (g_active && !g_loggedActive) {
            g_loggedActive = true;
            logLine("pimax layer: active in vrcompositor");
        }
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL layerCreateDevice(VkPhysicalDevice physicalDevice,
                                                 const VkDeviceCreateInfo *createInfo,
                                                 const VkAllocationCallbacks *allocator,
                                                 VkDevice *device) {
    logLine("pimax layer: createDevice entry");
    auto *chain = const_cast<VkLayerDeviceCreateInfo *>(
        reinterpret_cast<const VkLayerDeviceCreateInfo *>(createInfo->pNext));
    while (chain && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO &&
                      chain->function == VK_LAYER_LINK_INFO)) {
        chain = const_cast<VkLayerDeviceCreateInfo *>(
            reinterpret_cast<const VkLayerDeviceCreateInfo *>(chain->pNext));
    }
    if (!chain || !chain->u.pLayerInfo) {
        logLine("pimax layer: no layer link info in device chain");
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    g_nextGDPA = chain->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    const auto nextGetInstance = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
    const auto nextCreate = reinterpret_cast<PFN_vkCreateDevice>(
        nextGetInstance(g_instance, "vkCreateDevice"));
    if (!nextCreate) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    const VkResult result = nextCreate(physicalDevice, createInfo, allocator, device);
    if (result == VK_SUCCESS && device) {
        cacheDeviceFunctions(*device);
        const auto getMemoryProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
            nextGetInstance(g_instance, "vkGetPhysicalDeviceMemoryProperties"));
        if (getMemoryProperties && physicalDevice) {
            getMemoryProperties(physicalDevice, &g_memoryProperties);
            g_haveMemoryProperties = true;
        }
        if (g_active) {
            logLine("pimax layer: device created");
        }
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL layerGetDeviceQueue(VkDevice device, uint32_t family,
                                               uint32_t index, VkQueue *queue) {
    if (g_getDeviceQueue) {
        g_getDeviceQueue(device, family, index, queue);
        if (queue && *queue) {
            g_queueFamilies[*queue] = family;
        }
    }
}

VKAPI_ATTR VkResult VKAPI_CALL layerGetSwapchainImages(VkDevice device,
                                                       VkSwapchainKHR swapchain,
                                                       uint32_t *count, VkImage *images) {
    if (!g_getSwapchainImages) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    const VkResult result = g_getSwapchainImages(device, swapchain, count, images);
    if (result == VK_SUCCESS && images && count) {
        const auto it = g_swapchains.find(swapchain);
        if (it != g_swapchains.end()) {
            it->second.images.assign(images, images + *count);
        }
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL layerCreateSwapchain(VkDevice device,
                                                    const VkSwapchainCreateInfoKHR *createInfo,
                                                    const VkAllocationCallbacks *allocator,
                                                    VkSwapchainKHR *swapchain) {
    if (!g_createSwapchain) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    VkSwapchainCreateInfoKHR modified = *createInfo;
    modified.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkResult result = g_createSwapchain(device, &modified, allocator, swapchain);
    if (result != VK_SUCCESS) {
        result = g_createSwapchain(device, createInfo, allocator, swapchain);
    }
    if (result != VK_SUCCESS) {
        return result;
    }

    SwapchainInfo info;
    info.device = device;
    info.format = createInfo->imageFormat;
    info.extent = createInfo->imageExtent;

    uint32_t count = 0;
    if (g_getSwapchainImages && g_getSwapchainImages(device, *swapchain, &count, nullptr) == VK_SUCCESS &&
        count > 0) {
        info.images.resize(count);
        if (g_getSwapchainImages(device, *swapchain, &count, info.images.data()) != VK_SUCCESS) {
            info.images.clear();
        }
    }
    g_swapchains[*swapchain] = std::move(info);
    if (g_active && !g_swapchains[*swapchain].images.empty() && g_getImageMemoryRequirements) {
        VkMemoryRequirements req{};
        g_getImageMemoryRequirements(device, g_swapchains[*swapchain].images[0], &req);
        logLine("pimax layer: swapchain image bytes=%llu expect5760=%llu expect2880=%llu",
                static_cast<unsigned long long>(req.size),
                static_cast<unsigned long long>(5760ull * 2880ull * 4ull),
                static_cast<unsigned long long>(2880ull * 2880ull * 4ull));
    }
    if (g_active) {
        logLine("pimax layer: swapchain %ux%u format=%d images=%zu hmd=%d",
                createInfo->imageExtent.width, createInfo->imageExtent.height,
                static_cast<int>(createInfo->imageFormat),
                g_swapchains[*swapchain].images.size(),
                isHmdExtent(createInfo->imageExtent) ? 1 : 0);
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL layerDestroySwapchain(VkDevice device, VkSwapchainKHR swapchain,
                                                 const VkAllocationCallbacks *allocator) {
    const auto it = g_swapchains.find(swapchain);
    if (it != g_swapchains.end()) {
        SwapchainInfo &info = it->second;
        if (info.tempImage && g_destroyImage) {
            g_destroyImage(device, info.tempImage, allocator);
        }
        if (info.tempMemory && g_freeMemory) {
            g_freeMemory(device, info.tempMemory, allocator);
        }
        if (info.commandPool && g_destroyCommandPool) {
            g_destroyCommandPool(device, info.commandPool, allocator);
        }
        if (info.signalSemaphore && g_destroySemaphore) {
            g_destroySemaphore(device, info.signalSemaphore, allocator);
        }
        g_swapchains.erase(it);
    }
    if (g_destroySwapchain) {
        g_destroySwapchain(device, swapchain, allocator);
    }
}

bool ensureResources(SwapchainInfo &info, VkQueue queue) {
    if (info.tempInitialized) {
        return info.usable;
    }
    info.tempInitialized = true;
    if (!g_createImage || !g_allocateMemory || !g_bindImageMemory || !g_createCommandPool ||
        !g_allocateCommandBuffers || !g_createSemaphore) {
        info.usable = false;
        return false;
    }
    const auto familyIt = g_queueFamilies.find(queue);
    if (familyIt == g_queueFamilies.end()) {
        logLine("pimax layer: present queue family unknown; disabling rotation");
        info.usable = false;
        return false;
    }

    const uint32_t halfWidth = info.extent.width / 2;
    VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.extent = {halfWidth, info.extent.height, 1};
    imageInfo.format = info.format;
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (g_createImage(info.device, &imageInfo, nullptr, &info.tempImage) != VK_SUCCESS) {
        info.usable = false;
        return false;
    }

    VkMemoryRequirements req{};
    g_getImageMemoryRequirements(info.device, info.tempImage, &req);
    if (!g_haveMemoryProperties) {
        logLine("pimax layer: memory properties unavailable; disabling rotation");
        info.usable = false;
        return false;
    }
    uint32_t memoryType = UINT32_MAX;
    for (uint32_t i = 0; i < g_memoryProperties.memoryTypeCount; ++i) {
        if ((req.memoryTypeBits & (1u << i)) == 0) {
            continue;
        }
        if (g_memoryProperties.memoryTypes[i].propertyFlags &
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
            memoryType = i;
            break;
        }
        if (memoryType == UINT32_MAX) {
            memoryType = i;
        }
    }
    if (memoryType == UINT32_MAX) {
        logLine("pimax layer: no suitable memory type; disabling rotation");
        info.usable = false;
        return false;
    }
    VkMemoryAllocateInfo allocInfo{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocInfo.allocationSize = req.size;
    allocInfo.memoryTypeIndex = memoryType;
    VkResult result = g_allocateMemory(info.device, &allocInfo, nullptr, &info.tempMemory);
    if (result != VK_SUCCESS) {
        info.usable = false;
        return false;
    }
    if (g_bindImageMemory(info.device, info.tempImage, info.tempMemory, 0) != VK_SUCCESS) {
        info.usable = false;
        return false;
    }

    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = familyIt->second;
    if (g_createCommandPool(info.device, &poolInfo, nullptr, &info.commandPool) != VK_SUCCESS) {
        info.usable = false;
        return false;
    }

    VkCommandBufferAllocateInfo cmdInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cmdInfo.commandPool = info.commandPool;
    cmdInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmdInfo.commandBufferCount = 1;
    if (g_allocateCommandBuffers(info.device, &cmdInfo, &info.commandBuffer) != VK_SUCCESS) {
        info.usable = false;
        return false;
    }

    VkSemaphoreCreateInfo semInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (g_createSemaphore(info.device, &semInfo, nullptr, &info.signalSemaphore) != VK_SUCCESS) {
        info.usable = false;
        return false;
    }

    info.usable = true;
    logLine("pimax layer: rotation resources %ux%u (half %u)", info.extent.width,
            info.extent.height, halfWidth);
    return true;
}

bool recordRotation(SwapchainInfo &info, VkImage image) {
    if (!g_resetCommandBuffer || !g_beginCommandBuffer || !g_endCommandBuffer ||
        !g_cmdPipelineBarrier || !g_cmdBlitImage) {
        return false;
    }
    if (g_resetCommandBuffer(info.commandBuffer, 0) != VK_SUCCESS) {
        return false;
    }
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (g_beginCommandBuffer(info.commandBuffer, &begin) != VK_SUCCESS) {
        return false;
    }

    const uint32_t x0 = info.extent.width / 2;
    const uint32_t y0 = 0;
    const uint32_t x1 = info.extent.width;
    const uint32_t y1 = info.extent.height;
    const uint32_t halfWidth = info.extent.width / 2;

    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    // present -> transfer source
    barrier.image = image;
    barrier.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    g_cmdPipelineBarrier(info.commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &barrier);

    // temp undefined -> transfer destination
    barrier.image = info.tempImage;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcAccessMask = 0;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    g_cmdPipelineBarrier(info.commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &barrier);

    static const int testMode = [] {
        const char *v = std::getenv("PIMAX_LAYER_TEST_RED");
        return v ? std::atoi(v) : 0;
    }();

    if (testMode == 2 && g_cmdClearColorImage) {
        // Whole-image diagnostic: if both eyes turn red, the layer is on the
        // image that is actually scanned out.
        VkClearColorValue red{};
        red.float32[0] = 1.0f;
        red.float32[3] = 1.0f;
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange = range;
        b.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT;
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        g_cmdPipelineBarrier(info.commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        g_cmdClearColorImage(info.commandBuffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             &red, 1, &range);
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
        g_cmdPipelineBarrier(info.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        logLine("pimax layer: TEST_RED whole image");
        return g_endCommandBuffer(info.commandBuffer) == VK_SUCCESS;
    }

    if (testMode == 4 && g_cmdClearColorImage && info.tempImage) {
        const uint32_t halfW = info.extent.width / 2;
        const uint32_t halfH = info.extent.height / 2;
        struct Quad { uint32_t x0, y0, x1, y1; float r, g, b; const char *name; };
        const Quad quads[4] = {
            {0, 0, halfW, halfH, 1, 0, 0, "top-left RED"},
            {halfW, 0, info.extent.width, halfH, 0, 1, 0, "top-right GREEN"},
            {0, halfH, halfW, info.extent.height, 0, 0, 1, "bottom-left BLUE"},
            {halfW, halfH, info.extent.width, info.extent.height, 1, 1, 0,
             "bottom-right YELLOW"},
        };
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        bool imageInTransferDst = false;
        for (const Quad &q : quads) {
            VkClearColorValue color{};
            color.float32[0] = q.r;
            color.float32[1] = q.g;
            color.float32[2] = q.b;
            color.float32[3] = 1.0f;
            g_cmdClearColorImage(info.commandBuffer, info.tempImage,
                                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
            barrier.image = info.tempImage;
            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            g_cmdPipelineBarrier(info.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                 &barrier);
            if (!imageInTransferDst) {
                barrier.image = image;
                barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                g_cmdPipelineBarrier(info.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                                     nullptr, 1, &barrier);
                imageInTransferDst = true;
            }
            VkImageBlit fill{};
            fill.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            fill.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            fill.srcOffsets[0] = {0, 0, 0};
            fill.srcOffsets[1] = {1, 1, 1};
            fill.dstOffsets[0] = {static_cast<int32_t>(q.x0), static_cast<int32_t>(q.y0), 0};
            fill.dstOffsets[1] = {static_cast<int32_t>(q.x1), static_cast<int32_t>(q.y1), 1};
            g_cmdBlitImage(info.commandBuffer, info.tempImage,
                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &fill,
                           VK_FILTER_NEAREST);
            barrier.image = info.tempImage;
            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            g_cmdPipelineBarrier(info.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                 &barrier);
            logLine("pimax layer: TEST_QUAD %s", q.name);
        }
        barrier.image = image;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
        g_cmdPipelineBarrier(info.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
        return g_endCommandBuffer(info.commandBuffer) == VK_SUCCESS;
    }

    if (testMode == 3 && g_cmdClearColorImage && info.tempImage) {
        VkClearColorValue red{};
        red.float32[0] = 1.0f;
        red.float32[3] = 1.0f;
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        g_cmdClearColorImage(info.commandBuffer, info.tempImage,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &red, 1, &range);
        barrier.image = info.tempImage;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        g_cmdPipelineBarrier(info.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
        barrier.image = image;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        g_cmdPipelineBarrier(info.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
        VkImageBlit fill{};
        fill.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        fill.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        fill.srcOffsets[0] = {0, 0, 0};
        fill.srcOffsets[1] = {static_cast<int32_t>(halfWidth), static_cast<int32_t>(y1), 1};
        fill.dstOffsets[0] = {0, 0, 0};
        fill.dstOffsets[1] = {static_cast<int32_t>(info.extent.width), static_cast<int32_t>(y1), 1};
        g_cmdBlitImage(info.commandBuffer, info.tempImage,
                       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &fill, VK_FILTER_NEAREST);
        barrier.image = image;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
        g_cmdPipelineBarrier(info.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
        logLine("pimax layer: TEST_RED temp to whole image");
        return g_endCommandBuffer(info.commandBuffer) == VK_SUCCESS;
    }

    if (testMode == 1 && g_cmdClearColorImage && info.tempImage) {
        // Diagnostic: fill the right half red via the temp image. If the right
        // eye turns red, the layer reaches the HMD image; if the left eye does,
        // the half mapping is inverted; if neither, the layer is not on the
        // scanout image at all.
        VkClearColorValue red{};
        red.float32[0] = 1.0f;
        red.float32[1] = 0.0f;
        red.float32[2] = 0.0f;
        red.float32[3] = 1.0f;
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        g_cmdClearColorImage(info.commandBuffer, info.tempImage,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &red, 1, &range);
        barrier.image = info.tempImage;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        g_cmdPipelineBarrier(info.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
        barrier.image = image;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        g_cmdPipelineBarrier(info.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
        VkImageBlit fill{};
        fill.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        fill.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        fill.srcOffsets[0] = {0, 0, 0};
        fill.srcOffsets[1] = {static_cast<int32_t>(halfWidth), static_cast<int32_t>(y1), 1};
        fill.dstOffsets[0] = {static_cast<int32_t>(x0), 0, 0};
        fill.dstOffsets[1] = {static_cast<int32_t>(x1), static_cast<int32_t>(y1), 1};
        g_cmdBlitImage(info.commandBuffer, info.tempImage,
                       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &fill, VK_FILTER_NEAREST);
        barrier.image = image;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
        g_cmdPipelineBarrier(info.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
        logLine("pimax layer: TEST_RED right half fill");
        return g_endCommandBuffer(info.commandBuffer) == VK_SUCCESS;
    }

    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    // Right half of the swapchain -> temp, rotated 180 degrees by reversing
    // both destination corners.
    blit.srcOffsets[0] = {static_cast<int32_t>(x1), static_cast<int32_t>(y1), 0};
    blit.srcOffsets[1] = {static_cast<int32_t>(x0), static_cast<int32_t>(y0), 1};
    blit.dstOffsets[0] = {0, 0, 0};
    blit.dstOffsets[1] = {static_cast<int32_t>(halfWidth), static_cast<int32_t>(y1), 1};
    g_cmdBlitImage(info.commandBuffer, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   info.tempImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                   VK_FILTER_NEAREST);

    // swapchain transfer source -> transfer destination
    barrier.image = image;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    g_cmdPipelineBarrier(info.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &barrier);

    // temp transfer destination -> transfer source
    barrier.image = info.tempImage;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    g_cmdPipelineBarrier(info.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &barrier);

    blit.srcOffsets[0] = {0, 0, 0};
    blit.srcOffsets[1] = {static_cast<int32_t>(halfWidth), static_cast<int32_t>(y1), 1};
    blit.dstOffsets[0] = {static_cast<int32_t>(x0), static_cast<int32_t>(y0), 0};
    blit.dstOffsets[1] = {static_cast<int32_t>(x1), static_cast<int32_t>(y1), 1};
    g_cmdBlitImage(info.commandBuffer, info.tempImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                   VK_FILTER_NEAREST);

    // transfer destination -> present
    barrier.image = image;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    g_cmdPipelineBarrier(info.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &barrier);

    return g_endCommandBuffer(info.commandBuffer) == VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL layerQueuePresent(VkQueue queue,
                                                 const VkPresentInfoKHR *presentInfo) {
    if (!g_active || !g_queuePresent || !presentInfo) {
        return g_queuePresent ? g_queuePresent(queue, presentInfo) : VK_ERROR_INITIALIZATION_FAILED;
    }

    int target = -1;
    for (uint32_t i = 0; i < presentInfo->swapchainCount; ++i) {
        const auto it = g_swapchains.find(presentInfo->pSwapchains[i]);
        if (it != g_swapchains.end() && isHmdExtent(it->second.extent) &&
            it->second.images.size() > presentInfo->pImageIndices[i]) {
            target = static_cast<int>(i);
            // The compositor presents both an 8-bit and a 10-bit 5760x2880
            // swapchain. The 10-bit one is the direct-mode scanout that the
            // headset actually shows; rotate that one and stop looking.
            if (it->second.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32) {
                break;
            }
        }
    }
    if (target < 0) {
        return g_queuePresent(queue, presentInfo);
    }

    SwapchainInfo &info = g_swapchains[presentInfo->pSwapchains[target]];
    if (!ensureResources(info, queue)) {
        return g_queuePresent(queue, presentInfo);
    }
    const VkImage image = info.images[presentInfo->pImageIndices[target]];
    if (!recordRotation(info, image)) {
        return g_queuePresent(queue, presentInfo);
    }

    VkPipelineStageFlags stages[8] = {};
    const uint32_t waitCount = std::min<uint32_t>(presentInfo->waitSemaphoreCount, 8);
    for (uint32_t i = 0; i < waitCount; ++i) {
        stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    }
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &info.commandBuffer;
    submit.waitSemaphoreCount = waitCount;
    submit.pWaitSemaphores = presentInfo->pWaitSemaphores;
    submit.pWaitDstStageMask = stages;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &info.signalSemaphore;
    if (g_queueSubmit(queue, 1, &submit, VK_NULL_HANDLE) != VK_SUCCESS) {
        return g_queuePresent(queue, presentInfo);
    }

    VkPresentInfoKHR modified = *presentInfo;
    modified.waitSemaphoreCount = 1;
    modified.pWaitSemaphores = &info.signalSemaphore;
    const VkResult result = g_queuePresent(queue, &modified);
    ++info.frames;
    if (!info.logged) {
        info.logged = true;
        logLine("pimax layer: rotating right half of %ux%u format=%d images=%zu",
                info.extent.width, info.extent.height, static_cast<int>(info.format),
                info.images.size());
    }
    if ((info.frames % 120) == 0) {
        logLine("pimax layer: swapchain format=%d images=%zu frames=%llu", 
                static_cast<int>(info.format), info.images.size(),
                static_cast<unsigned long long>(info.frames));
    }
    return result;
}

} // namespace

namespace {
bool g_loadLogged = false;
}

extern "C" __attribute__((visibility("default"))) PFN_vkVoidFunction VKAPI_CALL
pimax_GetInstanceProcAddr(VkInstance instance, const char *name) {
    if (!g_loadLogged) {
        g_loadLogged = true;
        char exe[4096] = {};
        const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        logLine("pimax layer: loaded pid=%d exe=%s active=%d", static_cast<int>(::getpid()),
                n > 0 ? exe : "?", isCompositorProcess() ? 1 : 0);
    }
    return layerGetInstanceProcAddr(instance, name);
}

extern "C" __attribute__((visibility("default"))) PFN_vkVoidFunction VKAPI_CALL
pimax_GetDeviceProcAddr(VkDevice device, const char *name) {
    return layerGetDeviceProcAddr(device, name);
}
