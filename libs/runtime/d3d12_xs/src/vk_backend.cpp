// Vulkan bootstrap for d3d12_xs.dll (see vk_backend.hpp).
#include "vk_backend.hpp"

#include <rt/diag.hpp>

extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
__declspec(dllimport) void* LoadLibraryA(const char*);
__declspec(dllimport) void* GetProcAddress(void*, const char*);
__declspec(dllimport) void AcquireSRWLockExclusive(void*);
__declspec(dllimport) void ReleaseSRWLockExclusive(void*);
}

extern "C" __declspec(dllimport) rt::DWORD GetCurrentThreadId();

namespace vkb {
namespace {

constinit Backend g_backend{};
constinit volatile uint32_t g_queue_owner = 0; // thread id holding queue_lock (hang dump)
constinit int g_state = 0; // 0 not tried, 1 ready, 2 failed
constinit void* g_lock = nullptr;

void fail(const char* step, VkResult r) {
    rt::Line()
        .str("d3d12_xs.dll: vulkan: ")
        .str(step)
        .str(" failed")
        .kv("VkResult", static_cast<uint32_t>(r))
        .emit();
}

bool same_name(const char* a, const char* b) {
    while (*a && *a == *b)
        ++a, ++b;
    return *a == *b;
}

// The extension list comes from the heap: 512 VkExtensionProperties are 133 KiB, and this used
// to be inlined into vkb::init (a 152 KiB frame on whichever title thread creates the device).
__attribute__((noinline)) bool has_device_extension(PFN_vkEnumerateDeviceExtensionProperties enumerate,
                                                    VkPhysicalDevice p, const char* name) {
    uint32_t n = 0;
    if (enumerate(p, nullptr, &n, nullptr) != VK_SUCCESS || n == 0)
        return false;
    auto* props = static_cast<VkExtensionProperties*>(HeapAlloc(GetProcessHeap(), 0, n * sizeof(VkExtensionProperties)));
    if (props == nullptr)
        return false;
    bool found = false;
    if (enumerate(p, nullptr, &n, props) >= 0)
        for (uint32_t i = 0; i < n && !found; ++i)
            found = same_name(props[i].extensionName, name);
    HeapFree(GetProcessHeap(), 0, props);
    return found;
}

bool create() {
    Backend& b = g_backend;
    void* lib = LoadLibraryA("vulkan-1.dll");
    if (lib == nullptr) {
        rt::Line().str("d3d12_xs.dll: vulkan: vulkan-1.dll not found").emit();
        return false;
    }
    b.get_instance_proc =
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(lib, "vkGetInstanceProcAddr"));
    if (b.get_instance_proc == nullptr) {
        rt::Line().str("d3d12_xs.dll: vulkan: vkGetInstanceProcAddr missing").emit();
        return false;
    }
    auto gip = b.get_instance_proc;
    auto create_instance =
        reinterpret_cast<PFN_vkCreateInstance>(gip(VK_NULL_HANDLE, "vkCreateInstance"));
    if (create_instance == nullptr)
        return false;

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "d3d12_xs";
    app.pEngineName = "harness-d3d12_xs";
    app.apiVersion = VK_API_VERSION_1_3;
    const char* instance_ext[] = {"VK_KHR_surface", "VK_KHR_win32_surface",
                                  "VK_KHR_get_surface_capabilities2", "VK_EXT_surface_maintenance1"};
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 4;
    ici.ppEnabledExtensionNames = instance_ext;
    // Query optional instance dependencies before requesting them, including on compute-only hosts.
    auto enumerate_instance = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
        gip(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
    VkExtensionProperties instance_properties[64]{};
    uint32_t instance_count = 64;
    bool has_maintenance = false, has_surface_queries = false;
    if (enumerate_instance && enumerate_instance(nullptr, &instance_count, instance_properties) >= 0)
        for (uint32_t i = 0; i < instance_count; ++i) {
            has_maintenance |= same_name(instance_properties[i].extensionName, "VK_EXT_surface_maintenance1");
            has_surface_queries |= same_name(instance_properties[i].extensionName, "VK_KHR_get_surface_capabilities2");
        }
    ici.enabledExtensionCount = has_maintenance && has_surface_queries ? 4 : 2;
    VkResult r = create_instance(&ici, nullptr, &b.instance);
    const bool surface_maintenance = r == VK_SUCCESS && ici.enabledExtensionCount == 4;
    if (r != VK_SUCCESS) {
        ici.enabledExtensionCount = 2;
        r = create_instance(&ici, nullptr, &b.instance);
        if (r != VK_SUCCESS) {
            fail("vkCreateInstance with surface extensions", r);
            ici.enabledExtensionCount = 0;
            r = create_instance(&ici, nullptr, &b.instance);
            if (r != VK_SUCCESS) {
                fail("vkCreateInstance", r);
                return false;
            }
        }
    }

    auto enum_devices = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        gip(b.instance, "vkEnumeratePhysicalDevices"));
    auto get_props = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        gip(b.instance, "vkGetPhysicalDeviceProperties"));
    auto get_families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        gip(b.instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    auto get_features2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
        gip(b.instance, "vkGetPhysicalDeviceFeatures2"));
    auto enum_dev_ext = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        gip(b.instance, "vkEnumerateDeviceExtensionProperties"));
    auto create_device = reinterpret_cast<PFN_vkCreateDevice>(gip(b.instance, "vkCreateDevice"));
    b.get_device_proc =
        reinterpret_cast<PFN_vkGetDeviceProcAddr>(gip(b.instance, "vkGetDeviceProcAddr"));
    if (!enum_devices || !get_props || !get_families || !get_features2 || !enum_dev_ext ||
        !create_device || !b.get_device_proc) {
        rt::Line().str("d3d12_xs.dll: vulkan: instance entry points missing").emit();
        return false;
    }

    VkPhysicalDevice devices[16];
    uint32_t count = 16;
    r = enum_devices(b.instance, &count, devices);
    if (r < 0 || count == 0) {
        fail("vkEnumeratePhysicalDevices", r);
        return false;
    }
    // Prefer a discrete GPU (the RTX 4060 on the target machine), else the first device.
    uint32_t pick = 0;
    for (uint32_t i = 0; i < count; ++i) {
        VkPhysicalDeviceProperties p{};
        get_props(devices[i], &p);
        rt::Line()
            .str("d3d12_xs.dll: vulkan: device ")
            .dec(i)
            .str(" \"")
            .str(p.deviceName)
            .str("\"")
            .kv("type", p.deviceType)
            .kv("api", p.apiVersion)
            .kv("driver", p.driverVersion)
            .emit();
        if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            pick = i;
            break;
        }
    }
    b.physical = devices[pick];
    {
        VkPhysicalDeviceProperties p{};
        get_props(b.physical, &p);
        b.limits = p.limits;
        b.max_push_constants = p.limits.maxPushConstantsSize;
        b.max_image_dimension_2d = p.limits.maxImageDimension2D;
        b.max_image_array_layers = p.limits.maxImageArrayLayers;
        b.max_image_dimension_3d = p.limits.maxImageDimension3D;
        b.storage_buffer_alignment = p.limits.minStorageBufferOffsetAlignment;
        b.max_storage_buffer_range = p.limits.maxStorageBufferRange;
        b.timestamp_period = p.limits.timestampPeriod;
        b.max_sampler_anisotropy = p.limits.maxSamplerAnisotropy;
    }

    VkQueueFamilyProperties families[32];
    uint32_t nf = 32;
    get_families(b.physical, &nf, families);
    bool found = false;
    for (uint32_t i = 0; i < nf && !found; ++i) {
        const VkQueueFlags need = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
        if ((families[i].queueFlags & need) == need) {
            b.queue_family = i;
            b.timestamp_valid_bits = families[i].timestampValidBits;
            found = true;
        }
    }
    if (!found) {
        rt::Line().str("d3d12_xs.dll: vulkan: no graphics+compute queue family").emit();
        return false;
    }

    VkPhysicalDeviceVulkan12Features f12{};
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance{};
    maintenance.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT;
    if (surface_maintenance && has_device_extension(enum_dev_ext, b.physical, "VK_EXT_swapchain_maintenance1"))
        f12.pNext = &maintenance;
    const bool has_robustness2 =
        has_device_extension(enum_dev_ext, b.physical, "VK_EXT_robustness2");
    VkPhysicalDeviceRobustness2FeaturesEXT robustness{};
    robustness.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
    if (has_robustness2) {
        robustness.pNext = f12.pNext;
        f12.pNext = &robustness;
    }
    // DXGI A8_UNORM render targets (the UI's text mask, boot g1) as VK_FORMAT_A8_UNORM_KHR.
    VkPhysicalDeviceMaintenance5FeaturesKHR m5{};
    m5.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR;
    if (has_device_extension(enum_dev_ext, b.physical, "VK_KHR_maintenance5")) {
        m5.pNext = f12.pNext;
        f12.pNext = &m5;
    }
    VkPhysicalDeviceVulkan13Features f13{};
    f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    f13.pNext = f12.pNext;
    f12.pNext = &f13;
    VkPhysicalDeviceFeatures2 f2{};
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext = &f12;
    get_features2(b.physical, &f2);
    b.presentation_fences = maintenance.swapchainMaintenance1 == VK_TRUE;
    b.timeline_semaphore = f12.timelineSemaphore == VK_TRUE;
    b.buffer_device_address = f12.bufferDeviceAddress == VK_TRUE;
    VkPhysicalDeviceVulkan12Features enable12{};
    enable12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    enable12.timelineSemaphore = f12.timelineSemaphore;
    // Textured draws rewrite their descriptor set at submission when the title changed the
    // descriptors after recording.
    enable12.descriptorBindingSampledImageUpdateAfterBind = f12.descriptorBindingSampledImageUpdateAfterBind;
    b.update_after_bind = f12.descriptorBindingSampledImageUpdateAfterBind == VK_TRUE;
    enable12.bufferDeviceAddress = f12.bufferDeviceAddress;
    // Translated shaders declare the VulkanMemoryModel capability (dxil-spirv) and use 8/16-bit
    // storage and int64 for raw addressing: enable what the device has.
    enable12.vulkanMemoryModel = f12.vulkanMemoryModel;
    enable12.vulkanMemoryModelDeviceScope = f12.vulkanMemoryModelDeviceScope;
    enable12.shaderInt8 = f12.shaderInt8;
    enable12.storageBuffer8BitAccess = f12.storageBuffer8BitAccess;
    enable12.shaderFloat16 = f12.shaderFloat16;
    VkPhysicalDeviceVulkan13Features enable13{};
    enable13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    enable13.synchronization2 = VK_TRUE;
    enable13.dynamicRendering = f13.dynamicRendering;
    b.graphics = f13.dynamicRendering == VK_TRUE;
    VkPhysicalDeviceRobustness2FeaturesEXT enable_robustness{};
    enable_robustness.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
    b.robust_buffers = robustness.robustBufferAccess2 && f2.features.robustBufferAccess;
    enable_robustness.robustBufferAccess2 = b.robust_buffers;
    enable13.pNext = b.presentation_fences ? &maintenance : nullptr;
    if (b.robust_buffers) {
        enable_robustness.pNext = enable13.pNext;
        enable13.pNext = &enable_robustness;
    }
    VkPhysicalDeviceMaintenance5FeaturesKHR enable_m5{};
    enable_m5.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR;
    if (m5.maintenance5 == VK_TRUE) {
        if (auto fmt = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
                gip(b.instance, "vkGetPhysicalDeviceFormatProperties"))) {
            VkFormatProperties p{};
            fmt(b.physical, VK_FORMAT_A8_UNORM_KHR, &p);
            constexpr VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
                VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
            b.a8_unorm = (p.optimalTilingFeatures & need) == need;
        }
    }
    if (b.a8_unorm) {
        enable_m5.maintenance5 = VK_TRUE;
        enable_m5.pNext = enable13.pNext;
        enable13.pNext = &enable_m5;
    }
    enable12.pNext = &enable13;
    VkPhysicalDeviceFeatures2 enable2{};
    enable2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    enable2.pNext = &enable12;
    // D3D12 pipeline-statistics query heaps (the title creates one, query.cpp).
    b.pipeline_statistics = f2.features.pipelineStatisticsQuery == VK_TRUE;
    enable2.features.pipelineStatisticsQuery = f2.features.pipelineStatisticsQuery;
    enable2.features.shaderInt64 = f2.features.shaderInt64;
    enable2.features.samplerAnisotropy = f2.features.samplerAnisotropy;
    b.sampler_anisotropy = f2.features.samplerAnisotropy == VK_TRUE;
    enable2.features.geometryShader = f2.features.geometryShader;
    b.geometry_shader = f2.features.geometryShader == VK_TRUE;
    enable2.features.shaderInt16 = f2.features.shaderInt16;
    enable2.features.robustBufferAccess = f2.features.robustBufferAccess;

    if (auto fmt = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
            gip(b.instance, "vkGetPhysicalDeviceFormatProperties"))) {
        b.blend_32bit_float = true;
        const VkFormat floats[] = {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT};
        for (VkFormat f : floats) {
            VkFormatProperties p{};
            fmt(b.physical, f, &p);
            b.blend_32bit_float &= (p.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) != 0;
        }
    }
    b.swapchain = has_device_extension(enum_dev_ext, b.physical, "VK_KHR_swapchain");
    b.external_memory_host =
        has_device_extension(enum_dev_ext, b.physical, "VK_EXT_external_memory_host");
    const char* device_ext[5];
    uint32_t n_ext = 0;
    if (b.robust_buffers)
        device_ext[n_ext++] = "VK_EXT_robustness2";
    if (b.presentation_fences)
        device_ext[n_ext++] = "VK_EXT_swapchain_maintenance1";
    if (b.swapchain)
        device_ext[n_ext++] = "VK_KHR_swapchain";
    if (b.external_memory_host)
        device_ext[n_ext++] = "VK_EXT_external_memory_host";
    if (b.a8_unorm)
        device_ext[n_ext++] = "VK_KHR_maintenance5";
    auto get_props2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        gip(b.instance, "vkGetPhysicalDeviceProperties2"));
    auto get_mem = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        gip(b.instance, "vkGetPhysicalDeviceMemoryProperties"));
    if (get_mem)
        get_mem(b.physical, &b.memory);
    if (b.robust_buffers && get_props2) {
        VkPhysicalDeviceRobustness2PropertiesEXT bounds{};
        bounds.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_PROPERTIES_EXT;
        VkPhysicalDeviceProperties2 props{};
        props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        props.pNext = &bounds;
        get_props2(b.physical, &props);
        b.storage_buffer_bounds_alignment = bounds.robustStorageBufferAccessSizeAlignment;
    }
    if (b.external_memory_host && get_props2) {
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT hp{};
        hp.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT;
        VkPhysicalDeviceProperties2 p2{};
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2.pNext = &hp;
        get_props2(b.physical, &p2);
        b.host_pointer_alignment = hp.minImportedHostPointerAlignment;
    }
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = b.queue_family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &enable2;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = n_ext;
    dci.ppEnabledExtensionNames = device_ext;
    r = create_device(b.physical, &dci, nullptr, &b.device);
    if (r != VK_SUCCESS) {
        fail("vkCreateDevice", r);
        return false;
    }
    auto get_queue =
        reinterpret_cast<PFN_vkGetDeviceQueue>(b.get_device_proc(b.device, "vkGetDeviceQueue"));
    if (get_queue == nullptr)
        return false;
    get_queue(b.device, b.queue_family, 0, &b.queue);
    rt::Line()
        .str("d3d12_xs.dll: vulkan: ready")
        .kv("device", pick)
        .kv("queue_family", b.queue_family)
        .kv("timeline", b.timeline_semaphore)
        .kv("bda", b.buffer_device_address)
        .kv("swapchain", b.swapchain)
        .kv("presentation_fences", b.presentation_fences)
        .kv("robust_buffer_access2", b.robust_buffers)
        .kv("buffer_bounds_align", b.storage_buffer_bounds_alignment)
        .kv("external_memory_host", b.external_memory_host)
        .kv("host_align", b.host_pointer_alignment)
        .emit();
    auto dp = [&](const char* name) {
        return b.get_device_proc(b.device, name);
    };
    b.create_semaphore = reinterpret_cast<PFN_vkCreateSemaphore>(dp("vkCreateSemaphore"));
    b.destroy_semaphore = reinterpret_cast<PFN_vkDestroySemaphore>(dp("vkDestroySemaphore"));
    b.get_semaphore_counter =
        reinterpret_cast<PFN_vkGetSemaphoreCounterValue>(dp("vkGetSemaphoreCounterValue"));
    b.signal_semaphore = reinterpret_cast<PFN_vkSignalSemaphore>(dp("vkSignalSemaphore"));
    b.wait_semaphores = reinterpret_cast<PFN_vkWaitSemaphores>(dp("vkWaitSemaphores"));
    b.create_command_pool = reinterpret_cast<PFN_vkCreateCommandPool>(dp("vkCreateCommandPool"));
    b.destroy_command_pool = reinterpret_cast<PFN_vkDestroyCommandPool>(dp("vkDestroyCommandPool"));
    b.reset_command_pool = reinterpret_cast<PFN_vkResetCommandPool>(dp("vkResetCommandPool"));
