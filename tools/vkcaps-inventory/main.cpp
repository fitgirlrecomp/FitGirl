// E3c: Vulkan capabilities that the descriptor and memory decisions of the D3D12.x -> Vulkan
// layer depend on (docs/experiments/E3c-vulkan-descriptor-memory-caps.md). Read-only queries:
// no logical device is created. Each extension structure is chained only when the device
// reports the extension, as the Vulkan specification requires.
#include <harness/env.hpp>
#include <harness/json.hpp>
#include <harness/record.hpp>

#include <volk.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace json = harness::json;

constexpr const char* usage = "usage: vkcaps-inventory [--results-dir DIR] [--dry-run]\n";

// Extensions whose presence decides a design option.
constexpr const char* kExtensions[] = {
    "VK_EXT_descriptor_buffer",
    "VK_EXT_descriptor_indexing",
    "VK_EXT_mutable_descriptor_type",
    "VK_EXT_robustness2",
    "VK_EXT_external_memory_host",
    "VK_KHR_buffer_device_address",
    "VK_KHR_timeline_semaphore",
    "VK_KHR_synchronization2",
    "VK_EXT_memory_budget",
    "VK_KHR_swapchain",
    "VK_EXT_calibrated_timestamps",
    "VK_KHR_shader_float_controls",
    "VK_KHR_shader_subgroup_extended_types",
    "VK_EXT_subgroup_size_control",
    "VK_KHR_maintenance5",
    "VK_EXT_shader_object",
};

// A Vulkan structure, zeroed, with its sType set.
template <typename T>
T vk(VkStructureType type) {
    T s{};
    s.sType = type;
    return s;
}

std::string version(std::uint32_t v) {
    return std::format("{}.{}.{}", VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v),
                       VK_API_VERSION_PATCH(v));
}

std::string uuid_hex(const std::uint8_t (&u)[VK_UUID_SIZE]) {
    std::string s;
    for (auto b : u)
        s += std::format("{:02x}", b);
    return s;
}

