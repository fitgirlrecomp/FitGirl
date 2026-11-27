// E3b: GPU read bandwidth, latency and synchronization cost by memory placement.
// Protocol: docs/experiments/E3b-gpu-read-bandwidth.md (and its 2026-11-27 revision).
//
// Placements: P1 device-local; P2 host-visible coherent (Vulkan allocation); P3s host memory
// imported from one anonymous mmap; P3m host memory imported from a range built of 64 KiB
// MAP_SHARED views of one memfd (the layout libs/runtime/xmem gives physical pages).
// Patterns: seq (grid-stride uvec4), rand (hashed uvec4 gather), chase (dependent u32 loads,
// one invocation), plus K1 (empty dispatch) and the CPU round trip of an empty submission.
// Every cell's GPU result is checked against a CPU computation (K2); a cell that fails is
// recorded as invalid and gets no summary.
#include <harness/clock.hpp>
#include <harness/env.hpp>
#include <harness/json.hpp>
#include <harness/pcie_link.hpp>
#include <harness/process.hpp>
#include <harness/record.hpp>
#include <harness/stats.hpp>

#include <volk.h>

#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <numeric>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "chase.h"
#include "empty.h"
#include "rand.h"
#include "seq.h"

namespace {

namespace json = harness::json;

constexpr int kWarmup = 3;
constexpr int kIters = 30;
constexpr std::uint32_t kThreads = 1024 * 256; // seq and rand invocations
constexpr std::uint32_t kRandReads = 16;
constexpr std::uint32_t kChaseSteps = 20000;
constexpr std::uint64_t kPage = 64 << 10;
// K2 negative control: --fault-k2 flips the expected value, so every cell must be invalid.
bool g_fault_k2 = false;

[[noreturn]] void die(std::string_view what) {
    std::fprintf(stderr, "memread-bench: %.*s\n", static_cast<int>(what.size()), what.data());
    std::exit(1);
}
void check(VkResult r, std::string_view what) {
    if (r != VK_SUCCESS)
        die(std::format("{} failed: VkResult {}", what, static_cast<int>(r)));
}

// A Vulkan structure, zeroed, with its sType (and optionally pNext) set.
template <typename T>
T vk(VkStructureType type, void* next = nullptr) {
    T s{};
    s.sType = type;
    s.pNext = next;
    return s;
}

std::uint32_t hash32(std::uint32_t x) { // same as the shaders' lowbias32
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

struct Gpu {
    VkInstance instance{};
    VkPhysicalDevice phys{};
    VkDevice device{};
    VkQueue queue{};
    std::uint32_t family = 0;
    VkPhysicalDeviceMemoryProperties mem{};
    double ts_period = 0;
    std::uint32_t ts_bits = 0;
    std::uint64_t host_align = 0;
    std::string name;
    VkCommandPool pool{};
    VkCommandBuffer cb{};
    VkFence fence{};
    VkQueryPool queries{};
    VkDescriptorSetLayout dsl{};
    VkPipelineLayout layout{};
    VkDescriptorPool dpool{};
    VkPipeline pipe_seq{}, pipe_rand{}, pipe_chase{}, pipe_empty{};
};

struct Buffer {
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    void* map = nullptr; // host pointer (mapped or imported), if any
    std::uint64_t size = 0;
    // For imports: what to unmap or close when freed.
    void* host = nullptr;
    int memfd = -1;
    std::string import_handle; // which handle type the driver accepted
};

std::uint32_t find_type(const Gpu& g, std::uint32_t bits, VkMemoryPropertyFlags need,
                        VkMemoryPropertyFlags avoid = 0) {
    for (std::uint32_t i = 0; i < g.mem.memoryTypeCount; ++i) {
        const auto f = g.mem.memoryTypes[i].propertyFlags;
        if ((bits & (1u << i)) && (f & need) == need && (f & avoid) == 0)
            return i;
    }
    return UINT32_MAX;
}

VkPipeline make_pipeline(const Gpu& g, const std::uint32_t* code, std::size_t bytes) {
    auto smci = vk<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    smci.codeSize = bytes;
    smci.pCode = code;
    VkShaderModule module{};
    check(vkCreateShaderModule(g.device, &smci, nullptr, &module), "vkCreateShaderModule");
    auto ci = vk<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
    ci.stage =
        vk<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = module;
    ci.stage.pName = "main";
    ci.layout = g.layout;
    VkPipeline p{};
    check(vkCreateComputePipelines(g.device, VK_NULL_HANDLE, 1, &ci, nullptr, &p),
          "vkCreateComputePipelines");
    vkDestroyShaderModule(g.device, module, nullptr);
    return p;
}

Gpu init_gpu() {
    Gpu g;
    check(volkInitialize(), "volkInitialize");
    auto app = vk<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
    app.pApplicationName = "memread-bench";
    app.apiVersion = VK_API_VERSION_1_3;
    auto ici = vk<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    ici.pApplicationInfo = &app;
    check(vkCreateInstance(&ici, nullptr, &g.instance), "vkCreateInstance");
    volkLoadInstance(g.instance);
    std::uint32_t n = 0;
    vkEnumeratePhysicalDevices(g.instance, &n, nullptr);
    std::vector<VkPhysicalDevice> pds(n);
    vkEnumeratePhysicalDevices(g.instance, &n, pds.data());
    for (auto pd : pds) {
        VkPhysicalDeviceProperties p{};
        vkGetPhysicalDeviceProperties(pd, &p);
        if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            g.phys = pd;
            g.name = p.deviceName;
            g.ts_period = p.limits.timestampPeriod;
            break;
        }
    }
    if (g.phys == VK_NULL_HANDLE)
        die("no discrete GPU");
    vkGetPhysicalDeviceMemoryProperties(g.phys, &g.mem);
    auto hostp = vk<VkPhysicalDeviceExternalMemoryHostPropertiesEXT>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT);
    auto p2 =
        vk<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &hostp);
    vkGetPhysicalDeviceProperties2(g.phys, &p2);
    g.host_align = hostp.minImportedHostPointerAlignment;

    std::vector<VkQueueFamilyProperties> fams(32);
    std::uint32_t nf = 32;
    vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &nf, fams.data());
    for (std::uint32_t i = 0; i < nf; ++i)
        if (fams[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
            g.family = i;
            g.ts_bits = fams[i].timestampValidBits;
            break;
        }
    auto f12 =
        vk<VkPhysicalDeviceVulkan12Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    f12.hostQueryReset = VK_TRUE;
    auto f13 = vk<VkPhysicalDeviceVulkan13Features>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &f12);
    f13.synchronization2 = VK_TRUE;
    const float prio = 1.0f;
    auto qci = vk<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
    qci.queueFamilyIndex = g.family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    const char* ext[] = {"VK_EXT_external_memory_host"};
    auto dci = vk<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f13);
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = ext;
    check(vkCreateDevice(g.phys, &dci, nullptr, &g.device), "vkCreateDevice");
    volkLoadDevice(g.device);
    vkGetDeviceQueue(g.device, g.family, 0, &g.queue);

    auto pci = vk<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = g.family;
    check(vkCreateCommandPool(g.device, &pci, nullptr, &g.pool), "vkCreateCommandPool");
    auto cai = vk<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    cai.commandPool = g.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    check(vkAllocateCommandBuffers(g.device, &cai, &g.cb), "vkAllocateCommandBuffers");
    auto fci = vk<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    check(vkCreateFence(g.device, &fci, nullptr, &g.fence), "vkCreateFence");
    auto qpci = vk<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
    qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qpci.queryCount = 2;
    check(vkCreateQueryPool(g.device, &qpci, nullptr, &g.queries), "vkCreateQueryPool");

    VkDescriptorSetLayoutBinding b[2]{};
    for (std::uint32_t i = 0; i < 2; ++i) {
        b[i].binding = i;
        b[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    auto dslci =
        vk<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    dslci.bindingCount = 2;
    dslci.pBindings = b;
    check(vkCreateDescriptorSetLayout(g.device, &dslci, nullptr, &g.dsl), "dsl");
    VkPushConstantRange pc{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    auto plci = vk<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &g.dsl;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pc;
    check(vkCreatePipelineLayout(g.device, &plci, nullptr, &g.layout), "pipeline layout");
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 64};
    auto dpci = vk<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    dpci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    dpci.maxSets = 32;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &ps;
    check(vkCreateDescriptorPool(g.device, &dpci, nullptr, &g.dpool), "descriptor pool");
    g.pipe_seq = make_pipeline(g, spv_seq, sizeof spv_seq);
    g.pipe_rand = make_pipeline(g, spv_rand, sizeof spv_rand);
    g.pipe_chase = make_pipeline(g, spv_chase, sizeof spv_chase);
    g.pipe_empty = make_pipeline(g, spv_empty, sizeof spv_empty);
    return g;
}

VkBuffer make_buffer(const Gpu& g, std::uint64_t size, VkBufferUsageFlags usage,
                     bool external_host) {
    auto ext =
        vk<VkExternalMemoryBufferCreateInfo>(VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO);
    ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT |
                      VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_MAPPED_FOREIGN_MEMORY_BIT_EXT;
    auto bci = vk<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                      external_host ? &ext : nullptr);
    bci.size = size;
    bci.usage = usage;
    VkBuffer b{};
    check(vkCreateBuffer(g.device, &bci, nullptr, &b), "vkCreateBuffer");
    return b;
}

