// GPU execution test of the RDNA2 -> SPIR-V translator (libs/shader/src/rdna): an RDNA2 program
// (text, assembled by llvm-mc-19 into an object, .text extracted by llvm-objcopy-19) is decoded,
// translated and dispatched on the GPU; the resulting buffer must equal, byte for byte, what the
// CPU reference interpreter (interp.cpp, written independently of the translator) produces from
// the same program and initial state.
//
//   rdna-exec PROGRAM.s [--groups N] [--fault]
//
// Initial state: one buffer of 4 KiB with a deterministic pattern, except dwords 0-1 = the
// address of buffer + 256; s[0:1] = the buffer address (push constants), v0 = local invocation
// index, EXEC = all lanes; one wave per workgroup (32 invocations); with --groups N > 1 every
// workgroup runs the same program (the programs write fixed addresses: N = 1 by default).
// Requirements: subgroup size 32, Vulkan 1.2 buffer device addresses, subgroup ballot and
// shuffle in compute. --fault perturbs one byte of the reference: the comparison must fail.
// Exit: 0 equal, 1 different or failure, 77 skip (no tools, no GPU, subgroup size not 32).
#include <harness/process.hpp>

#include <volk.h>

#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "../../../libs/shader/src/rdna/interp.hpp"
#include "../../../libs/shader/src/rdna/translate.hpp"

namespace {

[[noreturn]] void die(int code, const std::string& what) {
    std::fprintf(stderr, "rdna-exec: %s\n", what.c_str());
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

std::vector<uint32_t> assemble(const std::string& path, bool wave64) {
    namespace fs = std::filesystem;
    const std::string stem =
        (fs::temp_directory_path() / ("rdna-exec-" + std::to_string(::getpid()))).string();
    std::vector<std::string> as{
        "llvm-mc-19", "-arch=amdgcn", "-mcpu=gfx1030", "-filetype=obj", "-o", stem + ".o", path};
    if (wave64)
        as.push_back("-mattr=+wavefrontsize64");
    auto r = harness::process::run_capture(as, std::chrono::seconds(60));
    if (!r)
        die(77, "llvm-mc-19 not available");
    if (r->exit_code != 0)
        die(1, "llvm-mc failed on " + path);
    const std::vector<std::string> cp{"llvm-objcopy-19",      "-O",        "binary",
                                      "--only-section=.text", stem + ".o", stem + ".bin"};
    auto c = harness::process::run_capture(cp, std::chrono::seconds(60));
    if (!c || c->exit_code != 0)
        die(77, "llvm-objcopy-19 failed");
    std::ifstream f(stem + ".bin", std::ios::binary);
    std::vector<char> b((std::istreambuf_iterator<char>(f)), {});
    fs::remove(stem + ".o");
    fs::remove(stem + ".bin");
    std::vector<uint32_t> w(b.size() / 4);
    std::memcpy(w.data(), b.data(), w.size() * 4);
    return w;
}

constexpr VkDeviceSize kBytes = 4096;

} // namespace

int main(int argc, char** argv) {
    std::string path;
    uint32_t groups = 1;
    bool fault = false, wave64 = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--groups" && i + 1 < argc)
            groups = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (a == "--fault")
            fault = true;
        else if (a == "--wave64")
            wave64 = true;
        else
            path = a;
    }
    const auto words = assemble(path, wave64);
    auto program = shader::rdna::decode(words);
    if (!program)
        die(1, "decode failed: " + program.error().message);
    shader::rdna::ComputeOptions options;
    options.user_sgprs = 2;
    const unsigned lanes = wave64 ? 64 : 32;
    options.wave_size = lanes;
    options.local_size[0] = lanes; // one wave per workgroup
    auto spirv = shader::rdna::translate_compute(*program, options);
    if (!spirv)
        die(1, "translation failed: " + spirv.error());
    std::printf("program %s: %zu instructions, SPIR-V %zu words\n", path.c_str(), program->size(),
                spirv->size());