#define LOAD(field, type, name) b.field = reinterpret_cast<type>(dp(name))
    LOAD(allocate_command_buffers, PFN_vkAllocateCommandBuffers, "vkAllocateCommandBuffers");
    LOAD(free_command_buffers, PFN_vkFreeCommandBuffers, "vkFreeCommandBuffers");
    LOAD(begin_command_buffer, PFN_vkBeginCommandBuffer, "vkBeginCommandBuffer");
    LOAD(end_command_buffer, PFN_vkEndCommandBuffer, "vkEndCommandBuffer");
    LOAD(reset_command_buffer, PFN_vkResetCommandBuffer, "vkResetCommandBuffer");
    LOAD(cmd_pipeline_barrier, PFN_vkCmdPipelineBarrier, "vkCmdPipelineBarrier");
    LOAD(cmd_pipeline_barrier2, PFN_vkCmdPipelineBarrier2, "vkCmdPipelineBarrier2");
    LOAD(queue_submit2, PFN_vkQueueSubmit2, "vkQueueSubmit2");
    LOAD(cmd_copy_buffer, PFN_vkCmdCopyBuffer, "vkCmdCopyBuffer");
    LOAD(cmd_fill_buffer, PFN_vkCmdFillBuffer, "vkCmdFillBuffer");
    LOAD(create_buffer, PFN_vkCreateBuffer, "vkCreateBuffer");
    LOAD(destroy_buffer, PFN_vkDestroyBuffer, "vkDestroyBuffer");
    LOAD(allocate_memory, PFN_vkAllocateMemory, "vkAllocateMemory");
    LOAD(free_memory, PFN_vkFreeMemory, "vkFreeMemory");
    LOAD(bind_buffer_memory, PFN_vkBindBufferMemory, "vkBindBufferMemory");
    LOAD(buffer_memory_requirements, PFN_vkGetBufferMemoryRequirements,
         "vkGetBufferMemoryRequirements");
    LOAD(create_query_pool, PFN_vkCreateQueryPool, "vkCreateQueryPool");
    LOAD(map_memory, PFN_vkMapMemory, "vkMapMemory");
    LOAD(create_shader_module, PFN_vkCreateShaderModule, "vkCreateShaderModule");
    LOAD(destroy_shader_module, PFN_vkDestroyShaderModule, "vkDestroyShaderModule");
    LOAD(create_pipeline_layout, PFN_vkCreatePipelineLayout, "vkCreatePipelineLayout");
    LOAD(destroy_pipeline_layout, PFN_vkDestroyPipelineLayout, "vkDestroyPipelineLayout");
    LOAD(create_compute_pipelines, PFN_vkCreateComputePipelines, "vkCreateComputePipelines");
    LOAD(destroy_pipeline, PFN_vkDestroyPipeline, "vkDestroyPipeline");
    LOAD(cmd_bind_pipeline, PFN_vkCmdBindPipeline, "vkCmdBindPipeline");
    LOAD(cmd_push_constants, PFN_vkCmdPushConstants, "vkCmdPushConstants");
    LOAD(cmd_dispatch, PFN_vkCmdDispatch, "vkCmdDispatch");
    LOAD(buffer_device_address_of, PFN_vkGetBufferDeviceAddress, "vkGetBufferDeviceAddress");
    LOAD(create_graphics_pipelines, PFN_vkCreateGraphicsPipelines, "vkCreateGraphicsPipelines");
    LOAD(create_image, PFN_vkCreateImage, "vkCreateImage");
    LOAD(destroy_image, PFN_vkDestroyImage, "vkDestroyImage");
    LOAD(image_requirements, PFN_vkGetImageMemoryRequirements, "vkGetImageMemoryRequirements");
    LOAD(bind_image, PFN_vkBindImageMemory, "vkBindImageMemory");
    LOAD(create_image_view, PFN_vkCreateImageView, "vkCreateImageView");
    LOAD(destroy_image_view, PFN_vkDestroyImageView, "vkDestroyImageView");
    LOAD(create_sampler, PFN_vkCreateSampler, "vkCreateSampler");
    LOAD(destroy_sampler, PFN_vkDestroySampler, "vkDestroySampler");
    LOAD(cmd_begin_rendering, PFN_vkCmdBeginRendering, "vkCmdBeginRendering");
    LOAD(cmd_end_rendering, PFN_vkCmdEndRendering, "vkCmdEndRendering");
    LOAD(cmd_set_viewport, PFN_vkCmdSetViewport, "vkCmdSetViewport");
    LOAD(cmd_set_scissor, PFN_vkCmdSetScissor, "vkCmdSetScissor");
    LOAD(cmd_set_blend_constants, PFN_vkCmdSetBlendConstants, "vkCmdSetBlendConstants");
    LOAD(cmd_set_primitive_topology, PFN_vkCmdSetPrimitiveTopology, "vkCmdSetPrimitiveTopology");
    LOAD(cmd_bind_vertex_buffers2, PFN_vkCmdBindVertexBuffers2, "vkCmdBindVertexBuffers2");
    LOAD(cmd_bind_index_buffer, PFN_vkCmdBindIndexBuffer, "vkCmdBindIndexBuffer");
    LOAD(cmd_draw, PFN_vkCmdDraw, "vkCmdDraw");
    LOAD(cmd_draw_indexed, PFN_vkCmdDrawIndexed, "vkCmdDrawIndexed");
    LOAD(cmd_copy_buffer_to_image, PFN_vkCmdCopyBufferToImage, "vkCmdCopyBufferToImage");
    LOAD(cmd_copy_image_to_buffer, PFN_vkCmdCopyImageToBuffer, "vkCmdCopyImageToBuffer");
    LOAD(create_descriptor_set_layout, PFN_vkCreateDescriptorSetLayout, "vkCreateDescriptorSetLayout");
    LOAD(destroy_descriptor_set_layout, PFN_vkDestroyDescriptorSetLayout, "vkDestroyDescriptorSetLayout");
    LOAD(create_descriptor_pool, PFN_vkCreateDescriptorPool, "vkCreateDescriptorPool");
    LOAD(destroy_descriptor_pool, PFN_vkDestroyDescriptorPool, "vkDestroyDescriptorPool");
    LOAD(allocate_descriptor_sets, PFN_vkAllocateDescriptorSets, "vkAllocateDescriptorSets");
    LOAD(update_descriptor_sets, PFN_vkUpdateDescriptorSets, "vkUpdateDescriptorSets");
    LOAD(cmd_bind_descriptor_sets, PFN_vkCmdBindDescriptorSets, "vkCmdBindDescriptorSets");
    LOAD(destroy_query_pool, PFN_vkDestroyQueryPool, "vkDestroyQueryPool");
    LOAD(image_memory_requirements, PFN_vkGetImageMemoryRequirements,
         "vkGetImageMemoryRequirements");
    LOAD(bind_image_memory, PFN_vkBindImageMemory, "vkBindImageMemory");
    LOAD(cmd_clear_color_image, PFN_vkCmdClearColorImage, "vkCmdClearColorImage");
    LOAD(cmd_clear_depth_image, PFN_vkCmdClearDepthStencilImage, "vkCmdClearDepthStencilImage");
    LOAD(queue_wait_idle, PFN_vkQueueWaitIdle, "vkQueueWaitIdle");
    LOAD(unmap_memory, PFN_vkUnmapMemory, "vkUnmapMemory");
    LOAD(invalidate_mapped_memory, PFN_vkInvalidateMappedMemoryRanges,
         "vkInvalidateMappedMemoryRanges");
    b.images = b.create_image && b.destroy_image && b.image_memory_requirements &&
               b.bind_image_memory && b.cmd_clear_color_image && b.cmd_copy_image_to_buffer &&
               b.queue_wait_idle && b.unmap_memory && b.invalidate_mapped_memory;
    if (b.external_memory_host)
        LOAD(host_pointer_properties, PFN_vkGetMemoryHostPointerPropertiesEXT,
             "vkGetMemoryHostPointerPropertiesEXT");