Buffer alloc_buffer(const Gpu& g, std::uint64_t size, VkMemoryPropertyFlags need,
                    VkMemoryPropertyFlags avoid, VkBufferUsageFlags usage) {
    Buffer out;
    out.size = size;
    out.buffer = make_buffer(g, size, usage, false);
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(g.device, out.buffer, &req);
    const auto type = find_type(g, req.memoryTypeBits, need, avoid);
    if (type == UINT32_MAX)
        die("no memory type for buffer");
    auto mai = vk<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = type;
    check(vkAllocateMemory(g.device, &mai, nullptr, &out.memory), "vkAllocateMemory");
    check(vkBindBufferMemory(g.device, out.buffer, out.memory, 0), "vkBindBufferMemory");
    if (need & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
        check(vkMapMemory(g.device, out.memory, 0, VK_WHOLE_SIZE, 0, &out.map), "vkMapMemory");
    return out;
}

// Imports `host` (already mapped, `size` bytes). Tries HOST_ALLOCATION, then
// HOST_MAPPED_FOREIGN_MEMORY; records which one the driver accepted. Returns false if neither.
bool import_host(const Gpu& g, Buffer& out, void* host, std::uint64_t size, std::string& error) {
    out.size = size;
    out.map = host;
    for (auto handle : {VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                        VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_MAPPED_FOREIGN_MEMORY_BIT_EXT}) {
        auto hp = vk<VkMemoryHostPointerPropertiesEXT>(
            VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT);
        VkResult r = vkGetMemoryHostPointerPropertiesEXT(g.device, handle, host, &hp);
        const char* hname = handle == VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT
                                ? "HOST_ALLOCATION"
                                : "HOST_MAPPED_FOREIGN_MEMORY";
        if (r != VK_SUCCESS) {
            error += std::format("{}: properties VkResult {}; ", hname, static_cast<int>(r));
            continue;
        }
        out.buffer = make_buffer(
            g, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, true);
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(g.device, out.buffer, &req);
        const auto type = find_type(g, req.memoryTypeBits & hp.memoryTypeBits, 0);
        if (type == UINT32_MAX) {
            vkDestroyBuffer(g.device, out.buffer, nullptr);
            error += std::format("{}: no common memory type; ", hname);
            continue;
        }
        auto imp = vk<VkImportMemoryHostPointerInfoEXT>(
            VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT);
        imp.handleType = handle;
        imp.pHostPointer = host;
        auto mai = vk<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp);
        mai.allocationSize = size;
        mai.memoryTypeIndex = type;
        r = vkAllocateMemory(g.device, &mai, nullptr, &out.memory);
        if (r != VK_SUCCESS) {
            vkDestroyBuffer(g.device, out.buffer, nullptr);
            error += std::format("{}: vkAllocateMemory VkResult {}; ", hname, static_cast<int>(r));
            continue;
        }
        check(vkBindBufferMemory(g.device, out.buffer, out.memory, 0), "bind imported");
        out.import_handle = hname;
        return true;
    }
    return false;
}

