// Synchronous bring-up interface for GPU-buffer -> Win32 Vulkan swapchain presentation.
// This layer-owned API is distinct from the console command-list/swapchain ABI.
#include "objects.hpp"
#include "stats.hpp"

extern "C" {
__declspec(dllimport) void AcquireSRWLockExclusive(void*);
__declspec(dllimport) void ReleaseSRWLockExclusive(void*);
__declspec(dllimport) void* LoadLibraryA(const char*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);
__declspec(dllimport) uint32_t GetCurrentProcessId();
__declspec(dllimport) int QueryPerformanceCounter(int64_t*);
__declspec(dllimport) int QueryPerformanceFrequency(int64_t*);
__declspec(dllimport) rt::DWORD GetEnvironmentVariableA(const char*, char*, rt::DWORD);
}

namespace d3d {
namespace {
struct Win32SurfaceInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    void* instance;
    void* window;
};
static_assert(sizeof(Win32SurfaceInfo) == 40);
using CreateWin32Surface = VkResult(VKAPI_PTR*)(VkInstance, const Win32SurfaceInfo*,
                                                const VkAllocationCallbacks*, VkSurfaceKHR*);

// Diagnostic: the blocking step present() is in (null outside it), shown by the hang dump.
constinit const char* volatile g_present_stage = nullptr;

// ---- Persistent presenter -----------------------------------------------------------------------
// One surface and swapchain per window, kept across presents and rebuilt only when the window
// changes or the presentation engine reports OUT_OF_DATE / SUBOPTIMAL / SURFACE_LOST. Frames go
// through kSlots slots (command buffer, acquire / present semaphores, submit fence, present fence of
// VK_EXT_swapchain_maintenance1, a 4-byte read-back buffer), each retired (fences waited, source
// released) before reuse. There is no device-wide wait: the presentation submission is ordered
// against the title's work by queue submission order, with a barrier before the blit (earlier
// writes -> transfer read) and one after it (transfer -> all later commands, so later title writes
// to the source wait for the blit).
//
// The first version (until 30/11/2026) created surface, swapchain, a 4K image and its memory per
// present and waited for the device to go idle: 26-212 ms per present (~140 typical) and 1.3-2.3 s
// for the first three, measured in boots s16 and g1 (stderr present_ms).
//
// Center-pixel sample (logs, XRuntimeLastPresent): read when the slot retires, so by default it is
// the sample of an earlier present (`sample_lag` presents behind). Synchronous presents (the slot
// retired before returning, sample of this present): synthetic buffers (XRuntimePresentBuffer),
// the first three render-target presents, and every present with D3D12XS_PRESENT_SYNC=1.
// D3D12XS_PRESENT_IDLE=1 additionally waits for the device to go idle after each present (the old
// behaviour, for A/B diagnosis).
constexpr uint32_t kSlots = 3;

struct Slot {
    VkCommandBuffer command{};
    VkSemaphore acquired{}, ready{};
    VkFence done{}, shown{};
    VkBuffer read_buffer{};
    VkDeviceMemory read_memory{};
    const uint32_t* mapped = nullptr;
    bool in_flight = false, present_pending = false;
    Object* owner = nullptr; // source held until the submission completes
    bool swap_bgra = false;  // the read-back pixel is BGRA (swapchain format)
    uint64_t frame = 0;      // present number of the submission
};

struct Presenter {
    bool initialized = false, broken = false;
    // Instance / device entry points.
    CreateWin32Surface create_surface{};
    PFN_vkGetPhysicalDeviceSurfaceSupportKHR support{};
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR capabilities{};
    PFN_vkGetPhysicalDeviceSurfaceFormatsKHR formats{};
    PFN_vkGetPhysicalDeviceFormatProperties format_properties{};
    PFN_vkDestroySurfaceKHR destroy_surface{};
    PFN_vkCreateSwapchainKHR create_swapchain{};
    PFN_vkDestroySwapchainKHR destroy_swapchain{};
    PFN_vkGetSwapchainImagesKHR swapchain_images{};
    PFN_vkAcquireNextImageKHR acquire{};
    PFN_vkQueuePresentKHR queue_present{};
    PFN_vkCmdBlitImage blit{};
    PFN_vkDeviceWaitIdle idle{};
    PFN_vkCreateFence create_fence{};
    PFN_vkWaitForFences wait_fences{};
    PFN_vkResetFences reset_fences{};
    // Window state.
    void* window = nullptr;
    VkSurfaceKHR surface{};
    VkSwapchainKHR swapchain{};
    bool stale = false; // rebuild the swapchain before the next acquire
    VkSurfaceFormatKHR format{};
    VkExtent2D extent{};
    uint32_t image_count = 0;
    VkImage images[16]{};
    uint64_t swapchains_created = 0;
    // Rebuild-storm guard (see note_suboptimal / note_out_of_date).
    uint32_t suboptimal_rebuilds = 0;  // consecutive SUBOPTIMAL rebuilds at `extent`
    uint32_t out_of_date_rebuilds = 0; // consecutive OUT_OF_DATE with no present in between
    uint32_t out_of_date_skip = 0;     // presents still skipped before the next rebuild
    // Frames.
    VkCommandPool pool{};
    Slot slots[kSlots];
    uint32_t next = 0;
    uint64_t frames = 0;
    uint32_t last_sample = 0;
    uint64_t last_sample_frame = 0;
    // Upload image for synthetic buffers (synchronous presents only, so one suffices).
    VkImage upload{};
    VkDeviceMemory upload_memory{};
    uint32_t upload_width = 0, upload_height = 0;
};
constinit Presenter g_p{};
constinit void* g_present_lock = nullptr; // SRWLOCK

uint32_t memory_type(const vkb::Backend& b, uint32_t bits, VkMemoryPropertyFlags properties) {
    for (uint32_t i = 0; i < b.memory.memoryTypeCount; ++i)
        if ((bits & (1u << i)) &&
            (b.memory.memoryTypes[i].propertyFlags & properties) == properties)
            return i;
    return UINT32_MAX;
}

bool env_is_one(const char* name) {
    char v[4] = {};
    return GetEnvironmentVariableA(name, v, sizeof v) == 1 && v[0] == '1';
}

// Fault injection for the storm-guard fixtures: D3D12XS_PRESENT_INJECT=s reports every present as
// SUBOPTIMAL, =o every acquire as OUT_OF_DATE (without calling it, so nothing is acquired).
// D3D12XS_PRESENT_NO_STORM_GUARD=1 disables the guard (the fixtures' negative control).
char present_injection() {
    char v[4] = {};
    return GetEnvironmentVariableA("D3D12XS_PRESENT_INJECT", v, sizeof v) == 1 ? v[0] : 0;
}

// A surface that keeps reporting SUBOPTIMAL / OUT_OF_DATE at an unchanged extent would otherwise
// rebuild the swapchain (retiring every slot first) on every present. SUBOPTIMAL images are still
// shown, so after kSuboptimalRebuilds consecutive rebuilds at one extent the swapchain is kept
// until the extent changes or a present succeeds. OUT_OF_DATE ones are not, so after
// kOutOfDateRebuilds consecutive rebuilds that never presented, presents are skipped (fast) for an
// exponentially growing count (2, 4, .. 64) before the next attempt. A successful present resets
// both.
constexpr uint32_t kSuboptimalRebuilds = 2, kOutOfDateRebuilds = 3;

void note_suboptimal(Presenter& p) {
    if (p.suboptimal_rebuilds >= kSuboptimalRebuilds &&
        !env_is_one("D3D12XS_PRESENT_NO_STORM_GUARD")) {
        if (p.suboptimal_rebuilds++ == kSuboptimalRebuilds)
            rt::Line()
                .str(
                    "d3d12_xs.dll: presentation keeps a SUBOPTIMAL swapchain (rebuild storm guard)")
                .kv("width", p.extent.width)
                .kv("height", p.extent.height)
                .kv("swapchains_created", p.swapchains_created)
                .emit();
        return;
    }
    ++p.suboptimal_rebuilds;
    p.stale = true;
}

void note_out_of_date(Presenter& p) {
    p.stale = true;
    if (++p.out_of_date_rebuilds < kOutOfDateRebuilds ||
        env_is_one("D3D12XS_PRESENT_NO_STORM_GUARD"))
        return;
    const uint32_t shift = p.out_of_date_rebuilds - kOutOfDateRebuilds + 1;
    p.out_of_date_skip = 1u << (shift < 6 ? shift : 6);
    static constinit uint64_t logged = 0;
    if (rt::should_log(rt::bump(&logged), 8))
        rt::Line()
            .str("d3d12_xs.dll: presentation OUT_OF_DATE persists; presents skipped (rebuild storm "
                 "guard)")
            .kv("consecutive", p.out_of_date_rebuilds)
            .kv("skip", p.out_of_date_skip)
            .kv("swapchains_created", p.swapchains_created)
            .emit();
}

void release_object(Object* o) {
    using Release = uint32_t (*)(Object*);
    reinterpret_cast<Release>(o->vtable[2])(o);
}

#define TRY(call)                                                                                  \
    do {                                                                                           \
        const VkResult status_ = (call);                                                           \
        if (status_ != VK_SUCCESS)                                                                 \
            return status_;                                                                        \
    } while (false)

VkResult presenter_init(Presenter& p) {
    if (p.initialized)
        return VK_SUCCESS;
    if (p.broken)
        return VK_ERROR_INITIALIZATION_FAILED;
    const auto& b = vkb::get();
    auto ip = [&](const char* name) { return b.get_instance_proc(b.instance, name); };
    auto dp = [&](const char* name) { return b.get_device_proc(b.device, name); };
    p.create_surface = reinterpret_cast<CreateWin32Surface>(ip("vkCreateWin32SurfaceKHR"));
    p.support = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceSupportKHR>(
        ip("vkGetPhysicalDeviceSurfaceSupportKHR"));
    p.capabilities = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
        ip("vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
    p.formats = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>(
        ip("vkGetPhysicalDeviceSurfaceFormatsKHR"));
    p.format_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
        ip("vkGetPhysicalDeviceFormatProperties"));
    p.destroy_surface = reinterpret_cast<PFN_vkDestroySurfaceKHR>(ip("vkDestroySurfaceKHR"));
    p.create_swapchain = reinterpret_cast<PFN_vkCreateSwapchainKHR>(dp("vkCreateSwapchainKHR"));
    p.destroy_swapchain = reinterpret_cast<PFN_vkDestroySwapchainKHR>(dp("vkDestroySwapchainKHR"));
    p.swapchain_images = reinterpret_cast<PFN_vkGetSwapchainImagesKHR>(dp("vkGetSwapchainImagesKHR"));
    p.acquire = reinterpret_cast<PFN_vkAcquireNextImageKHR>(dp("vkAcquireNextImageKHR"));
    p.queue_present = reinterpret_cast<PFN_vkQueuePresentKHR>(dp("vkQueuePresentKHR"));
    p.blit = reinterpret_cast<PFN_vkCmdBlitImage>(dp("vkCmdBlitImage"));
    p.idle = reinterpret_cast<PFN_vkDeviceWaitIdle>(dp("vkDeviceWaitIdle"));
    p.create_fence = reinterpret_cast<PFN_vkCreateFence>(dp("vkCreateFence"));
    p.wait_fences = reinterpret_cast<PFN_vkWaitForFences>(dp("vkWaitForFences"));
    p.reset_fences = reinterpret_cast<PFN_vkResetFences>(dp("vkResetFences"));
    if (!p.create_surface || !p.support || !p.capabilities || !p.formats || !p.format_properties ||
        !p.destroy_surface || !p.create_swapchain || !p.destroy_swapchain || !p.swapchain_images ||
        !p.acquire || !p.queue_present || !p.blit || !p.idle || !p.create_fence ||
        !p.wait_fences || !p.reset_fences || !b.cmd_copy_buffer_to_image ||
        !b.cmd_copy_image_to_buffer || !b.unmap_memory) {
        p.broken = true;
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    VkCommandPoolCreateInfo pool{};
    pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = b.queue_family;
    TRY(b.create_command_pool(b.device, &pool, nullptr, &p.pool));
    for (Slot& s : p.slots) {
        VkCommandBufferAllocateInfo allocate{};
        allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocate.commandPool = p.pool;
        allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate.commandBufferCount = 1;
        TRY(b.allocate_command_buffers(b.device, &allocate, &s.command));
        VkSemaphoreCreateInfo semaphore{};
        semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        TRY(b.create_semaphore(b.device, &semaphore, nullptr, &s.acquired));
        TRY(b.create_semaphore(b.device, &semaphore, nullptr, &s.ready));
        VkFenceCreateInfo fence{};
        fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        TRY(p.create_fence(b.device, &fence, nullptr, &s.done));
        TRY(p.create_fence(b.device, &fence, nullptr, &s.shown));
        VkBufferCreateInfo read{};
        read.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        read.size = 4;
        read.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        read.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        TRY(b.create_buffer(b.device, &read, nullptr, &s.read_buffer));
        VkMemoryRequirements req{};
        b.buffer_memory_requirements(b.device, s.read_buffer, &req);
        const uint32_t type = memory_type(b, req.memoryTypeBits,
                                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (type == UINT32_MAX)
            return VK_ERROR_FEATURE_NOT_PRESENT;
        VkMemoryAllocateInfo memory{};
        memory.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        memory.allocationSize = req.size;
        memory.memoryTypeIndex = type;
        TRY(b.allocate_memory(b.device, &memory, nullptr, &s.read_memory));
        TRY(b.bind_buffer_memory(b.device, s.read_buffer, s.read_memory, 0));
        void* host = nullptr;
        TRY(b.map_memory(b.device, s.read_memory, 0, 4, 0, &host));
        s.mapped = static_cast<const uint32_t*>(host);
    }
    p.initialized = true;
    return VK_SUCCESS;
}

// Waits for a slot's previous use, keeps its sample and drops its source reference.
void retire(Presenter& p, Slot& s) {
    const auto& b = vkb::get();
    if (s.in_flight) {
        g_present_stage = "retire: submit fence wait";
        p.wait_fences(b.device, 1, &s.done, VK_TRUE, UINT64_MAX);
        p.reset_fences(b.device, 1, &s.done);
        uint32_t pixel = __atomic_load_n(s.mapped, __ATOMIC_ACQUIRE);
        if (s.swap_bgra)
            pixel = (pixel & 0xff00ff00u) | ((pixel & 0xffu) << 16) | ((pixel >> 16) & 0xffu);
        if (s.frame >= p.last_sample_frame) {
            p.last_sample = pixel;
            p.last_sample_frame = s.frame;
        }
        if (s.owner != nullptr)
            release_object(s.owner);
        s.owner = nullptr;
        s.in_flight = false;
    }
    if (s.present_pending) {
        // The presentation engine is done with `ready` once this fence signals (maintenance1).
        g_present_stage = "retire: present fence wait";
        p.wait_fences(b.device, 1, &s.shown, VK_TRUE, UINT64_MAX);
        p.reset_fences(b.device, 1, &s.shown);
        s.present_pending = false;
    }
}

void retire_all(Presenter& p) {
    for (Slot& s : p.slots)
        retire(p, s);
}

void drop_swapchain(Presenter& p) {
    if (p.swapchain == VK_NULL_HANDLE)
        return;
    retire_all(p); // nothing of the old swapchain is in flight afterwards
    p.destroy_swapchain(vkb::get().device, p.swapchain, nullptr);
    p.swapchain = VK_NULL_HANDLE;
    p.image_count = 0;
}

void drop_surface(Presenter& p) {
    drop_swapchain(p);
    if (p.surface != VK_NULL_HANDLE)
        p.destroy_surface(vkb::get().instance, p.surface, nullptr);
    p.surface = VK_NULL_HANDLE;
    p.window = nullptr;
    p.suboptimal_rebuilds = p.out_of_date_rebuilds = p.out_of_date_skip = 0;
}

// A surface for `window` and a swapchain matching its current extent.
VkResult ensure_swapchain(Presenter& p, void* window, uint32_t width, uint32_t height) {
    const auto& b = vkb::get();
    if (p.window != window)
        drop_surface(p);
    if (p.stale) {
        drop_swapchain(p);
        p.stale = false;
    }
    if (p.surface == VK_NULL_HANDLE) {
        g_present_stage = "create surface";
        Win32SurfaceInfo info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, nullptr, 0,
                              GetModuleHandleW(nullptr), window};
        TRY(p.create_surface(b.instance, &info, nullptr, &p.surface));
        p.window = window;
        VkBool32 supported = VK_FALSE;
        TRY(p.support(b.physical, b.queue_family, p.surface, &supported));
        if (!supported)
            return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    g_present_stage = "surface queries";
    VkSurfaceCapabilitiesKHR caps{};
    TRY(p.capabilities(b.physical, p.surface, &caps));
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        extent.width = width < caps.minImageExtent.width ? caps.minImageExtent.width : width;
        extent.height = height < caps.minImageExtent.height ? caps.minImageExtent.height : height;
        if (extent.width > caps.maxImageExtent.width)
            extent.width = caps.maxImageExtent.width;
        if (extent.height > caps.maxImageExtent.height)
            extent.height = caps.maxImageExtent.height;
    }
    if (!extent.width || !extent.height)
        return VK_ERROR_OUT_OF_DATE_KHR; // minimized: nothing to present into
    if (p.swapchain != VK_NULL_HANDLE &&
        (extent.width != p.extent.width || extent.height != p.extent.height))
        drop_swapchain(p);
    if (p.swapchain != VK_NULL_HANDLE)
        return VK_SUCCESS;
    uint32_t count = 0;
    TRY(p.formats(b.physical, p.surface, &count, nullptr));
    if (!count || count > 64)
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    VkSurfaceFormatKHR choices[64]{};
    TRY(p.formats(b.physical, p.surface, &count, choices));
    VkSurfaceFormatKHR chosen{};
    for (uint32_t i = 0; i < count; ++i)
        if ((choices[i].format == VK_FORMAT_R8G8B8A8_UNORM ||
             choices[i].format == VK_FORMAT_B8G8R8A8_UNORM) &&
            choices[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
            chosen = choices[i];
    if (chosen.format == VK_FORMAT_UNDEFINED)
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    VkFormatProperties dst{};
    p.format_properties(b.physical, chosen.format, &dst);
    if (!(dst.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT))
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if ((caps.supportedUsageFlags & usage) != usage)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    VkSwapchainCreateInfoKHR swap{};
    swap.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    swap.surface = p.surface;
    swap.minImageCount = caps.minImageCount + 1;
    if (caps.maxImageCount && swap.minImageCount > caps.maxImageCount)
        swap.minImageCount = caps.maxImageCount;
    swap.imageFormat = chosen.format;
    swap.imageColorSpace = chosen.colorSpace;
    swap.imageExtent = extent;
    swap.imageArrayLayers = 1;
    swap.imageUsage = usage;
    swap.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    swap.preTransform = caps.currentTransform;
    swap.compositeAlpha = static_cast<VkCompositeAlphaFlagBitsKHR>(
        caps.supportedCompositeAlpha & (0u - caps.supportedCompositeAlpha));
    swap.presentMode = VK_PRESENT_MODE_FIFO_KHR; // always supported; the title paces itself
    swap.clipped = VK_TRUE;
    g_present_stage = "create swapchain";
    TRY(p.create_swapchain(b.device, &swap, nullptr, &p.swapchain));
    g_present_stage = "swapchain images";
    count = 0;
    TRY(p.swapchain_images(b.device, p.swapchain, &count, nullptr));
    if (!count || count > 16)
        return VK_ERROR_TOO_MANY_OBJECTS;
    TRY(p.swapchain_images(b.device, p.swapchain, &count, p.images));
    p.image_count = count;
    p.format = chosen;
    if (extent.width != p.extent.width || extent.height != p.extent.height)
        p.suboptimal_rebuilds = 0;
    p.extent = extent;
    ++p.swapchains_created;
    rt::Line()
        .str("d3d12_xs.dll: presentation swapchain created")
        .kv("window", reinterpret_cast<uint64_t>(window))
        .kv("width", extent.width)
        .kv("height", extent.height)
        .kv("images", count)
        .kv("vk_format", static_cast<uint32_t>(chosen.format))
        .kv("swapchains_created", p.swapchains_created)
        .emit();
    return VK_SUCCESS;
}

// The upload image a synthetic RGBA8 buffer is copied into (kept while the size stays).
VkResult ensure_upload(Presenter& p, uint32_t width, uint32_t height) {
    const auto& b = vkb::get();
    if (p.upload != VK_NULL_HANDLE && p.upload_width == width && p.upload_height == height)
        return VK_SUCCESS;
    retire_all(p);
    if (p.upload != VK_NULL_HANDLE) {
        b.destroy_image(b.device, p.upload, nullptr);
        b.free_memory(b.device, p.upload_memory, nullptr);
        p.upload = VK_NULL_HANDLE;
        p.upload_memory = VK_NULL_HANDLE;
    }
    VkImageCreateInfo image{};
    image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = VK_FORMAT_R8G8B8A8_UNORM;
    image.extent = {width, height, 1};
    image.mipLevels = image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.tiling = VK_IMAGE_TILING_OPTIMAL;
    image.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    TRY(b.create_image(b.device, &image, nullptr, &p.upload));
    VkMemoryRequirements req{};
    b.image_requirements(b.device, p.upload, &req);
    const uint32_t type = memory_type(b, req.memoryTypeBits, 0);
    if (type == UINT32_MAX)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    VkMemoryAllocateInfo memory{};
    memory.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    memory.allocationSize = req.size;
    memory.memoryTypeIndex = type;
    TRY(b.allocate_memory(b.device, &memory, nullptr, &p.upload_memory));
    TRY(b.bind_image(b.device, p.upload, p.upload_memory, 0));
    p.upload_width = width;
    p.upload_height = height;
    return VK_SUCCESS;
}

// Source formats a present may blit from (color formats whose blit converts by value).
bool presentable_format(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
    case VK_FORMAT_R16G16B16A16_SFLOAT:
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
        return true;
    default:
        return false;
    }
}

struct PresentSource {
    uint64_t address = 0;         // synthetic RGBA8 texels in guest memory (image == null)
    VkImage image = VK_NULL_HANDLE; // or an image in VK_IMAGE_LAYOUT_GENERAL
    VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    Object* owner = nullptr;      // image owner: a reference is added for the submission
};

VkResult present_locked(Presenter& p, void* window, const PresentSource& src, uint32_t width,
                        uint32_t height, uint32_t* sample, bool* synchronous, uint32_t* lag) {
    const auto& b = vkb::get();
    TRY(presenter_init(p));
    VkFormatProperties sp{};
    p.format_properties(b.physical, src.format, &sp);
    if (!presentable_format(src.format) || !(sp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT))
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    if (p.out_of_date_skip > 0 && p.window == window) { // storm guard backoff
        --p.out_of_date_skip;
        return VK_ERROR_OUT_OF_DATE_KHR;
    }
    const char inject = present_injection();
    const uint64_t frame = ++p.frames;
    const bool sync = src.image == VK_NULL_HANDLE || frame <= 3 || env_is_one("D3D12XS_PRESENT_SYNC");
    VkBuffer source{};
    uint64_t source_offset = 0;
    Object* owner = nullptr;
    if (src.image == VK_NULL_HANDLE) {
        if (!acquire_buffer_range(src.address, uint64_t{width} * height * 4, &source,
                                  &source_offset, &owner) ||
            (source_offset & 3)) {
            if (owner != nullptr)
                release_object(owner);
            return VK_ERROR_VALIDATION_FAILED_EXT;
        }
    } else if (src.owner != nullptr) {
        using AddRef = uint32_t (*)(Object*);
        reinterpret_cast<AddRef>(src.owner->vtable[1])(src.owner);
        owner = src.owner;
    }
    struct OwnerGuard { // released here unless handed to a slot
        Object*& o;
        ~OwnerGuard() { if (o != nullptr) release_object(o); }
    } guard{owner};
    if (src.image == VK_NULL_HANDLE)
        TRY(ensure_upload(p, width, height));

    Slot& s = p.slots[p.next];
    retire(p, s);
    uint32_t index = 0;
    VkResult acquired = VK_ERROR_OUT_OF_DATE_KHR;
    for (int attempt = 0; attempt < 2; ++attempt) {
        TRY(ensure_swapchain(p, window, width, height));
        g_present_stage = "acquire";
        // Bounded: FIFO with minImageCount + 1 images blocks at most about a refresh; a longer wait
        // means the window is not being composited (the present is skipped, not the title).
        acquired = inject == 'o' ? VK_ERROR_OUT_OF_DATE_KHR
                                 : p.acquire(b.device, p.swapchain, 1000000000ull, s.acquired,
                                             VK_NULL_HANDLE, &index);
        if (acquired == VK_ERROR_OUT_OF_DATE_KHR) {
            note_out_of_date(p);
            if (p.out_of_date_skip > 0)
                break;
            continue;
        }
        if (acquired == VK_ERROR_SURFACE_LOST_KHR) {
            drop_surface(p);
            continue;
        }
        break;
    }
    // SUBOPTIMAL: presented now, rebuilt next time (note_suboptimal, after the present).
    if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR)
        return acquired == VK_TIMEOUT || acquired == VK_NOT_READY ? VK_TIMEOUT : acquired;
    VkImage target = p.images[index];

    g_present_stage = "record";
    VkCommandBuffer command = s.command;
    b.reset_command_buffer(command, 0);
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    // From here the acquired semaphore is signalled: the submission must happen even if
    // recording fails, so errors below fall through to an empty-but-valid submission.
    VkResult recorded = b.begin_command_buffer(command, &begin);
    auto image_barrier = [&](VkImage image, VkImageLayout from, VkImageLayout to,
                             VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                             VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
        VkImageMemoryBarrier2 barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        barrier.srcStageMask = src_stage;
        barrier.srcAccessMask = src_access;
        barrier.dstStageMask = dst_stage;
        barrier.dstAccessMask = dst_access;
        barrier.oldLayout = from;
        barrier.newLayout = to;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo dependency{};
        dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dependency.imageMemoryBarrierCount = 1;
        dependency.pImageMemoryBarriers = &barrier;
        b.cmd_pipeline_barrier2(command, &dependency);
    };
    auto memory_barrier = [&](VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                              VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
        VkMemoryBarrier2 barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        barrier.srcStageMask = src_stage;
        barrier.srcAccessMask = src_access;
        barrier.dstStageMask = dst_stage;
        barrier.dstAccessMask = dst_access;
        VkDependencyInfo dependency{};
        dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &barrier;
        b.cmd_pipeline_barrier2(command, &dependency);
    };
    const bool bgra = p.format.format == VK_FORMAT_B8G8R8A8_UNORM;
    if (recorded == VK_SUCCESS) {
        // Everything submitted before (the title's lists writing the source) -> transfer reads.
        memory_barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        VkImage blit_source = src.image;
        VkImageLayout blit_layout = VK_IMAGE_LAYOUT_GENERAL;
        if (src.image == VK_NULL_HANDLE) {
            image_barrier(p.upload, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          VK_PIPELINE_STAGE_2_TRANSFER_BIT, 0, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                          VK_ACCESS_2_TRANSFER_WRITE_BIT);
            VkBufferImageCopy upload{};
            upload.bufferOffset = source_offset;
            upload.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            upload.imageExtent = {width, height, 1};
            b.cmd_copy_buffer_to_image(command, source, p.upload,
                                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &upload);
            image_barrier(p.upload, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                          VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                          VK_ACCESS_2_TRANSFER_READ_BIT);
            blit_source = p.upload;
            blit_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        }
        image_barrier(target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_PIPELINE_STAGE_2_TRANSFER_BIT, 0, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                      VK_ACCESS_2_TRANSFER_WRITE_BIT);
        VkImageBlit region{};
        region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.srcOffsets[1] = {static_cast<int32_t>(width), static_cast<int32_t>(height), 1};
        region.dstOffsets[1] = {static_cast<int32_t>(p.extent.width),
                                static_cast<int32_t>(p.extent.height), 1};
        // Scaled presents filter linearly when the source format allows it (a 4K target in a
        // smaller window: nearest drops whole rows of thin UI glyphs).
        const bool scaled = width != p.extent.width || height != p.extent.height;
        const VkFilter filter =
            scaled && (sp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)
                ? VK_FILTER_LINEAR
                : VK_FILTER_NEAREST;
        p.blit(command, blit_source, blit_layout, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
               &region, filter);
        image_barrier(target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                      VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                      VK_ACCESS_2_TRANSFER_READ_BIT);
        VkBufferImageCopy readback{};
        readback.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        readback.imageOffset = {static_cast<int32_t>(p.extent.width / 2),
                                static_cast<int32_t>(p.extent.height / 2), 0};
        readback.imageExtent = {1, 1, 1};
        b.cmd_copy_image_to_buffer(command, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   s.read_buffer, 1, &readback);
        image_barrier(target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                      VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, 0, 0);
        // The blit's reads of the source happen before any later command writes it (WAR), and
        // the read-back reaches the host.
        memory_barrier(VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
                       VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT |
                           VK_ACCESS_2_HOST_READ_BIT);
        recorded = b.end_command_buffer(command);
    }
    VkCommandBufferSubmitInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    cb.commandBuffer = command;
    VkSemaphoreSubmitInfo wait{}, signal{};
    wait.sType = signal.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    wait.semaphore = s.acquired;
    signal.semaphore = s.ready;
    wait.stageMask = signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submit.waitSemaphoreInfoCount = 1;
    submit.pWaitSemaphoreInfos = &wait;
    // A failed recording still consumes the acquire (wait only, nothing presented).
    submit.commandBufferInfoCount = recorded == VK_SUCCESS ? 1 : 0;
    submit.pCommandBufferInfos = &cb;
    submit.signalSemaphoreInfoCount = recorded == VK_SUCCESS ? 1 : 0;
    submit.pSignalSemaphoreInfos = &signal;
    VkSwapchainPresentFenceInfoEXT present_fence{};
    present_fence.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT;
    present_fence.swapchainCount = 1;
    present_fence.pFences = &s.shown;
    VkPresentInfoKHR show{};
    show.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    show.pNext = &present_fence;
    show.waitSemaphoreCount = show.swapchainCount = 1;
    show.pWaitSemaphores = &s.ready;
    show.pSwapchains = &p.swapchain;
    show.pImageIndices = &index;
    g_present_stage = "queue lock";
    AcquireSRWLockExclusive(&b.queue_lock);
    g_present_stage = "submit";
    VkResult result = b.queue_submit2(b.queue, 1, &submit, s.done);
    const bool submitted = result == VK_SUCCESS;
    if (submitted && recorded == VK_SUCCESS) {
        g_present_stage = "queue present";
        result = p.queue_present(b.queue, &show);
        if (inject == 's' && result == VK_SUCCESS)
            result = VK_SUBOPTIMAL_KHR;
        // These engine errors still enqueue the semaphore wait and the maintenance fence.
        s.present_pending = result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR ||
                            result == VK_ERROR_OUT_OF_DATE_KHR ||
                            result == VK_ERROR_SURFACE_LOST_KHR ||
                            result == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT;
    }
    VkResult idle = VK_SUCCESS;
    if (env_is_one("D3D12XS_PRESENT_IDLE")) {
        g_present_stage = "device idle";
        idle = p.idle(b.device);
    }
    ReleaseSRWLockExclusive(&b.queue_lock);
    if (submitted) {
        s.in_flight = true;
        s.owner = owner;
        owner = nullptr; // the slot holds it now
        s.swap_bgra = bgra;
        s.frame = frame;
        p.next = (p.next + 1) % kSlots;
    }
    if (submitted && recorded == VK_SUCCESS) {
        if (result == VK_ERROR_OUT_OF_DATE_KHR)
            note_out_of_date(p);
        else if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
            p.out_of_date_rebuilds = 0; // shown
        if (result == VK_SUBOPTIMAL_KHR || acquired == VK_SUBOPTIMAL_KHR)
            note_suboptimal(p);
        else if (result == VK_SUCCESS)
            p.suboptimal_rebuilds = 0;
    }
    if (result == VK_ERROR_SURFACE_LOST_KHR)
        drop_surface(p);
    if (recorded != VK_SUCCESS)
        return recorded;
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR && result != VK_ERROR_OUT_OF_DATE_KHR)
        return result;
    TRY(idle);
    if (sync)
        retire(p, s);
    *synchronous = sync;
    *sample = p.last_sample;
    *lag = static_cast<uint32_t>(frame - p.last_sample_frame);
    return VK_SUCCESS;
}

VkResult present(void* window, const PresentSource& src, uint32_t width, uint32_t height,
                 uint32_t* sample) {
    const auto& b = vkb::get();
    if (!b.ready || !b.swapchain || !b.presentation_fences || !window || !sample || !width ||
        !height || uint64_t{width} * height > UINT32_MAX / 4)
        return VK_ERROR_INITIALIZATION_FAILED;
    if (width > b.max_image_dimension_2d || height > b.max_image_dimension_2d)
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    int64_t t_enter = 0;
    QueryPerformanceCounter(&t_enter);
    bool synchronous = false;
    uint32_t lag = 0;
    AcquireSRWLockExclusive(&g_present_lock);
    const VkResult r = present_locked(g_p, window, src, width, height, sample, &synchronous, &lag);
    g_present_stage = nullptr;
    ReleaseSRWLockExclusive(&g_present_lock);
    if (r != VK_SUCCESS)
        return r;
    // Timing (ms): since the first present, since the previous one, and inside this call. The
    // title has a frame watchdog: frames that take too long make it give up (see rdna_draw.cpp).
    static constinit int64_t freq = 0, first = 0, previous = 0;
    int64_t now = 0;
    QueryPerformanceCounter(&now);
    if (freq == 0) {
        QueryPerformanceFrequency(&freq);
        first = previous = now;
    }
    const uint64_t since_first = static_cast<uint64_t>((now - first) * 1000 / freq),
                   frame = static_cast<uint64_t>((now - previous) * 1000 / freq),
                   inside_us = static_cast<uint64_t>((now - t_enter) * 1000000 / freq);
    previous = now;
    static constinit uint64_t logged = 0;
    const uint64_t n = rt::bump(&logged);
    if (synchronous || n <= 64 || rt::should_log(n, 16))
        rt::Line()
            .str(src.image ? "d3d12_xs.dll: render target presented through Vulkan swapchain"
                           : "d3d12_xs.dll: synthetic buffer presented through Vulkan swapchain")
            .kv("center_rgba", *sample)
            .kv("sample_lag", lag)
            .kv("ms", since_first)
            .kv("frame_ms", frame)
            .kv("present_ms", inside_us / 1000)
            .kv("present_us", inside_us)
            .emit();
    return VK_SUCCESS;
}
#undef TRY

// ---- Presentation of a title render target ----------------------------------------------------
// The console's present call names no window, so the layer presents into a visible top-level
// window of this process (the one the title created). user32 is loaded at run time.
struct WindowSearch {
    uint32_t process;
    void* window;
};
using EnumProc = int(__stdcall*)(void*, intptr_t);
using EnumWindowsFn = int (*)(EnumProc, intptr_t);
using WindowPidFn = uint32_t (*)(void*, uint32_t*);
using VisibleFn = int (*)(void*);
constinit WindowPidFn g_window_pid = nullptr;
constinit VisibleFn g_window_visible = nullptr;
int __stdcall find_window(void* window, intptr_t param) {
    auto* s = reinterpret_cast<WindowSearch*>(param);
    uint32_t pid = 0;
    g_window_pid(window, &pid);
    if (pid != s->process || !g_window_visible(window))
        return 1;
    s->window = window;
    return 0;
}
void* process_window() {
    void* user32 = LoadLibraryA("user32.dll");
    if (user32 == nullptr)
        return nullptr;
    auto enumerate = reinterpret_cast<EnumWindowsFn>(GetProcAddress(user32, "EnumWindows"));
    g_window_pid = reinterpret_cast<WindowPidFn>(GetProcAddress(user32, "GetWindowThreadProcessId"));
    g_window_visible = reinterpret_cast<VisibleFn>(GetProcAddress(user32, "IsWindowVisible"));
    if (!enumerate || !g_window_pid || !g_window_visible)
        return nullptr;
    WindowSearch s{GetCurrentProcessId(), nullptr};
    enumerate(&find_window, reinterpret_cast<intptr_t>(&s));
    return s.window;
}
// The window found by process_window(), re-checked every present (IsWindow / IsWindowVisible)
// instead of enumerating every top-level window each frame.
using IsWindowFn = int (*)(void*);
constinit IsWindowFn g_is_window = nullptr;
constinit void* g_window = nullptr;
void* cached_process_window() {
    if (g_window != nullptr && g_is_window != nullptr && g_is_window(g_window) &&
        g_window_visible(g_window))
        return g_window;
    g_window = process_window();
    if (g_is_window == nullptr)
        if (void* user32 = LoadLibraryA("user32.dll"))
            g_is_window = reinterpret_cast<IsWindowFn>(GetProcAddress(user32, "IsWindow"));
    return g_window;
}
constinit uint32_t g_shown = 0, g_last_pixel = 0;
} // namespace

