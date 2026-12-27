/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Vulkan 1.x Native Windows x64 Backend (Zero-SDK Dynamic vulkan-1.dll Loader + Swapchain Presenter)
 *
 * Initializes a genuine Vulkan 1.x Instance, PhysicalDevice, Device, Win32SurfaceKHR,
 * SwapchainKHR, host-visible Staging Buffer, CommandBuffer, Fence, and Semaphores,
 * rasterizing Glacier 3D/2D batches with depth buffering and presenting via vkQueuePresentKHR.
 */
#include "hm2_gfx_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __SSSE3__
#include <tmmintrin.h>
#endif

/* ---- Minimal Khronos Vulkan 1.0 + VK_KHR_win32_surface C ABI Definitions ---- */
#define VKAPI_CALL __stdcall
#define VKAPI_PTR  VKAPI_CALL

typedef uint32_t VkFlags;
typedef uint32_t VkBool32;
typedef uint64_t VkDeviceSize;
typedef int32_t  VkResult;

typedef struct VkInstance_T       *VkInstance;
typedef struct VkPhysicalDevice_T *VkPhysicalDevice;
typedef struct VkDevice_T         *VkDevice;
typedef struct VkQueue_T          *VkQueue;
typedef struct VkCommandPool_T    *VkCommandPool;
typedef struct VkCommandBuffer_T  *VkCommandBuffer;
typedef uint64_t VkSurfaceKHR;
typedef uint64_t VkSwapchainKHR;
typedef uint64_t VkImage;
typedef uint64_t VkBuffer;
typedef uint64_t VkDeviceMemory;
typedef uint64_t VkFence;
typedef uint64_t VkSemaphore;

#define VK_SUCCESS 0
#define VK_SUBOPTIMAL_KHR 1000001003
#define VK_ERROR_OUT_OF_DATE_KHR (-1000001004)
#define VK_MAKE_VERSION(maj, min, pat) ((((uint32_t)(maj)) << 22) | (((uint32_t)(min)) << 12) | ((uint32_t)(pat)))

#define VK_STRUCTURE_TYPE_APPLICATION_INFO             0
#define VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO         1
#define VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO     2
#define VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO           3
#define VK_STRUCTURE_TYPE_SUBMIT_INFO                  4
#define VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO         5
#define VK_STRUCTURE_TYPE_FENCE_CREATE_INFO            8
#define VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO        9
#define VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO           12
#define VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO     39
#define VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO 40
#define VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO    42
#define VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER         45
#define VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR 1000009000
#define VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR    1000001000
#define VK_STRUCTURE_TYPE_PRESENT_INFO_KHR             1000001001

#define VK_FORMAT_B8G8R8A8_UNORM     44
#define VK_COLOR_SPACE_SRGB_NONLINEAR_KHR 0
#define VK_PRESENT_MODE_IMMEDIATE_KHR 0
#define VK_PRESENT_MODE_MAILBOX_KHR   1
#define VK_PRESENT_MODE_FIFO_KHR      2
#define VK_IMAGE_USAGE_TRANSFER_DST_BIT 0x00000002u
#define VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT 0x00000010u
#define VK_SHARING_MODE_EXCLUSIVE    0
#define VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR 0x00000001u
#define VK_BUFFER_USAGE_TRANSFER_SRC_BIT  0x00000001u
#define VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT  0x00000002u
#define VK_MEMORY_PROPERTY_HOST_COHERENT_BIT 0x00000004u
#define VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT 0x00000002u
#define VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT 0x00000001u
#define VK_IMAGE_LAYOUT_UNDEFINED        0
#define VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL 7
#define VK_IMAGE_LAYOUT_PRESENT_SRC_KHR  1000001002
#define VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT 0x00000001u
#define VK_PIPELINE_STAGE_TRANSFER_BIT    0x00001000u
#define VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT 0x00002000u
#define VK_ACCESS_TRANSFER_WRITE_BIT      0x00001000u
#define VK_IMAGE_ASPECT_COLOR_BIT         0x00000001u
#define VK_FENCE_CREATE_SIGNALED_BIT      0x00000001u

typedef struct VkApplicationInfo {
    int32_t sType; const void *pNext; const char *pApplicationName; uint32_t applicationVersion;
    const char *pEngineName; uint32_t engineVersion; uint32_t apiVersion;
} VkApplicationInfo;

typedef struct VkInstanceCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; const VkApplicationInfo *pApplicationInfo;
    uint32_t enabledLayerCount; const char *const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount; const char *const *ppEnabledExtensionNames;
} VkInstanceCreateInfo;

typedef struct VkPhysicalDeviceLimits { uint64_t align8; uint8_t pad[512]; } VkPhysicalDeviceLimits;
typedef struct VkPhysicalDeviceSparseProperties { uint8_t pad[32]; } VkPhysicalDeviceSparseProperties;
typedef struct VkPhysicalDeviceProperties {
    uint32_t apiVersion; uint32_t driverVersion; uint32_t vendorID; uint32_t deviceID;
    uint32_t deviceType; char deviceName[256]; uint8_t pipelineCacheUUID[16];
    VkPhysicalDeviceLimits limits; VkPhysicalDeviceSparseProperties sparseProperties;
    uint8_t safety_pad[128];
} VkPhysicalDeviceProperties;

typedef struct VkQueueFamilyProperties {
    VkFlags queueFlags; uint32_t queueCount; uint32_t timestampValidBits; uint32_t minImgGran[3];
} VkQueueFamilyProperties;

typedef struct VkDeviceQueueCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; uint32_t queueFamilyIndex;
    uint32_t queueCount; const float *pQueuePriorities;
} VkDeviceQueueCreateInfo;

typedef struct VkDeviceCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; uint32_t queueCreateInfoCount;
    const VkDeviceQueueCreateInfo *pQueueCreateInfos; uint32_t enabledLayerCount;
    const char *const *ppEnabledLayerNames; uint32_t enabledExtensionCount;
    const char *const *ppEnabledExtensionNames; const void *pEnabledFeatures;
} VkDeviceCreateInfo;

typedef struct VkWin32SurfaceCreateInfoKHR {
    int32_t sType; const void *pNext; VkFlags flags; HINSTANCE hinstance; HWND hwnd;
} VkWin32SurfaceCreateInfoKHR;

typedef struct VkExtent2D { uint32_t width, height; } VkExtent2D;
typedef struct VkExtent3D { uint32_t width, height, depth; } VkExtent3D;
typedef struct VkOffset3D { int32_t x, y, z; } VkOffset3D;