void free_buffer(const Gpu& g, Buffer& b) {
    if (b.buffer)
        vkDestroyBuffer(g.device, b.buffer, nullptr);
    if (b.memory)
        vkFreeMemory(g.device, b.memory, nullptr);
    if (b.host)
        munmap(b.host, b.size);
    if (b.memfd >= 0)
        close(b.memfd);
    b = Buffer{};
}

// One anonymous mapping.
void* map_single(std::uint64_t size) {
    void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? nullptr : p;
}

// A reserved range, then one MAP_SHARED 64 KiB view of a memfd per page (xmem's layout).
void* map_views(std::uint64_t size, int& fd) {
    fd = memfd_create("memread", 0);
    if (fd < 0 || ftruncate(fd, static_cast<off_t>(size)) != 0)
        return nullptr;
    void* base = mmap(nullptr, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED)
        return nullptr;
    for (std::uint64_t off = 0; off < size; off += kPage) {
        void* v = mmap(static_cast<char*>(base) + off, kPage, PROT_READ | PROT_WRITE,
                       MAP_SHARED | MAP_FIXED, fd, static_cast<off_t>(off));
        if (v == MAP_FAILED)
            return nullptr;
    }
    return base;
}

struct Push {
    std::uint32_t a, b, c, d;
};