harness::Result<json::Value> device_caps(VkPhysicalDevice pd) {
    std::uint32_t n = 0;
    vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> exts(n);
    if (vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, exts.data()) < 0)
        return harness::fail("vkEnumerateDeviceExtensionProperties failed");
    auto has = [&](const char* name) {
        for (const auto& e : exts)
            if (std::strcmp(e.extensionName, name) == 0)
                return true;
        return false;
    };

    // Features.
    auto f12 =
        vk<VkPhysicalDeviceVulkan12Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    auto f13 =
        vk<VkPhysicalDeviceVulkan13Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
    auto fdb = vk<VkPhysicalDeviceDescriptorBufferFeaturesEXT>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT);
    auto frob = vk<VkPhysicalDeviceRobustness2FeaturesEXT>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT);
    auto fmut = vk<VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT);
    auto f2 = vk<VkPhysicalDeviceFeatures2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
    void** next = &f2.pNext;
    auto chain = [&](auto& s) {
        *next = &s;
        next = &s.pNext;
    };
    chain(f12);
    chain(f13);
    if (has("VK_EXT_descriptor_buffer"))
        chain(fdb);
    if (has("VK_EXT_robustness2"))
        chain(frob);
    if (has("VK_EXT_mutable_descriptor_type"))
        chain(fmut);
    vkGetPhysicalDeviceFeatures2(pd, &f2);

    // Properties.
    auto p12 = vk<VkPhysicalDeviceVulkan12Properties>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES);
    auto p13 = vk<VkPhysicalDeviceVulkan13Properties>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES);
    auto p11 = vk<VkPhysicalDeviceVulkan11Properties>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES);
    auto pdb = vk<VkPhysicalDeviceDescriptorBufferPropertiesEXT>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT);
    auto prob = vk<VkPhysicalDeviceRobustness2PropertiesEXT>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_PROPERTIES_EXT);
    auto pemh = vk<VkPhysicalDeviceExternalMemoryHostPropertiesEXT>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT);
    auto p2 = vk<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
    next = &p2.pNext;
    chain(p11);
    chain(p12);
    chain(p13);
    if (has("VK_EXT_descriptor_buffer"))
        chain(pdb);
    if (has("VK_EXT_robustness2"))
        chain(prob);
    if (has("VK_EXT_external_memory_host"))
        chain(pemh);
    vkGetPhysicalDeviceProperties2(pd, &p2);
    const auto& p = p2.properties;
    const auto& l = p.limits;

    auto ext = json::Value::object();
    for (const char* e : kExtensions)
        ext.set(e, has(e));

    auto indexing =
        json::Value::object()
            .set("descriptorIndexing", f12.descriptorIndexing != VK_FALSE)
            .set("runtimeDescriptorArray", f12.runtimeDescriptorArray != VK_FALSE)
            .set("descriptorBindingPartiallyBound", f12.descriptorBindingPartiallyBound != VK_FALSE)
            .set("descriptorBindingVariableDescriptorCount",
                 f12.descriptorBindingVariableDescriptorCount != VK_FALSE)
            .set("descriptorBindingSampledImageUpdateAfterBind",
                 f12.descriptorBindingSampledImageUpdateAfterBind != VK_FALSE)
            .set("descriptorBindingStorageBufferUpdateAfterBind",
                 f12.descriptorBindingStorageBufferUpdateAfterBind != VK_FALSE)
            .set("shaderSampledImageArrayNonUniformIndexing",
                 f12.shaderSampledImageArrayNonUniformIndexing != VK_FALSE)
            .set("maxUpdateAfterBindDescriptorsInAllPools",
                 p12.maxUpdateAfterBindDescriptorsInAllPools)
            .set("maxPerStageDescriptorUpdateAfterBindSampledImages",
                 p12.maxPerStageDescriptorUpdateAfterBindSampledImages)
            .set("maxPerStageDescriptorUpdateAfterBindStorageBuffers",
                 p12.maxPerStageDescriptorUpdateAfterBindStorageBuffers)
            .set("maxDescriptorSetUpdateAfterBindSampledImages",
                 p12.maxDescriptorSetUpdateAfterBindSampledImages)
            .set("maxDescriptorSetUpdateAfterBindSamplers",
                 p12.maxDescriptorSetUpdateAfterBindSamplers)
            .set("maxDescriptorSetUpdateAfterBindStorageImages",
                 p12.maxDescriptorSetUpdateAfterBindStorageImages);

    auto dbuf = json::Value::object().set("supported", has("VK_EXT_descriptor_buffer"));
    if (has("VK_EXT_descriptor_buffer"))
        dbuf.set("descriptorBuffer", fdb.descriptorBuffer != VK_FALSE)
            .set("descriptorBufferPushDescriptors", fdb.descriptorBufferPushDescriptors != VK_FALSE)
            .set("samplerDescriptorSize", static_cast<std::uint64_t>(pdb.samplerDescriptorSize))
            .set("sampledImageDescriptorSize",
                 static_cast<std::uint64_t>(pdb.sampledImageDescriptorSize))
            .set("storageImageDescriptorSize",
                 static_cast<std::uint64_t>(pdb.storageImageDescriptorSize))
            .set("uniformBufferDescriptorSize",
                 static_cast<std::uint64_t>(pdb.uniformBufferDescriptorSize))
            .set("storageBufferDescriptorSize",
                 static_cast<std::uint64_t>(pdb.storageBufferDescriptorSize))
            .set("uniformTexelBufferDescriptorSize",
                 static_cast<std::uint64_t>(pdb.uniformTexelBufferDescriptorSize))
            .set("combinedImageSamplerDescriptorSize",
                 static_cast<std::uint64_t>(pdb.combinedImageSamplerDescriptorSize))
            .set("descriptorBufferOffsetAlignment",
                 static_cast<std::uint64_t>(pdb.descriptorBufferOffsetAlignment))
            .set("maxResourceDescriptorBufferRange",
                 static_cast<std::uint64_t>(pdb.maxResourceDescriptorBufferRange))
            .set("maxSamplerDescriptorBufferRange",
                 static_cast<std::uint64_t>(pdb.maxSamplerDescriptorBufferRange))
            .set("resourceDescriptorBufferAddressSpaceSize",
                 static_cast<std::uint64_t>(pdb.resourceDescriptorBufferAddressSpaceSize))
            .set("samplerDescriptorBufferAddressSpaceSize",
                 static_cast<std::uint64_t>(pdb.samplerDescriptorBufferAddressSpaceSize))
            .set("maxDescriptorBufferBindings", pdb.maxDescriptorBufferBindings)
            .set("maxSamplerAllocationCount", l.maxSamplerAllocationCount);

    auto robust = json::Value::object().set("supported", has("VK_EXT_robustness2"));
    if (has("VK_EXT_robustness2"))
        robust.set("nullDescriptor", frob.nullDescriptor != VK_FALSE)
            .set("robustBufferAccess2", frob.robustBufferAccess2 != VK_FALSE)
            .set("robustImageAccess2", frob.robustImageAccess2 != VK_FALSE)
            .set("robustStorageBufferAccessSizeAlignment",
                 static_cast<std::uint64_t>(prob.robustStorageBufferAccessSizeAlignment));

    auto memory =
        json::Value::object()
            .set("bufferDeviceAddress", f12.bufferDeviceAddress != VK_FALSE)
            .set("external_memory_host", has("VK_EXT_external_memory_host"))
            .set("maxStorageBufferRange", l.maxStorageBufferRange)
            .set("maxMemoryAllocationSize", static_cast<std::uint64_t>(p11.maxMemoryAllocationSize))
            .set("maxMemoryAllocationCount", l.maxMemoryAllocationCount)
            .set("bufferImageGranularity", static_cast<std::uint64_t>(l.bufferImageGranularity))
            .set("minStorageBufferOffsetAlignment",
                 static_cast<std::uint64_t>(l.minStorageBufferOffsetAlignment));
    if (has("VK_EXT_external_memory_host"))
        memory.set("minImportedHostPointerAlignment",
                   static_cast<std::uint64_t>(pemh.minImportedHostPointerAlignment));

    auto sync = json::Value::object()
                    .set("timelineSemaphore", f12.timelineSemaphore != VK_FALSE)
                    .set("synchronization2", f13.synchronization2 != VK_FALSE)
                    .set("maxTimelineSemaphoreValueDifference",
                         static_cast<std::uint64_t>(p12.maxTimelineSemaphoreValueDifference));

    auto shader =
        json::Value::object()
            .set("subgroupSize", p11.subgroupSize)
            .set("subgroupSupportedOperations",
                 static_cast<std::uint64_t>(p11.subgroupSupportedOperations))
            .set("shaderDenormPreserveFloat32", p12.shaderDenormPreserveFloat32 != VK_FALSE)
            .set("shaderDenormFlushToZeroFloat32", p12.shaderDenormFlushToZeroFloat32 != VK_FALSE)
            .set("shaderRoundingModeRTEFloat32", p12.shaderRoundingModeRTEFloat32 != VK_FALSE)
            .set("shaderFloat16", f12.shaderFloat16 != VK_FALSE)
            .set("subgroupSizeControl", f13.subgroupSizeControl != VK_FALSE)
            .set("minSubgroupSize", p13.minSubgroupSize)
            .set("maxSubgroupSize", p13.maxSubgroupSize)
            .set("maxBoundDescriptorSets", l.maxBoundDescriptorSets)
            .set("maxPushConstantsSize", l.maxPushConstantsSize)
            .set("maxComputeSharedMemorySize", l.maxComputeSharedMemorySize);

    return json::Value::object()
        .set("name", std::string(p.deviceName))
        .set("type", static_cast<std::uint32_t>(p.deviceType))
        .set("vendor_id", p.vendorID)
        .set("device_id", p.deviceID)
        .set("api_version", version(p.apiVersion))
        .set("driver_version_raw", p.driverVersion)
        .set("driver_name", std::string(p12.driverName))
        .set("driver_info", std::string(p12.driverInfo))
        .set("device_uuid", uuid_hex(p11.deviceUUID))
        .set("extensions", std::move(ext))
        .set("descriptor_indexing", std::move(indexing))
        .set("descriptor_buffer", std::move(dbuf))
        .set("robustness2", std::move(robust))
        .set("memory", std::move(memory))
        .set("synchronization", std::move(sync))
        .set("shader", std::move(shader));
}

