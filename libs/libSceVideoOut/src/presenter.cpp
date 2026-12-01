// Presenter: Win32 window + Vulkan swapchain on a dedicated thread (see presenter.hpp).

#include "presenter.hpp"

#include "ps4/libSceVideoOut.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <future>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  define VK_USE_PLATFORM_WIN32_KHR
#endif
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

namespace ps4::videoout {

#if !defined(_WIN32)

struct Presenter::Impl {};
std::unique_ptr<Presenter> Presenter::create(uint32_t, uint32_t, const std::string&) {
    throw std::runtime_error("video output: no presenter for this host platform yet (Windows only)");
}
Presenter::Presenter(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Presenter::~Presenter() = default;
void Presenter::present(const void*, uint32_t, uint32_t, uint32_t) {
    throw std::runtime_error("video output: no presenter for this host platform yet (Windows only)");
}
uint64_t Presenter::wait_idle() { throw std::runtime_error("video output: no presenter for this host platform yet"); }
std::string Presenter::device_name() const { return "none"; }

#else

namespace {

// ---- Vulkan entry points, loaded from the driver at run time --------------------------------
#define PS4_VK_INSTANCE_FUNCS(X)                     \
    X(vkDestroyInstance)                             \
    X(vkEnumeratePhysicalDevices)                    \
    X(vkGetPhysicalDeviceProperties)                 \
    X(vkGetPhysicalDeviceQueueFamilyProperties)      \
    X(vkGetPhysicalDeviceMemoryProperties)           \
    X(vkGetPhysicalDeviceFormatProperties)           \
    X(vkGetPhysicalDeviceSurfaceSupportKHR)          \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)     \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR)          \
    X(vkCreateWin32SurfaceKHR)                       \
    X(vkDestroySurfaceKHR)                           \
    X(vkCreateDevice)                                \
    X(vkGetDeviceProcAddr)

#define PS4_VK_DEVICE_FUNCS(X)          \
    X(vkDestroyDevice)                  \
    X(vkDeviceWaitIdle)                 \
    X(vkGetDeviceQueue)                 \
    X(vkCreateSwapchainKHR)             \
    X(vkDestroySwapchainKHR)            \
    X(vkGetSwapchainImagesKHR)          \
    X(vkAcquireNextImageKHR)            \
    X(vkQueuePresentKHR)                \
    X(vkQueueSubmit)                    \
    X(vkCreateCommandPool)              \
    X(vkDestroyCommandPool)             \
    X(vkAllocateCommandBuffers)         \
    X(vkBeginCommandBuffer)             \
    X(vkEndCommandBuffer)               \
    X(vkResetCommandBuffer)             \
    X(vkCmdPipelineBarrier)             \
    X(vkCmdCopyBufferToImage)           \
    X(vkCmdBlitImage)                   \
    X(vkCmdClearColorImage)             \
    X(vkCreateFence)                    \
    X(vkDestroyFence)                   \
    X(vkWaitForFences)                  \
    X(vkResetFences)                    \
    X(vkCreateSemaphore)                \
    X(vkDestroySemaphore)               \
    X(vkCreateBuffer)                   \
    X(vkDestroyBuffer)                  \
    X(vkGetBufferMemoryRequirements)    \
    X(vkBindBufferMemory)               \
    X(vkCreateImage)                    \
    X(vkDestroyImage)                   \
    X(vkGetImageMemoryRequirements)     \
    X(vkBindImageMemory)                \
    X(vkAllocateMemory)                 \
    X(vkFreeMemory)                     \
    X(vkMapMemory)                      \
    X(vkUnmapMemory)

struct Vk {
    HMODULE dll = nullptr;
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
    PFN_vkCreateInstance vkCreateInstance = nullptr;
#define PS4_VK_DECLARE(name) PFN_##name name = nullptr;
    PS4_VK_INSTANCE_FUNCS(PS4_VK_DECLARE)
    PS4_VK_DEVICE_FUNCS(PS4_VK_DECLARE)
#undef PS4_VK_DECLARE
};

void check(VkResult r, const char* what) {
    if (r != VK_SUCCESS) throw std::runtime_error(std::string("video output: ") + what + " failed (VkResult " +
                                                  std::to_string(static_cast<int>(r)) + ")");
}

struct Frame {
    std::vector<uint8_t> pixels;  // empty: black
    uint32_t width = 0, height = 0, pitch = 0;
};

LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

}  // namespace

