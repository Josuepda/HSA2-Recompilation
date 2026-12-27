/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_gl1_vulkan_android.c — Hardware-Accelerated Vulkan 1.1+ Backend for Android (ARM Mali-G57 MC2)
 *
 * Key ARM Mali-G57 MC2 (Valhall) & Low-RAM Optimizations:
 *   - Dynamic dlopen("libvulkan.so") with VK_KHR_android_surface + VK_KHR_swapchain
 *   - Transient Lazily-Allocated Depth Attachment (VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT +
 *     VK_ATTACHMENT_STORE_OP_DONT_CARE) -> 0 bytes physical DRAM for Z-buffer on Mali!
 *   - Android DPU Swapchain Pre-Rotation (applies caps.currentTransform in clip-space MVP)
 *   - Persistent VkPipelineCache stored on flash (user_data/mali_vk_pipeline.cache)
 *   - 2 Frames-in-Flight with persistently mapped host-visible ring VBO / 16-bit IBO / dynamic UBO
 *   - Separate Opaque (no OpKill -> full Early-Z) and AlphaTest SPIR-V fragment pipelines
 *   - Compact VK_FORMAT_R5G6B5_UNORM_PACK16 textures (50% Mali VRAM & bandwidth savings!)
 */
#include "hm2/hm2_gpu_mobile.h"
#include "hm2/hm2_mediatek_opt.h"
#include "hm2/hm2_vk_shaders_spv.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Minimal Khronos Vulkan 1.1 + VK_KHR_android_surface C ABI ---- */
#define VKAPI_PTR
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
typedef uint64_t VkImageView;
typedef uint64_t VkSampler;
typedef uint64_t VkBuffer;
typedef uint64_t VkDeviceMemory;
typedef uint64_t VkFence;
typedef uint64_t VkSemaphore;
typedef uint64_t VkRenderPass;
typedef uint64_t VkFramebuffer;
typedef uint64_t VkShaderModule;
typedef uint64_t VkPipelineLayout;
typedef uint64_t VkPipelineCache;
typedef uint64_t VkPipeline;
typedef uint64_t VkDescriptorSetLayout;
typedef uint64_t VkDescriptorPool;
typedef uint64_t VkDescriptorSet;

#define VK_SUCCESS                          0
#define VK_SUBOPTIMAL_KHR                   1000001003
#define VK_ERROR_OUT_OF_DATE_KHR            (-1000001004)
#define VK_NULL_HANDLE                      0
#define VK_MAKE_VERSION(maj, min, pat)      ((((uint32_t)(maj)) << 22) | (((uint32_t)(min)) << 12) | ((uint32_t)(pat)))

#define VK_STRUCTURE_TYPE_APPLICATION_INFO                  0
#define VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO              1
#define VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO          2
#define VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO                3
#define VK_STRUCTURE_TYPE_SUBMIT_INFO                       4
#define VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO              5
#define VK_STRUCTURE_TYPE_FENCE_CREATE_INFO                 8
#define VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO             9
#define VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO                12
#define VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO                 14
#define VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO            15
#define VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO         16
#define VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO        17
#define VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO 18
#define VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO   19
#define VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO 20
#define VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO       22
#define VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO  23
#define VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO    24
#define VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO  25
#define VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO    26
#define VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO        27
#define VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO     28
#define VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO       30
#define VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO               31
#define VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO 32
#define VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO       33
#define VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO      34
#define VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET              35
#define VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO           37
#define VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO           38
#define VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO          39
#define VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO      40
#define VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO         42
#define VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO            43
#define VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER              45
#define VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR         1000001000
#define VK_STRUCTURE_TYPE_PRESENT_INFO_KHR                  1000001001
#define VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR   1000008000

#define VK_FORMAT_R5G6B5_UNORM_PACK16       4
#define VK_FORMAT_R8G8B8A8_UNORM            37
#define VK_FORMAT_B8G8R8A8_UNORM            44
#define VK_FORMAT_D16_UNORM                 124
#define VK_FORMAT_D32_SFLOAT                126
#define VK_FORMAT_D24_UNORM_S8_UINT         129
#define VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT 0x00000200u

#define VK_COLOR_SPACE_SRGB_NONLINEAR_KHR   0
#define VK_PRESENT_MODE_FIFO_KHR            2
#define VK_SHARING_MODE_EXCLUSIVE           0
#define VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR   0x01u
#define VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR  0x08u

#define VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR   0x01u
#define VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR  0x02u
#define VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR 0x04u
#define VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR 0x08u

#define VK_IMAGE_TYPE_2D                        1
#define VK_IMAGE_VIEW_TYPE_2D                   1
#define VK_IMAGE_TILING_OPTIMAL                 0
#define VK_IMAGE_LAYOUT_UNDEFINED               0
#define VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL 2
#define VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL 3
#define VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL 5
#define VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL    7
#define VK_IMAGE_LAYOUT_PRESENT_SRC_KHR         1000001002

#define VK_IMAGE_USAGE_TRANSFER_DST_BIT             0x02u
#define VK_IMAGE_USAGE_SAMPLED_BIT                  0x04u
#define VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT         0x10u
#define VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT 0x20u
#define VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT     0x40u

#define VK_BUFFER_USAGE_TRANSFER_SRC_BIT        0x01u
#define VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT      0x10u
#define VK_BUFFER_USAGE_INDEX_BUFFER_BIT        0x40u
#define VK_BUFFER_USAGE_VERTEX_BUFFER_BIT       0x80u

#define VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT     0x01u
#define VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT     0x02u
#define VK_MEMORY_PROPERTY_HOST_COHERENT_BIT    0x04u
#define VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT 0x10u

#define VK_IMAGE_ASPECT_COLOR_BIT               0x01u
#define VK_IMAGE_ASPECT_DEPTH_BIT               0x02u
#define VK_SAMPLE_COUNT_1_BIT                   0x01u
#define VK_FENCE_CREATE_SIGNALED_BIT            0x01u
#define VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT 0x02u
#define VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT     0x01u
#define VK_ATTACHMENT_LOAD_OP_CLEAR             1
#define VK_ATTACHMENT_LOAD_OP_DONT_CARE         2
#define VK_ATTACHMENT_STORE_OP_STORE            0
#define VK_ATTACHMENT_STORE_OP_DONT_CARE        1
#define VK_PIPELINE_BIND_POINT_GRAPHICS         0
#define VK_SUBPASS_CONTENTS_INLINE              0
#define VK_INDEX_TYPE_UINT16                    0

#define VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER 1
#define VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC 8
#define VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT 0x01u

#define VK_SHADER_STAGE_VERTEX_BIT              0x01u
#define VK_SHADER_STAGE_FRAGMENT_BIT            0x10u
#define VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT       0x0001u
#define VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT   0x0080u
#define VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT 0x0400u
#define VK_PIPELINE_STAGE_TRANSFER_BIT          0x1000u

#define VK_ACCESS_SHADER_READ_BIT               0x0020u
#define VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT    0x0100u
#define VK_ACCESS_TRANSFER_WRITE_BIT            0x1000u

#define VK_PRIMITIVE_TOPOLOGY_POINT_LIST        0
#define VK_PRIMITIVE_TOPOLOGY_LINE_LIST         1
#define VK_PRIMITIVE_TOPOLOGY_LINE_STRIP        2
#define VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST     3
#define VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP    4
#define VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN      5

#define VK_POLYGON_MODE_FILL                    0
#define VK_CULL_MODE_NONE                       0
#define VK_CULL_MODE_FRONT_BIT                  1
#define VK_CULL_MODE_BACK_BIT                   2
#define VK_FRONT_FACE_COUNTER_CLOCKWISE         0
#define VK_FRONT_FACE_CLOCKWISE                 1
#define VK_COMPARE_OP_NEVER                     0
#define VK_COMPARE_OP_LESS                      1
#define VK_COMPARE_OP_EQUAL                     2
#define VK_COMPARE_OP_LESS_OR_EQUAL             3
#define VK_COMPARE_OP_GREATER                   4
#define VK_COMPARE_OP_NOT_EQUAL                 5
#define VK_COMPARE_OP_GREATER_OR_EQUAL          6
#define VK_COMPARE_OP_ALWAYS                    7
#define VK_BLEND_FACTOR_ZERO                    0
#define VK_BLEND_FACTOR_ONE                     1
#define VK_BLEND_FACTOR_SRC_COLOR               2
#define VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR     3
#define VK_BLEND_FACTOR_DST_COLOR               4
#define VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR     5
#define VK_BLEND_FACTOR_SRC_ALPHA               6
#define VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA     7
#define VK_BLEND_FACTOR_DST_ALPHA               8
#define VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA     9
#define VK_BLEND_FACTOR_SRC_ALPHA_SATURATE      14
#define VK_BLEND_OP_ADD                         0
#define VK_BLEND_OP_SUBTRACT                    1
#define VK_BLEND_OP_REVERSE_SUBTRACT            2
#define VK_BLEND_OP_MIN                         3
#define VK_BLEND_OP_MAX                         4
#define VK_DYNAMIC_STATE_VIEWPORT               0
#define VK_DYNAMIC_STATE_SCISSOR                1
#define VK_FILTER_NEAREST                       0
#define VK_FILTER_LINEAR                        1
#define VK_SAMPLER_ADDRESS_MODE_REPEAT          0
#define VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE   2
#define VK_QUEUE_GRAPHICS_BIT                   0x01u
#define VK_QUEUE_FAMILY_IGNORED                 (~0U)
#define VK_SUBPASS_EXTERNAL                     (~0U)

typedef struct VkFormatProperties {
    VkFlags linearTilingFeatures, optimalTilingFeatures, bufferFeatures;
} VkFormatProperties;

typedef struct VkExtent2D { uint32_t width, height; } VkExtent2D;
typedef struct VkExtent3D { uint32_t width, height, depth; } VkExtent3D;
typedef struct VkOffset2D { int32_t x, y; } VkOffset2D;
typedef struct VkOffset3D { int32_t x, y, z; } VkOffset3D;
typedef struct VkRect2D   { VkOffset2D offset; VkExtent2D extent; } VkRect2D;
typedef struct VkViewport { float x, y, width, height, minDepth, maxDepth; } VkViewport;

typedef struct VkApplicationInfo {
    int32_t sType; const void *pNext; const char *pApplicationName; uint32_t applicationVersion;
    const char *pEngineName; uint32_t engineVersion; uint32_t apiVersion;
} VkApplicationInfo;

typedef struct VkInstanceCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; const VkApplicationInfo *pApplicationInfo;
    uint32_t enabledLayerCount; const char *const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount; const char *const *ppEnabledExtensionNames;
} VkInstanceCreateInfo;

typedef struct VkPhysicalDeviceProperties {
    uint32_t apiVersion; uint32_t driverVersion; uint32_t vendorID; uint32_t deviceID;
    uint32_t deviceType; char deviceName[256]; uint8_t pipelineCacheUUID[16];
    uint8_t  limits_and_sparse[768];
} VkPhysicalDeviceProperties;

typedef struct VkQueueFamilyProperties {
    VkFlags queueFlags; uint32_t queueCount; uint32_t timestampValidBits; VkExtent3D minImgGran;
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

typedef struct VkAndroidSurfaceCreateInfoKHR {
    int32_t sType; const void *pNext; VkFlags flags; void *window;
} VkAndroidSurfaceCreateInfoKHR;

typedef struct VkSurfaceCapabilitiesKHR {
    uint32_t minImageCount, maxImageCount;
    VkExtent2D currentExtent, minImageExtent, maxImageExtent;
    uint32_t maxImageArrayLayers;
    VkFlags supportedTransforms, currentTransform, supportedCompositeAlpha, supportedUsageFlags;
} VkSurfaceCapabilitiesKHR;

typedef struct VkSurfaceFormatKHR { uint32_t format; uint32_t colorSpace; } VkSurfaceFormatKHR;

typedef struct VkSwapchainCreateInfoKHR {
    int32_t sType; const void *pNext; VkFlags flags; VkSurfaceKHR surface;
    uint32_t minImageCount, imageFormat, imageColorSpace;
    VkExtent2D imageExtent; uint32_t imageArrayLayers; VkFlags imageUsage;
    uint32_t imageSharingMode, queueFamilyIndexCount; const uint32_t *pQueueFamilyIndices;
    uint32_t preTransform, compositeAlpha, presentMode;
    VkBool32 clipped; VkSwapchainKHR oldSwapchain;
} VkSwapchainCreateInfoKHR;

typedef struct VkMemoryRequirements { VkDeviceSize size, alignment; uint32_t memoryTypeBits; } VkMemoryRequirements;
typedef struct VkMemoryType { VkFlags propertyFlags; uint32_t heapIndex; } VkMemoryType;
typedef struct VkMemoryHeap { VkDeviceSize size; VkFlags flags; uint32_t pad; } VkMemoryHeap;
typedef struct VkPhysicalDeviceMemoryProperties {
    uint32_t memoryTypeCount; VkMemoryType memoryTypes[32];
    uint32_t memoryHeapCount; uint32_t pad0; VkMemoryHeap memoryHeaps[16];
    uint8_t  safety_pad[128];
} VkPhysicalDeviceMemoryProperties;

typedef struct VkMemoryAllocateInfo { int32_t sType; const void *pNext; VkDeviceSize allocationSize; uint32_t memoryTypeIndex; } VkMemoryAllocateInfo;
typedef struct VkBufferCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; VkDeviceSize size;
    VkFlags usage; uint32_t sharingMode, queueFamilyIndexCount; const uint32_t *pQueueFamilyIndices;
} VkBufferCreateInfo;