    // Vulkan device with buffer device addresses.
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
    auto mci = vk<VkDebugUtilsMessengerCreateInfoEXT>(
        VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT);
    mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                      VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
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
    auto sub = vk<VkPhysicalDeviceSubgroupProperties>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES);
    auto p2 = vk<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &sub);
    vkGetPhysicalDeviceProperties2(phys, &p2);
    const VkSubgroupFeatureFlags need =
        VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT;
    if (sub.subgroupSize != 32 || (sub.supportedOperations & need) != need ||
        !(sub.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT))
        die(77, "needs subgroup size 32 with ballot and shuffle in compute");
    std::printf("device %s, subgroup size %u\n", p2.properties.deviceName, sub.subgroupSize);
    VkPhysicalDeviceMemoryProperties mem{};
    vkGetPhysicalDeviceMemoryProperties(phys, &mem);
    auto f12 =
        vk<VkPhysicalDeviceVulkan12Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    f12.bufferDeviceAddress = VK_TRUE;
    auto f2 = vk<VkPhysicalDeviceFeatures2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12);
    f2.features.shaderInt64 = VK_TRUE;
    const float prio = 1.0f;
    auto qci = vk<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
    qci.queueFamilyIndex = 0;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    auto dci = vk<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2);
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    VkDevice device{};
    check(vkCreateDevice(phys, &dci, nullptr, &device), "vkCreateDevice");
    volkLoadDevice(device);
    VkQueue queue{};
    vkGetDeviceQueue(device, 0, 0, &queue);

    // The buffer, host-visible and coherent, with a device address.
    auto bci = vk<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    bci.size = kBytes;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    VkBuffer buffer{};
    check(vkCreateBuffer(device, &bci, nullptr, &buffer), "vkCreateBuffer");
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device, buffer, &req);
    auto flags = vk<VkMemoryAllocateFlagsInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO);
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    auto mai = vk<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &flags);
    mai.allocationSize = req.size;
    const auto want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    mai.memoryTypeIndex = ~0u;
    for (uint32_t i = 0; i < mem.memoryTypeCount && mai.memoryTypeIndex == ~0u; ++i)
        if ((req.memoryTypeBits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & want) == want)
            mai.memoryTypeIndex = i;
    VkDeviceMemory memory{};
    check(vkAllocateMemory(device, &mai, nullptr, &memory), "vkAllocateMemory");
    check(vkBindBufferMemory(device, buffer, memory, 0), "vkBindBufferMemory");
    void* map = nullptr;
    check(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &map), "vkMapMemory");
    auto bai = vk<VkBufferDeviceAddressInfo>(VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO);
    bai.buffer = buffer;
    const uint64_t address = vkGetBufferDeviceAddress(device, &bai);

    // Initial contents, shared by the GPU and the interpreter.
    std::vector<uint32_t> init(kBytes / 4);
    for (size_t i = 0; i < init.size(); ++i)
        init[i] = static_cast<uint32_t>(i * 2654435761u) ^ 0x5a5a5a5au;
    const uint64_t data = address + 256;
    init[0] = static_cast<uint32_t>(data);
    init[1] = static_cast<uint32_t>(data >> 32);
    for (size_t i = 64; i < 96; ++i) // the loads program's input: small integers
        init[i] = static_cast<uint32_t>(2 * (i - 64));
    std::memcpy(map, init.data(), kBytes);

    // Pipeline: push constants s0, s1.
    auto smci = vk<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    smci.codeSize = spirv->size() * 4;
    smci.pCode = spirv->data();
    VkShaderModule module{};
    check(vkCreateShaderModule(device, &smci, nullptr, &module), "vkCreateShaderModule");
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 8};
    auto plci = vk<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &range;
    VkPipelineLayout layout{};
    check(vkCreatePipelineLayout(device, &plci, nullptr, &layout), "vkCreatePipelineLayout");
    auto cpci = vk<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
    cpci.stage =
        vk<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = module;
    cpci.stage.pName = "main";
    cpci.layout = layout;
    VkPipeline pipeline{};
    check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpci, nullptr, &pipeline),
          "vkCreateComputePipelines");

    auto cpi = vk<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    VkCommandPool pool{};
    check(vkCreateCommandPool(device, &cpi, nullptr, &pool), "vkCreateCommandPool");
    auto cbai = vk<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    cbai.commandPool = pool;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cb{};
    check(vkAllocateCommandBuffers(device, &cbai, &cb), "vkAllocateCommandBuffers");
    auto cbbi = vk<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    check(vkBeginCommandBuffer(cb, &cbbi), "vkBeginCommandBuffer");
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    const uint32_t pc[2] = {static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32)};
    vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, pc);
    vkCmdDispatch(cb, groups, 1, 1);
    auto mb = vk<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &mb, 0, nullptr, 0, nullptr);
    check(vkEndCommandBuffer(cb), "vkEndCommandBuffer");
    auto si = vk<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    check(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE), "vkQueueSubmit");
    check(vkQueueWaitIdle(queue), "vkQueueWaitIdle");
    std::vector<uint32_t> gpu(kBytes / 4);
    std::memcpy(gpu.data(), map, kBytes);

    // Reference: the interpreter, one wave per workgroup, on the same initial memory.
    std::vector<uint32_t> cpu = init;
    shader::rdna::Memory cpu_mem{
        [&](uint64_t a, void* out, uint32_t b) {
            if (a < address || a + b > address + kBytes)
                return false;
            std::memcpy(out, reinterpret_cast<uint8_t*>(cpu.data()) + (a - address), b);
            return true;
        },
        [&](uint64_t a, const void* in, uint32_t b) {
            if (a < address || a + b > address + kBytes)
                return false;
            std::memcpy(reinterpret_cast<uint8_t*>(cpu.data()) + (a - address), in, b);
            return true;
        }};
    for (uint32_t g = 0; g < groups; ++g) {
        shader::rdna::Wave w;
        w.lanes = lanes;
        w.s[0] = pc[0];
        w.s[1] = pc[1];
        w.s[shader::rdna::op::kExecLo] = 0xffffffffu;
        if (wave64)
            w.s[shader::rdna::op::kExecHi] = 0xffffffffu;
        for (unsigned l = 0; l < lanes; ++l)
            w.v[0][l] = l;
        auto r = shader::rdna::run(*program, w, cpu_mem);
        if (!r)
            die(1, "interpreter: " + r.error().message);
    }
    if (fault)
        cpu[40] ^= 1u;

    size_t differ = 0;
    for (size_t i = 0; i < gpu.size(); ++i)
        if (gpu[i] != cpu[i]) {
            if (differ++ < 8)
                std::printf("dword %zu: GPU 0x%08x, interpreter 0x%08x\n", i, gpu[i], cpu[i]);
        }
    const bool modified = gpu != init;
    std::printf("GPU wrote the buffer: %s; dwords differing from the interpreter: %zu; validation "
                "messages: %u\n",
                modified ? "yes" : "NO", differ, g_messages);
    const bool pass = differ == 0 && modified && g_messages == 0;
    std::printf("result %s\n", pass ? "PASS" : "FAIL");
    vkDestroyPipeline(device, pipeline, nullptr);
    vkDestroyPipelineLayout(device, layout, nullptr);
    vkDestroyShaderModule(device, module, nullptr);
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyBuffer(device, buffer, nullptr);
    vkFreeMemory(device, memory, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroyDebugUtilsMessengerEXT(instance, messenger, nullptr);
    vkDestroyInstance(instance, nullptr);
    return pass ? 0 : 1;
}