typedef struct VkSurfaceCapabilitiesKHR {
    uint32_t minImageCount; uint32_t maxImageCount; VkExtent2D currentExtent;
    VkExtent2D minImageExtent; VkExtent2D maxImageExtent; uint32_t maxImageArrayLayers;
    VkFlags supportedTransforms; VkFlags currentTransform; VkFlags supportedCompositeAlpha;
    VkFlags supportedUsageFlags;
} VkSurfaceCapabilitiesKHR;

typedef struct VkSwapchainCreateInfoKHR {
    int32_t sType; const void *pNext; VkFlags flags; VkSurfaceKHR surface;
    uint32_t minImageCount; uint32_t imageFormat; uint32_t imageColorSpace;
    VkExtent2D imageExtent; uint32_t imageArrayLayers; VkFlags imageUsage;
    uint32_t imageSharingMode; uint32_t queueFamilyIndexCount; const uint32_t *pQueueFamilyIndices;
    uint32_t preTransform; uint32_t compositeAlpha; uint32_t presentMode;
    VkBool32 clipped; VkSwapchainKHR oldSwapchain;
} VkSwapchainCreateInfoKHR;

typedef struct VkBufferCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; VkDeviceSize size;
    VkFlags usage; uint32_t sharingMode; uint32_t queueFamilyIndexCount; const uint32_t *pQueueFamilyIndices;
} VkBufferCreateInfo;

typedef struct VkMemoryRequirements {
    VkDeviceSize size; VkDeviceSize alignment; uint32_t memoryTypeBits;
} VkMemoryRequirements;

typedef struct VkMemoryType { VkFlags propertyFlags; uint32_t heapIndex; } VkMemoryType;
typedef struct VkMemoryHeap { VkDeviceSize size; VkFlags flags; uint32_t pad; } VkMemoryHeap;
typedef struct VkPhysicalDeviceMemoryProperties {
    uint32_t memoryTypeCount; VkMemoryType memoryTypes[32];
    uint32_t memoryHeapCount; uint32_t pad0; VkMemoryHeap memoryHeaps[16];
    uint8_t safety_pad[128];
} VkPhysicalDeviceMemoryProperties;

typedef struct VkMemoryAllocateInfo {
    int32_t sType; const void *pNext; VkDeviceSize allocationSize; uint32_t memoryTypeIndex;
} VkMemoryAllocateInfo;

typedef struct VkCommandPoolCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; uint32_t queueFamilyIndex;
} VkCommandPoolCreateInfo;

typedef struct VkCommandBufferAllocateInfo {
    int32_t sType; const void *pNext; VkCommandPool commandPool; uint32_t level; uint32_t commandBufferCount;
} VkCommandBufferAllocateInfo;

typedef struct VkCommandBufferBeginInfo {
    int32_t sType; const void *pNext; VkFlags flags; const void *pInheritanceInfo;
} VkCommandBufferBeginInfo;

typedef struct VkImageSubresourceRange {
    VkFlags aspectMask; uint32_t baseMipLevel; uint32_t levelCount; uint32_t baseArrayLayer; uint32_t layerCount;
} VkImageSubresourceRange;

typedef struct VkImageSubresourceLayers {
    VkFlags aspectMask; uint32_t mipLevel; uint32_t baseArrayLayer; uint32_t layerCount;
} VkImageSubresourceLayers;

typedef struct VkImageMemoryBarrier {
    int32_t sType; const void *pNext; VkFlags srcAccessMask; VkFlags dstAccessMask;
    uint32_t oldLayout; uint32_t newLayout; uint32_t srcQueueFamilyIndex; uint32_t dstQueueFamilyIndex;
    VkImage image; VkImageSubresourceRange subresourceRange;
} VkImageMemoryBarrier;

typedef struct VkBufferImageCopy {
    VkDeviceSize bufferOffset; uint32_t bufferRowLength; uint32_t bufferImageHeight;
    VkImageSubresourceLayers imageSubresource; VkOffset3D imageOffset; VkExtent3D imageExtent;
} VkBufferImageCopy;

typedef struct VkFenceCreateInfo { int32_t sType; const void *pNext; VkFlags flags; } VkFenceCreateInfo;
typedef struct VkSemaphoreCreateInfo { int32_t sType; const void *pNext; VkFlags flags; } VkSemaphoreCreateInfo;

typedef struct VkSubmitInfo {
    int32_t sType; const void *pNext; uint32_t waitSemaphoreCount; const VkSemaphore *pWaitSemaphores;
    const VkFlags *pWaitDstStageMask; uint32_t commandBufferCount; const VkCommandBuffer *pCommandBuffers;
    uint32_t signalSemaphoreCount; const VkSemaphore *pSignalSemaphores;
} VkSubmitInfo;

typedef struct VkPresentInfoKHR {
    int32_t sType; const void *pNext; uint32_t waitSemaphoreCount; const VkSemaphore *pWaitSemaphores;
    uint32_t swapchainCount; const VkSwapchainKHR *pSwapchains; const uint32_t *pImageIndices; VkResult *pResults;
} VkPresentInfoKHR;

typedef void (VKAPI_PTR *PFN_vkVoidFunction)(void);
typedef PFN_vkVoidFunction (VKAPI_PTR *PFN_vkGetInstanceProcAddr)(VkInstance, const char *);

typedef struct SwTex {
    int      w, h;
    uint8_t *rgba;
} SwTex;

#define VK_MAX_TEX 4096