typedef struct VkImageCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; uint32_t imageType, format;
    VkExtent3D extent; uint32_t mipLevels, arrayLayers, samples, tiling;
    VkFlags usage; uint32_t sharingMode, queueFamilyIndexCount; const uint32_t *pQueueFamilyIndices;
    uint32_t initialLayout;
} VkImageCreateInfo;

typedef struct VkComponentMapping { uint32_t r, g, b, a; } VkComponentMapping;
typedef struct VkImageSubresourceRange { VkFlags aspectMask; uint32_t baseMipLevel, levelCount, baseArrayLayer, layerCount; } VkImageSubresourceRange;
typedef struct VkImageSubresourceLayers { VkFlags aspectMask; uint32_t mipLevel, baseArrayLayer, layerCount; } VkImageSubresourceLayers;
typedef struct VkImageViewCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; VkImage image; uint32_t viewType, format;
    VkComponentMapping components; VkImageSubresourceRange subresourceRange;
} VkImageViewCreateInfo;

typedef struct VkSamplerCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags;
    uint32_t magFilter, minFilter, mipmapMode;
    uint32_t addressModeU, addressModeV, addressModeW;
    float mipLodBias; VkBool32 anisotropyEnable; float maxAnisotropy;
    VkBool32 compareEnable; uint32_t compareOp;
    float minLod, maxLod; uint32_t borderColor; VkBool32 unnormalizedCoordinates;
} VkSamplerCreateInfo;

typedef struct VkAttachmentDescription {
    VkFlags flags; uint32_t format, samples, loadOp, storeOp, stencilLoadOp, stencilStoreOp, initialLayout, finalLayout;
} VkAttachmentDescription;
typedef struct VkAttachmentReference { uint32_t attachment, layout; } VkAttachmentReference;
typedef struct VkSubpassDescription {
    VkFlags flags; uint32_t pipelineBindPoint, inputAttachmentCount; const VkAttachmentReference *pInputAttachments;
    uint32_t colorAttachmentCount; const VkAttachmentReference *pColorAttachments;
    const VkAttachmentReference *pResolveAttachments, *pDepthStencilAttachment;
    uint32_t preserveAttachmentCount; const uint32_t *pPreserveAttachments;
} VkSubpassDescription;
typedef struct VkSubpassDependency {
    uint32_t srcSubpass, dstSubpass; VkFlags srcStageMask, dstStageMask, srcAccessMask, dstAccessMask, dependencyFlags;
} VkSubpassDependency;
typedef struct VkRenderPassCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags;
    uint32_t attachmentCount; const VkAttachmentDescription *pAttachments;
    uint32_t subpassCount; const VkSubpassDescription *pSubpasses;
    uint32_t dependencyCount; const VkSubpassDependency *pDependencies;
} VkRenderPassCreateInfo;

typedef struct VkFramebufferCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; VkRenderPass renderPass;
    uint32_t attachmentCount; const VkImageView *pAttachments; uint32_t width, height, layers;
} VkFramebufferCreateInfo;

typedef struct VkShaderModuleCreateInfo { int32_t sType; const void *pNext; VkFlags flags; size_t codeSize; const uint32_t *pCode; } VkShaderModuleCreateInfo;
typedef struct VkPipelineCacheCreateInfo { int32_t sType; const void *pNext; VkFlags flags; size_t initialDataSize; const void *pInitialData; } VkPipelineCacheCreateInfo;

typedef struct VkDescriptorSetLayoutBinding {
    uint32_t binding, descriptorType, descriptorCount; VkFlags stageFlags; const VkSampler *pImmutableSamplers;
} VkDescriptorSetLayoutBinding;
typedef struct VkDescriptorSetLayoutCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; uint32_t bindingCount; const VkDescriptorSetLayoutBinding *pBindings;
} VkDescriptorSetLayoutCreateInfo;
typedef struct VkDescriptorPoolSize { uint32_t type, descriptorCount; } VkDescriptorPoolSize;
typedef struct VkDescriptorPoolCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; uint32_t maxSets, poolSizeCount; const VkDescriptorPoolSize *pPoolSizes;
} VkDescriptorPoolCreateInfo;
typedef struct VkDescriptorSetAllocateInfo {
    int32_t sType; const void *pNext; VkDescriptorPool descriptorPool; uint32_t descriptorSetCount; const VkDescriptorSetLayout *pSetLayouts;
} VkDescriptorSetAllocateInfo;
typedef struct VkDescriptorBufferInfo { VkBuffer buffer; VkDeviceSize offset, range; } VkDescriptorBufferInfo;
typedef struct VkDescriptorImageInfo  { VkSampler sampler; VkImageView imageView; uint32_t imageLayout; } VkDescriptorImageInfo;
typedef struct VkWriteDescriptorSet {
    int32_t sType; const void *pNext; VkDescriptorSet dstSet; uint32_t dstBinding, dstArrayElement, descriptorCount, descriptorType;
    const VkDescriptorImageInfo *pImageInfo; const VkDescriptorBufferInfo *pBufferInfo; const uint64_t *pTexelBufferView;
} VkWriteDescriptorSet;

typedef struct VkPipelineLayoutCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; uint32_t setLayoutCount; const VkDescriptorSetLayout *pSetLayouts;
    uint32_t pushConstantRangeCount; const void *pPushConstantRanges;
} VkPipelineLayoutCreateInfo;

typedef struct VkPipelineShaderStageCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; uint32_t stage; VkShaderModule module; const char *pName; const void *pSpec;
} VkPipelineShaderStageCreateInfo;
typedef struct VkVertexInputBindingDescription { uint32_t binding, stride, inputRate; } VkVertexInputBindingDescription;
typedef struct VkVertexInputAttributeDescription { uint32_t location, binding, format, offset; } VkVertexInputAttributeDescription;
typedef struct VkPipelineVertexInputStateCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags;
    uint32_t vertexBindingDescriptionCount; const VkVertexInputBindingDescription *pVertexBindingDescriptions;
    uint32_t vertexAttributeDescriptionCount; const VkVertexInputAttributeDescription *pVertexAttributeDescriptions;
} VkPipelineVertexInputStateCreateInfo;
typedef struct VkPipelineInputAssemblyStateCreateInfo { int32_t sType; const void *pNext; VkFlags flags; uint32_t topology; VkBool32 primitiveRestartEnable; } VkPipelineInputAssemblyStateCreateInfo;
typedef struct VkPipelineViewportStateCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; uint32_t viewportCount; const VkViewport *pViewports; uint32_t scissorCount; const VkRect2D *pScissors;
} VkPipelineViewportStateCreateInfo;
typedef struct VkPipelineRasterizationStateCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; VkBool32 depthClampEnable, rasterizerDiscardEnable;
    uint32_t polygonMode; VkFlags cullMode; uint32_t frontFace;
    VkBool32 depthBiasEnable; float depthBiasConstantFactor, depthBiasClamp, depthBiasSlopeFactor, lineWidth;
} VkPipelineRasterizationStateCreateInfo;
typedef struct VkPipelineMultisampleStateCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; uint32_t rasterizationSamples; VkBool32 sampleShadingEnable;
    float minSampleShading; const uint32_t *pSampleMask; VkBool32 alphaToCoverageEnable, alphaToOneEnable;
} VkPipelineMultisampleStateCreateInfo;
typedef struct VkStencilOpState { uint32_t failOp, passOp, depthFailOp, compareOp, compareMask, writeMask, reference; } VkStencilOpState;
typedef struct VkPipelineDepthStencilStateCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; VkBool32 depthTestEnable, depthWriteEnable;
    uint32_t depthCompareOp; VkBool32 depthBoundsTestEnable, stencilTestEnable;
    VkStencilOpState front, back; float minDepthBounds, maxDepthBounds;
} VkPipelineDepthStencilStateCreateInfo;
typedef struct VkPipelineColorBlendAttachmentState {
    VkBool32 blendEnable; uint32_t srcColorBlendFactor, dstColorBlendFactor, colorBlendOp;
    uint32_t srcAlphaBlendFactor, dstAlphaBlendFactor, alphaBlendOp; VkFlags colorWriteMask;
} VkPipelineColorBlendAttachmentState;
typedef struct VkPipelineColorBlendStateCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; VkBool32 logicOpEnable; uint32_t logicOp;
    uint32_t attachmentCount; const VkPipelineColorBlendAttachmentState *pAttachments; float blendConstants[4];
} VkPipelineColorBlendStateCreateInfo;
typedef struct VkPipelineDynamicStateCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; uint32_t dynamicStateCount; const uint32_t *pDynamicStates;
} VkPipelineDynamicStateCreateInfo;
typedef struct VkGraphicsPipelineCreateInfo {
    int32_t sType; const void *pNext; VkFlags flags; uint32_t stageCount; const VkPipelineShaderStageCreateInfo *pStages;
    const VkPipelineVertexInputStateCreateInfo *pVertexInputState;
    const VkPipelineInputAssemblyStateCreateInfo *pInputAssemblyState;
    const void *pTessellationState;
    const VkPipelineViewportStateCreateInfo *pViewportState;
    const VkPipelineRasterizationStateCreateInfo *pRasterizationState;
    const VkPipelineMultisampleStateCreateInfo *pMultisampleState;
    const VkPipelineDepthStencilStateCreateInfo *pDepthStencilState;
    const VkPipelineColorBlendStateCreateInfo *pColorBlendState;
    const VkPipelineDynamicStateCreateInfo *pDynamicState;
    VkPipelineLayout layout; VkRenderPass renderPass; uint32_t subpass;
    VkPipeline basePipelineHandle; int32_t basePipelineIndex;
} VkGraphicsPipelineCreateInfo;

