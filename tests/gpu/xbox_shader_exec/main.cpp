// T4 execution test of translated console shaders (ADR-0004): independent correctness check of
// the dxil-spirv Xbox-intrinsic lowering on real shaders whose correct output is known.
//
// Shader: PrefixSum<2N> from the package's XboxBvhBuilder.dll (dumped by the boot, outside the
// repository). Behaviour read from its DXIL/SPIR-V: workgroup of N threads; thread i of group g
// loads the pair u0[2(gN+i)], u0[2(gN+i)+1], scans the pair sums across the group with
// xbox.LaneSwizzle (broadcasts of a group prefix scan) and xbox.V_CNDMASK_B32 (constant lane
// masks select which lanes add), and writes back, in place, the exclusive prefix sum of its block
// of 2N elements. With CBV.x bit 0 set, the last thread writes the block total to u1[g].
//
// Checks:
//   1. GPU output == CPU exclusive prefix sum per block, and u1 == block totals.
//   2. Control: the same scan simulated on the CPU with the V_CNDMASK value pair reversed
//      ({S1, S0} instead of {S0, S1}) gives a different result, so check 1 can tell the two
//      readings of the ASSUMED operand order apart.
//   3. Validation layer active and silent (debug-utils messenger counts warnings and errors).
// --fault compares against that reversed simulation instead: the test must fail.
// Exit: 0 pass, 1 fail, 77 skip (no GPU, shader missing).
#include <shader/translate.hpp>

#include <volk.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

namespace {

[[noreturn]] void die(int code, const std::string& what) {
    std::fprintf(stderr, "xbox-shader-exec: %s\n", what.c_str());
    std::exit(code);
}
void check(VkResult r, const char* what) {
    if (r != VK_SUCCESS)
        die(1, std::string(what) + " failed: VkResult " + std::to_string(r));
}
template <typename T>
T vk(VkStructureType type, void* next = nullptr) {
    T s{};
    s.sType = type;
    s.pNext = next;
    return s;
}

uint32_t g_messages = 0;
VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT,
                                          VkDebugUtilsMessageTypeFlagsEXT,
                                          const VkDebugUtilsMessengerCallbackDataEXT* d, void*) {
    ++g_messages;
    std::printf("validation: %s\n", d->pMessage ? d->pMessage : "");
    return VK_FALSE;
}

// CPU simulation of the shader's group scan, lane by lane, as the SPIR-V does it: for step
// k = 1, 2, 4, 8, 16 (and 32 for 64-thread groups) every lane reads the value of the lane
// ((lane & ~(2k-1)) | (k-1)) of its 32-lane group and adds it when its V_CNDMASK selects 1.
// `reversed` takes the value pair in the other order. Lanes >= 32 only see their own 32-lane
// group, like the swizzle; the cross-group step of 64-thread groups is not modelled here.
std::vector<uint32_t> simulate_group(const std::vector<uint32_t>& sums, bool reversed) {
    std::vector<uint32_t> v = sums;
    const size_t n = v.size();
    for (uint32_t k = 1; k < 32 && k < n; k <<= 1) {
        std::vector<uint32_t> next = v;
        for (size_t lane = 0; lane < n; ++lane) {
            const size_t base = lane & ~size_t{31};
            const size_t src = base | ((lane & 31 & ~(2 * k - 1)) | (k - 1));
            const bool upper = ((lane & 31) & k) != 0; // mask bit for this lane at this step
            const bool add = reversed ? !upper : upper;
            if (add)
                next[lane] = v[lane] + v[src];
        }
        v = next;
    }
    return v;
}

struct Expected {
    std::vector<uint32_t> out, totals;
};

Expected reference(const std::vector<uint32_t>& in, uint32_t threads, uint32_t groups, bool reversed) {
    Expected e{std::vector<uint32_t>(in.size()), std::vector<uint32_t>(groups)};
    for (uint32_t g = 0; g < groups; ++g) {
        std::vector<uint32_t> sums(threads);
        for (uint32_t i = 0; i < threads; ++i)
            sums[i] = in[2 * (g * threads + i)] + in[2 * (g * threads + i) + 1];
        const std::vector<uint32_t> inclusive = simulate_group(sums, reversed);
        for (uint32_t i = 0; i < threads; ++i) {
            const size_t at = 2 * (g * threads + i);
            const uint32_t excl = inclusive[i] - sums[i];
            e.out[at] = excl;
            e.out[at + 1] = excl + in[at];
        }
        e.totals[g] = inclusive[threads - 1];
    }
    return e;
}

std::vector<uint32_t> plain_exclusive(const std::vector<uint32_t>& in, uint32_t block) {
    std::vector<uint32_t> out(in.size());
    for (size_t b = 0; b < in.size(); b += block) {
        uint32_t acc = 0;
        for (size_t i = b; i < b + block; ++i) {
            out[i] = acc;
            acc += in[i];
        }
    }
    return out;
}

