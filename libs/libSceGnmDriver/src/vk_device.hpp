#pragma once
// The GPU library's Vulkan device (stage G3): instance, device and queue used to render draws.
//
// The Vulkan driver is loaded at run time (vulkan-1.dll / libvulkan.so.1), like the presenter
// in libSceVideoOut does, so the build needs only the Khronos headers. With
// PS4RL_VK_VALIDATION=1 the Khronos validation layer is enabled (Vulkan SDK); its errors and
// warnings are printed to stderr as "[ps4] VULKAN ..." lines, after a line saying it is on
// (2: information messages too).

#include <cstdint>
#include <string>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

namespace ps4::gnm::vk {

#define PS4_GNM_VK_INSTANCE_FUNCS(X)              \
    X(vkDestroyInstance)                          \
    X(vkEnumeratePhysicalDevices)                 \
    X(vkGetPhysicalDeviceProperties)              \
    X(vkGetPhysicalDeviceProperties2)             \
    X(vkGetPhysicalDeviceFeatures2)               \
    X(vkGetPhysicalDeviceQueueFamilyProperties)   \
    X(vkGetPhysicalDeviceMemoryProperties)        \
    X(vkGetPhysicalDeviceFormatProperties)        \
    X(vkGetPhysicalDeviceImageFormatProperties)   \
    X(vkGetPhysicalDeviceFeatures)                \
    X(vkEnumerateDeviceExtensionProperties)       \
    X(vkCreateDevice)                             \
    X(vkGetDeviceProcAddr)

#define PS4_GNM_VK_DEVICE_FUNCS(X)    \
    X(vkDestroyDevice)                \
    X(vkDeviceWaitIdle)               \
    X(vkGetDeviceQueue)               \
    X(vkQueueSubmit)                  \
    X(vkCreateCommandPool)            \
    X(vkAllocateCommandBuffers)       \
    X(vkResetCommandBuffer)           \
    X(vkBeginCommandBuffer)           \
    X(vkEndCommandBuffer)             \
    X(vkCreateFence)                  \
    X(vkWaitForFences)                \
    X(vkResetFences)                  \
    X(vkCreateImage)                  \
    X(vkDestroyImage)                 \
    X(vkDestroyImageView)             \
    X(vkDestroyFramebuffer)           \
    X(vkFreeMemory)                   \
    X(vkGetImageMemoryRequirements)   \
    X(vkBindImageMemory)              \
    X(vkCreateImageView)              \
    X(vkCreateBuffer)                 \
    X(vkGetBufferMemoryRequirements)  \
    X(vkBindBufferMemory)             \
    X(vkAllocateMemory)               \
    X(vkMapMemory)                    \
    X(vkInvalidateMappedMemoryRanges) \
    X(vkCreateRenderPass)             \
    X(vkCreateFramebuffer)            \
    X(vkCreateShaderModule)           \
    X(vkCreateDescriptorSetLayout)    \
    X(vkCreatePipelineLayout)         \
    X(vkCreateGraphicsPipelines)      \
    X(vkCreateComputePipelines)       \
    X(vkCmdDispatch)                  \
    X(vkCmdDispatchIndirect)          \
    X(vkCmdPushConstants)             \
    X(vkDestroyBuffer)                \
    X(vkCreateDescriptorPool)         \
    X(vkResetDescriptorPool)          \
    X(vkAllocateDescriptorSets)       \
    X(vkUpdateDescriptorSets)         \
    X(vkCreateSampler)                \
    X(vkCmdBeginRenderPass)           \
    X(vkCmdEndRenderPass)             \
    X(vkCmdBindPipeline)              \
    X(vkCmdBindDescriptorSets)        \
    X(vkCmdBindIndexBuffer)           \
    X(vkCmdSetViewport)               \
    X(vkCmdSetScissor)                \
    X(vkCmdSetStencilReference)       \
    X(vkCmdSetStencilCompareMask)     \
    X(vkCmdSetStencilWriteMask)       \
    X(vkCmdSetDepthBias)              \
    X(vkCmdSetDepthBounds)            \
    X(vkCmdDraw)                      \
    X(vkCmdDrawIndexed)               \
    X(vkCmdDrawIndirect)              \
    X(vkCmdDrawIndexedIndirect)       \
    X(vkCmdPipelineBarrier)           \
    X(vkCmdClearColorImage)           \
    X(vkCmdClearDepthStencilImage)    \
    X(vkCmdClearAttachments)          \
    X(vkCmdCopyImageToBuffer)         \
    X(vkCmdCopyBufferToImage)         \
    X(vkCmdCopyImage)                 \
    X(vkCmdCopyBuffer)                \
    X(vkCmdUpdateBuffer)              \
    X(vkCmdFillBuffer)                \
    X(vkCreateQueryPool)              \
    X(vkCmdResetQueryPool)            \
    X(vkCmdBeginQuery)                \
    X(vkCmdEndQuery)                  \
    X(vkCmdWriteTimestamp)            \
    X(vkGetQueryPoolResults)

/// The loaded device. Every function pointer of the lists above is a member.
struct Device {
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
    PFN_vkCreateInstance vkCreateInstance = nullptr;
#define PS4_GNM_VK_DECLARE(name) PFN_##name name = nullptr;
    PS4_GNM_VK_INSTANCE_FUNCS(PS4_GNM_VK_DECLARE)
    PS4_GNM_VK_DEVICE_FUNCS(PS4_GNM_VK_DECLARE)
#undef PS4_GNM_VK_DECLARE

    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queue_family = 0;
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceMemoryProperties memory{};
    std::string name;
    bool bc_textures = false;  // textureCompressionBC enabled
    bool independent_blend = false;  // independentBlend enabled
    bool depth_bias_clamp = false;   // depthBiasClamp enabled (PA_SU_POLY_OFFSET_CLAMP)
    bool depth_bounds = false;       // depthBounds enabled (DB_DEPTH_CONTROL.DEPTH_BOUNDS_ENABLE)
    bool depth_clamp = false;        // depthClamp enabled (PA_CL_CLIP_CNTL.ZCLIP_NEAR/FAR_DISABLE)
    bool anisotropy = false;         // samplerAnisotropy enabled
    bool geometry_shader = false;    // geometryShader enabled (rectangle lists)
    bool tessellation = false;       // tessellationShader enabled (tessellated draws)
    bool precise_occlusion = false;  // occlusionQueryPrecise enabled (sample counts, not just 0 / 1)
    uint32_t subgroup_size = 64;
    /// VK_EXT_external_memory_host: guest memory is imported, so the GPU reads and writes it
    /// in place (null when the device lacks the extension).
    PFN_vkGetMemoryHostPointerPropertiesEXT vkGetMemoryHostPointerPropertiesEXT = nullptr;
    VkDeviceSize import_alignment = 0;
    // VK_KHR_pipeline_executable_properties, enabled for PS4RL_GPU_PROFILE: the driver's
    // statistics of a pipeline (registers, spills...).
    bool pipeline_statistics = false;
    /// VK_EXT_attachment_feedback_loop_layout: a draw may sample the target it renders (each
    /// pixel reading its own texel), as the PS4's GPU does reading the memory it writes.
    bool feedback_loops = false;
    /// VK_NV_device_diagnostic_checkpoints, enabled for PS4RL_GPU_CHECKPOINTS=1: draws and
    /// dispatches leave a marker (their program hashes) the driver reports after a device loss.
    PFN_vkCmdSetCheckpointNV vkCmdSetCheckpointNV = nullptr;
    PFN_vkGetQueueCheckpointDataNV vkGetQueueCheckpointDataNV = nullptr;
    PFN_vkGetDeviceFaultInfoEXT vkGetDeviceFaultInfoEXT = nullptr;  // VK_EXT_device_fault (same switch)
    PFN_vkGetPipelineExecutablePropertiesKHR vkGetPipelineExecutablePropertiesKHR = nullptr;
    PFN_vkGetPipelineExecutableStatisticsKHR vkGetPipelineExecutableStatisticsKHR = nullptr;

    /// A memory type index with `flags` among `bits`; throws when none fits.
    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags flags) const;
};

/// The process's renderer device, created on first use. Throws std::runtime_error with the
/// reason when the host has no usable Vulkan driver (the renderer then stays off).
Device& device();

/// Throws std::runtime_error("<what>: VkResult n") unless r is VK_SUCCESS.
void check(VkResult r, const char* what);

}  // namespace ps4::gnm::vk