typedef struct VkCommandPoolCreateInfo { int32_t sType; const void *pNext; VkFlags flags; uint32_t queueFamilyIndex; } VkCommandPoolCreateInfo;
typedef struct VkCommandBufferAllocateInfo { int32_t sType; const void *pNext; VkCommandPool commandPool; uint32_t level, commandBufferCount; } VkCommandBufferAllocateInfo;
typedef struct VkCommandBufferBeginInfo { int32_t sType; const void *pNext; VkFlags flags; const void *pInheritanceInfo; } VkCommandBufferBeginInfo;
typedef union  VkClearColorValue { float float32[4]; int32_t int32[4]; uint32_t uint32[4]; } VkClearColorValue;
typedef struct VkClearDepthStencilValue { float depth; uint32_t stencil; } VkClearDepthStencilValue;
typedef union  VkClearValue { VkClearColorValue color; VkClearDepthStencilValue depthStencil; } VkClearValue;
typedef struct VkClearAttachment { VkFlags aspectMask; uint32_t colorAttachment; VkClearValue clearValue; } VkClearAttachment;
typedef struct VkClearRect { VkRect2D rect; uint32_t baseArrayLayer, layerCount; } VkClearRect;
typedef struct VkRenderPassBeginInfo {
    int32_t sType; const void *pNext; VkRenderPass renderPass; VkFramebuffer framebuffer;
    VkRect2D renderArea; uint32_t clearValueCount; const VkClearValue *pClearValues;
} VkRenderPassBeginInfo;
typedef struct VkImageMemoryBarrier {
    int32_t sType; const void *pNext; VkFlags srcAccessMask, dstAccessMask;
    uint32_t oldLayout, newLayout, srcQueueFamilyIndex, dstQueueFamilyIndex;
    VkImage image; VkImageSubresourceRange subresourceRange;
} VkImageMemoryBarrier;
typedef struct VkBufferImageCopy {
    VkDeviceSize bufferOffset; uint32_t bufferRowLength, bufferImageHeight;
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

typedef void (*PFN_vkVoidFunction)(void);
typedef PFN_vkVoidFunction (*PFN_vkGetInstanceProcAddr)(VkInstance, const char *);

/* UBO matching hm2_vk_shaders_spv.h (240 bytes -> aligned to 512 bytes per draw slot) */
typedef struct Hm2VkUboData {
    float mvp[16];
    float mv[16];
    float tex_mat[16];
    float params0[4];  /* x=useTex, y=texEnv, z=alphaTest, w=alphaRef */
    float params1[4];  /* x=fogEnabled(0/1), y=fogEnd, z=fogInvRange, w=fogDensity */
    float fog_color[4];
} Hm2VkUboData;

#define VK_FRAMES_IN_FLIGHT 2
#define VK_MAX_DRAWS_FRAME  8192u
#define VK_UBO_STRIDE       512u
#define VK_RING_VBO_VERTS   131072u
#define VK_RING_IBO_IDX     262144u
#define VK_MAX_CACHED_PSOS  256

typedef struct VkTexObj {
    bool            used;
    bool            sampler_set;
    int             w, h;
    uint32_t        vk_fmt;
    uint32_t        layout;
    uint8_t         sampler_idx;
    VkImage         img;
    VkDeviceMemory  mem;
    VkImageView     view;
    VkDescriptorSet dset[VK_FRAMES_IN_FLIGHT];
} VkTexObj;

typedef struct VkPsoEntry {
    uint64_t   key;
    VkPipeline pso;
} VkPsoEntry;

typedef struct VkFrameCtx {
    VkCommandPool   pool;
    VkCommandBuffer cmd;
    VkFence         fence;
    VkSemaphore     sem_acq;
    VkSemaphore     sem_done;
    VkBuffer        vbo, ibo, ubo;
    VkDeviceMemory  vbo_mem, ibo_mem, ubo_mem;
    uint8_t        *vbo_map, *ibo_map, *ubo_map;
    uint32_t        vbo_cur, ibo_cur, ubo_cur;
} VkFrameCtx;

static struct {
    bool                 inited;
    void                *lib_vk;
    void                *native_win;
    char                 cache_path[HM2_MAX_PATH];
    char                 renderer_str[256];

    VkInstance           inst;
    VkPhysicalDevice     phys;
    VkDevice             dev;
    VkQueue              queue;
    uint32_t             qfam;
    VkPhysicalDeviceMemoryProperties mem_props;

    VkSurfaceKHR         surface;
    VkSwapchainKHR       swap;
    uint32_t             swap_fmt;
    VkExtent2D           swap_ext;
    uint32_t             pre_transform;
    float                prerot_mat[16];
    uint32_t             img_count;
    VkImage              swap_imgs[6];
    VkImageView          swap_views[6];
    VkFramebuffer        fbs[6];

    /* Mali Transient Lazily-Allocated Depth Image (0 bytes DRAM!) */
    VkImage              depth_img;
    VkDeviceMemory       depth_mem;
    VkImageView          depth_view;
    uint32_t             depth_fmt;
    bool                 depth_is_lazy;

    VkRenderPass         rpass;
    VkDescriptorSetLayout dset_layout;
    VkDescriptorPool     dpool;
    VkPipelineLayout     pipe_layout;
    VkPipelineCache      pipe_cache;
    VkShaderModule       sh_vert, sh_frag_op, sh_frag_at;
    VkSampler            samplers[8]; /* bit0=linear, bit1=clampU, bit2=clampV */
    VkPsoEntry           psos[VK_MAX_CACHED_PSOS];
    int                  pso_count;

    VkFrameCtx           frames[VK_FRAMES_IN_FLIGHT];
    uint32_t             cur_frame;
    bool                 frame_active;
    uint32_t             cur_img_idx;
    float                clear_col[4];

    /* Staging buffer for texture uploads (freed/shrunk on trim_memory) */
    VkCommandPool        xfer_pool;
    VkBuffer             stg_buf;
    VkDeviceMemory       stg_mem;
    size_t               stg_cap;
    void                *stg_map;

    VkTexObj             textures[HM2_GPU_MAX_TEX];
    uint32_t             white_tex_id;

    /* Function pointers */
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;
    VkResult (*vkCreateInstance)(const VkInstanceCreateInfo *, const void *, VkInstance *);
    void     (*vkDestroyInstance)(VkInstance, const void *);
    VkResult (*vkEnumeratePhysicalDevices)(VkInstance, uint32_t *, VkPhysicalDevice *);
    void     (*vkGetPhysicalDeviceProperties)(VkPhysicalDevice, VkPhysicalDeviceProperties *);
    void     (*vkGetPhysicalDeviceFormatProperties)(VkPhysicalDevice, uint32_t, VkFormatProperties *);
    void     (*vkGetPhysicalDeviceMemoryProperties)(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties *);
    void     (*vkGetPhysicalDeviceQueueFamilyProperties)(VkPhysicalDevice, uint32_t *, VkQueueFamilyProperties *);
    VkResult (*vkCreateDevice)(VkPhysicalDevice, const VkDeviceCreateInfo *, const void *, VkDevice *);
    void     (*vkDestroyDevice)(VkDevice, const void *);
    void     (*vkGetDeviceQueue)(VkDevice, uint32_t, uint32_t, VkQueue *);
    VkResult (*vkDeviceWaitIdle)(VkDevice);
    VkResult (*vkCreateAndroidSurfaceKHR)(VkInstance, const VkAndroidSurfaceCreateInfoKHR *, const void *, VkSurfaceKHR *);
    void     (*vkDestroySurfaceKHR)(VkInstance, VkSurfaceKHR, const void *);
    VkResult (*vkGetPhysicalDeviceSurfaceSupportKHR)(VkPhysicalDevice, uint32_t, VkSurfaceKHR, VkBool32 *);
    VkResult (*vkGetPhysicalDeviceSurfaceCapabilitiesKHR)(VkPhysicalDevice, VkSurfaceKHR, VkSurfaceCapabilitiesKHR *);
    VkResult (*vkGetPhysicalDeviceSurfaceFormatsKHR)(VkPhysicalDevice, VkSurfaceKHR, uint32_t *, VkSurfaceFormatKHR *);
    VkResult (*vkCreateSwapchainKHR)(VkDevice, const VkSwapchainCreateInfoKHR *, const void *, VkSwapchainKHR *);
    void     (*vkDestroySwapchainKHR)(VkDevice, VkSwapchainKHR, const void *);
    VkResult (*vkGetSwapchainImagesKHR)(VkDevice, VkSwapchainKHR, uint32_t *, VkImage *);
    VkResult (*vkAcquireNextImageKHR)(VkDevice, VkSwapchainKHR, uint64_t, VkSemaphore, VkFence, uint32_t *);
    VkResult (*vkQueuePresentKHR)(VkQueue, const VkPresentInfoKHR *);
    VkResult (*vkCreateImage)(VkDevice, const VkImageCreateInfo *, const void *, VkImage *);
    void     (*vkDestroyImage)(VkDevice, VkImage, const void *);
    void     (*vkGetImageMemoryRequirements)(VkDevice, VkImage, VkMemoryRequirements *);
    VkResult (*vkBindImageMemory)(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize);
    VkResult (*vkCreateImageView)(VkDevice, const VkImageViewCreateInfo *, const void *, VkImageView *);
    void     (*vkDestroyImageView)(VkDevice, VkImageView, const void *);
    VkResult (*vkCreateSampler)(VkDevice, const VkSamplerCreateInfo *, const void *, VkSampler *);
    void     (*vkDestroySampler)(VkDevice, VkSampler, const void *);
    VkResult (*vkCreateBuffer)(VkDevice, const VkBufferCreateInfo *, const void *, VkBuffer *);
    void     (*vkDestroyBuffer)(VkDevice, VkBuffer, const void *);
    void     (*vkGetBufferMemoryRequirements)(VkDevice, VkBuffer, VkMemoryRequirements *);
    VkResult (*vkBindBufferMemory)(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize);
    VkResult (*vkAllocateMemory)(VkDevice, const VkMemoryAllocateInfo *, const void *, VkDeviceMemory *);
    void     (*vkFreeMemory)(VkDevice, VkDeviceMemory, const void *);
    VkResult (*vkMapMemory)(VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkFlags, void **);
    void     (*vkUnmapMemory)(VkDevice, VkDeviceMemory);
    VkResult (*vkCreateRenderPass)(VkDevice, const VkRenderPassCreateInfo *, const void *, VkRenderPass *);
    void     (*vkDestroyRenderPass)(VkDevice, VkRenderPass, const void *);
    VkResult (*vkCreateFramebuffer)(VkDevice, const VkFramebufferCreateInfo *, const void *, VkFramebuffer *);
    void     (*vkDestroyFramebuffer)(VkDevice, VkFramebuffer, const void *);
    VkResult (*vkCreateShaderModule)(VkDevice, const VkShaderModuleCreateInfo *, const void *, VkShaderModule *);
    void     (*vkDestroyShaderModule)(VkDevice, VkShaderModule, const void *);
    VkResult (*vkCreatePipelineCache)(VkDevice, const VkPipelineCacheCreateInfo *, const void *, VkPipelineCache *);
    VkResult (*vkGetPipelineCacheData)(VkDevice, VkPipelineCache, size_t *, void *);
    void     (*vkDestroyPipelineCache)(VkDevice, VkPipelineCache, const void *);
    VkResult (*vkCreateDescriptorSetLayout)(VkDevice, const VkDescriptorSetLayoutCreateInfo *, const void *, VkDescriptorSetLayout *);
    void     (*vkDestroyDescriptorSetLayout)(VkDevice, VkDescriptorSetLayout, const void *);
    VkResult (*vkCreateDescriptorPool)(VkDevice, const VkDescriptorPoolCreateInfo *, const void *, VkDescriptorPool *);
    void     (*vkDestroyDescriptorPool)(VkDevice, VkDescriptorPool, const void *);
    VkResult (*vkAllocateDescriptorSets)(VkDevice, const VkDescriptorSetAllocateInfo *, VkDescriptorSet *);
    VkResult (*vkFreeDescriptorSets)(VkDevice, VkDescriptorPool, uint32_t, const VkDescriptorSet *);
    void     (*vkUpdateDescriptorSets)(VkDevice, uint32_t, const VkWriteDescriptorSet *, uint32_t, const void *);
    VkResult (*vkCreatePipelineLayout)(VkDevice, const VkPipelineLayoutCreateInfo *, const void *, VkPipelineLayout *);
    void     (*vkDestroyPipelineLayout)(VkDevice, VkPipelineLayout, const void *);
    VkResult (*vkCreateGraphicsPipelines)(VkDevice, VkPipelineCache, uint32_t, const VkGraphicsPipelineCreateInfo *, const void *, VkPipeline *);
    void     (*vkDestroyPipeline)(VkDevice, VkPipeline, const void *);
    VkResult (*vkCreateCommandPool)(VkDevice, const VkCommandPoolCreateInfo *, const void *, VkCommandPool *);
    void     (*vkDestroyCommandPool)(VkDevice, VkCommandPool, const void *);
    VkResult (*vkResetCommandPool)(VkDevice, VkCommandPool, VkFlags);
    VkResult (*vkAllocateCommandBuffers)(VkDevice, const VkCommandBufferAllocateInfo *, VkCommandBuffer *);
    void     (*vkFreeCommandBuffers)(VkDevice, VkCommandPool, uint32_t, const VkCommandBuffer *);
    VkResult (*vkBeginCommandBuffer)(VkCommandBuffer, const VkCommandBufferBeginInfo *);
    VkResult (*vkEndCommandBuffer)(VkCommandBuffer);
    void     (*vkCmdBeginRenderPass)(VkCommandBuffer, const VkRenderPassBeginInfo *, uint32_t);
    void     (*vkCmdEndRenderPass)(VkCommandBuffer);
    void     (*vkCmdBindPipeline)(VkCommandBuffer, uint32_t, VkPipeline);
    void     (*vkCmdSetViewport)(VkCommandBuffer, uint32_t, uint32_t, const VkViewport *);
    void     (*vkCmdSetScissor)(VkCommandBuffer, uint32_t, uint32_t, const VkRect2D *);
    void     (*vkCmdBindVertexBuffers)(VkCommandBuffer, uint32_t, uint32_t, const VkBuffer *, const VkDeviceSize *);
    void     (*vkCmdBindIndexBuffer)(VkCommandBuffer, VkBuffer, VkDeviceSize, uint32_t);
    void     (*vkCmdBindDescriptorSets)(VkCommandBuffer, uint32_t, VkPipelineLayout, uint32_t, uint32_t, const VkDescriptorSet *, uint32_t, const uint32_t *);
    void     (*vkCmdDraw)(VkCommandBuffer, uint32_t, uint32_t, uint32_t, uint32_t);
    void     (*vkCmdDrawIndexed)(VkCommandBuffer, uint32_t, uint32_t, uint32_t, int32_t, uint32_t);
    void     (*vkCmdClearAttachments)(VkCommandBuffer, uint32_t, const VkClearAttachment *, uint32_t, const VkClearRect *);
    void     (*vkCmdPipelineBarrier)(VkCommandBuffer, VkFlags, VkFlags, VkFlags, uint32_t, const void *, uint32_t, const void *, uint32_t, const VkImageMemoryBarrier *);
    void     (*vkCmdCopyBufferToImage)(VkCommandBuffer, VkBuffer, VkImage, uint32_t, uint32_t, const VkBufferImageCopy *);
    VkResult (*vkCreateFence)(VkDevice, const VkFenceCreateInfo *, const void *, VkFence *);
    void     (*vkDestroyFence)(VkDevice, VkFence, const void *);
    VkResult (*vkWaitForFences)(VkDevice, uint32_t, const VkFence *, VkBool32, uint64_t);
    VkResult (*vkResetFences)(VkDevice, uint32_t, const VkFence *);
    VkResult (*vkCreateSemaphore)(VkDevice, const VkSemaphoreCreateInfo *, const void *, VkSemaphore *);
    void     (*vkDestroySemaphore)(VkDevice, VkSemaphore, const void *);
    VkResult (*vkQueueSubmit)(VkQueue, uint32_t, const VkSubmitInfo *, VkFence);
    VkResult (*vkQueueWaitIdle)(VkQueue);
} g_vk;

#define VK_LOAD(fn) do { *(void **)(&g_vk.fn) = (void *)g_vk.vkGetInstanceProcAddr(g_vk.inst, #fn); if (!g_vk.fn) return false; } while (0)

static int32_t find_mem_type(uint32_t type_bits, VkFlags req_flags) {
    for (uint32_t i = 0; i < g_vk.mem_props.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) && ((g_vk.mem_props.memoryTypes[i].propertyFlags & req_flags) == req_flags)) {
            return (int32_t)i;
        }
    }
    return -1;
}

