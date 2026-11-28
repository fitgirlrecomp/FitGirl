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
    bool pipeline_statistics = false; // VkPhysicalDeviceFeatures::pipelineStatisticsQuery enabled
    bool buffer_device_address = false;
    bool swapchain = false;
    bool external_memory_host = false; // VK_EXT_external_memory_host enabled
    uint64_t host_pointer_alignment = 0;
    VkPhysicalDeviceMemoryProperties memory{};
    void* queue_lock = nullptr; // SRWLOCK: vkQueueSubmit2 needs external synchronization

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
    PFN_vkCmdPipelineBarrier2 cmd_pipeline_barrier2 = nullptr;
    PFN_vkQueueSubmit2 queue_submit2 = nullptr;
    PFN_vkCmdCopyBuffer cmd_copy_buffer = nullptr;
    PFN_vkCmdFillBuffer cmd_fill_buffer = nullptr;
    PFN_vkCreateBuffer create_buffer = nullptr;
    PFN_vkDestroyBuffer destroy_buffer = nullptr;
    PFN_vkAllocateMemory allocate_memory = nullptr;
    PFN_vkFreeMemory free_memory = nullptr;
    PFN_vkBindBufferMemory bind_buffer_memory = nullptr;
    PFN_vkGetBufferMemoryRequirements buffer_memory_requirements = nullptr;
    PFN_vkGetMemoryHostPointerPropertiesEXT host_pointer_properties = nullptr;
    PFN_vkCreateQueryPool create_query_pool = nullptr;
    PFN_vkMapMemory map_memory = nullptr;
    PFN_vkCreateShaderModule create_shader_module = nullptr;
    PFN_vkDestroyShaderModule destroy_shader_module = nullptr;
    PFN_vkCreatePipelineLayout create_pipeline_layout = nullptr;
    PFN_vkDestroyPipelineLayout destroy_pipeline_layout = nullptr;
    PFN_vkCreateComputePipelines create_compute_pipelines = nullptr;
    PFN_vkDestroyPipeline destroy_pipeline = nullptr;
    PFN_vkCmdBindPipeline cmd_bind_pipeline = nullptr;
    PFN_vkCmdPushConstants cmd_push_constants = nullptr;
    PFN_vkCmdDispatch cmd_dispatch = nullptr;
    PFN_vkGetBufferDeviceAddress buffer_device_address_of = nullptr;
    uint32_t max_push_constants = 0; // VkPhysicalDeviceLimits::maxPushConstantsSize
    float timestamp_period = 0;      // ... ::timestampPeriod (ns per tick; 0: none)
    uint32_t timestamp_valid_bits = 0; // of the queue family used
    PFN_vkDestroyQueryPool destroy_query_pool = nullptr;
    // Images (render targets and textures backed by device memory); optional.
    PFN_vkCreateImage create_image = nullptr;
    PFN_vkDestroyImage destroy_image = nullptr;
    PFN_vkGetImageMemoryRequirements image_memory_requirements = nullptr;
    PFN_vkBindImageMemory bind_image_memory = nullptr;
    PFN_vkCmdClearColorImage cmd_clear_color_image = nullptr;
    PFN_vkCmdCopyImageToBuffer cmd_copy_image_to_buffer = nullptr;
    PFN_vkQueueWaitIdle queue_wait_idle = nullptr;
    PFN_vkUnmapMemory unmap_memory = nullptr;
    PFN_vkInvalidateMappedMemoryRanges invalidate_mapped_memory = nullptr;
    bool images = false; // all of the above loaded
};

// Creates the instance and the device once; later calls return the same result. Logs each step
// and every failure (with its VkResult). Returns false when Vulkan is not usable.
bool init();

const Backend& get();

// Submits under the queue lock. Returns the VkResult.
VkResult submit(const VkSubmitInfo2* infos, uint32_t count);

// Submits and waits for the queue to go idle (everything submitted so far finishes). For
// one-off work such as an image's first layout transition or a frame read-back.
VkResult submit_and_wait(const VkSubmitInfo2* infos, uint32_t count);

} // namespace vkb
