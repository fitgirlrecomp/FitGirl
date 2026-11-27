#include <harness/clock.hpp>
#include <harness/env.hpp>
#include <harness/json.hpp>
#include <harness/record.hpp>

#include <volk.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace json = harness::json;

constexpr const char* usage =
    "usage: vkmem-inventory [--results-dir DIR] [--dry-run] [--device INDEX|UUID]\n";

struct Options {
    std::filesystem::path results_dir = harness::record::default_results_dir();
    std::string_view device;
    bool dry_run = false;
    bool help = false;
};

harness::Result<Options> parse_args(std::span<char* const> args) {
    Options options;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string_view arg = args[i];
        if (arg == "--dry-run") {
            options.dry_run = true;
        } else if (arg == "--help" || arg == "-h") {
            options.help = true;
        } else if (arg == "--device" || arg == "--results-dir") {
            ++i;
            if (i == args.size() || std::string_view(args[i]).empty() ||
                std::string_view(args[i]).starts_with("--")) {
                return harness::fail(std::format("{} needs a value", arg));
            }
            if (arg == "--device") {
                options.device = args[i];
            } else {
                options.results_dir = args[i];
            }
        } else {
            return harness::fail(std::format("unknown argument {}", arg));
        }
    }
    return options;
}

struct Instance {
    VkInstance handle = VK_NULL_HANDLE;

    Instance() = default;
    Instance(const Instance&) = delete;
    Instance& operator=(const Instance&) = delete;
    Instance(Instance&&) = delete;
    Instance& operator=(Instance&&) = delete;
    ~Instance() {
        if (handle != VK_NULL_HANDLE) {
            vkDestroyInstance(handle, nullptr);
        }
    }
};

template <typename T, typename Query>
harness::Result<std::vector<T>> enumerate(std::string_view operation, Query query) {
    for (int attempt = 0; attempt < 4; ++attempt) {
        std::uint32_t count = 0;
        auto status = query(&count, nullptr);
        if (status != VK_SUCCESS) {
            return harness::fail(std::format("{} returned VkResult {}", operation, int(status)));
        }
        if (count == 0) {
            return std::vector<T>{};
        }
        std::vector<T> values(count);
        status = query(&count, values.data());
        if (status == VK_SUCCESS) {
            values.resize(count);
            return values;
        }
        if (status != VK_INCOMPLETE) {
            return harness::fail(std::format("{} returned VkResult {}", operation, int(status)));
        }
    }
    return harness::fail(std::format("{} did not stabilize", operation));
}

json::Value version(std::uint32_t raw) {
    return json::Value::object()
        .set("raw", raw)
        .set("decoded", std::format("{}.{}.{}", VK_API_VERSION_MAJOR(raw),
                                    VK_API_VERSION_MINOR(raw), VK_API_VERSION_PATCH(raw)));
}

std::string uuid(std::span<const std::uint8_t, VK_UUID_SIZE> bytes) {
    std::string value;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) {
            value += '-';
        }
        value += std::format("{:02x}", bytes[i]);
    }
    return value;
}

using FlagNames = std::initializer_list<std::pair<VkFlags, std::string_view>>;

json::Value flags(VkFlags bits, FlagNames names) {
    auto labels = json::Value::array();
    auto unknown = bits;
    for (const auto& [bit, name] : names) {
        if ((bits & bit) != 0) {
            labels.push(name);
            unknown &= ~bit;
        }
    }
    return json::Value::object()
        .set("raw", bits)
        .set("names", std::move(labels))
        .set("unknown_bits", unknown);
}

std::string_view device_type_name(VkPhysicalDeviceType type) {
    switch (type) {
    case VK_PHYSICAL_DEVICE_TYPE_OTHER:
        return "other";
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
        return "integrated_gpu";
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
        return "discrete_gpu";
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
        return "virtual_gpu";
    case VK_PHYSICAL_DEVICE_TYPE_CPU:
        return "cpu";
    default:
        return "unknown";
    }
}

std::string_view domain_name(VkTimeDomainKHR domain) {
    switch (domain) {
    case VK_TIME_DOMAIN_DEVICE_KHR:
        return "device";
    case VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR:
        return "clock_monotonic";
    case VK_TIME_DOMAIN_CLOCK_MONOTONIC_RAW_KHR:
        return "clock_monotonic_raw";
    case VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR:
        return "query_performance_counter";
    default:
        return "unknown";
    }
}