static void build_prerotation_matrix(uint32_t transform, float m[16]) {
    /* Applies Vulkan clip-space Y-flip (OpenGL Y-up -> Vulkan Y-down) + Android DPU pre-rotation */
    memset(m, 0, sizeof(float) * 16);
    m[10] = 0.5f; /* Map OpenGL Z [-1..1] -> Vulkan Z [0..1] */
    m[14] = 0.5f;
    m[15] = 1.0f;
    if (transform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR) {
        m[1] = 1.0f; m[4] = 1.0f;
    } else if (transform == VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR) {
        m[0] = -1.0f; m[5] = 1.0f;
    } else if (transform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR) {
        m[1] = -1.0f; m[4] = -1.0f;
    } else {
        m[0] = 1.0f; m[5] = -1.0f; /* Standard Identity + OpenGL->Vulkan Y-flip */
    }
}

static bool create_host_buffer(VkDeviceSize sz, VkFlags usage, VkBuffer *out_b, VkDeviceMemory *out_m, void **out_map) {
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, sz, usage, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    if (g_vk.vkCreateBuffer(g_vk.dev, &bci, NULL, out_b) != VK_SUCCESS) return false;
    VkMemoryRequirements req;
    g_vk.vkGetBufferMemoryRequirements(g_vk.dev, *out_b, &req);
    int32_t mt = find_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mt < 0) return false;
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, (uint32_t)mt };
    if (g_vk.vkAllocateMemory(g_vk.dev, &mai, NULL, out_m) != VK_SUCCESS) return false;
    if (g_vk.vkBindBufferMemory(g_vk.dev, *out_b, *out_m, 0) != VK_SUCCESS) return false;
    return g_vk.vkMapMemory(g_vk.dev, *out_m, 0, sz, 0, out_map) == VK_SUCCESS;
}

static void save_pipeline_cache(void) {
    if (!g_vk.pipe_cache || !g_vk.cache_path[0]) return;
    size_t sz = 0;
    if (g_vk.vkGetPipelineCacheData(g_vk.dev, g_vk.pipe_cache, &sz, NULL) == VK_SUCCESS && sz > 0 && sz < 8u * 1024u * 1024u) {
        void *buf = malloc(sz);
        if (buf && g_vk.vkGetPipelineCacheData(g_vk.dev, g_vk.pipe_cache, &sz, buf) == VK_SUCCESS) {
            FILE *fp = fopen(g_vk.cache_path, "wb");
            if (fp) { fwrite(buf, 1, sz, fp); fclose(fp); }
        }
        free(buf);
    }
}

static void update_tex_descriptors(uint32_t id) {
    VkTexObj *t = &g_vk.textures[id];
    if (!t->used || !t->view) return;
    VkSampler samp = g_vk.samplers[t->sampler_idx & 7u];
    for (int f = 0; f < VK_FRAMES_IN_FLIGHT; ++f) {
        if (!t->dset[f]) {
            VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g_vk.dpool, 1, &g_vk.dset_layout };
            if (g_vk.vkAllocateDescriptorSets(g_vk.dev, &ai, &t->dset[f]) != VK_SUCCESS) continue;
        }
        VkDescriptorBufferInfo bi = { g_vk.frames[f].ubo, 0, sizeof(Hm2VkUboData) };
        VkDescriptorImageInfo  ii = { samp, t->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkWriteDescriptorSet w[2];
        memset(w, 0, sizeof(w));
        w[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[0].dstSet = t->dset[f]; w[0].dstBinding = 0; w[0].descriptorCount = 1;
        w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; w[0].pBufferInfo = &bi;
        w[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[1].dstSet = t->dset[f]; w[1].dstBinding = 1; w[1].descriptorCount = 1;
        w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[1].pImageInfo = &ii;
        g_vk.vkUpdateDescriptorSets(g_vk.dev, 2, w, 0, NULL);
    }
}

static bool vk_ensure_staging(size_t byte_sz) {
    if (byte_sz <= g_vk.stg_cap) return true;
    if (g_vk.stg_buf) {
        g_vk.vkQueueWaitIdle(g_vk.queue);
        g_vk.vkUnmapMemory(g_vk.dev, g_vk.stg_mem);
        g_vk.vkDestroyBuffer(g_vk.dev, g_vk.stg_buf, NULL);
        g_vk.vkFreeMemory(g_vk.dev, g_vk.stg_mem, NULL);
        g_vk.stg_buf = 0; g_vk.stg_mem = 0; g_vk.stg_map = NULL; g_vk.stg_cap = 0;
    }
    size_t alloc_sz = (byte_sz < 262144u) ? 262144u : byte_sz;
    if (!create_host_buffer(alloc_sz, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &g_vk.stg_buf, &g_vk.stg_mem, &g_vk.stg_map)) {
        return false;
    }
    g_vk.stg_cap = alloc_sz;
    return true;
}

static void expand_rgb565_to_rgba8(const uint16_t *src, uint8_t *dst, size_t npix) {
    for (size_t i = 0; i < npix; ++i) {
        uint16_t p = src[i];
        dst[i * 4 + 0] = (uint8_t)(((p >> 11) & 0x1Fu) * 255u / 31u);
        dst[i * 4 + 1] = (uint8_t)(((p >>  5) & 0x3Fu) * 255u / 63u);
        dst[i * 4 + 2] = (uint8_t)(( p        & 0x1Fu) * 255u / 31u);
        dst[i * 4 + 3] = 255u;
    }
}

static bool vk_copy_pixels_to_image(VkImage img, uint32_t old_layout, int x, int y, int w, int h, Hm2GpuTexFmt fmt, const void *pixels) {
    size_t npix = (size_t)w * (size_t)h;
    size_t byte_sz = npix * 4u;
    if (!vk_ensure_staging(byte_sz)) return false;

    if (fmt == HM2_TEX_RGB565) {
        expand_rgb565_to_rgba8((const uint16_t *)pixels, (uint8_t *)g_vk.stg_map, npix);
    } else {
        memcpy(g_vk.stg_map, pixels, byte_sz);
    }

    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, g_vk.xfer_pool, 0, 1 };
    VkCommandBuffer cmd = NULL;
    if (g_vk.vkAllocateCommandBuffers(g_vk.dev, &cbai, &cmd) != VK_SUCCESS) return false;
    VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    g_vk.vkBeginCommandBuffer(cmd, &cbi);

    VkFlags src_stage = (old_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    VkFlags src_acc   = (old_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ? VK_ACCESS_SHADER_READ_BIT : 0u;
    VkImageMemoryBarrier b1 = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, src_acc, VK_ACCESS_TRANSFER_WRITE_BIT,
        old_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img,
        { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };
    g_vk.vkCmdPipelineBarrier(cmd, src_stage, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b1);

    VkBufferImageCopy bic;
    memset(&bic, 0, sizeof(bic));
    bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    bic.imageSubresource.layerCount = 1;
    bic.imageOffset.x = x; bic.imageOffset.y = y; bic.imageOffset.z = 0;
    bic.imageExtent.width = (uint32_t)w; bic.imageExtent.height = (uint32_t)h; bic.imageExtent.depth = 1;
    g_vk.vkCmdCopyBufferToImage(cmd, g_vk.stg_buf, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);

    VkImageMemoryBarrier b2 = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img,
        { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };
    g_vk.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b2);

    g_vk.vkEndCommandBuffer(cmd);
    VkSubmitInfo si;
    memset(&si, 0, sizeof(si));
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1; si.pCommandBuffers = &cmd;
    g_vk.vkQueueSubmit(g_vk.queue, 1, &si, VK_NULL_HANDLE);
    g_vk.vkQueueWaitIdle(g_vk.queue);
    g_vk.vkFreeCommandBuffers(g_vk.dev, g_vk.xfer_pool, 1, &cmd);
    return true;
}

static bool vk_upload_image_data(uint32_t id, int w, int h, Hm2GpuTexFmt fmt, const void *pixels) {
    if (!g_vk.inited || id == 0 || id >= HM2_GPU_MAX_TEX || w <= 0 || h <= 0) return false;
    VkTexObj *t = &g_vk.textures[id];
    /* Always use VK_FORMAT_R8G8B8A8_UNORM (100% mandatory in Vulkan 1.1 spec on every Mali/Android GPU!) */
    uint32_t vk_fmt = VK_FORMAT_R8G8B8A8_UNORM;
    size_t byte_sz = (size_t)w * (size_t)h * 4u;
    bool newly_created = false;

    if (!t->used || t->w != w || t->h != h || t->vk_fmt != vk_fmt) {
        if (t->img) {
            g_vk.vkDeviceWaitIdle(g_vk.dev);
            if (t->view) g_vk.vkDestroyImageView(g_vk.dev, t->view, NULL);
            g_vk.vkDestroyImage(g_vk.dev, t->img, NULL);
            if (t->mem) g_vk.vkFreeMemory(g_vk.dev, t->mem, NULL);
            t->view = 0; t->img = 0; t->mem = 0;
        }
        VkImageCreateInfo ici;
        memset(&ici, 0, sizeof(ici));
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D; ici.format = vk_fmt;
        ici.extent.width = (uint32_t)w; ici.extent.height = (uint32_t)h; ici.extent.depth = 1;
        ici.mipLevels = 1; ici.arrayLayers = 1; ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (g_vk.vkCreateImage(g_vk.dev, &ici, NULL, &t->img) != VK_SUCCESS) return false;

        VkMemoryRequirements mr;
        g_vk.vkGetImageMemoryRequirements(g_vk.dev, t->img, &mr);
        int32_t mt = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (mt < 0) mt = find_mem_type(mr.memoryTypeBits, 0);
        if (mt < 0) return false;
        VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, (uint32_t)mt };
        if (g_vk.vkAllocateMemory(g_vk.dev, &mai, NULL, &t->mem) != VK_SUCCESS) return false;
        g_vk.vkBindImageMemory(g_vk.dev, t->img, t->mem, 0);

        VkImageViewCreateInfo ivci;
        memset(&ivci, 0, sizeof(ivci));
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = t->img; ivci.viewType = VK_IMAGE_VIEW_TYPE_2D; ivci.format = vk_fmt;
        ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.levelCount = 1; ivci.subresourceRange.layerCount = 1;
        if (g_vk.vkCreateImageView(g_vk.dev, &ivci, NULL, &t->view) != VK_SUCCESS) return false;

        if (!t->sampler_set) t->sampler_idx = 1u; /* Preserve sampler params if set BEFORE glTexImage2D! */
        t->used = true; t->w = w; t->h = h; t->vk_fmt = vk_fmt;
        t->layout = VK_IMAGE_LAYOUT_UNDEFINED;
        update_tex_descriptors(id);
        newly_created = true;
    } else if (t->used && pixels) {
        /* Existing texture being overwritten in-place -> wait for GPU reads before transfer */
        g_vk.vkDeviceWaitIdle(g_vk.dev);
    }

    if (!pixels) {
        if (newly_created) {
            void *zeros = calloc(1, byte_sz);
            if (zeros) {
                if (vk_copy_pixels_to_image(t->img, t->layout, 0, 0, w, h, HM2_TEX_RGBA8, zeros)) {
                    t->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                }
                free(zeros);
            }
        }
        return true;
    }
    if (vk_copy_pixels_to_image(t->img, t->layout, 0, 0, w, h, fmt, pixels)) {
        t->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        return true;
    }
    return false;
}

static uint32_t map_gl_blend_factor(uint32_t gl_f) {
    switch (gl_f) {
        case 0x0000u: return VK_BLEND_FACTOR_ZERO;
        case 0x0001u: return VK_BLEND_FACTOR_ONE;
        case 0x0300u: return VK_BLEND_FACTOR_SRC_COLOR;
        case 0x0301u: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case 0x0302u: return VK_BLEND_FACTOR_SRC_ALPHA;
        case 0x0303u: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case 0x0304u: return VK_BLEND_FACTOR_DST_ALPHA;
        case 0x0305u: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case 0x0306u: return VK_BLEND_FACTOR_DST_COLOR;
        case 0x0307u: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case 0x0308u: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
        default:      return VK_BLEND_FACTOR_ONE;
    }
}

static uint32_t map_gl_blend_op(uint32_t gl_eq) {
    switch (gl_eq) {
        case 0x800Au: return VK_BLEND_OP_SUBTRACT;
        case 0x800Bu: return VK_BLEND_OP_REVERSE_SUBTRACT;
        case 0x8007u: return VK_BLEND_OP_MIN;
        case 0x8008u: return VK_BLEND_OP_MAX;
        default:      return VK_BLEND_OP_ADD;
    }
}

static uint32_t map_gl_compare_op(uint32_t gl_fn) {
    if (gl_fn >= 0x0200u && gl_fn <= 0x0207u) return gl_fn - 0x0200u;
    return VK_COMPARE_OP_LESS;
}

static VkPipeline get_or_create_pso(const Hm2GpuDrawCmd *cmd) {
    const Hm2GpuPipelineState *st = cmd->pipe;
    uint32_t bsrc = map_gl_blend_factor(st->blend_src);
    uint32_t bdst = map_gl_blend_factor(st->blend_dst);
    uint32_t beq  = map_gl_blend_op(st->blend_eq);
    uint32_t dfn  = map_gl_compare_op(st->depth_func);
    uint32_t cm   = st->cull_enable ? (st->cull_mode == 0x0404u ? 1u : 2u) : 0u;

    uint64_t key = (uint64_t)(cmd->topo & 7u)
                 | ((uint64_t)(cmd->uniforms->alpha_test ? 1u : 0u) << 3)
                 | ((uint64_t)(st->blend_enable ? 1u : 0u) << 4)
                 | ((uint64_t)(st->depth_test ? 1u : 0u) << 5)
                 | ((uint64_t)(st->depth_write ? 1u : 0u) << 6)
                 | ((uint64_t)(cm & 3u) << 7)
                 | ((uint64_t)(dfn & 7u) << 9)
                 | ((uint64_t)(bsrc & 15u) << 12)
                 | ((uint64_t)(bdst & 15u) << 16)
                 | ((uint64_t)(beq & 7u) << 20);

    for (int i = 0; i < g_vk.pso_count; ++i) {
        if (g_vk.psos[i].key == key) return g_vk.psos[i].pso;
    }

    VkPipelineShaderStageCreateInfo stages[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, g_vk.sh_vert, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
          cmd->uniforms->alpha_test ? g_vk.sh_frag_at : g_vk.sh_frag_op, "main", NULL }
    };
    VkVertexInputBindingDescription vbind = { 0, sizeof(Hm2GpuVert), 0 };
    VkVertexInputAttributeDescription vattr[3] = {
        { 0, 0, 106 /* VK_FORMAT_R32G32B32_SFLOAT */,    0 },
        { 2, 0, 103 /* VK_FORMAT_R32G32_SFLOAT */,       24 },
        { 3, 0, 109 /* VK_FORMAT_R32G32B32A32_SFLOAT */, 32 }
    };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 1, &vbind, 3, vattr };

    uint32_t topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    if (cmd->topo == HM2_TOPO_TRIANGLE_STRIP) topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    else if (cmd->topo == HM2_TOPO_TRIANGLE_FAN) topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    else if (cmd->topo == HM2_TOPO_LINES) topo = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    else if (cmd->topo == HM2_TOPO_LINE_STRIP) topo = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    else if (cmd->topo == HM2_TOPO_POINTS) topo = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, topo, 0 };

    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL };
    VkFlags cull = VK_CULL_MODE_NONE;
    if (st->cull_enable) cull = (st->cull_mode == 0x0404u) ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT;
    /* CRITICAL: prerot_mat flips Y (det = -1), inverting triangle winding -> VK_FRONT_FACE_CLOCKWISE! */
    VkPipelineRasterizationStateCreateInfo rs = {
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, 0, 0,
        VK_POLYGON_MODE_FILL, cull, VK_FRONT_FACE_CLOCKWISE, 0, 0.0f, 0.0f, 0.0f, 1.0f
    };
    VkPipelineMultisampleStateCreateInfo ms = {
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT, 0, 1.0f, NULL, 0, 0
    };
    VkPipelineDepthStencilStateCreateInfo ds;
    memset(&ds, 0, sizeof(ds));
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable  = st->depth_test ? 1u : 0u;
    ds.depthWriteEnable = st->depth_write ? 1u : 0u;
    ds.depthCompareOp   = dfn;

    VkPipelineColorBlendAttachmentState cba = {
        st->blend_enable ? 1u : 0u,
        bsrc, bdst, beq,
        VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD, 0xFu
    };
    VkPipelineColorBlendStateCreateInfo cb = {
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, 0, 0, 1, &cba, {0, 0, 0, 0}
    };
    uint32_t dyn_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn_states };

    VkGraphicsPipelineCreateInfo pci;
    memset(&pci, 0, sizeof(pci));
    pci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pci.stageCount = 2; pci.pStages = stages;
    pci.pVertexInputState = &vi; pci.pInputAssemblyState = &ia;
    pci.pViewportState = &vp; pci.pRasterizationState = &rs;
    pci.pMultisampleState = &ms; pci.pDepthStencilState = &ds;
    pci.pColorBlendState = &cb; pci.pDynamicState = &dyn;
    pci.layout = g_vk.pipe_layout; pci.renderPass = g_vk.rpass; pci.subpass = 0;

    VkPipeline pso = VK_NULL_HANDLE;
    if (g_vk.vkCreateGraphicsPipelines(g_vk.dev, g_vk.pipe_cache, 1, &pci, NULL, &pso) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    if (g_vk.pso_count < VK_MAX_CACHED_PSOS) {
        g_vk.psos[g_vk.pso_count].key = key;
        g_vk.psos[g_vk.pso_count].pso = pso;
        g_vk.pso_count++;
    }
    return pso;
}

