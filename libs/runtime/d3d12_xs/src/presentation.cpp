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

struct Frame {
    const vkb::Backend& b = vkb::get();
    VkSurfaceKHR surface{};
    VkSwapchainKHR swapchain{};
    VkImage image{};
    VkDeviceMemory image_memory{}, read_memory{};
    VkBuffer read_buffer{};
    VkCommandPool pool{};
    VkSemaphore acquired{}, ready{};
    VkFence present_done{};
    Object* source_owner{};
    bool has_image = false, submitted = false, presented = false;
    PFN_vkDestroySurfaceKHR destroy_surface{};
    PFN_vkDestroySwapchainKHR destroy_swapchain{};
    PFN_vkDestroyImage destroy_image{};
    PFN_vkDeviceWaitIdle idle{};
    PFN_vkDestroyFence destroy_fence{};
    PFN_vkWaitForFences wait_fences{};

    ~Frame() {
        AcquireSRWLockExclusive(&b.queue_lock);
        if (has_image && !submitted) {
            // Consume a successful acquisition even when recording/submission failed later.
            VkSemaphoreSubmitInfo wait{};
            wait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
            wait.semaphore = acquired;
            wait.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            VkSubmitInfo2 submit{};
            submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
            submit.waitSemaphoreInfoCount = 1;
            submit.pWaitSemaphoreInfos = &wait;
            b.queue_submit2(b.queue, 1, &submit, VK_NULL_HANDLE);
        }
        if (has_image && idle)
            idle(b.device);
        ReleaseSRWLockExclusive(&b.queue_lock);
        // Queue/device idle does not retire presentation-engine semaphore references.
        g_present_stage = "teardown: present fence wait";
        if (presented)
            wait_fences(b.device, 1, &present_done, VK_TRUE, UINT64_MAX);
        g_present_stage = "teardown: destroy";
        if (present_done)
            destroy_fence(b.device, present_done, nullptr);
        if (pool)
            b.destroy_command_pool(b.device, pool, nullptr);
        if (acquired)
            b.destroy_semaphore(b.device, acquired, nullptr);
        if (ready)
            b.destroy_semaphore(b.device, ready, nullptr);
        if (read_buffer)
            b.destroy_buffer(b.device, read_buffer, nullptr);
        if (read_memory)
            b.free_memory(b.device, read_memory, nullptr);
        if (image)
            destroy_image(b.device, image, nullptr);
        if (image_memory)
            b.free_memory(b.device, image_memory, nullptr);
        if (swapchain)
            destroy_swapchain(b.device, swapchain, nullptr);
        if (surface)
            destroy_surface(b.instance, surface, nullptr);
        if (source_owner) {
            using Release = uint32_t (*)(Object*);
            reinterpret_cast<Release>(source_owner->vtable[2])(source_owner);
        }
        g_present_stage = nullptr;
    }
};

uint32_t memory_type(const vkb::Backend& b, uint32_t bits, VkMemoryPropertyFlags properties) {
    for (uint32_t i = 0; i < b.memory.memoryTypeCount; ++i)
        if ((bits & (1u << i)) &&
            (b.memory.memoryTypes[i].propertyFlags & properties) == properties)
            return i;
    return UINT32_MAX;
}