harness::Result<json::Value> time_domains(VkPhysicalDevice device, bool khr, bool ext) {
    PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsKHR query = nullptr;
    const char* entry_point = nullptr;
    if (khr && vkGetPhysicalDeviceCalibrateableTimeDomainsKHR != nullptr) {
        query = vkGetPhysicalDeviceCalibrateableTimeDomainsKHR;
        entry_point = "KHR";
    } else if (ext && vkGetPhysicalDeviceCalibrateableTimeDomainsEXT != nullptr) {
        query = vkGetPhysicalDeviceCalibrateableTimeDomainsEXT;
        entry_point = "EXT";
    }
    auto domains = json::Value::array();
    if (query != nullptr) {
        const auto list = enumerate<VkTimeDomainKHR>(
            "query calibrated time domains", [&](std::uint32_t* count, VkTimeDomainKHR* values) {
                return query(device, count, values);
            });
        if (!list) {
            return std::unexpected(list.error());
        }
        for (const auto domain : *list) {
            domains.push(
                json::Value::object().set("raw", int(domain)).set("name", domain_name(domain)));
        }
    }
    return json::Value::object()
        .set("khr_advertised", khr)
        .set("ext_advertised", ext)
        .set("entry_point",
             entry_point != nullptr ? json::Value(entry_point) : json::Value(nullptr))
        .set("domains", std::move(domains));
}

json::Value memory_inventory(VkPhysicalDevice device, bool budget_supported) {
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{};
    budget.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
    VkPhysicalDeviceMemoryProperties2 properties{};
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
    properties.pNext = budget_supported ? &budget : nullptr;
    const auto time = harness::clock::monotonic_raw_ns();
    vkGetPhysicalDeviceMemoryProperties2(device, &properties);

    const auto& memory = properties.memoryProperties;
    auto heaps = json::Value::array();
    auto types = json::Value::array();
    for (std::uint32_t i = 0; i < memory.memoryHeapCount; ++i) {
        const auto& heap = memory.memoryHeaps[i];
        heaps.push(json::Value::object()
                       .set("index", i)
                       .set("size_bytes", heap.size)
                       .set("flags", flags(heap.flags,
                                           {{VK_MEMORY_HEAP_DEVICE_LOCAL_BIT, "device_local"},
                                            {VK_MEMORY_HEAP_MULTI_INSTANCE_BIT, "multi_instance"}}))
                       .set("budget_bytes", budget_supported ? json::Value(budget.heapBudget[i])
                                                             : json::Value(nullptr))
                       .set("usage_bytes", budget_supported ? json::Value(budget.heapUsage[i])
                                                            : json::Value(nullptr)));
    }
    for (std::uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
        const auto& type = memory.memoryTypes[i];
        types.push(json::Value::object()
                       .set("index", i)
                       .set("heap_index", type.heapIndex)
                       .set("flags", flags(type.propertyFlags,
                                           {{VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, "device_local"},
                                            {VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, "host_visible"},
                                            {VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, "host_coherent"},
                                            {VK_MEMORY_PROPERTY_HOST_CACHED_BIT, "host_cached"},
                                            {VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT, "lazy"},
                                            {VK_MEMORY_PROPERTY_PROTECTED_BIT, "protected"}})));
    }
    return json::Value::object()
        .set("query_monotonic_raw_ns", time)
        .set("budget_supported", budget_supported)
        .set("heaps", std::move(heaps))
        .set("types", std::move(types));
}