#undef LOAD
    if (!b.cmd_pipeline_barrier2 || !b.queue_submit2 || !b.cmd_copy_buffer || !b.cmd_fill_buffer ||
        !b.create_buffer || !b.destroy_buffer || !b.allocate_memory || !b.free_memory ||
        !b.bind_buffer_memory || !b.buffer_memory_requirements ||
        (b.external_memory_host && !b.host_pointer_properties) || !b.create_query_pool ||
        !b.destroy_query_pool || !b.create_shader_module || !b.create_pipeline_layout ||
        !b.create_compute_pipelines || !b.cmd_bind_pipeline || !b.cmd_push_constants ||
        !b.cmd_dispatch || !b.buffer_device_address_of || !b.map_memory) {
        rt::Line().str("d3d12_xs.dll: vulkan: submission or buffer entry points missing").emit();
        return false;
    }
    if (!b.create_descriptor_set_layout || !b.destroy_descriptor_set_layout ||
        !b.create_descriptor_pool || !b.destroy_descriptor_pool || !b.allocate_descriptor_sets ||
        !b.update_descriptor_sets || !b.cmd_bind_descriptor_sets)
        return false;
    if (!b.allocate_command_buffers || !b.free_command_buffers || !b.begin_command_buffer ||
        !b.end_command_buffer || !b.reset_command_buffer || !b.cmd_pipeline_barrier) {
        rt::Line().str("d3d12_xs.dll: vulkan: command buffer entry points missing").emit();
        return false;
    }
    if (!b.create_semaphore || !b.destroy_semaphore || !b.get_semaphore_counter ||
        !b.signal_semaphore || !b.wait_semaphores || !b.create_command_pool ||
        !b.destroy_command_pool || !b.reset_command_pool) {
        rt::Line().str("d3d12_xs.dll: vulkan: device entry points missing").emit();
        return false;
    }
    b.ready = true;
    return true;
}

} // namespace