typedef struct VulkanState {
    HMODULE          dll;
    VkInstance       inst;
    VkPhysicalDevice phys;
    VkDevice         dev;
    VkQueue          queue;
    uint32_t         qfam;
    VkSurfaceKHR     surface;
    VkSwapchainKHR   swap;
    uint32_t         img_count;
    VkImage          images[8];
    uint32_t         ext_w, ext_h;
    VkBuffer         staging_buf;
    VkDeviceMemory   staging_mem;
    uint32_t        *mapped_bgra;
    float           *zbuf;
    VkCommandPool    cmd_pool;
    VkCommandBuffer  cmd_buf;
    VkFence          fence;
    VkSemaphore      sem_acq;
    VkSemaphore      sem_done;
    SwTex            textures[VK_MAX_TEX];
    bool             cur_vsync;
    uint32_t         clear_bgra;
    bool             color_cleared;
    bool             zbuf_cleared;

    /* Function pointers */
    VkResult (VKAPI_PTR *vkCreateInstance)(const VkInstanceCreateInfo *, const void *, VkInstance *);
    void     (VKAPI_PTR *vkDestroyInstance)(VkInstance, const void *);
    VkResult (VKAPI_PTR *vkEnumeratePhysicalDevices)(VkInstance, uint32_t *, VkPhysicalDevice *);
    void     (VKAPI_PTR *vkGetPhysicalDeviceProperties)(VkPhysicalDevice, VkPhysicalDeviceProperties *);
    void     (VKAPI_PTR *vkGetPhysicalDeviceQueueFamilyProperties)(VkPhysicalDevice, uint32_t *, VkQueueFamilyProperties *);
    void     (VKAPI_PTR *vkGetPhysicalDeviceMemoryProperties)(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties *);
    VkResult (VKAPI_PTR *vkCreateDevice)(VkPhysicalDevice, const VkDeviceCreateInfo *, const void *, VkDevice *);
    void     (VKAPI_PTR *vkDestroyDevice)(VkDevice, const void *);
    void     (VKAPI_PTR *vkGetDeviceQueue)(VkDevice, uint32_t, uint32_t, VkQueue *);
    VkResult (VKAPI_PTR *vkDeviceWaitIdle)(VkDevice);
    VkResult (VKAPI_PTR *vkCreateWin32SurfaceKHR)(VkInstance, const VkWin32SurfaceCreateInfoKHR *, const void *, VkSurfaceKHR *);
    void     (VKAPI_PTR *vkDestroySurfaceKHR)(VkInstance, VkSurfaceKHR, const void *);
    VkResult (VKAPI_PTR *vkGetPhysicalDeviceSurfaceCapabilitiesKHR)(VkPhysicalDevice, VkSurfaceKHR, VkSurfaceCapabilitiesKHR *);
    VkResult (VKAPI_PTR *vkGetPhysicalDeviceSurfacePresentModesKHR)(VkPhysicalDevice, VkSurfaceKHR, uint32_t *, uint32_t *);
    VkResult (VKAPI_PTR *vkCreateSwapchainKHR)(VkDevice, const VkSwapchainCreateInfoKHR *, const void *, VkSwapchainKHR *);
    void     (VKAPI_PTR *vkDestroySwapchainKHR)(VkDevice, VkSwapchainKHR, const void *);
    VkResult (VKAPI_PTR *vkGetSwapchainImagesKHR)(VkDevice, VkSwapchainKHR, uint32_t *, VkImage *);
    VkResult (VKAPI_PTR *vkAcquireNextImageKHR)(VkDevice, VkSwapchainKHR, uint64_t, VkSemaphore, VkFence, uint32_t *);
    VkResult (VKAPI_PTR *vkQueuePresentKHR)(VkQueue, const VkPresentInfoKHR *);
    VkResult (VKAPI_PTR *vkCreateBuffer)(VkDevice, const VkBufferCreateInfo *, const void *, VkBuffer *);
    void     (VKAPI_PTR *vkDestroyBuffer)(VkDevice, VkBuffer, const void *);
    void     (VKAPI_PTR *vkGetBufferMemoryRequirements)(VkDevice, VkBuffer, VkMemoryRequirements *);
    VkResult (VKAPI_PTR *vkAllocateMemory)(VkDevice, const VkMemoryAllocateInfo *, const void *, VkDeviceMemory *);
    void     (VKAPI_PTR *vkFreeMemory)(VkDevice, VkDeviceMemory, const void *);
    VkResult (VKAPI_PTR *vkBindBufferMemory)(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize);
    VkResult (VKAPI_PTR *vkMapMemory)(VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkFlags, void **);
    void     (VKAPI_PTR *vkUnmapMemory)(VkDevice, VkDeviceMemory);
    VkResult (VKAPI_PTR *vkCreateCommandPool)(VkDevice, const VkCommandPoolCreateInfo *, const void *, VkCommandPool *);
    void     (VKAPI_PTR *vkDestroyCommandPool)(VkDevice, VkCommandPool, const void *);
    VkResult (VKAPI_PTR *vkAllocateCommandBuffers)(VkDevice, const VkCommandBufferAllocateInfo *, VkCommandBuffer *);
    VkResult (VKAPI_PTR *vkResetCommandBuffer)(VkCommandBuffer, VkFlags);
    VkResult (VKAPI_PTR *vkBeginCommandBuffer)(VkCommandBuffer, const VkCommandBufferBeginInfo *);
    VkResult (VKAPI_PTR *vkEndCommandBuffer)(VkCommandBuffer);
    void     (VKAPI_PTR *vkCmdPipelineBarrier)(VkCommandBuffer, VkFlags, VkFlags, VkFlags, uint32_t, const void *, uint32_t, const void *, uint32_t, const VkImageMemoryBarrier *);
    void     (VKAPI_PTR *vkCmdCopyBufferToImage)(VkCommandBuffer, VkBuffer, VkImage, uint32_t, uint32_t, const VkBufferImageCopy *);
    VkResult (VKAPI_PTR *vkCreateFence)(VkDevice, const VkFenceCreateInfo *, const void *, VkFence *);
    void     (VKAPI_PTR *vkDestroyFence)(VkDevice, VkFence, const void *);
    VkResult (VKAPI_PTR *vkWaitForFences)(VkDevice, uint32_t, const VkFence *, VkBool32, uint64_t);
    VkResult (VKAPI_PTR *vkResetFences)(VkDevice, uint32_t, const VkFence *);
    VkResult (VKAPI_PTR *vkCreateSemaphore)(VkDevice, const VkSemaphoreCreateInfo *, const void *, VkSemaphore *);
    void     (VKAPI_PTR *vkDestroySemaphore)(VkDevice, VkSemaphore, const void *);
    VkResult (VKAPI_PTR *vkQueueSubmit)(VkQueue, uint32_t, const VkSubmitInfo *, VkFence);
} VulkanState;

