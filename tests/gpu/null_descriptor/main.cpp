// T4 null-descriptor check (ADR-0001, docs/porte-pc/11-validacao-graficos.md).
//
// Question: on this host, does a compute shader that reads through a null descriptor
// (VK_EXT_robustness2 nullDescriptor) get zeros, for every descriptor type a D3D12 view can map
// to? D3D12 defines a null view as reading zero (all components, alpha included), and the layer
// plans to translate CreateShaderResourceView(resource=null) into a host null descriptor.
//
// One invocation of null.comp reads through six bindings (storage buffer, uniform buffer,
// uniform texel buffer, storage texel buffer, sampled image, storage image) and writes the
// values and the size queries to a result buffer. Two runs per process:
//   real  bindings 0-5 hold real resources with known contents (positive control: the shader,
//         the bindings and the comparison work);
//   null  bindings 0-5 hold null descriptors; every value and size must be zero.
// Host mechanisms (--mode): `sets` (descriptor sets, vkUpdateDescriptorSets) and `dbuf`
// (VK_EXT_descriptor_buffer, vkGetDescriptorEXT; ADR-0001 host representation). In dbuf mode the
// null descriptors' bytes are printed: if they are all zero, a zeroed host heap is a heap of
// null descriptors.
// Controls:
//   --fault-nonnull     the null run binds the real resources: the comparison must fail.
//   --fault-validation  the device is created without nullDescriptor and null descriptors are
//                       written anyway (no dispatch): the validation layer must report it,
//                       which proves the layer is active when the clean runs report 0 messages.
// Output: one line per check, `validation_messages N`, then `result PASS` or `result FAIL`.
// Exit: 0 pass, 1 fail, 77 no suitable GPU or extension.
#include <volk.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "null.h"

namespace {

[[noreturn]] void die(int code, const char* what) {
    std::fprintf(stderr, "null-descriptor-check: %s\n", what);
    std::exit(code);
}
void check(VkResult r, const char* what) {
    if (r != VK_SUCCESS) {
        std::fprintf(stderr, "null-descriptor-check: %s failed: VkResult %d\n", what,
                     static_cast<int>(r));
        std::exit(1);
    }
}

template <typename T>
T vk(VkStructureType type, void* next = nullptr) {
    T s{};
    s.sType = type;
    s.pNext = next;
    return s;
}

constexpr VkFormat kFormat = VK_FORMAT_R32G32B32A32_UINT;
constexpr std::uint32_t kBindings = 7; // 0-5 probed, 6 result
constexpr VkDescriptorType kTypes[kBindings] = {
    VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,       VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
    VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,
    VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,        VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
    VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
constexpr const char* kTypeNames[kBindings] = {"storage_buffer", "uniform_buffer",
                                               "uniform_texel_buffer", "storage_texel_buffer",
                                               "sampled_image", "storage_image", "result"};
constexpr std::uint32_t kSampledClear[4] = {11, 22, 33, 44};
constexpr std::uint32_t kStorageClear[4] = {55, 66, 77, 88};
constexpr std::uint32_t kSentinel[4] = {0xC0FFEEu, 0x5EED0001u, 0, 0};

std::uint32_t g_validation_messages = 0;
std::uint32_t g_setup_messages = 0;
std::uint32_t g_null_descriptor_messages = 0;

VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                          VkDebugUtilsMessageTypeFlagsEXT,
                                          const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    if (severity & (VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                    VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)) {
        const char* id = data->pMessageIdName ? data->pMessageIdName : "";
        const char* text = data->pMessage ? data->pMessage : "";
        // GPU-AV startup notices are not evidence of API misuse. Keep an exact, narrow
        // whitelist; unknown warnings, VUIDs, and all errors still fail the clean run.
        const bool setup =
            severity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT &&
            std::strcmp(id, "WARNING-GPU-Assisted-Validation") == 0 &&
            (std::strstr(text, "Internal Warning: Forcing ") != nullptr ||
             std::strstr(text, "Ray Query validation option was enabled, but the rayQuery feature "
                               "was not supported") != nullptr ||
             std::strstr(text, "VK_EXT_descriptor_buffer is enabled, but GPU-AV does not currently "
                               "support validation of descriptor buffers.") != nullptr);
        if (setup) {
            ++g_setup_messages;
            std::printf("validation setup [%s]: %s\n", id, text);
            if (std::strstr(text, "VK_EXT_descriptor_buffer"))
                std::puts("gpu_assisted_coverage descriptor_buffers_not_instrumented");
        } else {
            ++g_validation_messages;
            std::printf("validation [%s]: %s\n", id, text);
            if (std::strncmp(id, "VUID-", 5) == 0 && std::strstr(text, "nullDescriptor"))
                ++g_null_descriptor_messages;
        }
    }
    return VK_FALSE;
}

struct Buffer {
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    void* map = nullptr;
    VkDeviceAddress address = 0;
};

struct Image {
    VkImage image{};
    VkDeviceMemory memory{};
    VkImageView view{};
};

struct Ctx {
    bool dbuf = false;
    bool null_feature = true;
    VkInstance instance{};
    VkDebugUtilsMessengerEXT messenger{};
    VkPhysicalDevice phys{};
    VkPhysicalDeviceMemoryProperties mem{};
    VkPhysicalDeviceDescriptorBufferPropertiesEXT dbp{};
    VkDevice device{};
    VkQueue queue{};
    std::uint32_t family = 0;
    VkCommandPool pool{};
    VkCommandBuffer cb{};
    VkFence fence{};
    VkDescriptorSetLayout dsl{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    VkDescriptorPool dpool{};
    VkDescriptorSet set{};
    // dbuf
    Buffer descriptors;
    VkDeviceSize binding_offset[kBindings]{};
};

std::uint32_t find_type(const Ctx& c, std::uint32_t bits, VkMemoryPropertyFlags need) {
    for (std::uint32_t i = 0; i < c.mem.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (c.mem.memoryTypes[i].propertyFlags & need) == need)
            return i;
    die(1, "no memory type");
}

VkDeviceMemory allocate(const Ctx& c, const VkMemoryRequirements& req,
                        VkMemoryPropertyFlags need, bool device_address) {
    auto flags = vk<VkMemoryAllocateFlagsInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO);
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    auto mai = vk<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                        device_address ? &flags : nullptr);
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = find_type(c, req.memoryTypeBits, need);
    VkDeviceMemory m{};
    check(vkAllocateMemory(c.device, &mai, nullptr, &m), "vkAllocateMemory");
    return m;
}