// Records one dispatch between two timestamps, submits, waits; returns GPU ns.
double timed_dispatch(const Gpu& g, VkPipeline pipe, VkDescriptorSet set, Push push,
                      std::uint32_t groups) {
    vkResetQueryPool(g.device, g.queries, 0, 2);
    check(vkResetCommandBuffer(g.cb, 0), "vkResetCommandBuffer");
    auto bi = vk<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(g.cb, &bi), "vkBeginCommandBuffer");
    vkCmdBindPipeline(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    if (set)
        vkCmdBindDescriptorSets(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.layout, 0, 1, &set, 0,
                                nullptr);
    vkCmdPushConstants(g.cb, g.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
    vkCmdWriteTimestamp2(g.cb, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, g.queries, 0);
    vkCmdDispatch(g.cb, groups, 1, 1);
    vkCmdWriteTimestamp2(g.cb, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, g.queries, 1);
    check(vkEndCommandBuffer(g.cb), "vkEndCommandBuffer");
    auto si = vk<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    si.commandBufferCount = 1;
    si.pCommandBuffers = &g.cb;
    check(vkResetFences(g.device, 1, &g.fence), "vkResetFences");
    check(vkQueueSubmit(g.queue, 1, &si, g.fence), "vkQueueSubmit");
    check(vkWaitForFences(g.device, 1, &g.fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
    std::uint64_t ts[2]{};
    check(vkGetQueryPoolResults(g.device, g.queries, 0, 2, sizeof ts, ts, 8,
                                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
          "vkGetQueryPoolResults");
    const std::uint64_t mask = g.ts_bits >= 64 ? ~0ull : ((1ull << g.ts_bits) - 1);
    return static_cast<double>((ts[1] - ts[0]) & mask) * g.ts_period;
}

VkDescriptorSet make_set(const Gpu& g, const Buffer& src, const Buffer& out) {
    auto ai = vk<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    ai.descriptorPool = g.dpool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &g.dsl;
    VkDescriptorSet set{};
    check(vkAllocateDescriptorSets(g.device, &ai, &set), "vkAllocateDescriptorSets");
    VkDescriptorBufferInfo infos[2] = {{src.buffer, 0, VK_WHOLE_SIZE},
                                       {out.buffer, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet w[2]{};
    for (std::uint32_t i = 0; i < 2; ++i) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet = set;
        w[i].dstBinding = i;
        w[i].descriptorCount = 1;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w[i].pBufferInfo = &infos[i];
    }
    vkUpdateDescriptorSets(g.device, 2, w, 0, nullptr);
    return set;
}

// Copies host data into a device-local buffer through a staging buffer (untimed).
void upload(const Gpu& g, const Buffer& dst, const std::vector<std::uint32_t>& data) {
    Buffer staging = alloc_buffer(
        g, dst.size, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0,
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    std::memcpy(staging.map, data.data(), dst.size);
    check(vkResetCommandBuffer(g.cb, 0), "reset");
    auto bi = vk<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    check(vkBeginCommandBuffer(g.cb, &bi), "begin");
    VkBufferCopy c{0, 0, dst.size};
    vkCmdCopyBuffer(g.cb, staging.buffer, dst.buffer, 1, &c);
    check(vkEndCommandBuffer(g.cb), "end");
    auto si = vk<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    si.commandBufferCount = 1;
    si.pCommandBuffers = &g.cb;
    check(vkResetFences(g.device, 1, &g.fence), "reset fence");
    check(vkQueueSubmit(g.queue, 1, &si, g.fence), "submit upload");
    check(vkWaitForFences(g.device, 1, &g.fence, VK_TRUE, UINT64_MAX), "wait upload");
    free_buffer(g, staging);
}

json::Value summary_json(const std::vector<double>& ns, double bytes) {
    auto s = harness::stats::summarize(ns);
    if (!s)
        return json::Value::object().set("error", s.error().message);
    auto j = harness::stats::to_json(*s);
    if (bytes > 0)
        j.set("median_gib_s", bytes / s->median / 1.073741824);
    return j;
}

json::Value samples_json(const std::vector<double>& ns) {
    auto a = json::Value::array();
    for (double v : ns)
        a.push(v);
    return a;
}

enum class Placement { kDevice, kHostVisible, kImportSingle, kImportViews };
const char* placement_name(Placement p) {
    switch (p) {
    case Placement::kDevice:
        return "P1_device_local";
    case Placement::kHostVisible:
        return "P2_host_visible_coherent";
    case Placement::kImportSingle:
        return "P3s_import_single_mmap";
    case Placement::kImportViews:
        return "P3m_import_64k_views";
    }
    return "?";
}

// Creates the source buffer for a placement and fills it with `data`.
bool make_source(const Gpu& g, Placement p, const std::vector<std::uint32_t>& data,
                 std::uint64_t size, Buffer& src, json::Value& info) {
    const auto usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    std::string error;
    switch (p) {
    case Placement::kDevice:
        src = alloc_buffer(g, size, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, usage);
        upload(g, src, data);
        return true;
    case Placement::kHostVisible:
        src = alloc_buffer(
            g, size, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, usage);
        std::memcpy(src.map, data.data(), size);
        return true;
    case Placement::kImportSingle:
    case Placement::kImportViews: {
        int fd = -1;
        void* host = p == Placement::kImportSingle ? map_single(size) : map_views(size, fd);
        if (host == nullptr) {
            info.set("import_error", "host mapping failed");
            return false;
        }
        std::memcpy(host, data.data(), size);
        const auto t0 = harness::clock::monotonic_raw_ns();
        const bool ok = import_host(g, src, host, size, error);
        const auto t1 = harness::clock::monotonic_raw_ns();
        src.host = host;
        src.memfd = fd;
        src.size = size;
        if (!ok) {
            info.set("import_error", error);
            munmap(host, size);
            if (fd >= 0)
                close(fd);
            src = Buffer{};
            return false;
        }
        info.set("import_handle", src.import_handle).set("import_cpu_ns", t1 - t0);
        if (!error.empty())
            info.set("import_rejected_first", error);
        return true;
    }
    }
    return false;
}

std::vector<std::uint32_t> pattern(std::uint64_t words, std::uint32_t seed) {
    std::vector<std::uint32_t> v(words);
    for (std::uint64_t i = 0; i < words; ++i)
        v[i] = hash32(static_cast<std::uint32_t>(i) ^ seed);
    return v;
}

// One cell: warm-up, iterations, GPU result check. Returns the cell record.
json::Value run_cell(const Gpu& g, const char* pattern_name, Placement placement,
                     std::uint64_t size, int repeat) {
    auto cell = json::Value::object()
                    .set("pattern", pattern_name)
                    .set("placement", placement_name(placement))
                    .set("bytes", size)
                    .set("repeat", repeat)
                    .set("warmup", kWarmup)
                    .set("iterations", kIters);
    const std::string pat = pattern_name;
    std::vector<std::uint32_t> data =
        pattern(size / 4, 0x9e3779b9u + static_cast<std::uint32_t>(repeat));
    std::uint32_t expected = 0;
    double bytes_read = 0;
    Push push{};
    VkPipeline pipe{};
    std::uint32_t groups = 0;
    std::uint64_t out_words = kThreads;
    if (pat == "seq") {
        for (auto w : data)
            expected ^= w;
        push = {static_cast<std::uint32_t>(size / 16), kThreads, 0, 0};
        pipe = g.pipe_seq;
        groups = kThreads / 256;
        bytes_read = static_cast<double>(size);
    } else if (pat == "rand") {
        const std::uint32_t count = static_cast<std::uint32_t>(size / 16);
        for (std::uint32_t id = 0; id < kThreads; ++id)
            for (std::uint32_t k = 0; k < kRandReads; ++k) {
                const std::uint32_t e = hash32(id * kRandReads + k) & (count - 1);
                expected ^= data[e * 4] ^ data[e * 4 + 1] ^ data[e * 4 + 2] ^ data[e * 4 + 3];
            }
        push = {count, kThreads, kRandReads, 0};
        pipe = g.pipe_rand;
        groups = kThreads / 256;
        bytes_read = static_cast<double>(kThreads) * kRandReads * 16;
    } else { // chase: a random cycle over 64-byte lines (Sattolo), next index in word 0
        const std::uint64_t lines = size / 64;
        std::vector<std::uint32_t> order(lines);
        std::iota(order.begin(), order.end(), 0u);
        std::mt19937_64 rng(0x5eed + static_cast<unsigned>(repeat));
        for (std::uint64_t i = lines - 1; i > 0; --i) {
            std::uniform_int_distribution<std::uint64_t> d(0, i - 1);
            std::swap(order[i], order[d(rng)]);
        }
        for (std::uint64_t i = 0; i < lines; ++i)
            data[i * 16] = order[i] * 16; // line i -> line order[i]
        std::uint32_t idx = 0;
        for (std::uint32_t s = 0; s < kChaseSteps; ++s)
            idx = data[idx];
        expected = idx;
        push = {kChaseSteps, 0, 0, 0};
        pipe = g.pipe_chase;
        groups = 1;
        out_words = 1;
    }
    if (g_fault_k2)
        expected ^= 1u;
    Buffer src;
    json::Value info = json::Value::object();
    if (!make_source(g, placement, data, size, src, info)) {
        cell.set("valid", false).set("setup", std::move(info));
        return cell;
    }
    Buffer out =
        alloc_buffer(g, out_words * 4,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0,
                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    VkDescriptorSet set = make_set(g, src, out);
    std::vector<double> ns;
    bool verified = true;
    for (int i = 0; i < kWarmup + kIters; ++i) {
        std::memset(out.map, 0xee, out_words * 4);
        const double t = timed_dispatch(g, pipe, set, push, groups);
        std::uint32_t got = 0;
        const auto* w = static_cast<const std::uint32_t*>(out.map);
        for (std::uint64_t k = 0; k < out_words; ++k)
            got ^= w[k];
        if (got != expected)
            verified = false;
        if (i >= kWarmup)
            ns.push_back(t);
    }
    vkFreeDescriptorSets(g.device, g.dpool, 1, &set);
    free_buffer(g, out);
    free_buffer(g, src);
    cell.set("valid", verified).set("setup", std::move(info)).set("samples_ns", samples_json(ns));
    if (!verified) {
        cell.set("note", "K2 failed: GPU result differs from the CPU value; not summarized");
        return cell;
    }
    if (pat == "chase") {
        auto s = harness::stats::summarize(ns);
        auto j = summary_json(ns, 0);
        if (s)
            j.set("median_ns_per_load", s->median / kChaseSteps);
        cell.set("summary", std::move(j)).set("steps", kChaseSteps);
    } else {
        cell.set("summary", summary_json(ns, bytes_read)).set("bytes_read", bytes_read);
    }
    return cell;
}

json::Value nvidia_smi() {
    const std::vector<std::string> argv = {
        "nvidia-smi",
        "--query-gpu=name,driver_version,pstate,pcie.link.gen.current,pcie.link.width.current,"
        "clocks.sm,clocks.mem,temperature.gpu,power.draw",
        "--format=csv,noheader"};
    auto r = harness::process::run_capture(argv);
    if (!r)
        return json::Value::object().set("error", r.error().message);
    return json::Value::object().set("exit_code", r->exit_code).set("out", r->out);
}

json::Value pcie() {
    auto devs = harness::pcie::display_devices();
    auto a = json::Value::array();
    if (devs)
        for (const auto& bdf : *devs) {
            auto d = harness::pcie::read_device_link("/sys", bdf);
            if (d)
                a.push(harness::pcie::to_json(*d));
        }
    return a;
}

int run(std::span<char* const> args) {
    bool dry_run = false;
    bool quick = false;
    auto results_dir = harness::record::default_results_dir();
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string_view a = args[i];
        if (a == "--dry-run")
            dry_run = true;
        else if (a == "--fault-k2")
            g_fault_k2 = true;
        else if (a == "--quick")
            quick = true; // smallest sizes only (for the CTest smoke run)
        else if (a == "--results-dir" && i + 1 < args.size())
            results_dir = args[++i];
        else {
            std::fprintf(stderr,
                         "usage: memread-bench [--results-dir DIR] [--dry-run] [--quick]\n");
            return 2;
        }
    }
    harness::env::Recorder env(args);
    const auto smi_before = nvidia_smi();
    const auto pcie_before = pcie();
    Gpu g = init_gpu();

    // Synchronization floor: K1 empty dispatch (GPU) and the CPU round trip of an empty
    // submission (submit -> fence signalled -> wait returns).
    std::vector<double> k1, rtt;
    for (int i = 0; i < kWarmup + kIters; ++i) {
        const double t = timed_dispatch(g, g.pipe_empty, VK_NULL_HANDLE, Push{}, 1);
        check(vkResetCommandBuffer(g.cb, 0), "reset");
        auto bi = vk<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        check(vkBeginCommandBuffer(g.cb, &bi), "begin");
        check(vkEndCommandBuffer(g.cb), "end");
        auto si = vk<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        si.commandBufferCount = 1;
        si.pCommandBuffers = &g.cb;
        check(vkResetFences(g.device, 1, &g.fence), "reset fence");
        const auto c0 = harness::clock::monotonic_raw_ns();
        check(vkQueueSubmit(g.queue, 1, &si, g.fence), "submit");
        check(vkWaitForFences(g.device, 1, &g.fence, VK_TRUE, UINT64_MAX), "wait");
        const auto c1 = harness::clock::monotonic_raw_ns();
        if (i >= kWarmup) {
            k1.push_back(t);
            rtt.push_back(static_cast<double>(c1 - c0));
        }
    }
    auto sync = json::Value::object()
                    .set("k1_empty_dispatch_gpu", summary_json(k1, 0))
                    .set("k1_samples_ns", samples_json(k1))
                    .set("empty_submit_roundtrip_cpu", summary_json(rtt, 0))
                    .set("roundtrip_samples_ns", samples_json(rtt));

    const std::vector<std::uint64_t> seq_sizes =
        quick ? std::vector<std::uint64_t>{1ull << 20}
              : std::vector<std::uint64_t>{1ull << 20, 1ull << 24, 1ull << 26, 1ull << 28,
                                           1ull << 30};
    const std::uint64_t footprint = quick ? (1ull << 20) : (1ull << 28);
    const Placement placements[] = {Placement::kDevice, Placement::kHostVisible,
                                    Placement::kImportSingle, Placement::kImportViews};
    auto cells = json::Value::array();
    for (auto p : placements) {
        for (auto size : seq_sizes) {
            cells.push(run_cell(g, "seq", p, size, 0));
            std::fprintf(stderr, "memread-bench: seq %s %llu done\n", placement_name(p),
                         static_cast<unsigned long long>(size));
        }
        if (!quick)
            for (int r = 1; r <= 2; ++r) // run-to-run variation of the 256 MiB cell
                cells.push(run_cell(g, "seq", p, 1ull << 28, r));
        cells.push(run_cell(g, "rand", p, footprint, 0));
        cells.push(run_cell(g, "chase", p, footprint, 0));
        std::fprintf(stderr, "memread-bench: %s done\n", placement_name(p));
    }
    const auto pcie_after = pcie();
    const auto smi_after = nvidia_smi();

    const auto run_id =
        dry_run ? std::string("dry-run") : harness::record::make_run_id("memread-bench");
    const auto record = json::Value::object()
                            .set("schema", "phase0.e3b.v1")
                            .set("experiment", "E3b")
                            .set("tool", "memread-bench")
                            .set("run_id", run_id)
                            .set("quick", quick)
                            .set("fault_k2", g_fault_k2)
                            .set("source_sha256", MEMREAD_SOURCE_SHA256)
                            .set("device", g.name)
                            .set("timestamp_period_ns", g.ts_period)
                            .set("timestamp_valid_bits", g.ts_bits)
                            .set("min_imported_host_pointer_alignment", g.host_align)
                            .set("threads", kThreads)
                            .set("rand_reads_per_thread", kRandReads)
                            .set("nvidia_smi_before", smi_before)
                            .set("nvidia_smi_after", smi_after)
                            .set("pcie_before", pcie_before)
                            .set("pcie_after", pcie_after)
                            .set("synchronization", std::move(sync))
                            .set("cells", std::move(cells))
                            .set("env", env.finish());
    vkDeviceWaitIdle(g.device);
    if (dry_run) {
        auto out = json::serialize(record);
        if (!out)
            return 1;
        std::fwrite(out->data(), 1, out->size(), stdout);
        std::fputc('\n', stdout);
        return 0;
    }
    const auto written =
        harness::record::write(results_dir, run_id, "memread-bench", "E3b", record);
    if (!written) {
        std::fprintf(stderr, "memread-bench: %s\n", written.error().message.c_str());
        return 1;
    }
    std::puts(written->file.c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    return run(std::span<char* const>(argv, static_cast<std::size_t>(argc)));
}