struct Presenter::Impl {
    // ---- shared with callers (guarded by lock) ----
    std::mutex lock;
    std::condition_variable changed;
    std::deque<Frame> queue;
    uint64_t queued = 0;     // frames handed to present()
    uint64_t presented = 0;  // frames the thread finished with
    bool stop = false;

    // ---- owned by the presenter thread ----
    std::thread thread;
    uint32_t client_w = 0, client_h = 0;
    std::wstring title;
    HWND hwnd = nullptr;
    bool resized = false;
    // Full screen: the window without a frame over the whole of its monitor (the frame is
    // scaled to it as to any window size). PS4RL_FULLSCREEN=1 starts that way; F11 switches.
    bool fullscreen = false;
    WINDOWPLACEMENT windowed{};  // where the window was before it went full screen
    void set_fullscreen(bool on);
    Vk vk;
    VkInstance instance = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    std::string gpu_name;
    uint32_t queue_family = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue_handle = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat swap_format = VK_FORMAT_UNDEFINED;
    VkExtent2D swap_extent{};
    std::vector<VkImage> swap_images;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkSemaphore acquired = VK_NULL_HANDLE, rendered = VK_NULL_HANDLE;
    std::vector<VkSemaphore> rendered_per_image;  // signalled by the copy into each swapchain image
    // Upload path for frames.
    VkBuffer staging = VK_NULL_HANDLE;
    VkDeviceMemory staging_mem = VK_NULL_HANDLE;
    void* staging_ptr = nullptr;
    VkDeviceSize staging_size = 0;
    VkImage frame_image = VK_NULL_HANDLE;
    VkDeviceMemory frame_mem = VK_NULL_HANDLE;
    uint32_t frame_w = 0, frame_h = 0;

    void run(std::promise<void>& ready);
    void init_window();
    void init_vulkan();
    void create_swapchain();
    void destroy_swapchain();
    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags flags) const;
    void ensure_upload(uint32_t w, uint32_t h);
    void draw(const Frame& f);
    void shutdown();
    void pump_messages();
};

namespace {

LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* impl = reinterpret_cast<Presenter::Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_SIZE:
            if (impl != nullptr) impl->resized = true;
            return 0;
        case WM_KEYDOWN:
            if (impl != nullptr && wp == VK_F11 && (lp & (1 << 30)) == 0) {  // (not while held)
                impl->set_fullscreen(!impl->fullscreen);
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        case WM_SETCURSOR:
            if (impl != nullptr && impl->fullscreen && LOWORD(lp) == HTCLIENT) {  // no pointer over the picture
                SetCursor(nullptr);
                return TRUE;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        case WM_CLOSE:
            std::fprintf(stderr, "[ps4] video output window closed: exiting\n");
            std::fflush(stderr);
            ExitProcess(0);
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

// PS4RL_MONITOR: the work area of monitor number `wanted` - 1 is the primary one, the others
// count from 2 in the order the system lists them.
struct MonitorPick {
    int wanted = 0, others = 0;
    bool found = false;
    RECT work{};
};
BOOL CALLBACK pick_monitor(HMONITOR monitor, HDC, LPRECT, LPARAM param) {
    auto* pick = reinterpret_cast<MonitorPick*>(param);
    MONITORINFO mi{};
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(monitor, &mi)) return TRUE;
    const int number = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0 ? 1 : ++pick->others + 1;
    if (number != pick->wanted) return TRUE;
    pick->work = mi.rcWork;
    pick->found = true;
    return FALSE;
}

void barrier(const Vk& vk, VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
             VkAccessFlags src_access, VkAccessFlags dst_access) {
    VkImageMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = src_access;
    b.dstAccessMask = dst_access;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vk.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0,
                            nullptr, 0, nullptr, 1, &b);
}

}  // namespace