Buffer make_buffer(const Ctx& c, VkDeviceSize size, VkBufferUsageFlags usage) {
    Buffer b;
    if (c.dbuf)
        usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    auto bci = vk<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    bci.size = size;
    bci.usage = usage;
    check(vkCreateBuffer(c.device, &bci, nullptr, &b.buffer), "vkCreateBuffer");
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(c.device, b.buffer, &req);
    b.memory = allocate(c, req,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                        c.dbuf);
    check(vkBindBufferMemory(c.device, b.buffer, b.memory, 0), "vkBindBufferMemory");
    check(vkMapMemory(c.device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.map), "vkMapMemory");
    if (c.dbuf) {
        auto ai = vk<VkBufferDeviceAddressInfo>(VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO);
        ai.buffer = b.buffer;
        b.address = vkGetBufferDeviceAddress(c.device, &ai);
    }
    return b;
}

Image make_image(const Ctx& c) {
    Image im;
    auto ici = vk<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = kFormat;
    ici.extent = {2, 2, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
                VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    check(vkCreateImage(c.device, &ici, nullptr, &im.image), "vkCreateImage");
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(c.device, im.image, &req);
    im.memory = allocate(c, req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false);
    check(vkBindImageMemory(c.device, im.image, im.memory, 0), "vkBindImageMemory");
    auto vci = vk<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    vci.image = im.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = kFormat;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    check(vkCreateImageView(c.device, &vci, nullptr, &im.view), "vkCreateImageView");
    return im;
}

bool has_extension(const std::vector<VkExtensionProperties>& list, const char* name) {
    for (const auto& e : list)
        if (std::strcmp(e.extensionName, name) == 0)
            return true;
    return false;
}

void init(Ctx& c) {
    if (volkInitialize() != VK_SUCCESS)
        die(77, "no Vulkan loader");
    std::uint32_t n = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> iext(n);
    vkEnumerateInstanceExtensionProperties(nullptr, &n, iext.data());
    const bool debug_utils = has_extension(iext, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    auto app = vk<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
    app.pApplicationName = "null-descriptor-check";
    app.apiVersion = VK_API_VERSION_1_3;
    const char* inst_ext[] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
    auto ici = vk<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = debug_utils ? 1 : 0;
    ici.ppEnabledExtensionNames = inst_ext;
    check(vkCreateInstance(&ici, nullptr, &c.instance), "vkCreateInstance");
    volkLoadInstance(c.instance);
    if (debug_utils) {
        auto mci = vk<VkDebugUtilsMessengerCreateInfoEXT>(
            VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT);
        mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        mci.pfnUserCallback = &on_message;
        check(vkCreateDebugUtilsMessengerEXT(c.instance, &mci, nullptr, &c.messenger),
              "vkCreateDebugUtilsMessengerEXT");
    }

    n = 0;
    vkEnumeratePhysicalDevices(c.instance, &n, nullptr);
    std::vector<VkPhysicalDevice> pds(n);
    vkEnumeratePhysicalDevices(c.instance, &n, pds.data());
    VkPhysicalDeviceProperties props{};
    for (auto pd : pds) {
        vkGetPhysicalDeviceProperties(pd, &props);
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            c.phys = pd;
            break;
        }
    }
    if (c.phys == VK_NULL_HANDLE)
        die(77, "no discrete GPU");
    std::printf("device %s driver 0x%x api %u.%u.%u mode %s\n", props.deviceName,
                props.driverVersion, VK_API_VERSION_MAJOR(props.apiVersion),
                VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion),
                c.dbuf ? "dbuf" : "sets");
    vkGetPhysicalDeviceMemoryProperties(c.phys, &c.mem);
    n = 0;
    vkEnumerateDeviceExtensionProperties(c.phys, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> dext(n);
    vkEnumerateDeviceExtensionProperties(c.phys, nullptr, &n, dext.data());
    if (!has_extension(dext, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME))
        die(77, "VK_EXT_robustness2 missing");
    if (c.dbuf && !has_extension(dext, VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME))
        die(77, "VK_EXT_descriptor_buffer missing");
    if (c.dbuf) {
        c.dbp = vk<VkPhysicalDeviceDescriptorBufferPropertiesEXT>(
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT);
        auto p2 = vk<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                                  &c.dbp);
        vkGetPhysicalDeviceProperties2(c.phys, &p2);
    }
    for (auto [what, features] :
         {std::pair{"uniform_texel_buffer", VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT},
          std::pair{"storage_texel_buffer", VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT}}) {
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(c.phys, kFormat, &fp);
        if ((fp.bufferFeatures & features) == 0)
            die(77, what);
    }

    std::vector<VkQueueFamilyProperties> fams(32);
    std::uint32_t nf = 32;
    vkGetPhysicalDeviceQueueFamilyProperties(c.phys, &nf, fams.data());
    for (std::uint32_t i = 0; i < nf; ++i)
        if (fams[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
            c.family = i;
            break;
        }

    auto fdb = vk<VkPhysicalDeviceDescriptorBufferFeaturesEXT>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT);
    fdb.descriptorBuffer = VK_TRUE;
    auto frb = vk<VkPhysicalDeviceRobustness2FeaturesEXT>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT, c.dbuf ? &fdb : nullptr);
    frb.nullDescriptor = c.null_feature ? VK_TRUE : VK_FALSE;
    auto f12 = vk<VkPhysicalDeviceVulkan12Features>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &frb);
    f12.bufferDeviceAddress = c.dbuf ? VK_TRUE : VK_FALSE;
    auto f13 = vk<VkPhysicalDeviceVulkan13Features>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &f12);
    f13.synchronization2 = VK_TRUE;
    const float prio = 1.0f;
    auto qci = vk<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
    qci.queueFamilyIndex = c.family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    const char* ext[] = {VK_EXT_ROBUSTNESS_2_EXTENSION_NAME,
                         VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME};
    auto dci = vk<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f13);
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = c.dbuf ? 2 : 1;
    dci.ppEnabledExtensionNames = ext;
    check(vkCreateDevice(c.phys, &dci, nullptr, &c.device), "vkCreateDevice");
    volkLoadDevice(c.device);
    vkGetDeviceQueue(c.device, c.family, 0, &c.queue);

    auto pci = vk<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = c.family;
    check(vkCreateCommandPool(c.device, &pci, nullptr, &c.pool), "vkCreateCommandPool");
    auto cai = vk<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    cai.commandPool = c.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    check(vkAllocateCommandBuffers(c.device, &cai, &c.cb), "vkAllocateCommandBuffers");
    auto fci = vk<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    check(vkCreateFence(c.device, &fci, nullptr, &c.fence), "vkCreateFence");

    VkDescriptorSetLayoutBinding b[kBindings]{};
    for (std::uint32_t i = 0; i < kBindings; ++i) {
        b[i].binding = i;
        b[i].descriptorType = kTypes[i];
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    auto dslci =
        vk<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    dslci.flags = c.dbuf ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT : 0;
    dslci.bindingCount = kBindings;
    dslci.pBindings = b;
    check(vkCreateDescriptorSetLayout(c.device, &dslci, nullptr, &c.dsl),
          "vkCreateDescriptorSetLayout");
    auto plci = vk<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &c.dsl;
    check(vkCreatePipelineLayout(c.device, &plci, nullptr, &c.layout), "vkCreatePipelineLayout");

    auto smci = vk<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    smci.codeSize = sizeof spv_null;
    smci.pCode = spv_null;
    VkShaderModule module{};
    check(vkCreateShaderModule(c.device, &smci, nullptr, &module), "vkCreateShaderModule");
    auto cpci = vk<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
    cpci.flags = c.dbuf ? VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT : 0;
    cpci.stage =
        vk<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = module;
    cpci.stage.pName = "main";
    cpci.layout = c.layout;
    check(vkCreateComputePipelines(c.device, VK_NULL_HANDLE, 1, &cpci, nullptr, &c.pipeline),
          "vkCreateComputePipelines");
    vkDestroyShaderModule(c.device, module, nullptr);

    if (c.dbuf) {
        VkDeviceSize size = 0;
        vkGetDescriptorSetLayoutSizeEXT(c.device, c.dsl, &size);
        for (std::uint32_t i = 0; i < kBindings; ++i)
            vkGetDescriptorSetLayoutBindingOffsetEXT(c.device, c.dsl, i, &c.binding_offset[i]);
        std::printf("descriptor-buffer layout size %llu\n",
                    static_cast<unsigned long long>(size));
        c.descriptors = make_buffer(c, size, VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT);
    } else {
        VkDescriptorPoolSize ps[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2},
                                     {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
                                     {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1},
                                     {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1},
                                     {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1},
                                     {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1}};
        auto dpci = vk<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        dpci.maxSets = 1;
        dpci.poolSizeCount = 6;
        dpci.pPoolSizes = ps;
        check(vkCreateDescriptorPool(c.device, &dpci, nullptr, &c.dpool),
              "vkCreateDescriptorPool");
        auto dsai =
            vk<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        dsai.descriptorPool = c.dpool;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts = &c.dsl;
        check(vkAllocateDescriptorSets(c.device, &dsai, &c.set), "vkAllocateDescriptorSets");
    }
}