json::Value queue_inventory(VkPhysicalDevice device) {
    std::uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties2(device, &count, nullptr);
    VkQueueFamilyProperties2 init{};
    init.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2;
    std::vector<VkQueueFamilyProperties2> queues(count, init);
    if (count != 0) {
        vkGetPhysicalDeviceQueueFamilyProperties2(device, &count, queues.data());
    }
    auto inventory = json::Value::array();
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& queue = queues[i].queueFamilyProperties;
        const auto& granularity = queue.minImageTransferGranularity;
        inventory.push(json::Value::object()
                           .set("index", i)
                           .set("queue_count", queue.queueCount)
                           .set("flags", flags(queue.queueFlags,
                                               {{VK_QUEUE_GRAPHICS_BIT, "graphics"},
                                                {VK_QUEUE_COMPUTE_BIT, "compute"},
                                                {VK_QUEUE_TRANSFER_BIT, "transfer"},
                                                {VK_QUEUE_SPARSE_BINDING_BIT, "sparse"},
                                                {VK_QUEUE_PROTECTED_BIT, "protected"},
                                                {VK_QUEUE_VIDEO_DECODE_BIT_KHR, "video_decode"},
                                                {VK_QUEUE_VIDEO_ENCODE_BIT_KHR, "video_encode"}}))
                           .set("timestamp_valid_bits", queue.timestampValidBits)
                           .set("min_image_transfer_granularity", json::Value::array()
                                                                      .push(granularity.width)
                                                                      .push(granularity.height)
                                                                      .push(granularity.depth)));
    }
    return inventory;
}

harness::Result<json::Value> device_inventory(VkPhysicalDevice device, std::size_t index,
                                              std::uint32_t instance_version,
                                              std::string_view selected) {
    VkPhysicalDeviceProperties base{};
    vkGetPhysicalDeviceProperties(device, &base);
    const auto level = std::min(instance_version, base.apiVersion);
    if (level < VK_API_VERSION_1_1) {
        if (!selected.empty() && selected != std::to_string(index)) {
            return nullptr;
        }
        return harness::fail(
            std::format("device {} ({}) requires Vulkan 1.1 or newer", index, base.deviceName));
    }
    VkPhysicalDeviceDriverProperties driver{};
    driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
    VkPhysicalDeviceIDProperties id{};
    id.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
    const bool has_driver_properties = level >= VK_API_VERSION_1_2;
    id.pNext = has_driver_properties ? &driver : nullptr;
    VkPhysicalDeviceProperties2 properties{};
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties.pNext = &id;
    vkGetPhysicalDeviceProperties2(device, &properties);

    const auto device_uuid = uuid(id.deviceUUID);
    if (!selected.empty() && selected != device_uuid && selected != std::to_string(index)) {
        return nullptr;
    }
    const auto extensions = enumerate<VkExtensionProperties>(
        "vkEnumerateDeviceExtensionProperties",
        [&](std::uint32_t* count, VkExtensionProperties* values) {
            return vkEnumerateDeviceExtensionProperties(device, nullptr, count, values);
        });
    if (!extensions) {
        return std::unexpected(extensions.error());
    }
    const auto supports = [&](std::string_view name) {
        return std::ranges::any_of(*extensions,
                                   [name](const auto& item) { return item.extensionName == name; });
    };
    auto domains = time_domains(device, supports(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME),
                                supports(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME));
    if (!domains) {
        return std::unexpected(domains.error());
    }
    const auto& limits = base.limits;
    return json::Value::object()
        .set("index", index)
        .set("device_name", base.deviceName)
        .set("device_type", json::Value::object()
                                .set("raw", int(base.deviceType))
                                .set("name", device_type_name(base.deviceType)))
        .set("device_uuid", device_uuid)
        .set("driver_uuid", uuid(id.driverUUID))
        .set("vendor_id", base.vendorID)
        .set("device_id", base.deviceID)
        .set("api_version", version(base.apiVersion))
        .set("driver_version_raw", base.driverVersion)
        .set("driver_properties", has_driver_properties ? json::Value::object()
                                                              .set("id", int(driver.driverID))
                                                              .set("name", driver.driverName)
                                                              .set("info", driver.driverInfo)
                                                        : json::Value(nullptr))
        .set("limits", json::Value::object()
                           .set("timestamp_period_ns", static_cast<double>(limits.timestampPeriod))
                           .set("timestamp_compute_and_graphics",
                                limits.timestampComputeAndGraphics != VK_FALSE)
                           .set("non_coherent_atom_size", limits.nonCoherentAtomSize)
                           .set("optimal_buffer_copy_offset_alignment",
                                limits.optimalBufferCopyOffsetAlignment)
                           .set("max_memory_allocation_count", limits.maxMemoryAllocationCount))
        .set("memory", memory_inventory(device, supports(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)))
        .set("queue_families", queue_inventory(device))
        .set("time_domains", std::move(*domains));
}