void Presenter::Impl::init_window() {
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &window_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.lpszClassName = L"ps4rl_video_out";
    RegisterClassExW(&wc);  // fails harmlessly if already registered
    RECT r{0, 0, static_cast<LONG>(client_w), static_cast<LONG>(client_h)};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT, w = r.right - r.left, h = r.bottom - r.top;
    // PS4RL_MONITOR=<n> (ps4/libSceVideoOut.h): on that monitor, and shown without activating.
    bool quiet = false;
    if (const char* v = std::getenv("PS4RL_MONITOR"); v != nullptr && std::atoi(v) >= 1) {
        MonitorPick pick;
        pick.wanted = std::atoi(v);
        EnumDisplayMonitors(nullptr, nullptr, &pick_monitor, reinterpret_cast<LPARAM>(&pick));
        if (pick.found) {
            const ps4::libSceVideoOut::WindowPlace at =
                ps4::libSceVideoOut::window_place(pick.work.left, pick.work.top, pick.work.right, pick.work.bottom, w, h);
            x = at.x;
            y = at.y;
            w = at.width;
            h = at.height;
            quiet = true;
        } else {
            std::fprintf(stderr, "[ps4] video output: PS4RL_MONITOR=%s: no such monitor (%d found); the window opens where the system puts it\n",
                         v, pick.others + 1);
        }
    }
    hwnd = CreateWindowExW(quiet ? WS_EX_NOACTIVATE : 0, wc.lpszClassName, title.c_str(), WS_OVERLAPPEDWINDOW, x, y, w, h, nullptr, nullptr,
                           inst, nullptr);
    if (hwnd == nullptr) throw std::runtime_error("video output: cannot create the window");
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    ShowWindow(hwnd, quiet ? SW_SHOWNOACTIVATE : SW_SHOW);
    // (Only its opening is quiet: clicked, it takes the keyboard like any window.)
    if (quiet) SetWindowLongPtrW(hwnd, GWL_EXSTYLE, GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & ~static_cast<LONG_PTR>(WS_EX_NOACTIVATE));
    if (const char* v = std::getenv("PS4RL_FULLSCREEN"); v != nullptr && *v != '\0' && *v != '0') set_fullscreen(true);
}