// The source is either RGBA8 texels in guest memory (`address`) or, when `source_image` is set, an
// RGBA8 image in VK_IMAGE_LAYOUT_GENERAL that is blitted directly.
VkResult present(void* window, uint64_t address, uint32_t width, uint32_t height,
                 uint32_t* sample, VkImage source_image = VK_NULL_HANDLE) {
    const auto& b = vkb::get();
    if (!b.ready || !b.swapchain || !b.presentation_fences || !window || !sample || !width ||
        !height || uint64_t{width} * height > UINT32_MAX / 4)
        return VK_ERROR_INITIALIZATION_FAILED;
    if (width > b.max_image_dimension_2d || height > b.max_image_dimension_2d)
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    int64_t t_enter = 0;
    QueryPerformanceCounter(&t_enter);
    Frame f;
    auto ip = [&](const char* name) {
        return b.get_instance_proc(b.instance, name);
    };
    auto dp = [&](const char* name) {
        return b.get_device_proc(b.device, name);
    };
    auto create_surface = reinterpret_cast<CreateWin32Surface>(ip("vkCreateWin32SurfaceKHR"));
    auto support = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceSupportKHR>(
        ip("vkGetPhysicalDeviceSurfaceSupportKHR"));
    auto capabilities = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
        ip("vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
    auto formats = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>(
        ip("vkGetPhysicalDeviceSurfaceFormatsKHR"));
    auto format_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
        ip("vkGetPhysicalDeviceFormatProperties"));
    f.destroy_surface = reinterpret_cast<PFN_vkDestroySurfaceKHR>(ip("vkDestroySurfaceKHR"));
    auto create_swapchain = reinterpret_cast<PFN_vkCreateSwapchainKHR>(dp("vkCreateSwapchainKHR"));
    f.destroy_swapchain = reinterpret_cast<PFN_vkDestroySwapchainKHR>(dp("vkDestroySwapchainKHR"));
    auto images = reinterpret_cast<PFN_vkGetSwapchainImagesKHR>(dp("vkGetSwapchainImagesKHR"));
    auto acquire = reinterpret_cast<PFN_vkAcquireNextImageKHR>(dp("vkAcquireNextImageKHR"));
    auto queue_present = reinterpret_cast<PFN_vkQueuePresentKHR>(dp("vkQueuePresentKHR"));
    auto create_image = reinterpret_cast<PFN_vkCreateImage>(dp("vkCreateImage"));
    f.destroy_image = reinterpret_cast<PFN_vkDestroyImage>(dp("vkDestroyImage"));
    auto image_requirements =
        reinterpret_cast<PFN_vkGetImageMemoryRequirements>(dp("vkGetImageMemoryRequirements"));
    auto bind_image = reinterpret_cast<PFN_vkBindImageMemory>(dp("vkBindImageMemory"));
    auto copy_image = reinterpret_cast<PFN_vkCmdCopyBufferToImage>(dp("vkCmdCopyBufferToImage"));
    auto copy_readback = reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(dp("vkCmdCopyImageToBuffer"));
    auto blit = reinterpret_cast<PFN_vkCmdBlitImage>(dp("vkCmdBlitImage"));
    auto unmap = reinterpret_cast<PFN_vkUnmapMemory>(dp("vkUnmapMemory"));
    f.idle = reinterpret_cast<PFN_vkDeviceWaitIdle>(dp("vkDeviceWaitIdle"));
    auto create_fence = reinterpret_cast<PFN_vkCreateFence>(dp("vkCreateFence"));
    f.destroy_fence = reinterpret_cast<PFN_vkDestroyFence>(dp("vkDestroyFence"));
    f.wait_fences = reinterpret_cast<PFN_vkWaitForFences>(dp("vkWaitForFences"));
    if (!create_surface || !support || !capabilities || !formats || !format_properties ||
        !f.destroy_surface || !create_swapchain || !f.destroy_swapchain || !images || !acquire ||
        !queue_present || !create_image || !f.destroy_image || !image_requirements || !bind_image ||
        !copy_image || !copy_readback || !blit || !unmap || !f.idle || !create_fence ||
        !f.destroy_fence || !f.wait_fences)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkBuffer source{};
    uint64_t source_offset = 0;
    if (!source_image && (!acquire_buffer_range(address, uint64_t{width} * height * 4, &source,
                                                &source_offset, &f.source_owner) ||
                          (source_offset & 3)))
        return VK_ERROR_VALIDATION_FAILED_EXT;

#define TRY(call)                                                                                  \
    do {                                                                                           \
        VkResult status = (call);                                                                  \
        if (status != VK_SUCCESS)                                                                  \
            return status;                                                                         \
    } while (false)
    Win32SurfaceInfo surface{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, nullptr, 0,
                             GetModuleHandleW(nullptr), window};
    g_present_stage = "create surface";
    TRY(create_surface(b.instance, &surface, nullptr, &f.surface));
    g_present_stage = "surface queries";
    VkBool32 supported = VK_FALSE;
    TRY(support(b.physical, b.queue_family, f.surface, &supported));
    if (!supported)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    VkSurfaceCapabilitiesKHR caps{};
    TRY(capabilities(b.physical, f.surface, &caps));
    uint32_t count = 0;
    TRY(formats(b.physical, f.surface, &count, nullptr));
    if (!count || count > 64)
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    VkSurfaceFormatKHR choices[64]{};
    TRY(formats(b.physical, f.surface, &count, choices));
    VkSurfaceFormatKHR chosen{};
    for (uint32_t i = 0; i < count; ++i)
        if ((choices[i].format == VK_FORMAT_R8G8B8A8_UNORM ||
             choices[i].format == VK_FORMAT_B8G8R8A8_UNORM) &&
            choices[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
            chosen = choices[i];
    if (chosen.format == VK_FORMAT_UNDEFINED)
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    VkFormatProperties src_properties{}, dst_properties{};
    format_properties(b.physical, VK_FORMAT_R8G8B8A8_UNORM, &src_properties);
    format_properties(b.physical, chosen.format, &dst_properties);
    if (!(src_properties.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) ||
        !(dst_properties.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT))
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    const VkImageUsageFlags usage =
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if ((caps.supportedUsageFlags & usage) != usage)
        return VK_ERROR_FEATURE_NOT_PRESENT;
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
        return VK_ERROR_OUT_OF_DATE_KHR;
    VkSwapchainCreateInfoKHR swap{};
    swap.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    swap.surface = f.surface;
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
    swap.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    swap.clipped = VK_TRUE;
    g_present_stage = "create swapchain";
    TRY(create_swapchain(b.device, &swap, nullptr, &f.swapchain));
    g_present_stage = "create objects";
    TRY(images(b.device, f.swapchain, &count, nullptr));
    if (!count || count > 16)
        return VK_ERROR_TOO_MANY_OBJECTS;
    VkImage swap_images[16]{};
    TRY(images(b.device, f.swapchain, &count, swap_images));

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
    TRY(create_image(b.device, &image, nullptr, &f.image));
    VkMemoryRequirements req{};
    image_requirements(b.device, f.image, &req);
    uint32_t type = memory_type(b, req.memoryTypeBits, 0);
    if (type == UINT32_MAX)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    VkMemoryAllocateInfo memory{};
    memory.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    memory.allocationSize = req.size;
    memory.memoryTypeIndex = type;
    TRY(b.allocate_memory(b.device, &memory, nullptr, &f.image_memory));
    TRY(bind_image(b.device, f.image, f.image_memory, 0));
    VkBufferCreateInfo read{};
    read.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    read.size = 4;
    read.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    read.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    TRY(b.create_buffer(b.device, &read, nullptr, &f.read_buffer));
    b.buffer_memory_requirements(b.device, f.read_buffer, &req);
    type = memory_type(b, req.memoryTypeBits,
                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (type == UINT32_MAX)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    memory.allocationSize = req.size;
    memory.memoryTypeIndex = type;
    TRY(b.allocate_memory(b.device, &memory, nullptr, &f.read_memory));
    TRY(b.bind_buffer_memory(b.device, f.read_buffer, f.read_memory, 0));
    VkCommandPoolCreateInfo pool{};
    pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool.queueFamilyIndex = b.queue_family;
    TRY(b.create_command_pool(b.device, &pool, nullptr, &f.pool));
    VkCommandBufferAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocate.commandPool = f.pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 1;
    VkCommandBuffer command{};
    TRY(b.allocate_command_buffers(b.device, &allocate, &command));
    VkSemaphoreCreateInfo semaphore{};
    semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    TRY(b.create_semaphore(b.device, &semaphore, nullptr, &f.acquired));
    TRY(b.create_semaphore(b.device, &semaphore, nullptr, &f.ready));
    VkFenceCreateInfo fence{};
    fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    TRY(create_fence(b.device, &fence, nullptr, &f.present_done));
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    TRY(b.begin_command_buffer(command, &begin));
    uint32_t index = 0;
    g_present_stage = "acquire";
    VkResult acquired =
        acquire(b.device, f.swapchain, UINT64_MAX, f.acquired, VK_NULL_HANDLE, &index);
    g_present_stage = "record";
    if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR)
        return acquired;
    f.has_image = true;
    auto transition = [&](VkImage target, VkImageLayout old_layout, VkImageLayout new_layout,
                          VkPipelineStageFlags2 source_stage, VkAccessFlags2 source_access,
                          VkPipelineStageFlags2 destination_stage,
                          VkAccessFlags2 destination_access) {
        VkImageMemoryBarrier2 barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        barrier.srcStageMask = source_stage;
        barrier.srcAccessMask = source_access;
        barrier.dstStageMask = destination_stage;
        barrier.dstAccessMask = destination_access;
        barrier.oldLayout = old_layout;
        barrier.newLayout = new_layout;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = target;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo dependency{};
        dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dependency.imageMemoryBarrierCount = 1;
        dependency.pImageMemoryBarriers = &barrier;
        b.cmd_pipeline_barrier2(command, &dependency);
    };
    VkMemoryBarrier2 visibility{};
    visibility.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    visibility.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    visibility.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    visibility.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    visibility.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
    VkDependencyInfo dependency{};
    dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &visibility;
    b.cmd_pipeline_barrier2(command, &dependency);
    if (!source_image) {
    transition(f.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 0,
               VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkBufferImageCopy upload{};
    upload.bufferOffset = source_offset;
    upload.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    upload.imageExtent = {width, height, 1};
    copy_image(command, source, f.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &upload);
    transition(f.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
               VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    }
    transition(swap_images[index], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               0, 0, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkImageBlit region{};
    region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.srcOffsets[1] = {static_cast<int32_t>(width), static_cast<int32_t>(height), 1};
    region.dstOffsets[1] = {static_cast<int32_t>(extent.width), static_cast<int32_t>(extent.height),
                            1};
    blit(command, source_image ? source_image : f.image,
         source_image ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         swap_images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region, VK_FILTER_NEAREST);
    transition(swap_images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
               VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
               VK_ACCESS_2_TRANSFER_READ_BIT);
    VkBufferImageCopy readback{};
    readback.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    readback.imageOffset = {static_cast<int32_t>(extent.width / 2),
                            static_cast<int32_t>(extent.height / 2), 0};
    readback.imageExtent = {1, 1, 1};
    copy_readback(command, swap_images[index], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, f.read_buffer,
                  1, &readback);
    transition(swap_images[index], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
               VK_ACCESS_2_TRANSFER_READ_BIT, 0, 0);
    visibility.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    visibility.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    visibility.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    visibility.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    b.cmd_pipeline_barrier2(command, &dependency);
    TRY(b.end_command_buffer(command));
    VkCommandBufferSubmitInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    cb.commandBuffer = command;
    VkSemaphoreSubmitInfo wait{};
    wait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    VkSemaphoreSubmitInfo signal{};
    signal.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    wait.semaphore = f.acquired;
    signal.semaphore = f.ready;
    wait.stageMask = signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submit.waitSemaphoreInfoCount = submit.signalSemaphoreInfoCount =
        submit.commandBufferInfoCount = 1;
    submit.pWaitSemaphoreInfos = &wait;
    submit.pSignalSemaphoreInfos = &signal;
    submit.pCommandBufferInfos = &cb;
    VkPresentInfoKHR show{};
    show.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    VkSwapchainPresentFenceInfoEXT present_fence{};
    present_fence.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT;
    present_fence.swapchainCount = 1;
    present_fence.pFences = &f.present_done;
    show.pNext = &present_fence;
    show.waitSemaphoreCount = show.swapchainCount = 1;
    show.pWaitSemaphores = &f.ready;
    show.pSwapchains = &f.swapchain;
    show.pImageIndices = &index;
    g_present_stage = "queue lock";
    AcquireSRWLockExclusive(&b.queue_lock);
    g_present_stage = "submit";
    VkResult result = b.queue_submit2(b.queue, 1, &submit, VK_NULL_HANDLE);
    if (result == VK_SUCCESS) {
        f.submitted = true;
        g_present_stage = "queue present";
        result = queue_present(b.queue, &show);
        // These engine errors still enqueue semaphore waits and the maintenance fence.
        f.presented = result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR ||
                      result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_ERROR_SURFACE_LOST_KHR ||
                      result == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT;
    }
    g_present_stage = "device idle";
    VkResult idle_result = f.idle(b.device);
    ReleaseSRWLockExclusive(&b.queue_lock);
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
        return result;
    TRY(idle_result);
    g_present_stage = "present fence wait";
    TRY(f.wait_fences(b.device, 1, &f.present_done, VK_TRUE, UINT64_MAX));
    g_present_stage = "readback";
    void* host = nullptr;
    TRY(b.map_memory(b.device, f.read_memory, 0, 4, 0, &host));
    uint32_t pixel = *static_cast<uint32_t*>(host);
    unmap(b.device, f.read_memory);
    if (chosen.format == VK_FORMAT_B8G8R8A8_UNORM)
        pixel = (pixel & 0xff00ff00u) | ((pixel & 0xffu) << 16) | ((pixel >> 16) & 0xffu);
    *sample = pixel;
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
                   inside = static_cast<uint64_t>((now - t_enter) * 1000 / freq);
    previous = now;
    rt::Line()
        .str(source_image ? "d3d12_xs.dll: render target presented through Vulkan swapchain"
                          : "d3d12_xs.dll: synthetic buffer presented through Vulkan swapchain")
        .kv("center_rgba", pixel)
        .kv("ms", since_first)
        .kv("frame_ms", frame)
        .kv("present_ms", inside)
        .emit();
    return VK_SUCCESS;
#undef TRY
}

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
    void* window = image.format == VK_FORMAT_R8G8B8A8_UNORM ? process_window() : nullptr;
    uint32_t pixel = 0;
    const VkResult r = window != nullptr
                           ? present(window, 0, image.width, image.height, &pixel, image.image)
                           : VK_ERROR_INITIALIZATION_FAILED;
    release();
    if (r != VK_SUCCESS) {
        static constinit uint64_t failed = 0;
        if (rt::should_log(rt::bump(&failed), 8))
            rt::Line()
                .str("d3d12_xs.dll: render target not presented")
                .kv("window", reinterpret_cast<uint64_t>(window))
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
    VkResult result = d3d::present(window, address, width, height, center_rgba);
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
