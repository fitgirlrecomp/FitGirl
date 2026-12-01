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
    bool graphics = false;
    bool update_after_bind = false; // sampled image and sampler descriptors
    bool geometry_shader = false; // geometryShader enabled (rect list emulation)
    bool sampler_anisotropy = false; // samplerAnisotropy enabled
    bool a8_unorm = false; // VK_KHR_maintenance5 enabled and A8_UNORM_KHR is a sampled + blendable color attachment
    bool blend_32bit_float = false; // R32 / R32G32 / R32G32B32A32_SFLOAT all have COLOR_ATTACHMENT_BLEND
    float max_sampler_anisotropy = 1.0f;
    VkPhysicalDeviceLimits limits{};
    bool timeline_semaphore = false;
    bool pipeline_statistics = false; // VkPhysicalDeviceFeatures::pipelineStatisticsQuery enabled
    bool buffer_device_address = false;
    bool swapchain = false;
    bool presentation_fences = false;
    bool robust_buffers = false; // robustBufferAccess2: out-of-view stores must be discarded
    uint64_t storage_buffer_alignment = 0, max_storage_buffer_range = 0;
    uint64_t storage_buffer_bounds_alignment = 0;
    bool external_memory_host = false; // VK_EXT_external_memory_host enabled
    uint64_t host_pointer_alignment = 0;
    VkPhysicalDeviceMemoryProperties memory{};
    mutable void* queue_lock = nullptr; // SRWLOCK: vkQueueSubmit2 needs external synchronization

    PFN_vkGetInstanceProcAddr get_instance_proc = nullptr;
    PFN_vkGetDeviceProcAddr get_device_proc = nullptr;

    // Device entry points used by the D3D12 objects (loaded once the device exists).
    PFN_vkCreateGraphicsPipelines create_graphics_pipelines = nullptr;
    PFN_vkCreateImage create_image = nullptr;
    PFN_vkDestroyImage destroy_image = nullptr;
    PFN_vkGetImageMemoryRequirements image_requirements = nullptr;
    PFN_vkBindImageMemory bind_image = nullptr;
    PFN_vkCreateImageView create_image_view = nullptr;
    PFN_vkDestroyImageView destroy_image_view = nullptr;
    PFN_vkCreateSampler create_sampler = nullptr;
    PFN_vkDestroySampler destroy_sampler = nullptr;
    PFN_vkCmdBeginRendering cmd_begin_rendering = nullptr;
    PFN_vkCmdEndRendering cmd_end_rendering = nullptr;
    PFN_vkCmdSetViewport cmd_set_viewport = nullptr;
    PFN_vkCmdSetScissor cmd_set_scissor = nullptr;
    PFN_vkCmdSetBlendConstants cmd_set_blend_constants = nullptr;
    // Vulkan 1.3 core (dynamic primitive topology); null when the device does not expose it.
    PFN_vkCmdSetPrimitiveTopology cmd_set_primitive_topology = nullptr;
    PFN_vkCmdBindVertexBuffers2 cmd_bind_vertex_buffers2 = nullptr;
    PFN_vkCmdBindIndexBuffer cmd_bind_index_buffer = nullptr;
    PFN_vkCmdDraw cmd_draw = nullptr;
    PFN_vkCmdDrawIndexed cmd_draw_indexed = nullptr;
    PFN_vkCmdCopyBufferToImage cmd_copy_buffer_to_image = nullptr;
    PFN_vkCmdCopyImageToBuffer cmd_copy_image_to_buffer = nullptr;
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
    PFN_vkCreateDescriptorSetLayout create_descriptor_set_layout = nullptr;
    PFN_vkDestroyDescriptorSetLayout destroy_descriptor_set_layout = nullptr;
    PFN_vkCreateDescriptorPool create_descriptor_pool = nullptr;
    PFN_vkDestroyDescriptorPool destroy_descriptor_pool = nullptr;
    PFN_vkAllocateDescriptorSets allocate_descriptor_sets = nullptr;
    PFN_vkUpdateDescriptorSets update_descriptor_sets = nullptr;
    PFN_vkCmdBindDescriptorSets cmd_bind_descriptor_sets = nullptr;
    PFN_vkDestroyPipeline destroy_pipeline = nullptr;
    PFN_vkCmdBindPipeline cmd_bind_pipeline = nullptr;
    PFN_vkCmdPushConstants cmd_push_constants = nullptr;
    PFN_vkCmdDispatch cmd_dispatch = nullptr;
    PFN_vkGetBufferDeviceAddress buffer_device_address_of = nullptr;
    uint32_t max_image_dimension_2d = 0, max_image_array_layers = 0;
    uint32_t max_image_dimension_3d = 0;
    uint32_t max_push_constants = 0; // VkPhysicalDeviceLimits::maxPushConstantsSize
    float timestamp_period = 0;      // ... ::timestampPeriod (ns per tick; 0: none)
    uint32_t timestamp_valid_bits = 0; // of the queue family used
    PFN_vkDestroyQueryPool destroy_query_pool = nullptr;
    // Images (render targets and textures backed by device memory); optional.
    PFN_vkGetImageMemoryRequirements image_memory_requirements = nullptr;
    PFN_vkBindImageMemory bind_image_memory = nullptr;
    PFN_vkCmdClearColorImage cmd_clear_color_image = nullptr;
    PFN_vkCmdClearDepthStencilImage cmd_clear_depth_image = nullptr;
    PFN_vkQueueWaitIdle queue_wait_idle = nullptr;
    PFN_vkUnmapMemory unmap_memory = nullptr;
    PFN_vkInvalidateMappedMemoryRanges invalidate_mapped_memory = nullptr;
    bool images = false; // all of the above loaded
};

// Creates the instance and the device once; later calls return the same result. Logs each step
// and every failure (with its VkResult). Returns false when Vulkan is not usable.
bool init();

const Backend& get();
uint32_t queue_lock_owner(); // hang dump: thread id holding the queue lock, 0 = free

// Submits under the queue lock. Returns the VkResult.
VkResult submit(const VkSubmitInfo2* infos, uint32_t count);

// Submits and waits for the queue to go idle (everything submitted so far finishes). For
// one-off work such as an image's first layout transition or a frame read-back.
VkResult submit_and_wait(const VkSubmitInfo2* infos, uint32_t count);

} // namespace vkb