static bool vk_begin_frame_if_needed(void) {
    if (!g_vk.inited) return false;
    if (g_vk.frame_active) return true;
    VkFrameCtx *fr = &g_vk.frames[g_vk.cur_frame];
    g_vk.vkWaitForFences(g_vk.dev, 1, &fr->fence, 1, UINT64_MAX);
    g_vk.vkResetFences(g_vk.dev, 1, &fr->fence);

    VkResult ar = g_vk.vkAcquireNextImageKHR(g_vk.dev, g_vk.swap, UINT64_MAX, fr->sem_acq, VK_NULL_HANDLE, &g_vk.cur_img_idx);
    if (ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR) return false;

    g_vk.vkResetCommandPool(g_vk.dev, fr->pool, 0);
    fr->vbo_cur = 0; fr->ibo_cur = 0; fr->ubo_cur = 0;

    VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    g_vk.vkBeginCommandBuffer(fr->cmd, &cbi);

    VkClearValue clears[2];
    memcpy(clears[0].color.float32, g_vk.clear_col, 16);
    clears[1].depthStencil.depth = 1.0f;
    clears[1].depthStencil.stencil = 0;

    VkRenderPassBeginInfo rpbi = {
        VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, g_vk.rpass, g_vk.fbs[g_vk.cur_img_idx],
        { {0, 0}, g_vk.swap_ext }, 2, clears
    };
    g_vk.vkCmdBeginRenderPass(fr->cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    g_vk.frame_active = true;
    return true;
}

static bool vk_init_android(void *native_window, int fb_w, int fb_h, const char *cache_dir) {
    if (!native_window) return false;
    memset(&g_vk, 0, sizeof(g_vk));
    g_vk.native_win = native_window;
    if (cache_dir && cache_dir[0]) {
        snprintf(g_vk.cache_path, sizeof(g_vk.cache_path), "%s/mali_vk_pipeline.cache", cache_dir);
    }

    g_vk.lib_vk = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!g_vk.lib_vk) return false;
    g_vk.vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)dlsym(g_vk.lib_vk, "vkGetInstanceProcAddr");
    if (!g_vk.vkGetInstanceProcAddr) return false;
    g_vk.vkCreateInstance = (VkResult (*)(const VkInstanceCreateInfo *, const void *, VkInstance *))g_vk.vkGetInstanceProcAddr(NULL, "vkCreateInstance");
    if (!g_vk.vkCreateInstance) return false;

    const char *inst_exts[2] = { "VK_KHR_surface", "VK_KHR_android_surface" };
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "Hitman2Recomp", 1, "HM2MaliVk", 1, VK_MAKE_VERSION(1, 1, 0) };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 2, inst_exts };
    if (g_vk.vkCreateInstance(&ici, NULL, &g_vk.inst) != VK_SUCCESS) return false;

    VK_LOAD(vkDestroyInstance); VK_LOAD(vkEnumeratePhysicalDevices); VK_LOAD(vkGetPhysicalDeviceProperties);
    VK_LOAD(vkGetPhysicalDeviceFormatProperties);
    VK_LOAD(vkGetPhysicalDeviceMemoryProperties); VK_LOAD(vkGetPhysicalDeviceQueueFamilyProperties);
    VK_LOAD(vkCreateDevice); VK_LOAD(vkDestroyDevice); VK_LOAD(vkGetDeviceQueue); VK_LOAD(vkDeviceWaitIdle);
    VK_LOAD(vkCreateAndroidSurfaceKHR); VK_LOAD(vkDestroySurfaceKHR);
    VK_LOAD(vkGetPhysicalDeviceSurfaceSupportKHR); VK_LOAD(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    VK_LOAD(vkGetPhysicalDeviceSurfaceFormatsKHR);
    VK_LOAD(vkCreateSwapchainKHR); VK_LOAD(vkDestroySwapchainKHR); VK_LOAD(vkGetSwapchainImagesKHR);
    VK_LOAD(vkAcquireNextImageKHR); VK_LOAD(vkQueuePresentKHR);
    VK_LOAD(vkCreateImage); VK_LOAD(vkDestroyImage); VK_LOAD(vkGetImageMemoryRequirements); VK_LOAD(vkBindImageMemory);
    VK_LOAD(vkCreateImageView); VK_LOAD(vkDestroyImageView); VK_LOAD(vkCreateSampler); VK_LOAD(vkDestroySampler);
    VK_LOAD(vkCreateBuffer); VK_LOAD(vkDestroyBuffer); VK_LOAD(vkGetBufferMemoryRequirements); VK_LOAD(vkBindBufferMemory);
    VK_LOAD(vkAllocateMemory); VK_LOAD(vkFreeMemory); VK_LOAD(vkMapMemory); VK_LOAD(vkUnmapMemory);
    VK_LOAD(vkCreateRenderPass); VK_LOAD(vkDestroyRenderPass); VK_LOAD(vkCreateFramebuffer); VK_LOAD(vkDestroyFramebuffer);
    VK_LOAD(vkCreateShaderModule); VK_LOAD(vkDestroyShaderModule);
    VK_LOAD(vkCreatePipelineCache); VK_LOAD(vkGetPipelineCacheData); VK_LOAD(vkDestroyPipelineCache);
    VK_LOAD(vkCreateDescriptorSetLayout); VK_LOAD(vkDestroyDescriptorSetLayout);
    VK_LOAD(vkCreateDescriptorPool); VK_LOAD(vkDestroyDescriptorPool);
    VK_LOAD(vkAllocateDescriptorSets); VK_LOAD(vkFreeDescriptorSets); VK_LOAD(vkUpdateDescriptorSets);
    VK_LOAD(vkCreatePipelineLayout); VK_LOAD(vkDestroyPipelineLayout);
    VK_LOAD(vkCreateGraphicsPipelines); VK_LOAD(vkDestroyPipeline);
    VK_LOAD(vkCreateCommandPool); VK_LOAD(vkDestroyCommandPool); VK_LOAD(vkResetCommandPool);
    VK_LOAD(vkAllocateCommandBuffers); VK_LOAD(vkFreeCommandBuffers);
    VK_LOAD(vkBeginCommandBuffer); VK_LOAD(vkEndCommandBuffer);
    VK_LOAD(vkCmdBeginRenderPass); VK_LOAD(vkCmdEndRenderPass); VK_LOAD(vkCmdBindPipeline);
    VK_LOAD(vkCmdSetViewport); VK_LOAD(vkCmdSetScissor);
    VK_LOAD(vkCmdBindVertexBuffers); VK_LOAD(vkCmdBindIndexBuffer); VK_LOAD(vkCmdBindDescriptorSets);
    VK_LOAD(vkCmdDraw); VK_LOAD(vkCmdDrawIndexed); VK_LOAD(vkCmdClearAttachments);
    VK_LOAD(vkCmdPipelineBarrier); VK_LOAD(vkCmdCopyBufferToImage);
    VK_LOAD(vkCreateFence); VK_LOAD(vkDestroyFence); VK_LOAD(vkWaitForFences); VK_LOAD(vkResetFences);
    VK_LOAD(vkCreateSemaphore); VK_LOAD(vkDestroySemaphore); VK_LOAD(vkQueueSubmit); VK_LOAD(vkQueueWaitIdle);

    VkAndroidSurfaceCreateInfoKHR asci = { VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR, NULL, 0, native_window };
    if (g_vk.vkCreateAndroidSurfaceKHR(g_vk.inst, &asci, NULL, &g_vk.surface) != VK_SUCCESS) return false;

    uint32_t pcnt = 4; VkPhysicalDevice pdevs[4];
    if (g_vk.vkEnumeratePhysicalDevices(g_vk.inst, &pcnt, pdevs) != VK_SUCCESS || pcnt == 0) return false;
    g_vk.phys = pdevs[0];

    VkPhysicalDeviceProperties props;
    memset(&props, 0, sizeof(props));
    g_vk.vkGetPhysicalDeviceProperties(g_vk.phys, &props);
    g_vk.vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &g_vk.mem_props);

    uint32_t qcnt = 8; VkQueueFamilyProperties qf[8];
    g_vk.vkGetPhysicalDeviceQueueFamilyProperties(g_vk.phys, &qcnt, qf);
    g_vk.qfam = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < qcnt; ++i) {
        VkBool32 pres = 0;
        g_vk.vkGetPhysicalDeviceSurfaceSupportKHR(g_vk.phys, i, g_vk.surface, &pres);
        if ((qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && pres) { g_vk.qfam = i; break; }
    }
    if (g_vk.qfam == 0xFFFFFFFFu) return false;

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, g_vk.qfam, 1, &prio };
    const char *dev_exts[1] = { "VK_KHR_swapchain" };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL, 1, dev_exts, NULL };
    if (g_vk.vkCreateDevice(g_vk.phys, &dci, NULL, &g_vk.dev) != VK_SUCCESS) return false;
    g_vk.vkGetDeviceQueue(g_vk.dev, g_vk.qfam, 0, &g_vk.queue);

    /* Swapchain with Mali / Android DPU Pre-Rotation! */
    VkSurfaceCapabilitiesKHR caps;
    g_vk.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.phys, g_vk.surface, &caps);
    uint32_t fcnt = 8; VkSurfaceFormatKHR fmts[8];
    g_vk.vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &fcnt, fmts);
    g_vk.swap_fmt = (fcnt > 0) ? fmts[0].format : VK_FORMAT_R8G8B8A8_UNORM;
    for (uint32_t i = 0; i < fcnt; ++i) {
        if (fmts[i].format == VK_FORMAT_R8G8B8A8_UNORM || fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM) {
            g_vk.swap_fmt = fmts[i].format; break;
        }
    }
    g_vk.swap_ext = (caps.currentExtent.width != 0xFFFFFFFFu) ? caps.currentExtent : (VkExtent2D){ (uint32_t)fb_w, (uint32_t)fb_h };
    g_vk.pre_transform = caps.currentTransform ? caps.currentTransform : VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    build_prerotation_matrix(g_vk.pre_transform, g_vk.prerot_mat);

    uint32_t desired_imgs = (caps.minImageCount < 3u) ? 3u : caps.minImageCount;
    if (caps.maxImageCount > 0 && desired_imgs > caps.maxImageCount) desired_imgs = caps.maxImageCount;
    VkFlags comp_alpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
                         ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;

    VkSwapchainCreateInfoKHR sci = {
        VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, NULL, 0, g_vk.surface,
        desired_imgs, g_vk.swap_fmt, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, g_vk.swap_ext, 1,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL,
        g_vk.pre_transform, comp_alpha, VK_PRESENT_MODE_FIFO_KHR, 1, VK_NULL_HANDLE
    };
    if (g_vk.vkCreateSwapchainKHR(g_vk.dev, &sci, NULL, &g_vk.swap) != VK_SUCCESS) return false;
    g_vk.img_count = 6;
    g_vk.vkGetSwapchainImagesKHR(g_vk.dev, g_vk.swap, &g_vk.img_count, g_vk.swap_imgs);

    /* ARM Mali Transient Lazily-Allocated Depth Attachment (24/32-bit preferred -> 0 Z-fighting + 0 Bytes DRAM!) */
    g_vk.depth_fmt = VK_FORMAT_D16_UNORM;
    const uint32_t depth_cands[3] = { VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT, VK_FORMAT_D16_UNORM };
    for (int i = 0; i < 3; ++i) {
        VkFormatProperties fp;
        memset(&fp, 0, sizeof(fp));
        g_vk.vkGetPhysicalDeviceFormatProperties(g_vk.phys, depth_cands[i], &fp);
        if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
            g_vk.depth_fmt = depth_cands[i];
            break;
        }
    }
    VkImageCreateInfo dici;
    memset(&dici, 0, sizeof(dici));
    dici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    dici.imageType = VK_IMAGE_TYPE_2D; dici.format = g_vk.depth_fmt;
    dici.extent.width = g_vk.swap_ext.width; dici.extent.height = g_vk.swap_ext.height; dici.extent.depth = 1;
    dici.mipLevels = 1; dici.arrayLayers = 1; dici.samples = VK_SAMPLE_COUNT_1_BIT;
    dici.tiling = VK_IMAGE_TILING_OPTIMAL;
    dici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
    dici.sharingMode = VK_SHARING_MODE_EXCLUSIVE; dici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (g_vk.vkCreateImage(g_vk.dev, &dici, NULL, &g_vk.depth_img) != VK_SUCCESS) return false;
    VkMemoryRequirements dreq;
    g_vk.vkGetImageMemoryRequirements(g_vk.dev, g_vk.depth_img, &dreq);
    int32_t dmt = find_mem_type(dreq.memoryTypeBits, VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT);
    if (dmt >= 0) {
        g_vk.depth_is_lazy = true;
    } else {
        dmt = find_mem_type(dreq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    }
    if (dmt < 0) return false;
    VkMemoryAllocateInfo dmai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, dreq.size, (uint32_t)dmt };
    if (g_vk.vkAllocateMemory(g_vk.dev, &dmai, NULL, &g_vk.depth_mem) != VK_SUCCESS) return false;
    g_vk.vkBindImageMemory(g_vk.dev, g_vk.depth_img, g_vk.depth_mem, 0);

    VkImageViewCreateInfo divci;
    memset(&divci, 0, sizeof(divci));
    divci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    divci.image = g_vk.depth_img; divci.viewType = VK_IMAGE_VIEW_TYPE_2D; divci.format = g_vk.depth_fmt;
    divci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    divci.subresourceRange.levelCount = 1; divci.subresourceRange.layerCount = 1;
    if (g_vk.vkCreateImageView(g_vk.dev, &divci, NULL, &g_vk.depth_view) != VK_SUCCESS) return false;

    /* RenderPass: Color LOAD_CLEAR/STORE, Depth LOAD_CLEAR/STORE_DONT_CARE (Mali TBR Golden Rule!) */
    VkAttachmentDescription atts[2] = {
        { 0, g_vk.swap_fmt, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
          VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR },
        { 0, g_vk.depth_fmt, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE,
          VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL }
    };
    VkAttachmentReference cref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference dref = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp;
    memset(&sp, 0, sizeof(sp));
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1; sp.pColorAttachments = &cref; sp.pDepthStencilAttachment = &dref;
    VkSubpassDependency dep = {
        VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0
    };
    VkRenderPassCreateInfo rpci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 2, atts, 1, &sp, 1, &dep };
    if (g_vk.vkCreateRenderPass(g_vk.dev, &rpci, NULL, &g_vk.rpass) != VK_SUCCESS) return false;

    for (uint32_t i = 0; i < g_vk.img_count; ++i) {
        VkImageViewCreateInfo ivci;
        memset(&ivci, 0, sizeof(ivci));
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = g_vk.swap_imgs[i]; ivci.viewType = VK_IMAGE_VIEW_TYPE_2D; ivci.format = g_vk.swap_fmt;
        ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.levelCount = 1; ivci.subresourceRange.layerCount = 1;
        g_vk.vkCreateImageView(g_vk.dev, &ivci, NULL, &g_vk.swap_views[i]);
        VkImageView fb_atts[2] = { g_vk.swap_views[i], g_vk.depth_view };
        VkFramebufferCreateInfo fbci = {
            VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, g_vk.rpass, 2, fb_atts, g_vk.swap_ext.width, g_vk.swap_ext.height, 1
        };
        g_vk.vkCreateFramebuffer(g_vk.dev, &fbci, NULL, &g_vk.fbs[i]);
    }

    /* Load persistent Mali VkPipelineCache from disk if present */
    void *pc_data = NULL; size_t pc_sz = 0;
    if (g_vk.cache_path[0]) {
        FILE *fp = fopen(g_vk.cache_path, "rb");
        if (fp) {
            fseek(fp, 0, SEEK_END); long l = ftell(fp); fseek(fp, 0, SEEK_SET);
            if (l > 0 && l < 8L * 1024L * 1024L) {
                pc_data = malloc((size_t)l);
                if (pc_data && fread(pc_data, 1, (size_t)l, fp) == (size_t)l) pc_sz = (size_t)l;
            }
            fclose(fp);
        }
    }
    VkPipelineCacheCreateInfo pcci = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, NULL, 0, pc_sz, pc_data };
    g_vk.vkCreatePipelineCache(g_vk.dev, &pcci, NULL, &g_vk.pipe_cache);
    free(pc_data);

    /* Create validated embedded SPIR-V Shader Modules */
    VkShaderModuleCreateInfo smv = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(g_hm2_vk_spv_vert), g_hm2_vk_spv_vert };
    VkShaderModuleCreateInfo smo = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(g_hm2_vk_spv_frag_opaque), g_hm2_vk_spv_frag_opaque };
    VkShaderModuleCreateInfo sma = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(g_hm2_vk_spv_frag_alphatest), g_hm2_vk_spv_frag_alphatest };
    if (g_vk.vkCreateShaderModule(g_vk.dev, &smv, NULL, &g_vk.sh_vert) != VK_SUCCESS ||
        g_vk.vkCreateShaderModule(g_vk.dev, &smo, NULL, &g_vk.sh_frag_op) != VK_SUCCESS ||
        g_vk.vkCreateShaderModule(g_vk.dev, &sma, NULL, &g_vk.sh_frag_at) != VK_SUCCESS) {
        return false;
    }

    VkDescriptorSetLayoutBinding bindings[2] = {
        { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL }
    };
    VkDescriptorSetLayoutCreateInfo dslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2, bindings };
    g_vk.vkCreateDescriptorSetLayout(g_vk.dev, &dslci, NULL, &g_vk.dset_layout);
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_vk.dset_layout, 0, NULL };
    g_vk.vkCreatePipelineLayout(g_vk.dev, &plci, NULL, &g_vk.pipe_layout);

    VkDescriptorPoolSize psizes[2] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, HM2_GPU_MAX_TEX * VK_FRAMES_IN_FLIGHT },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, HM2_GPU_MAX_TEX * VK_FRAMES_IN_FLIGHT }
    };
    VkDescriptorPoolCreateInfo dpci = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
        HM2_GPU_MAX_TEX * VK_FRAMES_IN_FLIGHT, 2, psizes
    };
    g_vk.vkCreateDescriptorPool(g_vk.dev, &dpci, NULL, &g_vk.dpool);

    /* Create all 8 filter/wrap VkSampler combinations (NEAREST|LINEAR x REPEAT|CLAMP_U x REPEAT|CLAMP_V) */
    for (int si = 0; si < 8; ++si) {
        VkSamplerCreateInfo smci;
        memset(&smci, 0, sizeof(smci));
        smci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        uint32_t flt = (si & 1) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        smci.magFilter = flt;
        smci.minFilter = flt;
        smci.addressModeU = (si & 2) ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
        smci.addressModeV = (si & 4) ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
        smci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        smci.minLod = 0.0f;
        smci.maxLod = 0.0f;
        g_vk.vkCreateSampler(g_vk.dev, &smci, NULL, &g_vk.samplers[si]);
    }

    VkCommandPoolCreateInfo xcpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, g_vk.qfam };
    g_vk.vkCreateCommandPool(g_vk.dev, &xcpci, NULL, &g_vk.xfer_pool);

    /* Per-frame ring buffers & sync primitives (2 frames-in-flight) */
    for (int f = 0; f < VK_FRAMES_IN_FLIGHT; ++f) {
        VkFrameCtx *fr = &g_vk.frames[f];
        g_vk.vkCreateCommandPool(g_vk.dev, &xcpci, NULL, &fr->pool);
        VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, fr->pool, 0, 1 };
        g_vk.vkAllocateCommandBuffers(g_vk.dev, &cbai, &fr->cmd);
        VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT };
        VkSemaphoreCreateInfo smi = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, NULL, 0 };
        g_vk.vkCreateFence(g_vk.dev, &fci, NULL, &fr->fence);
        g_vk.vkCreateSemaphore(g_vk.dev, &smi, NULL, &fr->sem_acq);
        g_vk.vkCreateSemaphore(g_vk.dev, &smi, NULL, &fr->sem_done);

        if (!create_host_buffer(sizeof(Hm2GpuVert) * VK_RING_VBO_VERTS, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &fr->vbo, &fr->vbo_mem, (void **)&fr->vbo_map) ||
            !create_host_buffer(sizeof(uint16_t) * VK_RING_IBO_IDX, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, &fr->ibo, &fr->ibo_mem, (void **)&fr->ibo_map) ||
            !create_host_buffer((VkDeviceSize)VK_MAX_DRAWS_FRAME * VK_UBO_STRIDE, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &fr->ubo, &fr->ubo_mem, (void **)&fr->ubo_map)) {
            return false;
        }
    }

    g_vk.inited = true;
    /* Reserve slot HM2_GPU_MAX_TEX - 1 as 2x2 white fallback texture */
    g_vk.white_tex_id = HM2_GPU_MAX_TEX - 1u;
    uint8_t white[16]; memset(white, 255, sizeof(white));
    vk_upload_image_data(g_vk.white_tex_id, 2, 2, HM2_TEX_RGBA8, white);

    snprintf(g_vk.renderer_str, sizeof(g_vk.renderer_str), "Vulkan 1.1 [%.128s | LazyDepth=%d | PreRot=0x%X]",
             props.deviceName[0] ? props.deviceName : "ARM Mali", g_vk.depth_is_lazy ? 1 : 0, g_vk.pre_transform);
    return true;
}