const char* present_stage() { return g_present_stage; }

bool present_render_target(const void* resource) {
    char v[4] = {};
    if (GetEnvironmentVariableA("D3D12XS_PRESENT", v, sizeof v) == 1 && v[0] == '0')
        return false;
    ImageRef image{};
    // Only a resource that already has its image (it was cleared or drawn to) has contents.
    uint64_t address = 0;
    ResourceDesc desc{};
    if (!resource_info(resource, &address, &desc))
        return false;
    void* held = resource_rendered_at(address, &image);
    if (held == nullptr)
        return false;
    auto release = [&] {
        auto* o = static_cast<Object*>(held);
        reinterpret_cast<uint32_t (*)(Object*)>(o->vtable[2])(o);
    };
    void* window = presentable_format(image.format) ? cached_process_window() : nullptr;
    uint32_t pixel = 0;
    PresentSource src{};
    src.image = image.image;
    src.format = image.format;
    src.owner = static_cast<Object*>(held); // present() adds the reference its submission holds
    const VkResult r = window != nullptr ? present(window, src, image.width, image.height, &pixel)
                                         : VK_ERROR_INITIALIZATION_FAILED;
    release();
    if (r != VK_SUCCESS) {
        static constinit uint64_t failed = 0;
        if (rt::should_log(rt::bump(&failed), 8))
            rt::Line()
                .str("d3d12_xs.dll: render target not presented")
                .kv("window", reinterpret_cast<uint64_t>(window))
                .kv("vk_format", static_cast<uint32_t>(image.format))
                .kv("VkResult", static_cast<uint32_t>(r))
                .emit();
        return false;
    }
    __atomic_store_n(&g_last_pixel, pixel, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_shown, 1, __ATOMIC_ACQ_REL);
    stats::add(stats::kPresentsShown);
    return true;
}
} // namespace d3d