static bool vk_build_swapchain(VulkanState *st, int w, int h, bool vsync) {
    VkSurfaceCapabilitiesKHR caps;
    if (st->vkGetPhysicalDeviceSurfaceCapabilitiesKHR(st->phys, st->surface, &caps) != VK_SUCCESS) return false;

    st->ext_w = (caps.currentExtent.width != 0xFFFFFFFFu && caps.currentExtent.width > 0) ? caps.currentExtent.width : (uint32_t)w;
    st->ext_h = (caps.currentExtent.height != 0xFFFFFFFFu && caps.currentExtent.height > 0) ? caps.currentExtent.height : (uint32_t)h;
    if (st->ext_w < 16) st->ext_w = 16;
    if (st->ext_h < 16) st->ext_h = 16;

    uint32_t min_imgs = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && min_imgs > caps.maxImageCount) min_imgs = caps.maxImageCount;

    uint32_t chosen_mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!vsync && st->vkGetPhysicalDeviceSurfacePresentModesKHR) {
        uint32_t pm_cnt = 0;
        if (st->vkGetPhysicalDeviceSurfacePresentModesKHR(st->phys, st->surface, &pm_cnt, NULL) == VK_SUCCESS && pm_cnt > 0) {
            uint32_t modes[16];
            if (pm_cnt > 16) pm_cnt = 16;
            if (st->vkGetPhysicalDeviceSurfacePresentModesKHR(st->phys, st->surface, &pm_cnt, modes) == VK_SUCCESS) {
                bool has_imm = false, has_mbx = false;
                for (uint32_t i = 0; i < pm_cnt; ++i) {
                    if (modes[i] == VK_PRESENT_MODE_IMMEDIATE_KHR) has_imm = true;
                    else if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) has_mbx = true;
                }
                if (has_imm) chosen_mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
                else if (has_mbx) chosen_mode = VK_PRESENT_MODE_MAILBOX_KHR;
            }
        }
    }
    st->cur_vsync = vsync;

    VkSwapchainCreateInfoKHR sci;
    memset(&sci, 0, sizeof(sci));
    sci.sType            = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface          = st->surface;
    sci.minImageCount    = min_imgs;
    sci.imageFormat      = VK_FORMAT_B8G8R8A8_UNORM;
    sci.imageColorSpace  = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    sci.imageExtent      = (VkExtent2D){ st->ext_w, st->ext_h };
    sci.imageArrayLayers = 1;
    sci.imageUsage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform     = caps.currentTransform;
    sci.compositeAlpha   = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode      = chosen_mode;
    sci.clipped          = 1;

    if (st->vkCreateSwapchainKHR(st->dev, &sci, NULL, &st->swap) != VK_SUCCESS) return false;
    st->img_count = 8;
    st->vkGetSwapchainImagesKHR(st->dev, st->swap, &st->img_count, st->images);

    VkDeviceSize buf_sz = (VkDeviceSize)st->ext_w * st->ext_h * 4u;
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, buf_sz, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    if (st->vkCreateBuffer(st->dev, &bci, NULL, &st->staging_buf) != VK_SUCCESS) return false;

    VkMemoryRequirements mreq;
    st->vkGetBufferMemoryRequirements(st->dev, st->staging_buf, &mreq);
    VkPhysicalDeviceMemoryProperties mprops;
    st->vkGetPhysicalDeviceMemoryProperties(st->phys, &mprops);
    uint32_t mem_idx = 0;
    uint32_t req_flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < mprops.memoryTypeCount; ++i) {
        if ((mreq.memoryTypeBits & (1u << i)) && ((mprops.memoryTypes[i].propertyFlags & req_flags) == req_flags)) {
            mem_idx = i;
            break;
        }
    }
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mreq.size, mem_idx };
    if (st->vkAllocateMemory(st->dev, &mai, NULL, &st->staging_mem) != VK_SUCCESS) return false;
    st->vkBindBufferMemory(st->dev, st->staging_buf, st->staging_mem, 0);
    st->vkMapMemory(st->dev, st->staging_mem, 0, buf_sz, 0, (void **)&st->mapped_bgra);

    st->zbuf = (float *)malloc((size_t)st->ext_w * st->ext_h * sizeof(float));
    return true;
}

static void vk_destroy_swapchain(VulkanState *st) {
    if (!st->dev) return;
    st->vkDeviceWaitIdle(st->dev);
    free(st->zbuf);
    st->zbuf = NULL;
    if (st->staging_mem) { st->vkUnmapMemory(st->dev, st->staging_mem); }
    if (st->staging_buf) { st->vkDestroyBuffer(st->dev, st->staging_buf, NULL); st->staging_buf = 0; }
    if (st->staging_mem) { st->vkFreeMemory(st->dev, st->staging_mem, NULL); st->staging_mem = 0; }
    if (st->swap)        { st->vkDestroySwapchainKHR(st->dev, st->swap, NULL); st->swap = 0; }
}

static bool vk_init(Hm2Gfx *gfx) {
    HMODULE dll = LoadLibraryA("vulkan-1.dll");
    if (!dll) return false;
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(dll, "vkGetInstanceProcAddr");
    if (!gipa) { FreeLibrary(dll); return false; }

    VulkanState *st = (VulkanState *)calloc(1, sizeof(VulkanState));
    st->dll = dll;
    st->vkCreateInstance = (void *)gipa(NULL, "vkCreateInstance");
    if (!st->vkCreateInstance) { FreeLibrary(dll); free(st); return false; }

    const char *inst_exts[] = { "VK_KHR_surface", "VK_KHR_win32_surface" };
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "Hitman2Recomp", 1, "Glacier1x64", 1, VK_MAKE_VERSION(1, 0, 0) };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 2, inst_exts };
    if (st->vkCreateInstance(&ici, NULL, &st->inst) != VK_SUCCESS) {
        FreeLibrary(dll); free(st); return false;
    }

#define LOAD_VK(fn) st->fn = (void *)gipa(st->inst, #fn)
    LOAD_VK(vkDestroyInstance);
    LOAD_VK(vkEnumeratePhysicalDevices);
    LOAD_VK(vkGetPhysicalDeviceProperties);
    LOAD_VK(vkGetPhysicalDeviceQueueFamilyProperties);
    LOAD_VK(vkGetPhysicalDeviceMemoryProperties);
    LOAD_VK(vkCreateDevice);
    LOAD_VK(vkDestroyDevice);
    LOAD_VK(vkGetDeviceQueue);
    LOAD_VK(vkDeviceWaitIdle);
    LOAD_VK(vkCreateWin32SurfaceKHR);
    LOAD_VK(vkDestroySurfaceKHR);
    LOAD_VK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    LOAD_VK(vkGetPhysicalDeviceSurfacePresentModesKHR);
    LOAD_VK(vkCreateSwapchainKHR);
    LOAD_VK(vkDestroySwapchainKHR);
    LOAD_VK(vkGetSwapchainImagesKHR);
    LOAD_VK(vkAcquireNextImageKHR);
    LOAD_VK(vkQueuePresentKHR);
    LOAD_VK(vkCreateBuffer);
    LOAD_VK(vkDestroyBuffer);
    LOAD_VK(vkGetBufferMemoryRequirements);
    LOAD_VK(vkAllocateMemory);
    LOAD_VK(vkFreeMemory);
    LOAD_VK(vkBindBufferMemory);
    LOAD_VK(vkMapMemory);
    LOAD_VK(vkUnmapMemory);
    LOAD_VK(vkCreateCommandPool);
    LOAD_VK(vkDestroyCommandPool);
    LOAD_VK(vkAllocateCommandBuffers);
    LOAD_VK(vkResetCommandBuffer);
    LOAD_VK(vkBeginCommandBuffer);
    LOAD_VK(vkEndCommandBuffer);
    LOAD_VK(vkCmdPipelineBarrier);
    LOAD_VK(vkCmdCopyBufferToImage);
    LOAD_VK(vkCreateFence);
    LOAD_VK(vkDestroyFence);
    LOAD_VK(vkWaitForFences);
    LOAD_VK(vkResetFences);
    LOAD_VK(vkCreateSemaphore);
    LOAD_VK(vkDestroySemaphore);
    LOAD_VK(vkQueueSubmit);