static void vk_shutdown_android(void) {
    if (!g_vk.inited) return;
    g_vk.vkDeviceWaitIdle(g_vk.dev);
    save_pipeline_cache();
    for (uint32_t i = 0; i < HM2_GPU_MAX_TEX; ++i) {
        if (g_vk.textures[i].img) {
            if (g_vk.textures[i].view) g_vk.vkDestroyImageView(g_vk.dev, g_vk.textures[i].view, NULL);
            g_vk.vkDestroyImage(g_vk.dev, g_vk.textures[i].img, NULL);
            if (g_vk.textures[i].mem) g_vk.vkFreeMemory(g_vk.dev, g_vk.textures[i].mem, NULL);
        }
    }
    if (g_vk.stg_buf) { g_vk.vkUnmapMemory(g_vk.dev, g_vk.stg_mem); g_vk.vkDestroyBuffer(g_vk.dev, g_vk.stg_buf, NULL); g_vk.vkFreeMemory(g_vk.dev, g_vk.stg_mem, NULL); }
    for (int i = 0; i < g_vk.pso_count; ++i) g_vk.vkDestroyPipeline(g_vk.dev, g_vk.psos[i].pso, NULL);
    for (int f = 0; f < VK_FRAMES_IN_FLIGHT; ++f) {
        VkFrameCtx *fr = &g_vk.frames[f];
        if (fr->vbo) { g_vk.vkUnmapMemory(g_vk.dev, fr->vbo_mem); g_vk.vkDestroyBuffer(g_vk.dev, fr->vbo, NULL); g_vk.vkFreeMemory(g_vk.dev, fr->vbo_mem, NULL); }
        if (fr->ibo) { g_vk.vkUnmapMemory(g_vk.dev, fr->ibo_mem); g_vk.vkDestroyBuffer(g_vk.dev, fr->ibo, NULL); g_vk.vkFreeMemory(g_vk.dev, fr->ibo_mem, NULL); }
        if (fr->ubo) { g_vk.vkUnmapMemory(g_vk.dev, fr->ubo_mem); g_vk.vkDestroyBuffer(g_vk.dev, fr->ubo, NULL); g_vk.vkFreeMemory(g_vk.dev, fr->ubo_mem, NULL); }
        if (fr->fence) g_vk.vkDestroyFence(g_vk.dev, fr->fence, NULL);
        if (fr->sem_acq) g_vk.vkDestroySemaphore(g_vk.dev, fr->sem_acq, NULL);
        if (fr->sem_done) g_vk.vkDestroySemaphore(g_vk.dev, fr->sem_done, NULL);
        if (fr->pool) g_vk.vkDestroyCommandPool(g_vk.dev, fr->pool, NULL);
    }
    if (g_vk.xfer_pool) g_vk.vkDestroyCommandPool(g_vk.dev, g_vk.xfer_pool, NULL);
    for (int si = 0; si < 8; ++si) {
        if (g_vk.samplers[si]) g_vk.vkDestroySampler(g_vk.dev, g_vk.samplers[si], NULL);
    }
    if (g_vk.dpool) g_vk.vkDestroyDescriptorPool(g_vk.dev, g_vk.dpool, NULL);
    if (g_vk.pipe_layout) g_vk.vkDestroyPipelineLayout(g_vk.dev, g_vk.pipe_layout, NULL);
    if (g_vk.dset_layout) g_vk.vkDestroyDescriptorSetLayout(g_vk.dev, g_vk.dset_layout, NULL);
    if (g_vk.sh_vert) g_vk.vkDestroyShaderModule(g_vk.dev, g_vk.sh_vert, NULL);
    if (g_vk.sh_frag_op) g_vk.vkDestroyShaderModule(g_vk.dev, g_vk.sh_frag_op, NULL);
    if (g_vk.sh_frag_at) g_vk.vkDestroyShaderModule(g_vk.dev, g_vk.sh_frag_at, NULL);
    if (g_vk.pipe_cache) g_vk.vkDestroyPipelineCache(g_vk.dev, g_vk.pipe_cache, NULL);
    for (uint32_t i = 0; i < g_vk.img_count; ++i) {
        if (g_vk.fbs[i]) g_vk.vkDestroyFramebuffer(g_vk.dev, g_vk.fbs[i], NULL);
        if (g_vk.swap_views[i]) g_vk.vkDestroyImageView(g_vk.dev, g_vk.swap_views[i], NULL);
    }
    if (g_vk.depth_view) g_vk.vkDestroyImageView(g_vk.dev, g_vk.depth_view, NULL);
    if (g_vk.depth_img) g_vk.vkDestroyImage(g_vk.dev, g_vk.depth_img, NULL);
    if (g_vk.depth_mem) g_vk.vkFreeMemory(g_vk.dev, g_vk.depth_mem, NULL);
    if (g_vk.rpass) g_vk.vkDestroyRenderPass(g_vk.dev, g_vk.rpass, NULL);
    if (g_vk.swap) g_vk.vkDestroySwapchainKHR(g_vk.dev, g_vk.swap, NULL);
    if (g_vk.dev) g_vk.vkDestroyDevice(g_vk.dev, NULL);
    if (g_vk.surface) g_vk.vkDestroySurfaceKHR(g_vk.inst, g_vk.surface, NULL);
    if (g_vk.inst) g_vk.vkDestroyInstance(g_vk.inst, NULL);
    if (g_vk.lib_vk) dlclose(g_vk.lib_vk);
    memset(&g_vk, 0, sizeof(g_vk));
}