harness::Result<json::Value> inventory(std::string_view selected) {
    const auto init = volkInitialize();
    if (init != VK_SUCCESS) {
        return harness::fail(std::format("volkInitialize returned VkResult {}", int(init)));
    }
    const auto supported_version = volkGetInstanceVersion();
    if (supported_version < VK_API_VERSION_1_1) {
        return harness::fail("a Vulkan 1.1 or newer loader is required");
    }
    const auto requested_version = std::min(supported_version, VK_HEADER_VERSION_COMPLETE);
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "vkmem-inventory";
    app.apiVersion = requested_version;
    VkInstanceCreateInfo create{};
    create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    create.pApplicationInfo = &app;
    Instance instance;
    const auto status = vkCreateInstance(&create, nullptr, &instance.handle);
    if (status != VK_SUCCESS) {
        return harness::fail(std::format("vkCreateInstance returned VkResult {}", int(status)));
    }
    volkLoadInstanceOnly(instance.handle);

    const auto devices = enumerate<VkPhysicalDevice>(
        "vkEnumeratePhysicalDevices", [&](std::uint32_t* count, VkPhysicalDevice* values) {
            return vkEnumeratePhysicalDevices(instance.handle, count, values);
        });
    if (!devices) {
        return std::unexpected(devices.error());
    }
    if (devices->empty()) {
        return harness::fail("no Vulkan physical devices found");
    }
    auto entries = json::Value::array();
    for (std::size_t i = 0; i < devices->size(); ++i) {
        auto device = device_inventory((*devices)[i], i, requested_version, selected);
        if (!device) {
            return std::unexpected(device.error());
        }
        if (!device->is_null()) {
            entries.push(std::move(*device));
        }
    }
    if (entries.size() == 0) {
        return harness::fail(std::format("no Vulkan device matches {}", selected));
    }
    return json::Value::object()
        .set("header_version", VK_HEADER_VERSION)
        .set("loader_version", version(supported_version))
        .set("instance_version", version(requested_version))
        .set("devices", std::move(entries));
}

harness::Result<void> publish(const Options& options, const std::string& run_id,
                              const json::Value& record) {
    if (options.dry_run) {
        auto output = json::serialize(record);
        if (!output) {
            return std::unexpected(output.error());
        }
        output->push_back('\n');
        if (std::fwrite(output->data(), 1, output->size(), stdout) != output->size() ||
            std::fflush(stdout) != 0) {
            return harness::fail("writing to stdout failed");
        }
        return {};
    }
    const auto written =
        harness::record::write(options.results_dir, run_id, "vkmem-inventory", "E3a", record);
    if (!written) {
        return std::unexpected(written.error());
    }
    static_cast<void>(std::puts(written->file.c_str()));
    return {};
}

int run(std::span<char* const> args) {
    const auto options = parse_args(args);
    if (!options) {
        static_cast<void>(std::fprintf(stderr, "vkmem-inventory: %s\n%s",
                                       options.error().message.c_str(), usage));
        return 2;
    }
    if (options->help) {
        static_cast<void>(std::fputs(usage, stdout));
        return 0;
    }

    harness::env::Recorder env(args);
    auto data = inventory(options->device);
    if (!data) {
        static_cast<void>(
            std::fprintf(stderr, "vkmem-inventory: %s\n", data.error().message.c_str()));
        return 1;
    }
    const auto run_id =
        options->dry_run ? std::string("dry-run") : harness::record::make_run_id("vkmem-inventory");
    const auto record = json::Value::object()
                            .set("schema", "phase0.e3a.preview.v1")
                            .set("experiment", "E3a")
                            .set("tool", "vkmem-inventory")
                            .set("run_id", run_id)
                            .set("dry_run", options->dry_run)
                            .set("logical_device_created", false)
                            .set("vulkan", std::move(*data))
                            .set("env", env.finish());
    const auto result = publish(*options, run_id, record);
    if (!result) {
        static_cast<void>(
            std::fprintf(stderr, "vkmem-inventory: %s\n", result.error().message.c_str()));
        return 1;
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    return run(std::span<char* const>(argv, static_cast<std::size_t>(argc)));
}