#undef LOAD_VK

    uint32_t pcnt = 0;
    st->vkEnumeratePhysicalDevices(st->inst, &pcnt, NULL);
    if (pcnt == 0) { st->vkDestroyInstance(st->inst, NULL); FreeLibrary(dll); free(st); return false; }
    VkPhysicalDevice devs[8];
    if (pcnt > 8) pcnt = 8;
    st->vkEnumeratePhysicalDevices(st->inst, &pcnt, devs);
    st->phys = devs[0];

    VkPhysicalDeviceProperties props;
    st->vkGetPhysicalDeviceProperties(st->phys, &props);
    snprintf(gfx->adapter_name, sizeof(gfx->adapter_name), "Vulkan %u.%u (%s)",
             (props.apiVersion >> 22) & 0x3FFu, (props.apiVersion >> 12) & 0x3FFu, props.deviceName);

    uint32_t qcnt = 0;
    st->vkGetPhysicalDeviceQueueFamilyProperties(st->phys, &qcnt, NULL);
    VkQueueFamilyProperties qprops[16];
    if (qcnt > 16) qcnt = 16;
    st->vkGetPhysicalDeviceQueueFamilyProperties(st->phys, &qcnt, qprops);
    st->qfam = 0;
    for (uint32_t i = 0; i < qcnt; ++i) {
        if (qprops[i].queueFlags & 1u) { st->qfam = i; break; }
    }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, st->qfam, 1, &prio };
    const char *dev_exts[] = { "VK_KHR_swapchain" };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL, 1, dev_exts, NULL };
    if (st->vkCreateDevice(st->phys, &dci, NULL, &st->dev) != VK_SUCCESS) {
        st->vkDestroyInstance(st->inst, NULL); FreeLibrary(dll); free(st); return false;
    }
    st->vkGetDeviceQueue(st->dev, st->qfam, 0, &st->queue);

    VkWin32SurfaceCreateInfoKHR wsci = { VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, NULL, 0, GetModuleHandleA(NULL), gfx->hwnd };
    if (st->vkCreateWin32SurfaceKHR(st->inst, &wsci, NULL, &st->surface) != VK_SUCCESS) {
        st->vkDestroyDevice(st->dev, NULL); st->vkDestroyInstance(st->inst, NULL); FreeLibrary(dll); free(st); return false;
    }

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, st->qfam };
    st->vkCreateCommandPool(st->dev, &cpci, NULL, &st->cmd_pool);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, st->cmd_pool, 0, 1 };
    st->vkAllocateCommandBuffers(st->dev, &cbai, &st->cmd_buf);

    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT };
    st->vkCreateFence(st->dev, &fci, NULL, &st->fence);
    VkSemaphoreCreateInfo smci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, NULL, 0 };
    st->vkCreateSemaphore(st->dev, &smci, NULL, &st->sem_acq);
    st->vkCreateSemaphore(st->dev, &smci, NULL, &st->sem_done);

    if (!vk_build_swapchain(st, gfx->width, gfx->height, false)) {
        st->vkDestroySurfaceKHR(st->inst, st->surface, NULL);
        st->vkDestroyDevice(st->dev, NULL);
        st->vkDestroyInstance(st->inst, NULL);
        FreeLibrary(dll);
        free(st);
        return false;
    }

    gfx->backend_data = st;
    return true;
}

static void vk_shutdown(Hm2Gfx *gfx) {
    VulkanState *st = (VulkanState *)gfx->backend_data;
    if (!st) return;
    vk_destroy_swapchain(st);
    for (int i = 1; i < VK_MAX_TEX; ++i) free(st->textures[i].rgba);
    if (st->sem_done) st->vkDestroySemaphore(st->dev, st->sem_done, NULL);
    if (st->sem_acq)  st->vkDestroySemaphore(st->dev, st->sem_acq, NULL);
    if (st->fence)    st->vkDestroyFence(st->dev, st->fence, NULL);
    if (st->cmd_pool) st->vkDestroyCommandPool(st->dev, st->cmd_pool, NULL);
    if (st->surface)  st->vkDestroySurfaceKHR(st->inst, st->surface, NULL);
    if (st->dev)      st->vkDestroyDevice(st->dev, NULL);
    if (st->inst)     st->vkDestroyInstance(st->inst, NULL);
    if (st->dll)      FreeLibrary(st->dll);
    free(st);
    gfx->backend_data = NULL;
}

static void vk_resize(Hm2Gfx *gfx, int w, int h) {
    VulkanState *st = (VulkanState *)gfx->backend_data;
    bool keep_vsync = st->cur_vsync;
    vk_destroy_swapchain(st);
    vk_build_swapchain(st, w, h, keep_vsync);
}

static uint32_t vk_upload_rgba(Hm2Gfx *gfx, int w, int h, const uint8_t *rgba) {
    VulkanState *st = (VulkanState *)gfx->backend_data;
    for (int i = 1; i < VK_MAX_TEX; ++i) {
        if (!st->textures[i].rgba) {
            st->textures[i].w = w;
            st->textures[i].h = h;
            st->textures[i].rgba = (uint8_t *)malloc((size_t)w * h * 4);
            if (!st->textures[i].rgba) return 0;
            memcpy(st->textures[i].rgba, rgba, (size_t)w * h * 4);
            return (uint32_t)i;
        }
    }
    return 0;
}

static bool vk_update_rgba(Hm2Gfx *gfx, uint32_t tex_id, int w, int h, const uint8_t *rgba) {
    VulkanState *st = (VulkanState *)gfx->backend_data;
    if (tex_id == 0 || tex_id >= VK_MAX_TEX) return false;
    SwTex *t = &st->textures[tex_id];
    if (!t->rgba || t->w != w || t->h != h) return false;
    memcpy(t->rgba, rgba, (size_t)w * (size_t)h * 4);
    return true;
}