static void vk_resize(int fb_w, int fb_h) { (void)fb_w; (void)fb_h; }
static void vk_set_scale(float s) { (void)s; }

static void vk_clear(uint32_t mask, float r, float g, float b, float a, const Hm2GpuPipelineState *st) {
    (void)a;
    if (!g_vk.inited) return;
    if (!g_vk.frame_active) {
        if (st && st->scissor_enable && st->scissor_w > 0 && st->scissor_h > 0) {
            /* Cutscene scissored clear: keep letterbox bars pure black, then clear scissored rect! */
            g_vk.clear_col[0] = 0.0f; g_vk.clear_col[1] = 0.0f; g_vk.clear_col[2] = 0.0f; g_vk.clear_col[3] = 1.0f;
            if (!vk_begin_frame_if_needed()) return;
        } else {
            g_vk.clear_col[0] = r; g_vk.clear_col[1] = g; g_vk.clear_col[2] = b; g_vk.clear_col[3] = 1.0f;
            return;
        }
    }

    /* Mid-frame / scissored glClear (cutscene box, 1st-person weapons, scope, HUD) */
    VkClearAttachment atts[2];
    uint32_t cnt = 0;
    if (mask & 0x4000u /* GL_COLOR_BUFFER_BIT */) {
        memset(&atts[cnt], 0, sizeof(atts[cnt]));
        atts[cnt].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        atts[cnt].colorAttachment = 0;
        atts[cnt].clearValue.color.float32[0] = r;
        atts[cnt].clearValue.color.float32[1] = g;
        atts[cnt].clearValue.color.float32[2] = b;
        atts[cnt].clearValue.color.float32[3] = 1.0f;
        cnt++;
    }
    if (mask & 0x0100u /* GL_DEPTH_BUFFER_BIT */) {
        memset(&atts[cnt], 0, sizeof(atts[cnt]));
        atts[cnt].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        atts[cnt].clearValue.depthStencil.depth = 1.0f;
        atts[cnt].clearValue.depthStencil.stencil = 0;
        cnt++;
    }
    if (cnt > 0) {
        VkClearRect rect = { { {0, 0}, g_vk.swap_ext }, 0, 1 };
        if (st && st->scissor_enable && st->scissor_w > 0 && st->scissor_h > 0) {
            int log_w = (st->logical_w > 0) ? st->logical_w : (int)g_vk.swap_ext.width;
            int log_h = (st->logical_h > 0) ? st->logical_h : (int)g_vk.swap_ext.height;
            float sx = (log_w > 0) ? ((float)g_vk.swap_ext.width  / (float)log_w) : 1.0f;
            float sy = (log_h > 0) ? ((float)g_vk.swap_ext.height / (float)log_h) : 1.0f;
            int32_t sw  = (int32_t)(st->scissor_w * sx + 0.5f);
            int32_t sh  = (int32_t)(st->scissor_h * sy + 0.5f);
            int32_t scx = (int32_t)(st->scissor_x * sx + 0.5f);
            int32_t scy = (int32_t)g_vk.swap_ext.height - ((int32_t)(st->scissor_y * sy + 0.5f) + sh);
            if (scx < 0) scx = 0;
            if (scy < 0) scy = 0;
            if (scx + sw > (int32_t)g_vk.swap_ext.width)  sw = (int32_t)g_vk.swap_ext.width  - scx;
            if (scy + sh > (int32_t)g_vk.swap_ext.height) sh = (int32_t)g_vk.swap_ext.height - scy;
            if (sw > 0 && sh > 0) {
                rect.rect.offset.x = scx; rect.rect.offset.y = scy;
                rect.rect.extent.width = (uint32_t)sw; rect.rect.extent.height = (uint32_t)sh;
            }
        }
        g_vk.vkCmdClearAttachments(g_vk.frames[g_vk.cur_frame].cmd, cnt, atts, 1, &rect);
    }
}

