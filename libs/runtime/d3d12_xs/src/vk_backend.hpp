// Vulkan backend of d3d12_xs.dll: instance, physical device, logical device and queues.
//
// The PE DLL reaches the host driver through Wine's vulkan-1.dll (winevulkan), loaded at run
// time with LoadLibraryA. No Vulkan loader is linked. Every Vulkan entry point is fetched with
// vkGetInstanceProcAddr or vkGetDeviceProcAddr.
#pragma once

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

namespace vkb {

struct Backend {
    bool ready = false;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    uint32_t queue_family = 0;
    VkQueue queue = VK_NULL_HANDLE; // graphics + compute; D3D12 queues share it for now
    bool timeline_semaphore = false;
    bool buffer_device_address = false;
    bool swapchain = false;

    PFN_vkGetInstanceProcAddr get_instance_proc = nullptr;
    PFN_vkGetDeviceProcAddr get_device_proc = nullptr;

    // Device entry points used by the D3D12 objects (loaded once the device exists).
    PFN_vkCreateSemaphore create_semaphore = nullptr;
    PFN_vkDestroySemaphore destroy_semaphore = nullptr;
    PFN_vkGetSemaphoreCounterValue get_semaphore_counter = nullptr;
    PFN_vkSignalSemaphore signal_semaphore = nullptr;
    PFN_vkWaitSemaphores wait_semaphores = nullptr;
    PFN_vkCreateCommandPool create_command_pool = nullptr;
    PFN_vkDestroyCommandPool destroy_command_pool = nullptr;
    PFN_vkResetCommandPool reset_command_pool = nullptr;
    PFN_vkAllocateCommandBuffers allocate_command_buffers = nullptr;
    PFN_vkFreeCommandBuffers free_command_buffers = nullptr;
    PFN_vkBeginCommandBuffer begin_command_buffer = nullptr;
    PFN_vkEndCommandBuffer end_command_buffer = nullptr;
    PFN_vkResetCommandBuffer reset_command_buffer = nullptr;
    PFN_vkCmdPipelineBarrier cmd_pipeline_barrier = nullptr;
};

// Creates the instance and the device once; later calls return the same result. Logs each step
// and every failure (with its VkResult). Returns false when Vulkan is not usable.
bool init();

const Backend& get();

} // namespace vkb