static void vk_free_tex(Hm2Gfx *gfx, uint32_t tex_id) {
    VulkanState *st = (VulkanState *)gfx->backend_data;
    if (tex_id > 0 && tex_id < VK_MAX_TEX) {
        free(st->textures[tex_id].rgba);
        st->textures[tex_id].rgba = NULL;
    }
}

static void vk_ensure_color_cleared(VulkanState *st) {
    if (st->color_cleared || !st->mapped_bgra) return;
    size_t npx = (size_t)st->ext_w * st->ext_h;
    uint32_t bgra = st->clear_bgra;
    if (bgra == 0xFF000000u) {
        memset(st->mapped_bgra, 0, npx * 4);
    } else {
        for (size_t i = 0; i < npx; ++i) st->mapped_bgra[i] = bgra;
    }
    st->color_cleared = true;
}

static void vk_ensure_zbuf_cleared(VulkanState *st) {
    if (st->zbuf_cleared || !st->zbuf) return;
    size_t npx = (size_t)st->ext_w * st->ext_h;
    for (size_t i = 0; i < npx; ++i) st->zbuf[i] = 1.0f;
    st->zbuf_cleared = true;
}

static void vk_begin_frame(Hm2Gfx *gfx, float r, float g, float b) {
    VulkanState *st = (VulkanState *)gfx->backend_data;
    if (!st->mapped_bgra || !st->zbuf) return;
    st->vkWaitForFences(st->dev, 1, &st->fence, 1, UINT64_MAX);

    uint32_t cr = (uint32_t)(r * 255.0f) & 0xFFu;
    uint32_t cg = (uint32_t)(g * 255.0f) & 0xFFu;
    uint32_t cb = (uint32_t)(b * 255.0f) & 0xFFu;
    st->clear_bgra    = 0xFF000000u | (cr << 16) | (cg << 8) | cb;
    st->color_cleared = false;
    st->zbuf_cleared  = false;
}