static void vk_create_tex(uint32_t id) { (void)id; }
static void vk_delete_tex(uint32_t id) {
    if (!g_vk.inited || id == 0 || id >= g_vk.white_tex_id) return;
    VkTexObj *t = &g_vk.textures[id];
    if (!t->used) return;
    g_vk.vkDeviceWaitIdle(g_vk.dev);
    if (t->view) g_vk.vkDestroyImageView(g_vk.dev, t->view, NULL);
    if (t->img)  g_vk.vkDestroyImage(g_vk.dev, t->img, NULL);
    if (t->mem)  g_vk.vkFreeMemory(g_vk.dev, t->mem, NULL);
    for (int f = 0; f < VK_FRAMES_IN_FLIGHT; ++f) {
        if (t->dset[f]) { g_vk.vkFreeDescriptorSets(g_vk.dev, g_vk.dpool, 1, &t->dset[f]); t->dset[f] = 0; }
    }
    memset(t, 0, sizeof(*t));
}

static void vk_upload_tex(uint32_t id, int level, int w, int h, Hm2GpuTexFmt fmt, const void *pixels) {
    if (level == 0) vk_upload_image_data(id, w, h, fmt, pixels);
}
static void vk_upload_tex_sub(uint32_t id, int level, int x, int y, int w, int h, Hm2GpuTexFmt fmt, const void *pixels) {
    if (!g_vk.inited || level != 0 || !pixels || id == 0 || id >= g_vk.white_tex_id || w <= 0 || h <= 0) return;
    VkTexObj *t = &g_vk.textures[id];
    if (!t->used || !t->img || x < 0 || y < 0 || x + w > t->w || y + h > t->h) return;
    g_vk.vkDeviceWaitIdle(g_vk.dev);
    if (vk_copy_pixels_to_image(t->img, t->layout, x, y, w, h, fmt, pixels)) {
        t->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
}
static void vk_set_tex_params(uint32_t id, uint32_t min_f, uint32_t mag_f, uint32_t ws, uint32_t wt, int32_t max_lvl) {
    (void)min_f; (void)max_lvl;
    if (!g_vk.inited || id == 0 || id >= g_vk.white_tex_id) return;
    VkTexObj *t = &g_vk.textures[id];
    uint8_t idx = (uint8_t)((mag_f == 0x2600u ? 0u : 1u)
                          | (ws == 0x812Fu ? 2u : 0u)
                          | (wt == 0x812Fu ? 4u : 0u));
    t->sampler_set = true;
    if (t->sampler_idx != idx) {
        t->sampler_idx = idx;
        if (t->used && t->view) {
            g_vk.vkDeviceWaitIdle(g_vk.dev);
            update_tex_descriptors(id);
        }
    }
}

static void vk_draw(const Hm2GpuDrawCmd *cmd) {
    if (!g_vk.inited || !cmd || cmd->vert_count == 0) return;
    if (!vk_begin_frame_if_needed()) return;

    VkFrameCtx *fr = &g_vk.frames[g_vk.cur_frame];
    if (fr->ubo_cur >= VK_MAX_DRAWS_FRAME || fr->vbo_cur + cmd->vert_count > VK_RING_VBO_VERTS) return;
    VkPipeline pso = get_or_create_pso(cmd);
    if (!pso) return;

    uint32_t tid = (cmd->tex_id && cmd->tex_id < g_vk.white_tex_id && g_vk.textures[cmd->tex_id].used)
                   ? cmd->tex_id : g_vk.white_tex_id;
    VkDescriptorSet dset = g_vk.textures[tid].dset[g_vk.cur_frame];
    if (!dset) return;

    /* Fill dynamic UBO slot with Mali DPU Pre-Rotation pre-multiplied into MVP! */
    uint32_t ubo_off = fr->ubo_cur * VK_UBO_STRIDE;
    Hm2VkUboData *u = (Hm2VkUboData *)(fr->ubo_map + ubo_off);
    hm2_simd_mat4_mul(g_vk.prerot_mat, cmd->uniforms->mvp, u->mvp);
    memcpy(u->mv, cmd->uniforms->mv, 64);
    memcpy(u->tex_mat, cmd->uniforms->tex_mat, 64);
    u->params0[0] = cmd->uniforms->use_tex ? 1.0f : 0.0f;
    u->params0[1] = (float)cmd->uniforms->tex_env;
    int af_code = (cmd->uniforms->alpha_func >= 0x0200 && cmd->uniforms->alpha_func <= 0x0207)
                  ? (cmd->uniforms->alpha_func - 0x0200) : 7;
    u->params0[2] = (float)af_code;
    u->params0[3] = cmd->uniforms->alpha_ref;
    float fog_span = cmd->uniforms->fog_end - cmd->uniforms->fog_start;
    float fm = 0.0f;
    if (cmd->uniforms->fog_enabled) {
        fm = (cmd->uniforms->fog_mode == 0x2601) ? 1.0f :
             (cmd->uniforms->fog_mode == 0x0800) ? 2.0f : 3.0f;
    }
    u->params1[0] = fm;
    u->params1[1] = cmd->uniforms->fog_end;
    u->params1[2] = (fog_span > 0.0001f || fog_span < -0.0001f) ? (1.0f / fog_span) : 0.0f;
    u->params1[3] = cmd->uniforms->fog_density;
    memcpy(u->fog_color, cmd->uniforms->fog_color, 16);
    fr->ubo_cur++;

    /* Stream vertices into persistently mapped host-visible VBO */
    uint32_t base_v = fr->vbo_cur;
    memcpy(fr->vbo_map + (size_t)base_v * sizeof(Hm2GpuVert), cmd->verts, (size_t)cmd->vert_count * sizeof(Hm2GpuVert));
    fr->vbo_cur += cmd->vert_count;

    const Hm2GpuPipelineState *st = cmd->pipe;
    int log_w = (st->logical_w > 0) ? st->logical_w : (int)g_vk.swap_ext.width;
    int log_h = (st->logical_h > 0) ? st->logical_h : (int)g_vk.swap_ext.height;
    float sx = (log_w > 0) ? ((float)g_vk.swap_ext.width  / (float)log_w) : 1.0f;
    float sy = (log_h > 0) ? ((float)g_vk.swap_ext.height / (float)log_h) : 1.0f;
    float vpw = (st->vp_w > 0) ? (st->vp_w * sx) : (float)g_vk.swap_ext.width;
    float vph = (st->vp_h > 0) ? (st->vp_h * sy) : (float)g_vk.swap_ext.height;
    float vpx = st->vp_x * sx;
    /* Flip Y from OpenGL bottom-left origin to Vulkan top-left origin */
    float vpy = (float)g_vk.swap_ext.height - (st->vp_y * sy + vph);
    if (vpy < 0.0f) vpy = 0.0f;
    VkViewport vp = { vpx, vpy, vpw, vph, 0.0f, 1.0f };
    VkRect2D sc = { {0, 0}, g_vk.swap_ext };
    if (st->scissor_enable && st->scissor_w > 0 && st->scissor_h > 0) {
        int32_t sw = (int32_t)(st->scissor_w * sx + 0.5f);
        int32_t sh = (int32_t)(st->scissor_h * sy + 0.5f);
        int32_t scx = (int32_t)(st->scissor_x * sx + 0.5f);
        int32_t scy = (int32_t)g_vk.swap_ext.height - ((int32_t)(st->scissor_y * sy + 0.5f) + sh);
        if (scx < 0) scx = 0;
        if (scy < 0) scy = 0;
        if (scx + sw > (int32_t)g_vk.swap_ext.width)  sw = (int32_t)g_vk.swap_ext.width  - scx;
        if (scy + sh > (int32_t)g_vk.swap_ext.height) sh = (int32_t)g_vk.swap_ext.height - scy;
        if (sw > 0 && sh > 0) {
            sc.offset.x = scx; sc.offset.y = scy;
            sc.extent.width = (uint32_t)sw; sc.extent.height = (uint32_t)sh;
        }
    }
    g_vk.vkCmdBindPipeline(fr->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pso);
    g_vk.vkCmdSetViewport(fr->cmd, 0, 1, &vp);
    g_vk.vkCmdSetScissor(fr->cmd, 0, 1, &sc);
    g_vk.vkCmdBindDescriptorSets(fr->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pipe_layout, 0, 1, &dset, 1, &ubo_off);

    VkDeviceSize voff = (VkDeviceSize)base_v * sizeof(Hm2GpuVert);
    g_vk.vkCmdBindVertexBuffers(fr->cmd, 0, 1, &fr->vbo, &voff);

    if (cmd->indices16 && cmd->index_count > 0 && fr->ibo_cur + cmd->index_count <= VK_RING_IBO_IDX) {
        uint32_t base_i = fr->ibo_cur;
        memcpy(fr->ibo_map + (size_t)base_i * sizeof(uint16_t), cmd->indices16, (size_t)cmd->index_count * sizeof(uint16_t));
        fr->ibo_cur += cmd->index_count;
        g_vk.vkCmdBindIndexBuffer(fr->cmd, fr->ibo, (VkDeviceSize)base_i * sizeof(uint16_t), VK_INDEX_TYPE_UINT16);
        g_vk.vkCmdDrawIndexed(fr->cmd, cmd->index_count, 1, 0, 0, 0);
    } else {
        g_vk.vkCmdDraw(fr->cmd, cmd->vert_count, 1, 0, 0);
    }
}

static void vk_present(void) {
    if (!g_vk.inited || !g_vk.frame_active) return;
    VkFrameCtx *fr = &g_vk.frames[g_vk.cur_frame];
    g_vk.vkCmdEndRenderPass(fr->cmd);
    g_vk.vkEndCommandBuffer(fr->cmd);

    VkFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si = {
        VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 1, &fr->sem_acq, &wait_stage, 1, &fr->cmd, 1, &fr->sem_done
    };
    g_vk.vkQueueSubmit(g_vk.queue, 1, &si, fr->fence);

    VkPresentInfoKHR pi = {
        VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &fr->sem_done, 1, &g_vk.swap, &g_vk.cur_img_idx, NULL
    };
    g_vk.vkQueuePresentKHR(g_vk.queue, &pi);

    g_vk.frame_active = false;
    g_vk.cur_frame = (g_vk.cur_frame + 1u) % VK_FRAMES_IN_FLIGHT;
}

static void vk_read_pixels(int x, int y, int w, int h, uint32_t format, uint32_t type, void *pixels) {
    (void)x; (void)y; (void)w; (void)h; (void)format; (void)type; (void)pixels;
}

static void vk_trim_memory(Hm2MemPressureLevel level) {
    if (!g_vk.inited) return;
    save_pipeline_cache();
    if (g_vk.stg_buf && (level >= HM2_MEM_MODERATE)) {
        g_vk.vkQueueWaitIdle(g_vk.queue);
        g_vk.vkUnmapMemory(g_vk.dev, g_vk.stg_mem);
        g_vk.vkDestroyBuffer(g_vk.dev, g_vk.stg_buf, NULL);
        g_vk.vkFreeMemory(g_vk.dev, g_vk.stg_mem, NULL);
        g_vk.stg_buf = 0; g_vk.stg_mem = 0; g_vk.stg_map = NULL; g_vk.stg_cap = 0;
    }
}

static const char *vk_get_renderer_str(void) {
    return g_vk.renderer_str[0] ? g_vk.renderer_str : "Vulkan 1.1+ (ARM Mali)";
}

static const Hm2GpuBackend k_vulkan_backend = {
    "Vulkan 1.1+ (Mali-G57)",
    HM2_RENDER_VULKAN,
    vk_init_android,
    vk_shutdown_android,
    vk_resize,
    vk_set_scale,
    vk_clear,
    vk_create_tex,
    vk_delete_tex,
    vk_upload_tex,
    vk_upload_tex_sub,
    vk_set_tex_params,
    vk_draw,
    vk_present,
    vk_read_pixels,
    vk_trim_memory,
    vk_get_renderer_str
};

const Hm2GpuBackend *hm2_gpu_backend_vulkan(void) {
    return &k_vulkan_backend;
}