struct Buffer {
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    void* map = nullptr;
};

} // namespace

int main(int argc, char** argv) {
    std::string path;
    uint32_t threads = 32, groups = 64;
    bool fault = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--threads" && i + 1 < argc)
            threads = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (a == "--groups" && i + 1 < argc)
            groups = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (a == "--fault")
            fault = true;
        else
            path = a;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in)
        die(77, "shader blob not found: " + path);
    std::vector<char> raw((std::istreambuf_iterator<char>(in)), {});
    auto spirv = shader::translate(std::as_bytes(std::span(raw)), shader::Options{});
    if (!spirv)
        die(1, "translation failed: " + spirv.error().message);

    // Inputs and references.
    const uint32_t elements = 2 * threads * groups;
    std::vector<uint32_t> input(elements);
    std::mt19937 rng(12345);
    for (auto& x : input)
        x = rng() & 0xffff;
    // Ground truth: the exclusive prefix sum of each block and the block totals, computed directly.
    Expected good{plain_exclusive(input, 2 * threads), std::vector<uint32_t>(groups)};
    for (uint32_t g = 0; g < groups; ++g)
        for (uint32_t i = 0; i < 2 * threads; ++i)
            good.totals[g] += input[g * 2 * threads + i];
    const Expected reversed = reference(input, threads, groups, true);
    // Cross-check of the reading of the shader (32-thread groups: the simulation is complete).
    const bool reference_is_scan = threads != 32 || reference(input, threads, groups, false).out == good.out;
    const bool control_differs = reversed.out != good.out;
    std::printf("simulated shader (32-lane steps) equals the exclusive scan: %s\n",
                threads != 32 ? "not checked (64-thread groups)" : reference_is_scan ? "yes" : "NO");
    std::printf("control (reversed V_CNDMASK pair) differs from the reference: %s\n",
                control_differs ? "yes" : "NO");

    // Vulkan.
    if (volkInitialize() != VK_SUCCESS)
        die(77, "no Vulkan loader");
    auto app = vk<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
    app.apiVersion = VK_API_VERSION_1_3;
    const char* inst_ext[] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
    auto ici = vk<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 1;
    ici.ppEnabledExtensionNames = inst_ext;
    VkInstance instance{};
    check(vkCreateInstance(&ici, nullptr, &instance), "vkCreateInstance");
    volkLoadInstance(instance);
    auto mci = vk<VkDebugUtilsMessengerCreateInfoEXT>(VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT);
    mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
    mci.pfnUserCallback = &on_message;
    VkDebugUtilsMessengerEXT messenger{};
    check(vkCreateDebugUtilsMessengerEXT(instance, &mci, nullptr, &messenger), "messenger");
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance, &n, nullptr);
    std::vector<VkPhysicalDevice> pds(n);
    vkEnumeratePhysicalDevices(instance, &n, pds.data());
    VkPhysicalDevice phys{};
    for (auto pd : pds) {
        VkPhysicalDeviceProperties p{};
        vkGetPhysicalDeviceProperties(pd, &p);
        if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
            phys = pd;
    }
    if (phys == VK_NULL_HANDLE)
        die(77, "no discrete GPU");
    auto sub = vk<VkPhysicalDeviceSubgroupProperties>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES);
    auto p2 = vk<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &sub);
    vkGetPhysicalDeviceProperties2(phys, &p2);
    std::printf("device %s subgroup %u threads %u groups %u\n", p2.properties.deviceName, sub.subgroupSize,
                threads, groups);
    VkPhysicalDeviceMemoryProperties mem{};
    vkGetPhysicalDeviceMemoryProperties(phys, &mem);

    auto f12 = vk<VkPhysicalDeviceVulkan12Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    f12.vulkanMemoryModel = VK_TRUE;
    f12.vulkanMemoryModelDeviceScope = VK_TRUE;
    const float prio = 1.0f;
    auto qci = vk<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
    qci.queueFamilyIndex = 0;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    auto dci = vk<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f12);
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    VkDevice device{};
    check(vkCreateDevice(phys, &dci, nullptr, &device), "vkCreateDevice");
    volkLoadDevice(device);
    VkQueue queue{};
    vkGetDeviceQueue(device, 0, 0, &queue);

    auto make = [&](VkDeviceSize size, VkBufferUsageFlags usage) {
        Buffer b;
        auto bci = vk<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        bci.size = size;
        bci.usage = usage;
        check(vkCreateBuffer(device, &bci, nullptr, &b.buffer), "vkCreateBuffer");
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, b.buffer, &req);
        auto mai = vk<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        mai.allocationSize = req.size;
        const auto want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (uint32_t i = 0; i < mem.memoryTypeCount; ++i)
            if ((req.memoryTypeBits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & want) == want) {
                mai.memoryTypeIndex = i;
                break;
            }
        check(vkAllocateMemory(device, &mai, nullptr, &b.memory), "vkAllocateMemory");
        check(vkBindBufferMemory(device, b.buffer, b.memory, 0), "vkBindBufferMemory");
        check(vkMapMemory(device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.map), "vkMapMemory");
        return b;
    };
    Buffer u0 = make(elements * 4ull, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    Buffer u1 = make(groups * 4ull, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    Buffer cbv = make(16, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    std::memcpy(u0.map, input.data(), elements * 4ull);
    std::memset(u1.map, 0xAB, groups * 4ull);
    const uint32_t constants[4] = {1, 0, 0, 0}; // bit 0: write the block totals to u1
    std::memcpy(cbv.map, constants, sizeof constants);

    VkDescriptorSetLayoutBinding b[3]{};
    const uint32_t numbers[3] = {0, 64, 65};
    for (int i = 0; i < 3; ++i) {
        b[i].binding = numbers[i];
        b[i].descriptorType = i == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    auto dslci = vk<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    dslci.bindingCount = 3;
    dslci.pBindings = b;
    VkDescriptorSetLayout dsl{};
    check(vkCreateDescriptorSetLayout(device, &dslci, nullptr, &dsl), "dsl");
    auto plci = vk<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &dsl;
    VkPipelineLayout layout{};
    check(vkCreatePipelineLayout(device, &plci, nullptr, &layout), "pipeline layout");
    auto smci = vk<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    smci.codeSize = spirv->words.size() * 4;
    smci.pCode = spirv->words.data();
    VkShaderModule module{};
    check(vkCreateShaderModule(device, &smci, nullptr, &module), "shader module");
    auto cpci = vk<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
    cpci.stage = vk<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = module;
    cpci.stage.pName = spirv->entry_point.c_str();
    cpci.layout = layout;
    VkPipeline pipeline{};
    check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpci, nullptr, &pipeline), "pipeline");

    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}};
    auto dpci = vk<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    dpci.maxSets = 1;
    dpci.poolSizeCount = 2;
    dpci.pPoolSizes = ps;
    VkDescriptorPool pool{};
    check(vkCreateDescriptorPool(device, &dpci, nullptr, &pool), "descriptor pool");
    auto dsai = vk<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    dsai.descriptorPool = pool;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &dsl;
    VkDescriptorSet set{};
    check(vkAllocateDescriptorSets(device, &dsai, &set), "descriptor set");
    VkDescriptorBufferInfo infos[3] = {{cbv.buffer, 0, VK_WHOLE_SIZE}, {u0.buffer, 0, VK_WHOLE_SIZE},
                                       {u1.buffer, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet w[3]{};
    for (int i = 0; i < 3; ++i) {
        w[i] = vk<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        w[i].dstSet = set;
        w[i].dstBinding = numbers[i];
        w[i].descriptorCount = 1;
        w[i].descriptorType = b[i].descriptorType;
        w[i].pBufferInfo = &infos[i];
    }
    vkUpdateDescriptorSets(device, 3, w, 0, nullptr);

    auto pci = vk<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    VkCommandPool cmd_pool{};
    check(vkCreateCommandPool(device, &pci, nullptr, &cmd_pool), "command pool");
    auto cai = vk<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    cai.commandPool = cmd_pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer cb{};
    check(vkAllocateCommandBuffers(device, &cai, &cb), "command buffer");
    auto bi = vk<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    check(vkBeginCommandBuffer(cb, &bi), "begin");
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
    vkCmdDispatch(cb, groups, 1, 1);
    auto mb = vk<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0,
                         nullptr, 0, nullptr);
    check(vkEndCommandBuffer(cb), "end");
    auto si = vk<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    check(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE), "submit");
    check(vkQueueWaitIdle(queue), "wait");

    std::vector<uint32_t> out(elements), totals(groups);
    std::memcpy(out.data(), u0.map, elements * 4ull);
    std::memcpy(totals.data(), u1.map, groups * 4ull);
    const Expected& want = fault ? reversed : good;
    size_t bad_out = 0, bad_totals = 0, first_bad = SIZE_MAX;
    for (size_t i = 0; i < out.size(); ++i)
        if (out[i] != want.out[i]) {
            ++bad_out;
            if (first_bad == SIZE_MAX)
                first_bad = i;
        }
    for (size_t g = 0; g < totals.size(); ++g)
        bad_totals += totals[g] != want.totals[g];
    std::printf("compared against %s: %zu/%u elements and %zu/%u totals differ\n",
                fault ? "the reversed control (fault)" : "the reference", bad_out, elements, bad_totals,
                groups);
    if (first_bad != SIZE_MAX)
        std::printf("first difference at %zu (block %zu): got %u want %u\n", first_bad,
                    first_bad / (2 * threads), out[first_bad], want.out[first_bad]);
    std::printf("validation_messages %u\n", g_messages);
    vkDeviceWaitIdle(device);
    const bool ok = bad_out == 0 && bad_totals == 0 && reference_is_scan && control_differs && g_messages == 0;
    std::printf("result %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