extern "C" rt::com::HRESULT XRuntimePresentBuffer(void* window, uint64_t address, uint32_t width,
                                                  uint32_t height, uint32_t* center_rgba) {
    if (!center_rgba)
        return rt::com::kPointer;
    *center_rgba = 0;
    d3d::PresentSource src{};
    src.address = address;
    VkResult result = d3d::present(window, src, width, height, center_rgba);
    if (result != VK_SUCCESS) {
        rt::Line().str("d3d12_xs.dll: XRuntimePresentBuffer failed").kv("VkResult", result).emit();
        return static_cast<rt::com::HRESULT>(0x80004005);
    }
    return rt::com::kOk;
}

// Test hook: render targets presented so far and the center pixel of the last one (RGBA8).
extern "C" uint32_t XRuntimeLastPresent(uint32_t* center_rgba) {
    if (center_rgba != nullptr)
        *center_rgba = __atomic_load_n(&d3d::g_last_pixel, __ATOMIC_ACQUIRE);
    return __atomic_load_n(&d3d::g_shown, __ATOMIC_ACQUIRE);
}

// Test hooks of the persistent presenter. XRuntimePresentInfo: out[0] presents submitted,
// out[1] swapchains created, out[2] present number of the newest center sample, out[3] that
// sample (RGBA8). XRuntimePresentFlush: retires every in-flight present (their samples taken,
// sources released) and returns the newest sample; the swapchain is kept.
extern "C" void XRuntimePresentInfo(uint64_t* out) {
    if (out == nullptr)
        return;
    AcquireSRWLockExclusive(&d3d::g_present_lock);
    out[0] = d3d::g_p.frames;
    out[1] = d3d::g_p.swapchains_created;
    out[2] = d3d::g_p.last_sample_frame;
    out[3] = d3d::g_p.last_sample;
    ReleaseSRWLockExclusive(&d3d::g_present_lock);
}

extern "C" uint32_t XRuntimePresentFlush() {
    AcquireSRWLockExclusive(&d3d::g_present_lock);
    if (d3d::g_p.initialized)
        d3d::retire_all(d3d::g_p);
    d3d::g_present_stage = nullptr;
    const uint32_t sample = d3d::g_p.last_sample;
    ReleaseSRWLockExclusive(&d3d::g_present_lock);
    __atomic_store_n(&d3d::g_last_pixel, sample, __ATOMIC_RELEASE);
    return sample;
}