// What bindings 0-5 point at for one run. Null members mean a null descriptor.
struct Bound {
    const Buffer* data = nullptr;
    VkBufferView texel_view = VK_NULL_HANDLE;
    VkBufferView storage_texel_view = VK_NULL_HANDLE;
    const Image* sampled = nullptr;
    const Image* storage = nullptr;
};

constexpr VkDeviceSize kDataBytes = 64; // four uvec4
constexpr VkDeviceSize kResultBytes = 16 * 16;

void write_sets(const Ctx& c, const Bound& w, const Buffer& result) {
    VkDescriptorBufferInfo data{w.data != nullptr ? w.data->buffer : VK_NULL_HANDLE, 0,
                                VK_WHOLE_SIZE};
    VkDescriptorBufferInfo res{result.buffer, 0, VK_WHOLE_SIZE};
    VkDescriptorImageInfo sampled{VK_NULL_HANDLE,
                                  w.sampled != nullptr ? w.sampled->view : VK_NULL_HANDLE,
                                  VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo storage{VK_NULL_HANDLE,
                                  w.storage != nullptr ? w.storage->view : VK_NULL_HANDLE,
                                  VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wr[kBindings]{};
    for (std::uint32_t i = 0; i < kBindings; ++i) {
        wr[i] = vk<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        wr[i].dstSet = c.set;
        wr[i].dstBinding = i;
        wr[i].descriptorCount = 1;
        wr[i].descriptorType = kTypes[i];
    }
    wr[0].pBufferInfo = &data;
    wr[1].pBufferInfo = &data;
    wr[2].pTexelBufferView = &w.texel_view;
    wr[3].pTexelBufferView = &w.storage_texel_view;
    wr[4].pImageInfo = &sampled;
    wr[5].pImageInfo = &storage;
    wr[6].pBufferInfo = &res;
    vkUpdateDescriptorSets(c.device, kBindings, wr, 0, nullptr);
}

std::size_t descriptor_size(const Ctx& c, VkDescriptorType t) {
    switch (t) {
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: return c.dbp.storageBufferDescriptorSize;
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: return c.dbp.uniformBufferDescriptorSize;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: return c.dbp.uniformTexelBufferDescriptorSize;
    case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: return c.dbp.storageTexelBufferDescriptorSize;
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: return c.dbp.sampledImageDescriptorSize;
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: return c.dbp.storageImageDescriptorSize;
    default: return 0;
    }
}

// Writes binding i of the descriptor buffer and, for null descriptors, prints their bytes.
void put_descriptor(const Ctx& c, std::uint32_t i, VkDescriptorGetInfoEXT& gi, bool is_null) {
    const std::size_t size = descriptor_size(c, kTypes[i]);
    auto* dst = static_cast<std::uint8_t*>(c.descriptors.map) + c.binding_offset[i];
    vkGetDescriptorEXT(c.device, &gi, size, dst);
    if (!is_null)
        return;
    bool zero = true;
    std::string hex;
    for (std::size_t k = 0; k < size; ++k) {
        char two[4];
        std::snprintf(two, sizeof two, "%02x", dst[k]);
        hex += two;
        zero = zero && dst[k] == 0;
    }
    std::printf("null-bytes %s size %zu %s %s\n", kTypeNames[i], size, zero ? "all-zero" : "nonzero",
                hex.c_str());
}

void write_dbuf(const Ctx& c, const Bound& w, const Buffer& result) {
    auto addr = [](VkDeviceAddress a, VkDeviceSize range, VkFormat format) {
        auto ai = vk<VkDescriptorAddressInfoEXT>(VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT);
        ai.address = a;
        ai.range = range;
        ai.format = format;
        return ai;
    };
    const VkDescriptorAddressInfoEXT data =
        addr(w.data != nullptr ? w.data->address : 0, kDataBytes, VK_FORMAT_UNDEFINED);
    const VkDescriptorAddressInfoEXT texel =
        addr(w.texel_view != VK_NULL_HANDLE ? w.data->address : 0, kDataBytes, kFormat);
    const VkDescriptorAddressInfoEXT stexel =
        addr(w.storage_texel_view != VK_NULL_HANDLE ? w.data->address : 0, kDataBytes, kFormat);
    const VkDescriptorAddressInfoEXT res = addr(result.address, kResultBytes, VK_FORMAT_UNDEFINED);
    const VkDescriptorImageInfo sampled{VK_NULL_HANDLE,
                                        w.sampled != nullptr ? w.sampled->view : VK_NULL_HANDLE,
                                        VK_IMAGE_LAYOUT_GENERAL};
    const VkDescriptorImageInfo storage{VK_NULL_HANDLE,
                                        w.storage != nullptr ? w.storage->view : VK_NULL_HANDLE,
                                        VK_IMAGE_LAYOUT_GENERAL};
    for (std::uint32_t i = 0; i < kBindings; ++i) {
        auto gi = vk<VkDescriptorGetInfoEXT>(VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT);
        gi.type = kTypes[i];
        bool is_null = false;
        switch (i) {
        case 0: // a null buffer descriptor is a null pointer (robustness2 nullDescriptor)
            is_null = w.data == nullptr;
            gi.data.pStorageBuffer = is_null ? nullptr : &data;
            break;
        case 1:
            is_null = w.data == nullptr;
            gi.data.pUniformBuffer = is_null ? nullptr : &data;
            break;
        case 2:
            is_null = w.texel_view == VK_NULL_HANDLE;
            gi.data.pUniformTexelBuffer = is_null ? nullptr : &texel;
            break;
        case 3:
            is_null = w.storage_texel_view == VK_NULL_HANDLE;
            gi.data.pStorageTexelBuffer = is_null ? nullptr : &stexel;
            break;
        case 4: // a null image descriptor is an image info with a null view
            is_null = w.sampled == nullptr;
            gi.data.pSampledImage = &sampled;
            break;
        case 5:
            is_null = w.storage == nullptr;
            gi.data.pStorageImage = &storage;
            break;
        default: gi.data.pStorageBuffer = &res; break;
        }
        put_descriptor(c, i, gi, is_null);
    }
}

void image_barrier(VkCommandBuffer cb, VkImage image, VkImageLayout from, VkImageLayout to,
                   VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                   VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
    auto b = vk<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
    b.srcStageMask = src_stage;
    b.srcAccessMask = src_access;
    b.dstStageMask = dst_stage;
    b.dstAccessMask = dst_access;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    auto dep = vk<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cb, &dep);
}

// Records the image clears, the dispatch and the host-read barrier; submits and waits.
void dispatch(const Ctx& c, const Image& sampled, const Image& storage) {
    check(vkResetCommandBuffer(c.cb, 0), "vkResetCommandBuffer");
    auto bi = vk<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(c.cb, &bi), "vkBeginCommandBuffer");
    for (auto [im, value] : {std::pair{&sampled, kSampledClear}, std::pair{&storage, kStorageClear}}) {
        image_barrier(c.cb, im->image, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      0, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        VkClearColorValue cv{};
        std::memcpy(cv.uint32, value, sizeof cv.uint32);
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(c.cb, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1,
                             &range);
        image_barrier(c.cb, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_CLEAR_BIT,
                      VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      VK_ACCESS_2_SHADER_READ_BIT);
    }
    vkCmdBindPipeline(c.cb, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipeline);
    if (c.dbuf) {
        auto bind = vk<VkDescriptorBufferBindingInfoEXT>(
            VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT);
        bind.address = c.descriptors.address;
        bind.usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT;
        vkCmdBindDescriptorBuffersEXT(c.cb, 1, &bind);
        const std::uint32_t index = 0;
        const VkDeviceSize offset = 0;
        vkCmdSetDescriptorBufferOffsetsEXT(c.cb, VK_PIPELINE_BIND_POINT_COMPUTE, c.layout, 0, 1,
                                           &index, &offset);
    } else {
        vkCmdBindDescriptorSets(c.cb, VK_PIPELINE_BIND_POINT_COMPUTE, c.layout, 0, 1, &c.set, 0,
                                nullptr);
    }
    vkCmdDispatch(c.cb, 1, 1, 1);
    auto mb = vk<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
    mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    mb.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    auto dep = vk<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(c.cb, &dep);
    check(vkEndCommandBuffer(c.cb), "vkEndCommandBuffer");
    auto cbi = vk<VkCommandBufferSubmitInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO);
    cbi.commandBuffer = c.cb;
    auto si = vk<VkSubmitInfo2>(VK_STRUCTURE_TYPE_SUBMIT_INFO_2);
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    check(vkResetFences(c.device, 1, &c.fence), "vkResetFences");
    check(vkQueueSubmit2(c.queue, 1, &si, c.fence), "vkQueueSubmit2");
    check(vkWaitForFences(c.device, 1, &c.fence, VK_TRUE, 5'000'000'000ull), "vkWaitForFences");
}

struct Expect {
    const char* what;
    std::uint32_t v[4];
};

// The 16 result slots for real resources (see null.comp).
std::vector<Expect> expect_real() {
    const Expect d0{"", {0x1001, 0x1002, 0x1003, 0x1004}};
    const Expect d1{"", {0x1005, 0x1006, 0x1007, 0x1008}};
    auto e = [](const char* w, const Expect& x) { return Expect{w, {x.v[0], x.v[1], x.v[2], x.v[3]}}; };
    return {e("storage_buffer[0]", d0),
            e("storage_buffer[1]", d1),
            {"storage_buffer.length", {4, 0, 0, 0}},
            e("uniform_buffer[0]", d0),
            e("uniform_buffer[1]", d1),
            e("uniform_texel_buffer[0]", d0),
            e("uniform_texel_buffer[1]", d1),
            {"uniform_texel_buffer.size", {4, 0, 0, 0}},
            e("storage_texel_buffer[0]", d0),
            e("storage_texel_buffer[1]", d1),
            {"storage_texel_buffer.size", {4, 0, 0, 0}},
            {"sampled_image(1,1)", {kSampledClear[0], kSampledClear[1], kSampledClear[2], kSampledClear[3]}},
            {"sampled_image.size", {2, 2, 0, 0}},
            {"storage_image(1,1)", {kStorageClear[0], kStorageClear[1], kStorageClear[2], kStorageClear[3]}},
            {"storage_image.size", {2, 2, 0, 0}},
            {"sentinel", {kSentinel[0], kSentinel[1], kSentinel[2], kSentinel[3]}}};
}

// Null descriptors: every value and size reads zero (D3D12 null-view semantics); the sentinel
// still proves the shader ran.
std::vector<Expect> expect_null() {
    auto e = expect_real();
    for (std::size_t i = 0; i + 1 < e.size(); ++i)
        std::memset(e[i].v, 0, sizeof e[i].v);
    return e;
}

bool compare(const char* run, const Buffer& result, const std::vector<Expect>& want) {
    const auto* got = static_cast<const std::uint32_t*>(result.map);
    bool ok = true;
    for (std::size_t i = 0; i < want.size(); ++i) {
        const std::uint32_t* g = got + 4 * i;
        const bool pass = std::memcmp(g, want[i].v, 16) == 0;
        ok = ok && pass;
        std::printf("%s %-26s got (%u,%u,%u,%u) want (%u,%u,%u,%u) %s\n", run, want[i].what, g[0],
                    g[1], g[2], g[3], want[i].v[0], want[i].v[1], want[i].v[2], want[i].v[3],
                    pass ? "ok" : "MISMATCH");
    }
    return ok;
}

// Destroy the device while the validation layer and its GPU-AV worker threads are still live.
// Exiting with a live device used to abort inside layer shutdown (Resource deadlock avoided).
void destroy_buffer(Ctx& c, Buffer& b) {
    if (b.map)
        vkUnmapMemory(c.device, b.memory);
    if (b.buffer)
        vkDestroyBuffer(c.device, b.buffer, nullptr);
    if (b.memory)
        vkFreeMemory(c.device, b.memory, nullptr);
    b = {};
}
void cleanup(Ctx& c, Buffer& data, Buffer& result, VkBufferView texel, VkBufferView storage_texel,
             Image& sampled, Image& storage) {
    check(vkDeviceWaitIdle(c.device), "cleanup wait");
    vkDestroyCommandPool(c.device, c.pool, nullptr);
    vkDestroyFence(c.device, c.fence, nullptr);
    if (c.dpool)
        vkDestroyDescriptorPool(c.device, c.dpool, nullptr);
    vkDestroyPipeline(c.device, c.pipeline, nullptr);
    vkDestroyPipelineLayout(c.device, c.layout, nullptr);
    vkDestroyDescriptorSetLayout(c.device, c.dsl, nullptr);
    vkDestroyBufferView(c.device, texel, nullptr);
    vkDestroyBufferView(c.device, storage_texel, nullptr);
    for (Image* i : {&sampled, &storage}) {
        vkDestroyImageView(c.device, i->view, nullptr);
        vkDestroyImage(c.device, i->image, nullptr);
        vkFreeMemory(c.device, i->memory, nullptr);
    }
    destroy_buffer(c, c.descriptors);
    destroy_buffer(c, result);
    destroy_buffer(c, data);
    vkDestroyDevice(c.device, nullptr);
    if (c.messenger)
        vkDestroyDebugUtilsMessengerEXT(c.instance, c.messenger, nullptr);
    vkDestroyInstance(c.instance, nullptr);
}
bool diagnostic_control() {
    auto data = vk<VkDebugUtilsMessengerCallbackDataEXT>(
        VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT);
    data.pMessageIdName = "WARNING-GPU-Assisted-Validation";
    data.pMessage = "vkCreateDevice(): Internal Warning: Forcing shaderInt64 to VK_TRUE";
    on_message(VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT, 0, &data, nullptr);
    bool ok = g_setup_messages == 1 && g_validation_messages == 0;
    data.pMessage = "unexpected GPU-AV instrumentation failure";
    on_message(VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT, 0, &data, nullptr);
    ok = ok && g_validation_messages == 1;
    data.pMessageIdName = "VUID-synthetic-control";
    data.pMessage = "synthetic API misuse";
    on_message(VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT, 0, &data, nullptr);
    ok = ok && g_validation_messages == 2 && g_null_descriptor_messages == 0;
    std::printf("result %s\n", ok ? "PASS" : "FAIL");
    return ok;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--check-diagnostic-filter")
        return diagnostic_control() ? 0 : 1;
    Ctx c;
    bool fault_nonnull = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--mode" && i + 1 < argc) {
            const std::string_view m = argv[++i];
            if (m != "sets" && m != "dbuf")
                die(2, "--mode takes sets or dbuf");
            c.dbuf = m == "dbuf";
        } else if (a == "--fault-nonnull") {
            fault_nonnull = true;
        } else if (a == "--fault-validation") {
            c.null_feature = false;
        } else {
            die(2, "usage: null-descriptor-check [--mode sets|dbuf] [--fault-nonnull | "
                   "--fault-validation]");
        }
    }
    init(c);

    Buffer data = make_buffer(
        c, kDataBytes,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
            VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT);
    auto* d = static_cast<std::uint32_t*>(data.map);
    for (std::uint32_t k = 0; k < kDataBytes / 4; ++k)
        d[k] = 0x1001 + k;
    Buffer result = make_buffer(c, kResultBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    VkBufferView texel{}, storage_texel{};
    for (VkBufferView* view : {&texel, &storage_texel}) {
        auto bvci = vk<VkBufferViewCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO);
        bvci.buffer = data.buffer;
        bvci.format = kFormat;
        bvci.offset = 0;
        bvci.range = kDataBytes;
        check(vkCreateBufferView(c.device, &bvci, nullptr, view), "vkCreateBufferView");
    }
    Image sampled = make_image(c);
    Image storage = make_image(c);
    const Bound real{&data, texel, storage_texel, &sampled, &storage};
    const Bound null_bound = fault_nonnull ? real : Bound{};

    auto write = [&](const Bound& w) {
        if (c.dbuf)
            write_dbuf(c, w, result);
        else
            write_sets(c, w, result);
    };

    if (!c.null_feature) {
        // Validation control: null descriptors written on a device without nullDescriptor. No
        // dispatch (the driver owes nothing for this misuse); the layer must have spoken.
        write(Bound{});
        cleanup(c, data, result, texel, storage_texel, sampled, storage);
        std::printf("validation_setup_messages %u\n", g_setup_messages);
        std::printf("validation_messages %u\n", g_validation_messages);
        const bool reported =
            g_null_descriptor_messages > 0 && g_validation_messages == g_null_descriptor_messages;
        std::printf("result %s (validation control: the layer %s the misuse)\n",
                    reported ? "PASS" : "FAIL", reported ? "reported" : "did not report");
        return reported ? 0 : 1;
    }

    bool ok = true;
    std::memset(result.map, 0xAB, kResultBytes);
    write(real);
    dispatch(c, sampled, storage);
    ok = compare("real", result, expect_real()) && ok;

    std::memset(result.map, 0xAB, kResultBytes);
    write(null_bound);
    dispatch(c, sampled, storage);
    ok = compare("null", result, expect_null()) && ok;

    cleanup(c, data, result, texel, storage_texel, sampled, storage);
    std::printf("validation_setup_messages %u\n", g_setup_messages);
    std::printf("validation_messages %u\n", g_validation_messages);
    ok = ok && g_validation_messages == 0;
    std::printf("result %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
