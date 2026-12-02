// The GPU library's Vulkan device (see vk_device.hpp).

#include "vk_device.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <dlfcn.h>
#endif

namespace ps4::gnm::vk {

void check(VkResult r, const char* what) {
    if (r != VK_SUCCESS) throw std::runtime_error(std::string(what) + ": VkResult " + std::to_string(static_cast<int>(r)));
}

uint32_t Device::memory_type(uint32_t bits, VkMemoryPropertyFlags flags) const {
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) != 0 && (memory.memoryTypes[i].propertyFlags & flags) == flags) return i;
    }
    throw std::runtime_error("Vulkan: no memory type with flags " + std::to_string(flags));
}

namespace {

std::string validation_line(const char* severity, const char* id_name, const char* message) {
    return std::string("[ps4] VULKAN ") + severity + ": " + (id_name != nullptr ? id_name : "(no id)") + ": " +
           (message != nullptr ? message : "");
}

// The validation layer's messages (PS4RL_VK_VALIDATION=1), on whichever thread made the call.
VKAPI_ATTR VkBool32 VKAPI_CALL validation_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                                                  const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    static std::mutex lock;
    static std::map<int32_t, uint32_t> seen;  // message id -> times shown
    static uint32_t lines = 0;
    if (data == nullptr) return VK_FALSE;
    const std::lock_guard<std::mutex> guard(lock);
    uint32_t& times = seen[data->messageIdNumber];
    if (++times > 8 || lines >= 400) return VK_FALSE;
    ++lines;
    const char* kind = (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0     ? "error"
                       : (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0 ? "warning"
                                                                                           : "info";
    const std::string line = validation_line(kind, data->pMessageIdName, data->pMessage);
    std::fprintf(stderr, "%s%s\n", line.c_str(), times == 8 ? " (this message is not shown again)" : lines == 400 ? " (no more validation lines)" : "");
    std::fflush(stderr);
    return VK_FALSE;  // (never abort the call)
}

std::unique_ptr<Device> create() {
    auto d = std::make_unique<Device>();
#if defined(_WIN32)
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    if (lib == nullptr) throw std::runtime_error("vulkan-1.dll not found (no Vulkan driver)");
    d->vkGetInstanceProcAddr =
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(GetProcAddress(lib, "vkGetInstanceProcAddr")));
#else
    void* lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (lib == nullptr) throw std::runtime_error("libvulkan.so.1 not found (no Vulkan driver)");
    d->vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
#endif
    if (d->vkGetInstanceProcAddr == nullptr) throw std::runtime_error("Vulkan loader without vkGetInstanceProcAddr");
    d->vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(d->vkGetInstanceProcAddr(nullptr, "vkCreateInstance"));

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "ps4-relinker";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    const char* layer = "VK_LAYER_KHRONOS_validation";
    const char* validation = std::getenv("PS4RL_VK_VALIDATION");
    const bool validate = validation != nullptr && (*validation == '1' || *validation == '2');
    const bool verbose = validate && *validation == '2';  // 2: information messages too (to check the routing)
    // With validation, the layer's messages go to stderr through a debug-utils messenger (the
    // layer's own default is stdout, which is lost when a run is ended from outside): errors
    // and warnings, each distinct message id up to 8 times, 400 lines at most. The line saying
    // it is on makes a quiet log conclusive.
    const char* debug_utils = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    VkDebugUtilsMessengerCreateInfoEXT messenger{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
    messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
    if (verbose) {
        messenger.messageSeverity |= VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT;
        messenger.messageType |= VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    }
    messenger.pfnUserCallback = validation_message;
    if (validate) {
        ici.enabledLayerCount = 1;
        ici.ppEnabledLayerNames = &layer;
        ici.enabledExtensionCount = 1;
        ici.ppEnabledExtensionNames = &debug_utils;
        ici.pNext = &messenger;  // (instance creation itself is covered too)
    }
    check(d->vkCreateInstance(&ici, nullptr, &d->instance), "vkCreateInstance");
    if (validate) {
        const auto create_messenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            d->vkGetInstanceProcAddr(d->instance, "vkCreateDebugUtilsMessengerEXT"));
        VkDebugUtilsMessengerEXT handle = VK_NULL_HANDLE;  // lives as long as the instance (the process)
        const bool on = create_messenger != nullptr && create_messenger(d->instance, &messenger, nullptr, &handle) == VK_SUCCESS;
        std::fprintf(stderr, "[ps4] Vulkan validation: %s\n",
                     on ? "on (errors and warnings follow as [ps4] VULKAN lines)" : "layer loaded, but its messages cannot be routed to stderr");
        std::fflush(stderr);
    }
#define PS4_GNM_VK_LOAD(name)                                                                                     \
    d->name = reinterpret_cast<PFN_##name>(d->vkGetInstanceProcAddr(d->instance, #name));                       \
    if (d->name == nullptr) throw std::runtime_error("Vulkan: missing " #name);
    PS4_GNM_VK_INSTANCE_FUNCS(PS4_GNM_VK_LOAD)
#undef PS4_GNM_VK_LOAD

    // A GPU with a graphics queue; discrete GPUs first, like the presenter's choice.
    uint32_t count = 0;
    d->vkEnumeratePhysicalDevices(d->instance, &count, nullptr);
    std::vector<VkPhysicalDevice> gpus(count);
    d->vkEnumeratePhysicalDevices(d->instance, &count, gpus.data());
    int best = -1;
    for (VkPhysicalDevice g : gpus) {
        VkPhysicalDeviceProperties p;
        d->vkGetPhysicalDeviceProperties(g, &p);
        uint32_t qn = 0;
        d->vkGetPhysicalDeviceQueueFamilyProperties(g, &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qn);
        d->vkGetPhysicalDeviceQueueFamilyProperties(g, &qn, qs.data());
        for (uint32_t q = 0; q < qn; ++q) {
            if (!(qs[q].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
            const int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 : 1;
            if (score > best) {
                best = score;
                d->gpu = g;
                d->queue_family = q;
                d->properties = p;
            }
            break;
        }
    }
    if (d->gpu == VK_NULL_HANDLE) throw std::runtime_error("Vulkan: no GPU with a graphics queue");
    d->name = d->properties.deviceName;
    d->vkGetPhysicalDeviceMemoryProperties(d->gpu, &d->memory);

    // Translated shaders use subgroup ballot and shuffle in vertex and fragment shaders.
    VkPhysicalDeviceSubgroupProperties sub{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceExternalMemoryHostPropertiesEXT host{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    std::vector<const char*> extensions;
    bool host_import = false, statistics = false, feedback = false, unified_layouts = false, image_robustness = false,
         checkpoints = false, device_fault = false;
    {
        uint32_t n = 0;
        d->vkEnumerateDeviceExtensionProperties(d->gpu, nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> exts(n);
        d->vkEnumerateDeviceExtensionProperties(d->gpu, nullptr, &n, exts.data());
        for (const auto& e : exts) {
            if (std::strcmp(e.extensionName, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME) == 0) {
                extensions.push_back(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
                sub.pNext = &host;
                host_import = true;
            }
            if (std::strcmp(e.extensionName, VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME) == 0) feedback = true;
            if (std::strcmp(e.extensionName, VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME) == 0) unified_layouts = true;
            if (std::strcmp(e.extensionName, VK_EXT_IMAGE_ROBUSTNESS_EXTENSION_NAME) == 0) image_robustness = true;
            if (std::strcmp(e.extensionName, VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME) == 0 && std::getenv("PS4RL_GPU_CHECKPOINTS") != nullptr) {
                extensions.push_back(VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME);
                checkpoints = true;
            }
            if (std::strcmp(e.extensionName, VK_EXT_DEVICE_FAULT_EXTENSION_NAME) == 0 && std::getenv("PS4RL_GPU_CHECKPOINTS") != nullptr) {
                device_fault = true;
            }
            if (std::strcmp(e.extensionName, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME) == 0 && std::getenv("PS4RL_GPU_PROFILE") != nullptr) {
                extensions.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
                statistics = true;
            }
        }
    }
    p2.pNext = &sub;
    d->vkGetPhysicalDeviceProperties2(d->gpu, &p2);
    const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkSubgroupFeatureFlags ops = VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT;
    if ((sub.supportedStages & stages) != stages || (sub.supportedOperations & ops) != ops || sub.subgroupSize > 64) {
        std::fprintf(stderr, "[ps4] GPU: %s lacks subgroup ballot/shuffle in vertex and pixel shaders (size %u); shaders "
                             "with lane masks may misrender\n", d->name.c_str(), sub.subgroupSize);
    }

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = d->queue_family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    // Block-compressed textures (BC1-BC5) are what titles mostly sample.
    VkPhysicalDeviceFeatures supported{}, enabled{};
    d->vkGetPhysicalDeviceFeatures(d->gpu, &supported);
    enabled.textureCompressionBC = supported.textureCompressionBC;
    d->bc_textures = supported.textureCompressionBC == VK_TRUE;
    // Each render target has its own CB_BLENDn_CONTROL.
    enabled.independentBlend = supported.independentBlend;
    enabled.dualSrcBlend = supported.dualSrcBlend;  // CB blend factors SRC1_* (15-18)
    enabled.shaderFloat64 = supported.shaderFloat64;  // V_*_F64
    d->independent_blend = supported.independentBlend == VK_TRUE;
    enabled.depthBiasClamp = supported.depthBiasClamp;
    d->depth_bias_clamp = supported.depthBiasClamp == VK_TRUE;
    // DB_DEPTH_CONTROL.DEPTH_BOUNDS_ENABLE (a title's shadow cascades each touch only the
    // pixels of their depth slice).
    enabled.depthBounds = supported.depthBounds;
    d->depth_bounds = supported.depthBounds == VK_TRUE;
    enabled.depthClamp = supported.depthClamp;  // PA_CL_CLIP_CNTL ZCLIP_*_DISABLE
    d->depth_clamp = supported.depthClamp == VK_TRUE;
    // S# MAX_ANISO_RATIO; cube arrays for array cube views.
    enabled.samplerAnisotropy = supported.samplerAnisotropy;
    d->anisotropy = supported.samplerAnisotropy == VK_TRUE;
    enabled.imageCubeArray = supported.imageCubeArray;
    // Shaders store to buffers in every stage; out-of-range accesses read 0 or are dropped.
    enabled.robustBufferAccess = supported.robustBufferAccess;
    enabled.fragmentStoresAndAtomics = supported.fragmentStoresAndAtomics;
    enabled.vertexPipelineStoresAndAtomics = supported.vertexPipelineStoresAndAtomics;
    enabled.shaderStorageImageWriteWithoutFormat = supported.shaderStorageImageWriteWithoutFormat;  // IMAGE_STORE
    enabled.geometryShader = supported.geometryShader;  // rectangle lists (rect_list_geometry_shader)
    d->geometry_shader = supported.geometryShader == VK_TRUE;
    enabled.tessellationShader = supported.tessellationShader;  // tessellated draws (LS / HS / domain shader)
    d->tessellation = supported.tessellationShader == VK_TRUE;
    enabled.occlusionQueryPrecise = supported.occlusionQueryPrecise;  // occlusion counter dumps (ZPASS_DONE)
    d->precise_occlusion = supported.occlusionQueryPrecise == VK_TRUE;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR executables{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
    executables.pipelineExecutableInfo = VK_TRUE;
    if (statistics) dci.pNext = &executables;
    // Feedback loops (see the header). Targets stay in the GENERAL layout, which the unified
    // image layouts extension makes valid for them where the driver has it.
    VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT loops{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_FEATURES_EXT};
    loops.attachmentFeedbackLoopLayout = VK_TRUE;
    VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR unified{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR};
    unified.unifiedImageLayouts = VK_TRUE;
    if (feedback) {
        extensions.push_back(VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME);
        loops.pNext = const_cast<void*>(dci.pNext);
        dci.pNext = &loops;
        d->feedback_loops = true;
        if (unified_layouts) {
            extensions.push_back(VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME);
            unified.pNext = const_cast<void*>(dci.pNext);
            dci.pNext = &unified;
        }
    }
    // Image accesses out of range read 0 and stores there are dropped, as on the GPU titles
    // were made for (a store into a stand-in image is out of range almost everywhere; left
    // undefined, a driver may lose the device over it - Bloodborne's first seconds did).
    VkPhysicalDeviceImageRobustnessFeaturesEXT robust_images{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_ROBUSTNESS_FEATURES_EXT};
    if (image_robustness) {
        VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        f2.pNext = &robust_images;
        d->vkGetPhysicalDeviceFeatures2(d->gpu, &f2);
        if (robust_images.robustImageAccess == VK_TRUE) {
            extensions.push_back(VK_EXT_IMAGE_ROBUSTNESS_EXTENSION_NAME);
            robust_images.pNext = const_cast<void*>(dci.pNext);
            dci.pNext = &robust_images;
        }
    }
    // VK_EXT_device_fault (with PS4RL_GPU_CHECKPOINTS): after a device loss, what the GPU faulted on.
    VkPhysicalDeviceFaultFeaturesEXT fault{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
    if (device_fault) {
        VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        f2.pNext = &fault;
        d->vkGetPhysicalDeviceFeatures2(d->gpu, &f2);
        if (fault.deviceFault == VK_TRUE) {
            extensions.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
            fault.deviceFaultVendorBinary = VK_FALSE;
            fault.pNext = const_cast<void*>(dci.pNext);
            dci.pNext = &fault;
        } else {
            device_fault = false;
        }
    }
    dci.pEnabledFeatures = &enabled;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    dci.ppEnabledExtensionNames = extensions.data();
    check(d->vkCreateDevice(d->gpu, &dci, nullptr, &d->device), "vkCreateDevice");
#define PS4_GNM_VK_LOAD(name)                                                                                     \
    d->name = reinterpret_cast<PFN_##name>(d->vkGetDeviceProcAddr(d->device, #name));                           \
    if (d->name == nullptr) throw std::runtime_error("Vulkan: missing " #name);
    PS4_GNM_VK_DEVICE_FUNCS(PS4_GNM_VK_LOAD)
#undef PS4_GNM_VK_LOAD
    d->vkGetDeviceQueue(d->device, d->queue_family, 0, &d->queue);
    if (device_fault) {
        d->vkGetDeviceFaultInfoEXT = reinterpret_cast<PFN_vkGetDeviceFaultInfoEXT>(d->vkGetDeviceProcAddr(d->device, "vkGetDeviceFaultInfoEXT"));
    }
    if (checkpoints) {
        d->vkCmdSetCheckpointNV = reinterpret_cast<PFN_vkCmdSetCheckpointNV>(d->vkGetDeviceProcAddr(d->device, "vkCmdSetCheckpointNV"));
        d->vkGetQueueCheckpointDataNV =
            reinterpret_cast<PFN_vkGetQueueCheckpointDataNV>(d->vkGetDeviceProcAddr(d->device, "vkGetQueueCheckpointDataNV"));
    }
    if (statistics) {
        d->vkGetPipelineExecutablePropertiesKHR = reinterpret_cast<PFN_vkGetPipelineExecutablePropertiesKHR>(
            d->vkGetDeviceProcAddr(d->device, "vkGetPipelineExecutablePropertiesKHR"));
        d->vkGetPipelineExecutableStatisticsKHR = reinterpret_cast<PFN_vkGetPipelineExecutableStatisticsKHR>(
            d->vkGetDeviceProcAddr(d->device, "vkGetPipelineExecutableStatisticsKHR"));
        d->pipeline_statistics = d->vkGetPipelineExecutablePropertiesKHR != nullptr && d->vkGetPipelineExecutableStatisticsKHR != nullptr;
    }
    if (host_import) {
        d->vkGetMemoryHostPointerPropertiesEXT = reinterpret_cast<PFN_vkGetMemoryHostPointerPropertiesEXT>(
            d->vkGetDeviceProcAddr(d->device, "vkGetMemoryHostPointerPropertiesEXT"));
        d->import_alignment = host.minImportedHostPointerAlignment;
    }
    d->subgroup_size = sub.subgroupSize;
    std::fprintf(stderr, "[ps4] GPU: rendering with %s (subgroup size %u)\n", d->name.c_str(), sub.subgroupSize);
    return d;
}

}  // namespace

Device& device() {
    // Never destroyed: process-lifetime, like the GPU queues.
    static Device* d = create().release();
    return *d;
}

}  // namespace ps4::gnm::vk