static void vk_draw_line_2d(VulkanState *st, int x0, int y0, int x1, int y1, uint32_t bgra) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    int w = (int)st->ext_w, h = (int)st->ext_h;
    for (int steps = 0; steps < 4096; ++steps) {
        if ((unsigned)x0 < (unsigned)w && (unsigned)y0 < (unsigned)h) {
            st->mapped_bgra[(size_t)y0 * w + x0] = bgra;
        }
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void vk_draw_mesh(Hm2Gfx *gfx, const Hm2Mesh *mesh, const Hm2Mat4 *mvp,
                         uint32_t tex_id, bool wireframe, uint32_t tint_rgba) {
    VulkanState *st = (VulkanState *)gfx->backend_data;
    if (!st->mapped_bgra) return;
    vk_ensure_color_cleared(st);
    vk_ensure_zbuf_cleared(st);
    int W = (int)st->ext_w, H = (int)st->ext_h;
    const SwTex *tex = (tex_id > 0 && tex_id < VK_MAX_TEX && st->textures[tex_id].rgba)
                       ? &st->textures[tex_id] : &st->textures[gfx->white_tex];

    uint32_t tr = tint_rgba & 0xFFu, tg = (tint_rgba >> 8) & 0xFFu, tb = (tint_rgba >> 16) & 0xFFu;

    if (mesh->is_lines || wireframe) {
        uint32_t wire_col = 0xFF000000u | (tr << 16) | (tg << 8) | tb;
        uint32_t step = mesh->is_lines ? 2u : 3u;
        for (uint32_t i = 0; i + (step - 1) < mesh->index_count; i += step) {
            int sx[3], sy[3];
            bool ok = true;
            for (uint32_t k = 0; k < step; ++k) {
                const Hm2Vertex *v = &mesh->vertices[mesh->indices[i + k]];
                float cx = mvp->m[0]*v->px + mvp->m[4]*v->py + mvp->m[8]*v->pz  + mvp->m[12];
                float cy = mvp->m[1]*v->px + mvp->m[5]*v->py + mvp->m[9]*v->pz  + mvp->m[13];
                float cw = mvp->m[3]*v->px + mvp->m[7]*v->py + mvp->m[11]*v->pz + mvp->m[15];
                if (cw <= 0.05f) { ok = false; break; }
                float invw = 1.0f / cw;
                sx[k] = (int)((cx * invw * 0.5f + 0.5f) * (float)W);
                sy[k] = (int)((0.5f - cy * invw * 0.5f) * (float)H);
            }
            if (!ok) continue;
            vk_draw_line_2d(st, sx[0], sy[0], sx[1], sy[1], wire_col);
            if (step == 3) {
                vk_draw_line_2d(st, sx[1], sy[1], sx[2], sy[2], wire_col);
                vk_draw_line_2d(st, sx[2], sy[2], sx[0], sy[0], wire_col);
            }
        }
        return;
    }

    for (uint32_t i = 0; i + 2 < mesh->index_count; i += 3) {
        const Hm2Vertex *v0 = &mesh->vertices[mesh->indices[i + 0]];
        const Hm2Vertex *v1 = &mesh->vertices[mesh->indices[i + 1]];
        const Hm2Vertex *v2 = &mesh->vertices[mesh->indices[i + 2]];

        const Hm2Vertex *vs[3] = { v0, v1, v2 };
        float px[3], py[3], pz[3], invw[3];
        bool clip = false;
        for (int k = 0; k < 3; ++k) {
            float cx = mvp->m[0]*vs[k]->px + mvp->m[4]*vs[k]->py + mvp->m[8]*vs[k]->pz  + mvp->m[12];
            float cy = mvp->m[1]*vs[k]->px + mvp->m[5]*vs[k]->py + mvp->m[9]*vs[k]->pz  + mvp->m[13];
            float cz = mvp->m[2]*vs[k]->px + mvp->m[6]*vs[k]->py + mvp->m[10]*vs[k]->pz + mvp->m[14];
            float cw = mvp->m[3]*vs[k]->px + mvp->m[7]*vs[k]->py + mvp->m[11]*vs[k]->pz + mvp->m[15];
            if (cw <= 0.05f) { clip = true; break; }
            invw[k] = 1.0f / cw;
            px[k] = (cx * invw[k] * 0.5f + 0.5f) * (float)W;
            py[k] = (0.5f - cy * invw[k] * 0.5f) * (float)H;
            pz[k] = 0.5f * (cz * invw[k] + 1.0f);
        }
        if (clip) continue;

        float area = (px[1] - px[0]) * (py[2] - py[0]) - (py[1] - py[0]) * (px[2] - px[0]);
        if (fabsf(area) < 0.5f) continue;
        float inv_area = 1.0f / area;

        int minx = (int)fminf(fminf(px[0], px[1]), px[2]);
        int maxx = (int)fmaxf(fmaxf(px[0], px[1]), px[2]);
        int miny = (int)fminf(fminf(py[0], py[1]), py[2]);
        int maxy = (int)fmaxf(fmaxf(py[0], py[1]), py[2]);
        if (minx < 0) minx = 0;
        if (miny < 0) miny = 0;
        if (maxx >= W) maxx = W - 1;
        if (maxy >= H) maxy = H - 1;
        if (minx > maxx || miny > maxy) continue;

        float ndotl = v0->nx * 0.45f + v0->ny * 0.75f + v0->nz * 0.48f;
        uint32_t shade256 = (uint32_t)((0.58f + 0.42f * (ndotl > 0.0f ? ndotl : -ndotl * 0.35f)) * 256.0f);
        uint32_t sr = (tr * shade256) >> 8, sg = (tg * shade256) >> 8, sb = (tb * shade256) >> 8;

        int tw = tex ? tex->w : 1, th = tex ? tex->h : 1;
        const uint8_t *tdata = tex ? tex->rgba : NULL;

        for (int y = miny; y <= maxy; ++y) {
            float fy = (float)y + 0.5f;
            for (int x = minx; x <= maxx; ++x) {
                float fx = (float)x + 0.5f;
                float w0 = ((px[1] - fx) * (py[2] - fy) - (py[1] - fy) * (px[2] - fx)) * inv_area;
                float w1 = ((px[2] - fx) * (py[0] - fy) - (py[2] - fy) * (px[0] - fx)) * inv_area;
                float w2 = 1.0f - w0 - w1;
                if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;

                float z = w0 * pz[0] + w1 * pz[1] + w2 * pz[2];
                size_t idx = (size_t)y * W + x;
                if (z < 0.0f || z >= st->zbuf[idx]) continue;
                st->zbuf[idx] = z;

                uint32_t r = sr, g = sg, b = sb;
                if (tdata) {
                    float u = w0 * v0->u + w1 * v1->u + w2 * v2->u;
                    float v = w0 * v0->v + w1 * v1->v + w2 * v2->v;
                    int tx = ((int)(u * (float)tw) % tw + tw) % tw;
                    int ty = ((int)(v * (float)th) % th + th) % th;
                    const uint8_t *tp = tdata + ((size_t)ty * tw + tx) * 4;
                    r = (r * tp[0]) >> 8;
                    g = (g * tp[1]) >> 8;
                    b = (b * tp[2]) >> 8;
                }
                st->mapped_bgra[idx] = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
        }
    }
}

static void vk_draw_quad(Hm2Gfx *gfx, const Hm2Quad2D *q) {
    VulkanState *st = (VulkanState *)gfx->backend_data;
    if (!st->mapped_bgra) return;
    int W = (int)st->ext_w, H = (int)st->ext_h;
    float sx = (float)W / (float)gfx->width;
    float sy = (float)H / (float)gfx->height;

    int x0 = (int)(q->x * sx), y0 = (int)(q->y * sy);
    int x1 = (int)((q->x + q->w) * sx), y1 = (int)((q->y + q->h) * sy);
    if (x1 <= x0 || y1 <= y0) return;

    int cx0 = x0 < 0 ? 0 : x0, cy0 = y0 < 0 ? 0 : y0;
    int cx1 = x1 > W ? W : x1, cy1 = y1 > H ? H : y1;

    const SwTex *tex = (q->tex_id > 0 && q->tex_id < VK_MAX_TEX && st->textures[q->tex_id].rgba)
                       ? &st->textures[q->tex_id] : &st->textures[gfx->white_tex];
    uint32_t qr = q->color_rgba & 0xFFu;
    uint32_t qg = (q->color_rgba >> 8) & 0xFFu;
    uint32_t qb = (q->color_rgba >> 16) & 0xFFu;
    uint32_t qa = (q->color_rgba >> 24) & 0xFFu;

    /* Fullscreen opaque 1:1 flipped/unflipped SIMD fast-path (eliminates per-pixel float & div!) */
    bool covers_all = (cx0 == 0 && cy0 == 0 && cx1 == W && cy1 == H);
    if (!covers_all) {
        vk_ensure_color_cleared(st);
    }

    if (tex && tex->rgba && q->color_rgba == 0xFFFFFFFFu && q->u0 == 0.0f && q->u1 == 1.0f &&
        ((q->v0 == 1.0f && q->v1 == 0.0f) || (q->v0 == 0.0f && q->v1 == 1.0f))) {
        bool flipped = (q->v0 > q->v1);
        if (covers_all && tex->w == W && tex->h == H) {
#ifdef __SSSE3__
            const __m128i shuf = _mm_setr_epi8(2,1,0,3, 6,5,4,7, 10,9,8,11, 14,13,12,15);
            const __m128i alpha_ff = _mm_set1_epi32((int)0xFF000000u);
#endif
            for (int y = 0; y < H; ++y) {
                int sy_src = flipped ? (H - 1 - y) : y;
                const uint32_t *src = (const uint32_t *)(tex->rgba + (size_t)sy_src * (size_t)W * 4);
                uint32_t *dst = st->mapped_bgra + (size_t)y * (size_t)W;
                int x = 0;
#ifdef __SSSE3__
                for (; x + 4 <= W; x += 4) {
                    __m128i px = _mm_loadu_si128((const __m128i *)(src + x));
                    px = _mm_or_si128(_mm_shuffle_epi8(px, shuf), alpha_ff);
                    _mm_storeu_si128((__m128i *)(dst + x), px);
                }
#endif
                for (; x < W; ++x) {
                    uint32_t p = src[x];
                    dst[x] = 0xFF000000u | ((p & 0x000000FFu) << 16) | (p & 0x0000FF00u) | ((p >> 16) & 0x000000FFu);
                }
            }
            st->color_cleared = true;
            return;
        }
        /* Scaled opaque blit fast-path using 16.16 fixed-point stepping */
        int dw = x1 - x0, dh = y1 - y0;
        uint32_t u_step = (uint32_t)(((uint64_t)tex->w << 16) / (uint64_t)dw);
        for (int y = cy0; y < cy1; ++y) {
            int sy_src = (int)(((int64_t)(y - y0) * tex->h) / dh);
            if (flipped) sy_src = (tex->h - 1) - sy_src;
            if (sy_src < 0) sy_src = 0;
            if (sy_src >= tex->h) sy_src = tex->h - 1;
            const uint32_t *src = (const uint32_t *)(tex->rgba + (size_t)sy_src * (size_t)tex->w * 4);
            uint32_t *dst = st->mapped_bgra + (size_t)y * (size_t)W;
            uint32_t u_acc = (uint32_t)(cx0 - x0) * u_step;
            for (int x = cx0; x < cx1; ++x) {
                int tx = (int)(u_acc >> 16);
                if (tx >= tex->w) tx = tex->w - 1;
                uint32_t p = src[tx];
                dst[x] = 0xFF000000u | ((p & 0x000000FFu) << 16) | (p & 0x0000FF00u) | ((p >> 16) & 0x000000FFu);
                u_acc += u_step;
            }
        }
        if (covers_all) st->color_cleared = true;
        return;
    }

    vk_ensure_color_cleared(st);

    float inv_w = 1.0f / (float)(x1 - x0);
    float inv_h = 1.0f / (float)(y1 - y0);

    for (int y = cy0; y < cy1; ++y) {
        float v = q->v0 + (q->v1 - q->v0) * ((float)(y - y0) * inv_h);
        int ty = tex ? (int)(v * (float)tex->h) : 0;
        if (tex) { if (ty < 0) ty = 0; if (ty >= tex->h) ty = tex->h - 1; }
        for (int x = cx0; x < cx1; ++x) {
            uint32_t tr = 255, tg = 255, tb = 255, ta = 255;
            if (tex && tex->rgba) {
                float u = q->u0 + (q->u1 - q->u0) * ((float)(x - x0) * inv_w);
                int tx = (int)(u * (float)tex->w);
                if (tx < 0) tx = 0;
                if (tx >= tex->w) tx = tex->w - 1;
                const uint8_t *tp = tex->rgba + ((size_t)ty * tex->w + tx) * 4;
                tr = tp[0]; tg = tp[1]; tb = tp[2]; ta = tp[3];
            }
            uint32_t a = (qa * ta) / 255u;
            if (a == 0) continue;
            uint32_t sr = (qr * tr) / 255u;
            uint32_t sg = (qg * tg) / 255u;
            uint32_t sb = (qb * tb) / 255u;
            uint32_t *dst = &st->mapped_bgra[(size_t)y * W + x];
            if (a >= 254) {
                *dst = 0xFF000000u | (sr << 16) | (sg << 8) | sb;
            } else {
                uint32_t d = *dst;
                uint32_t dr = (d >> 16) & 0xFFu, dg = (d >> 8) & 0xFFu, db = d & 0xFFu;
                uint32_t ia = 255u - a;
                uint32_t nr = (sr * a + dr * ia) / 255u;
                uint32_t ng = (sg * a + dg * ia) / 255u;
                uint32_t nb = (sb * a + db * ia) / 255u;
                *dst = 0xFF000000u | (nr << 16) | (ng << 8) | nb;
            }
        }
    }
}

static void vk_end_frame(Hm2Gfx *gfx, bool vsync) {
    VulkanState *st = (VulkanState *)gfx->backend_data;
    if (!st->swap) return;
    if (st->cur_vsync != vsync) {
        vk_destroy_swapchain(st);
        if (!vk_build_swapchain(st, gfx->width, gfx->height, vsync)) return;
        return;
    }
    vk_ensure_color_cleared(st);

    uint32_t img_idx = 0;
    VkResult acq_res = st->vkAcquireNextImageKHR(st->dev, st->swap, UINT64_MAX, st->sem_acq, 0, &img_idx);
    if (acq_res == VK_ERROR_OUT_OF_DATE_KHR) {
        vk_destroy_swapchain(st);
        vk_build_swapchain(st, gfx->width, gfx->height, vsync);
        return;
    }
    if (acq_res != VK_SUCCESS && acq_res != VK_SUBOPTIMAL_KHR) return;

    st->vkResetFences(st->dev, 1, &st->fence);
    st->vkResetCommandBuffer(st->cmd_buf, 0);

    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    st->vkBeginCommandBuffer(st->cmd_buf, &bi);

    VkImageMemoryBarrier to_dst = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL,
        0, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        0xFFFFFFFFu, 0xFFFFFFFFu, st->images[img_idx],
        { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };
    st->vkCmdPipelineBarrier(st->cmd_buf, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, NULL, 0, NULL, 1, &to_dst);

    VkBufferImageCopy region = {
        0, 0, 0,
        { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        { 0, 0, 0 },
        { st->ext_w, st->ext_h, 1 }
    };
    st->vkCmdCopyBufferToImage(st->cmd_buf, st->staging_buf, st->images[img_idx],
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    VkImageMemoryBarrier to_pres = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL,
        VK_ACCESS_TRANSFER_WRITE_BIT, 0,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        0xFFFFFFFFu, 0xFFFFFFFFu, st->images[img_idx],
        { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };
    st->vkCmdPipelineBarrier(st->cmd_buf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                             0, 0, NULL, 0, NULL, 1, &to_pres);

    st->vkEndCommandBuffer(st->cmd_buf);

    VkFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 1, &st->sem_acq, &wait_stage, 1, &st->cmd_buf, 1, &st->sem_done };
    st->vkQueueSubmit(st->queue, 1, &si, st->fence);

    VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &st->sem_done, 1, &st->swap, &img_idx, NULL };
    VkResult pres_res = st->vkQueuePresentKHR(st->queue, &pi);
    if (pres_res == VK_ERROR_OUT_OF_DATE_KHR || pres_res == VK_SUBOPTIMAL_KHR) {
        vk_destroy_swapchain(st);
        vk_build_swapchain(st, gfx->width, gfx->height, vsync);
    }
}

bool hm2_backend_vulkan_setup(Hm2Gfx *gfx) {
    gfx->ops.init        = vk_init;
    gfx->ops.shutdown    = vk_shutdown;
    gfx->ops.resize      = vk_resize;
    gfx->ops.upload_rgba = vk_upload_rgba;
    gfx->ops.update_rgba = vk_update_rgba;
    gfx->ops.free_tex    = vk_free_tex;
    gfx->ops.begin_frame = vk_begin_frame;
    gfx->ops.draw_mesh   = vk_draw_mesh;
    gfx->ops.draw_quad   = vk_draw_quad;
    gfx->ops.end_frame   = vk_end_frame;
    return true;
}