bool init() {
    AcquireSRWLockExclusive(&g_lock);
    if (g_state == 0)
        g_state = create() ? 1 : 2;
    const bool ok = g_state == 1;
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

uint32_t queue_lock_owner() {
    return g_queue_owner;
}

const Backend& get() {
    return g_backend;
}

VkResult submit(const VkSubmitInfo2* infos, uint32_t count) {
    AcquireSRWLockExclusive(&g_backend.queue_lock);
    g_queue_owner = GetCurrentThreadId();
    const VkResult r = g_backend.queue_submit2(g_backend.queue, count, infos, VK_NULL_HANDLE);
    g_queue_owner = 0;
    ReleaseSRWLockExclusive(&g_backend.queue_lock);
    return r;
}

VkResult submit_and_wait(const VkSubmitInfo2* infos, uint32_t count) {
    AcquireSRWLockExclusive(&g_backend.queue_lock);
    g_queue_owner = GetCurrentThreadId();
    VkResult r = g_backend.queue_submit2(g_backend.queue, count, infos, VK_NULL_HANDLE);
    if (r == VK_SUCCESS)
        r = g_backend.queue_wait_idle(g_backend.queue);
    g_queue_owner = 0;
    ReleaseSRWLockExclusive(&g_backend.queue_lock);
    return r;
}

} // namespace vkb