void Presenter::Impl::set_fullscreen(bool on) {
    if (on == fullscreen || hwnd == nullptr) return;
    if (on) {
        windowed.length = sizeof windowed;
        MONITORINFO mi{};
        mi.cbSize = sizeof mi;
        if (!GetWindowPlacement(hwnd, &windowed) || !GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) return;
        SetWindowLongPtrW(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
    } else {
        SetWindowLongPtrW(hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        SetWindowPlacement(hwnd, &windowed);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    fullscreen = on;
    resized = true;  // (the swapchain is made again for the new size)
}

void Presenter::Impl::init_vulkan() {
    vk.dll = LoadLibraryW(L"vulkan-1.dll");
    if (vk.dll == nullptr) {
        throw std::runtime_error("video output: no Vulkan driver (vulkan-1.dll not found); a Vulkan 1.1 GPU driver is required");
    }
    vk.vkGetInstanceProcAddr =
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(GetProcAddress(vk.dll, "vkGetInstanceProcAddr")));
    if (vk.vkGetInstanceProcAddr == nullptr) throw std::runtime_error("video output: vulkan-1.dll lacks vkGetInstanceProcAddr");
    vk.vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(vk.vkGetInstanceProcAddr(nullptr, "vkCreateInstance"));

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "ps4-relinker title";
    app.pEngineName = "ps4-relinker";
    app.apiVersion = VK_API_VERSION_1_1;
    const char* exts[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = exts;
    check(vk.vkCreateInstance(&ici, nullptr, &instance), "vkCreateInstance");
#define PS4_VK_LOAD_INSTANCE(name)                                                                    \
    vk.name = reinterpret_cast<PFN_##name>(vk.vkGetInstanceProcAddr(instance, #name));               \
    if (vk.name == nullptr) throw std::runtime_error("video output: missing Vulkan function " #name);
    PS4_VK_INSTANCE_FUNCS(PS4_VK_LOAD_INSTANCE)
#undef PS4_VK_LOAD_INSTANCE

    VkWin32SurfaceCreateInfoKHR sci{};
    sci.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    sci.hinstance = GetModuleHandleW(nullptr);
    sci.hwnd = hwnd;
    check(vk.vkCreateWin32SurfaceKHR(instance, &sci, nullptr, &surface), "vkCreateWin32SurfaceKHR");

    // A device with a queue that can draw (transfer/blit) and present to the window; prefer a
    // discrete GPU.
    uint32_t n = 0;
    vk.vkEnumeratePhysicalDevices(instance, &n, nullptr);
    std::vector<VkPhysicalDevice> gpus(n);
    vk.vkEnumeratePhysicalDevices(instance, &n, gpus.data());
    int best_score = -1;
    for (VkPhysicalDevice g : gpus) {
        uint32_t qn = 0;
        vk.vkGetPhysicalDeviceQueueFamilyProperties(g, &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qn);
        vk.vkGetPhysicalDeviceQueueFamilyProperties(g, &qn, qs.data());
        for (uint32_t q = 0; q < qn; ++q) {
            VkBool32 can_present = VK_FALSE;
            vk.vkGetPhysicalDeviceSurfaceSupportKHR(g, q, surface, &can_present);
            if (!(qs[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !can_present) continue;
            VkPhysicalDeviceProperties props;
            vk.vkGetPhysicalDeviceProperties(g, &props);
            const int score = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 : 1;
            if (score > best_score) {
                best_score = score;
                gpu = g;
                queue_family = q;
                gpu_name = props.deviceName;
            }
            break;
        }
    }
    if (gpu == VK_NULL_HANDLE) throw std::runtime_error("video output: no Vulkan GPU can present to a window");

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = queue_family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    const char* dev_exts[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = dev_exts;
    check(vk.vkCreateDevice(gpu, &dci, nullptr, &device), "vkCreateDevice");
#define PS4_VK_LOAD_DEVICE(name)                                                                     \
    vk.name = reinterpret_cast<PFN_##name>(vk.vkGetDeviceProcAddr(device, #name));                   \
    if (vk.name == nullptr) throw std::runtime_error("video output: missing Vulkan function " #name);
    PS4_VK_DEVICE_FUNCS(PS4_VK_LOAD_DEVICE)
#undef PS4_VK_LOAD_DEVICE
    vk.vkGetDeviceQueue(device, queue_family, 0, &queue_handle);

    VkCommandPoolCreateInfo pci{};
    pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = queue_family;
    check(vk.vkCreateCommandPool(device, &pci, nullptr, &pool), "vkCreateCommandPool");
    VkCommandBufferAllocateInfo cai{};
    cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    check(vk.vkAllocateCommandBuffers(device, &cai, &cmd), "vkAllocateCommandBuffers");
    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    check(vk.vkCreateFence(device, &fci, nullptr, &fence), "vkCreateFence");
    VkSemaphoreCreateInfo semi{};
    semi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    check(vk.vkCreateSemaphore(device, &semi, nullptr, &acquired), "vkCreateSemaphore");
    check(vk.vkCreateSemaphore(device, &semi, nullptr, &rendered), "vkCreateSemaphore");
    create_swapchain();
}

void Presenter::Impl::create_swapchain() {
    VkSurfaceCapabilitiesKHR caps;
    check(vk.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps), "surface capabilities");
    uint32_t fn = 0;
    vk.vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &fn, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(fn);
    vk.vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &fn, formats.data());
    VkSurfaceFormatKHR chosen = formats.empty() ? VkSurfaceFormatKHR{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}
                                                : formats[0];
    for (const auto& f : formats) {  // the title's pixels are sRGB-encoded: keep them that way
        if (f.format == VK_FORMAT_B8G8R8A8_SRGB || f.format == VK_FORMAT_R8G8B8A8_SRGB) {
            chosen = f;
            break;
        }
    }
    swap_format = chosen.format;
    swap_extent = caps.currentExtent;
    if (swap_extent.width == 0xFFFFFFFFu) swap_extent = {client_w, client_h};
    if (swap_extent.width == 0 || swap_extent.height == 0) return;  // minimized: nothing to draw into
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        throw std::runtime_error("video output: the swapchain cannot be a transfer destination on this GPU");
    }
    VkSwapchainCreateInfoKHR ci{};
    ci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    ci.surface = surface;
    ci.minImageCount = std::max<uint32_t>(caps.minImageCount, 2);
    if (caps.maxImageCount != 0) ci.minImageCount = std::min(ci.minImageCount, caps.maxImageCount);
    ci.imageFormat = chosen.format;
    ci.imageColorSpace = chosen.colorSpace;
    ci.imageExtent = swap_extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;  // always available; paces to the display
    ci.clipped = VK_TRUE;
    check(vk.vkCreateSwapchainKHR(device, &ci, nullptr, &swapchain), "vkCreateSwapchainKHR");
    uint32_t in = 0;
    vk.vkGetSwapchainImagesKHR(device, swapchain, &in, nullptr);
    swap_images.resize(in);
    vk.vkGetSwapchainImagesKHR(device, swapchain, &in, swap_images.data());
    // One "copied" semaphore per swapchain image: a present may still wait on the one of an
    // image shown earlier, so signalling a single shared one again is not allowed (the
    // validation layer reports it; Bloodborne, windowed).
    rendered_per_image.assign(in, VK_NULL_HANDLE);
    VkSemaphoreCreateInfo semi{};
    semi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    for (VkSemaphore& s : rendered_per_image) check(vk.vkCreateSemaphore(device, &semi, nullptr, &s), "vkCreateSemaphore");
}

void Presenter::Impl::destroy_swapchain() {
    if (swapchain != VK_NULL_HANDLE) {
        vk.vkDeviceWaitIdle(device);
        vk.vkDestroySwapchainKHR(device, swapchain, nullptr);
        swapchain = VK_NULL_HANDLE;
        swap_images.clear();
        for (VkSemaphore s : rendered_per_image) {
            if (s != VK_NULL_HANDLE) vk.vkDestroySemaphore(device, s, nullptr);
        }
        rendered_per_image.clear();
    }
}

uint32_t Presenter::Impl::memory_type(uint32_t bits, VkMemoryPropertyFlags flags) const {
    VkPhysicalDeviceMemoryProperties mp;
    vk.vkGetPhysicalDeviceMemoryProperties(gpu, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & flags) == flags) return i;
    }
    throw std::runtime_error("video output: no suitable Vulkan memory type");
}

void Presenter::Impl::ensure_upload(uint32_t w, uint32_t h) {
    const VkDeviceSize need = VkDeviceSize{w} * h * 4;
    if (need > staging_size) {
        if (staging != VK_NULL_HANDLE) {
            vk.vkDestroyBuffer(device, staging, nullptr);
            vk.vkFreeMemory(device, staging_mem, nullptr);
        }
        VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size = need;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        check(vk.vkCreateBuffer(device, &bi, nullptr, &staging), "vkCreateBuffer");
        VkMemoryRequirements mr;
        vk.vkGetBufferMemoryRequirements(device, staging, &mr);
        VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize = mr.size;
        ai.memoryTypeIndex =
            memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        check(vk.vkAllocateMemory(device, &ai, nullptr, &staging_mem), "vkAllocateMemory");
        check(vk.vkBindBufferMemory(device, staging, staging_mem, 0), "vkBindBufferMemory");
        check(vk.vkMapMemory(device, staging_mem, 0, need, 0, &staging_ptr), "vkMapMemory");
        staging_size = need;
    }
    if (w != frame_w || h != frame_h) {
        if (frame_image != VK_NULL_HANDLE) {
            vk.vkDestroyImage(device, frame_image, nullptr);
            vk.vkFreeMemory(device, frame_mem, nullptr);
        }
        VkImageCreateInfo ii{};
    ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ii.imageType = VK_IMAGE_TYPE_2D;
        ii.format = VK_FORMAT_R8G8B8A8_SRGB;  // SCE_VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB byte order
        ii.extent = {w, h, 1};
        ii.mipLevels = 1;
        ii.arrayLayers = 1;
        ii.samples = VK_SAMPLE_COUNT_1_BIT;
        ii.tiling = VK_IMAGE_TILING_OPTIMAL;
        ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        check(vk.vkCreateImage(device, &ii, nullptr, &frame_image), "vkCreateImage");
        VkMemoryRequirements mr;
        vk.vkGetImageMemoryRequirements(device, frame_image, &mr);
        VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize = mr.size;
        ai.memoryTypeIndex = memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        check(vk.vkAllocateMemory(device, &ai, nullptr, &frame_mem), "vkAllocateMemory");
        check(vk.vkBindImageMemory(device, frame_image, frame_mem, 0), "vkBindImageMemory");
        frame_w = w;
        frame_h = h;
    }
}

void Presenter::Impl::draw(const Frame& f) {
    if (resized) {
        resized = false;
        destroy_swapchain();
        create_swapchain();
    }
    if (swapchain == VK_NULL_HANDLE) {  // minimized
        create_swapchain();
        if (swapchain == VK_NULL_HANDLE) return;
    }
    check(vk.vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
    uint32_t index = 0;
    VkResult r = vk.vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, acquired, VK_NULL_HANDLE, &index);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        destroy_swapchain();
        create_swapchain();
        return;  // the next frame draws into the new swapchain
    }
    if (r != VK_SUBOPTIMAL_KHR) check(r, "vkAcquireNextImageKHR");
    check(vk.vkResetFences(device, 1, &fence), "vkResetFences");

    const bool has_pixels = !f.pixels.empty();
    if (has_pixels) {
        ensure_upload(f.width, f.height);
        std::memcpy(staging_ptr, f.pixels.data(), f.pixels.size());
    }
    vk.vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vk.vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
    const VkImage target = swap_images[index];
    barrier(vk, cmd, target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT);
    const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 1.0f}};
    vk.vkCmdClearColorImage(cmd, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &whole);
    if (has_pixels) {
        barrier(vk, cmd, frame_image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                VK_ACCESS_TRANSFER_WRITE_BIT);
        VkBufferImageCopy copy{};
        copy.bufferRowLength = f.width;  // pixels were packed tightly when queued
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {f.width, f.height, 1};
        vk.vkCmdCopyBufferToImage(cmd, staging, frame_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        barrier(vk, cmd, frame_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        // Scale into the window, keeping the aspect ratio (letterbox / pillarbox in black).
        const double sx = double(swap_extent.width) / f.width, sy = double(swap_extent.height) / f.height;
        const double s = std::min(sx, sy);
        const int32_t w = static_cast<int32_t>(f.width * s), h = static_cast<int32_t>(f.height * s);
        const int32_t x = (static_cast<int32_t>(swap_extent.width) - w) / 2;
        const int32_t y = (static_cast<int32_t>(swap_extent.height) - h) / 2;
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {static_cast<int32_t>(f.width), static_cast<int32_t>(f.height), 1};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.dstOffsets[0] = {x, y, 0};
        blit.dstOffsets[1] = {x + w, y + h, 1};
        vk.vkCmdBlitImage(cmd, frame_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
    }
    barrier(vk, cmd, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_ACCESS_TRANSFER_WRITE_BIT, 0);
    check(vk.vkEndCommandBuffer(cmd), "vkEndCommandBuffer");

    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &acquired;
    si.pWaitDstStageMask = &wait_stage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    VkSemaphore& copied = rendered_per_image.at(index);
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &copied;
    check(vk.vkQueueSubmit(queue_handle, 1, &si, fence), "vkQueueSubmit");
    VkPresentInfoKHR pi{};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &copied;
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain;
    pi.pImageIndices = &index;
    r = vk.vkQueuePresentKHR(queue_handle, &pi);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) {
        resized = true;
    } else {
        check(r, "vkQueuePresentKHR");
    }
}

void Presenter::Impl::pump_messages() {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

void Presenter::Impl::shutdown() {
    if (device != VK_NULL_HANDLE) {
        vk.vkDeviceWaitIdle(device);
        if (frame_image != VK_NULL_HANDLE) vk.vkDestroyImage(device, frame_image, nullptr);
        if (frame_mem != VK_NULL_HANDLE) vk.vkFreeMemory(device, frame_mem, nullptr);
        if (staging != VK_NULL_HANDLE) vk.vkDestroyBuffer(device, staging, nullptr);
        if (staging_mem != VK_NULL_HANDLE) vk.vkFreeMemory(device, staging_mem, nullptr);
        destroy_swapchain();
        if (acquired != VK_NULL_HANDLE) vk.vkDestroySemaphore(device, acquired, nullptr);
        if (rendered != VK_NULL_HANDLE) vk.vkDestroySemaphore(device, rendered, nullptr);
        if (fence != VK_NULL_HANDLE) vk.vkDestroyFence(device, fence, nullptr);
        if (pool != VK_NULL_HANDLE) vk.vkDestroyCommandPool(device, pool, nullptr);
        vk.vkDestroyDevice(device, nullptr);
    }
    if (surface != VK_NULL_HANDLE) vk.vkDestroySurfaceKHR(instance, surface, nullptr);
    if (instance != VK_NULL_HANDLE) vk.vkDestroyInstance(instance, nullptr);
    if (hwnd != nullptr) DestroyWindow(hwnd);
}

void Presenter::Impl::run(std::promise<void>& ready) {
    try {
        init_window();
        init_vulkan();
        ready.set_value();
    } catch (...) {
        ready.set_exception(std::current_exception());
        shutdown();
        return;
    }
    for (;;) {
        pump_messages();
        Frame frame;
        {
            std::unique_lock<std::mutex> lk(lock);
            changed.wait_for(lk, std::chrono::milliseconds(8), [this] { return stop || !queue.empty(); });
            if (stop) break;
            if (queue.empty()) continue;
            frame = std::move(queue.front());
            queue.pop_front();
        }
        try {
            draw(frame);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[ps4] FATAL: video output: %s\n", e.what());
            std::fflush(stderr);
            std::abort();
        }
        {
            const std::lock_guard<std::mutex> g(lock);
            ++presented;
        }
        changed.notify_all();
    }
    shutdown();
}

std::unique_ptr<Presenter> Presenter::create(uint32_t width, uint32_t height, const std::string& title) {
    auto impl = std::make_unique<Impl>();
    impl->client_w = width;
    impl->client_h = height;
    impl->title.assign(title.begin(), title.end());
    std::promise<void> ready;
    auto started = ready.get_future();
    Impl* raw = impl.get();
    impl->thread = std::thread([raw, &ready] { raw->run(ready); });
    try {
        started.get();  // rethrows an initialization failure
    } catch (...) {
        impl->thread.join();
        throw;
    }
    return std::unique_ptr<Presenter>(new Presenter(std::move(impl)));
}

Presenter::Presenter(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Presenter::~Presenter() {
    {
        const std::lock_guard<std::mutex> g(impl_->lock);
        impl_->stop = true;
    }
    impl_->changed.notify_all();
    if (!impl_->thread.joinable()) return;
    // Closing the window calls ExitProcess on the presenter's own thread, and process exit runs
    // this destructor (a static owns the presenter) on that same thread: joining itself throws
    // EDEADLK out of a destructor and turns a clean close into an abort (0xC0000409).
    if (impl_->thread.get_id() == std::this_thread::get_id()) {
        impl_->thread.detach();
        return;
    }
    impl_->thread.join();
}

void Presenter::present(const void* pixels, uint32_t width, uint32_t height, uint32_t pitch) {
    Frame f;
    if (pixels != nullptr) {
        if (width == 0 || height == 0 || pitch < width) throw std::invalid_argument("video output: bad frame size");
        f.width = width;
        f.height = height;
        f.pitch = width;
        f.pixels.resize(std::size_t{width} * height * 4);
        for (uint32_t row = 0; row < height; ++row) {  // pack rows tightly
            std::memcpy(f.pixels.data() + std::size_t{row} * width * 4,
                        static_cast<const uint8_t*>(pixels) + std::size_t{row} * pitch * 4, std::size_t{width} * 4);
        }
    }
    {
        const std::lock_guard<std::mutex> g(impl_->lock);
        impl_->queue.push_back(std::move(f));
        ++impl_->queued;
    }
    impl_->changed.notify_all();
}

uint64_t Presenter::wait_idle() {
    std::unique_lock<std::mutex> lk(impl_->lock);
    impl_->changed.wait(lk, [this] { return impl_->presented >= impl_->queued; });
    return impl_->presented;
}

std::string Presenter::device_name() const { return impl_->gpu_name; }

#endif  // _WIN32

}  // namespace ps4::videoout