int run(std::span<char* const> args) {
    bool dry_run = false;
    auto results_dir = harness::record::default_results_dir();
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string_view a = args[i];
        if (a == "--dry-run")
            dry_run = true;
        else if (a == "--results-dir" && i + 1 < args.size())
            results_dir = args[++i];
        else if (a == "--help" || a == "-h") {
            std::fputs(usage, stdout);
            return 0;
        } else {
            std::fprintf(stderr, "vkcaps-inventory: unknown argument %s\n%s", args[i], usage);
            return 2;
        }
    }
    harness::env::Recorder env(args);
    if (volkInitialize() != VK_SUCCESS) {
        std::fputs("vkcaps-inventory: no Vulkan loader\n", stderr);
        return 1;
    }
    auto app = vk<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
    app.pApplicationName = "vkcaps-inventory";
    app.apiVersion = VK_API_VERSION_1_3;
    auto ici = vk<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    ici.pApplicationInfo = &app;
    VkInstance instance = VK_NULL_HANDLE;
    if (vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS) {
        std::fputs("vkcaps-inventory: vkCreateInstance failed\n", stderr);
        return 1;
    }
    volkLoadInstance(instance);
    std::uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> pds(count);
    vkEnumeratePhysicalDevices(instance, &count, pds.data());
    auto devices = json::Value::array();
    int status = 0;
    for (auto pd : pds) {
        auto d = device_caps(pd);
        if (!d) {
            std::fprintf(stderr, "vkcaps-inventory: %s\n", d.error().message.c_str());
            status = 1;
            continue;
        }
        devices.push(std::move(*d));
    }
    vkDestroyInstance(instance, nullptr);
    if (status != 0)
        return status;
    const auto run_id =
        dry_run ? std::string("dry-run") : harness::record::make_run_id("vkcaps-inventory");
    const auto record = json::Value::object()
                            .set("schema", "phase0.e3c.v1")
                            .set("experiment", "E3c")
                            .set("tool", "vkcaps-inventory")
                            .set("run_id", run_id)
                            .set("dry_run", dry_run)
                            .set("logical_device_created", false)
                            .set("header_version", VK_HEADER_VERSION)
                            .set("devices", std::move(devices))
                            .set("env", env.finish());
    if (dry_run) {
        auto out = json::serialize(record);
        if (!out)
            return 1;
        std::fwrite(out->data(), 1, out->size(), stdout);
        std::fputc('\n', stdout);
        return 0;
    }
    const auto written =
        harness::record::write(results_dir, run_id, "vkcaps-inventory", "E3c", record);
    if (!written) {
        std::fprintf(stderr, "vkcaps-inventory: %s\n", written.error().message.c_str());
        return 1;
    }
    std::puts(written->file.c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    return run(std::span<char* const>(argv, static_cast<std::size_t>(argc)));
}
