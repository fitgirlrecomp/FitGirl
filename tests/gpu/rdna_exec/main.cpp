// GPU execution test of the RDNA2 -> SPIR-V translator (libs/shader/src/rdna): an RDNA2 program
// is decoded, translated and dispatched on the GPU; the resulting buffer must equal, byte for
// byte, what the CPU reference interpreter (interp.cpp, written independently of the translator)
// produces from the same program and initial state.
//
//   rdna-exec PROGRAM [--wave64] [--image-kernel] [--fault]
//
// PROGRAM: RDNA2 text (.s, assembled by llvm-mc-19 into an object, .text extracted by
// llvm-objcopy-19; wave64 with -mattr=+wavefrontsize64), or raw code words (.bin: a program
// dumped from the title, outside the repository).
//
// Default mode: one 8 KiB buffer with a deterministic pattern, dwords 0-1 = buffer + 256;
// s[0:1] = buffer address, v0 = lane, EXEC = all lanes, one wave in one workgroup.
// --image-kernel: the title's compute ABI as decoded from its pipeline metadata (COMPUTE_PGM_RSRC2
// USER_SGPR = 5, TGID_X/Y/Z_EN, TIDIG_COMP_CNT = 1; 8x8 groups; wave64; table of T# at s4):
//   s4 = 32-bit address of a table of two T# (input, output image), s5/s6/s7 = workgroup id,
//   v0/v1 = local x/y; two linear 32x16 8_8_8_8_UNORM images; 4 x 2 workgroups. Besides the
//   interpreter comparison, out(x, y) must be (R, R, R, R) of in(x, y) (the kernels' shape).
// Requirements: subgroup size 32, buffer device addresses, 8-bit storage, subgroup ballot and
// shuffle in compute. --fault perturbs one byte of the reference: the comparison must fail.
// Exit: 0 equal, 1 different or failure, 77 skip (no tools, no GPU, unsuitable device).
#include <harness/process.hpp>

#include <volk.h>

#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "../../../libs/runtime/common/include/rt/va_table.hpp"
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

std::vector<uint32_t> read_words(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f)
        die(77, "program not found: " + path);
    std::vector<char> b((std::istreambuf_iterator<char>(f)), {});
    std::vector<uint32_t> w(b.size() / 4);
    std::memcpy(w.data(), b.data(), w.size() * 4);
    return w;
}

std::vector<uint32_t> assemble(const std::string& path, bool wave64) {
    namespace fs = std::filesystem;
    if (path.ends_with(".bin"))
        return read_words(path);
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
    auto w = read_words(stem + ".bin");
    fs::remove(stem + ".o");
    fs::remove(stem + ".bin");
    return w;
}

VkDeviceSize kBytes = 8192; // 1 MiB in --va mode
// --va layout (byte offsets): device pages P0, P1, P2 and the page table
constexpr uint32_t kP0 = 0, kP1 = 0x10000, kVaTable = 0x40000;
constexpr uint64_t kGuest = 0x300000000ull;
constexpr uint32_t kVaSpecId = 100;
// Image kernel layout (bytes from the buffer start).
constexpr uint32_t kTable = 512, kIn = 1024, kOut = 4096, kW = 32, kH = 16;
constexpr uint32_t kGroupsX = kW / 8, kGroupsY = kH / 8;

// T# of a linear 2D 8_8_8_8_UNORM image (AMD RDNA2 ISA guide, table 45), dst_sel RGBA.
void image_descriptor(uint32_t* d, uint64_t base, uint32_t width, uint32_t height) {
    std::memset(d, 0, 32);
    const uint64_t b = base >> 8;
    d[0] = static_cast<uint32_t>(b);
    d[1] = static_cast<uint32_t>((b >> 32) & 0xff) | (56u << 20) | (((width - 1) & 3) << 30);
    d[2] = ((width - 1) >> 2) | ((height - 1) << 14);
    d[3] = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (9u << 28); // dst_sel R G B A, linear, type 2D
}

// Two results that are not bit-equal but accepted: both NaN (payloads are unspecified) with
// nan_any, or float values within `ulp` units in the last place or `abs` absolute difference. A
// value that is infinite or NaN on one side only is never accepted.
bool float_close(uint32_t a, uint32_t b, bool nan_any, uint32_t ulp, double abs) {
    float x, y;
    std::memcpy(&x, &a, 4);
    std::memcpy(&y, &b, 4);
    if (x != x || y != y)
        return nan_any && x != x && y != y;
    if (std::isinf(x) || std::isinf(y))
        return false;
    if (abs > 0 && std::fabs(static_cast<double>(x) - y) <= abs)
        return true;
    if (ulp == 0 || (a >> 31) != (b >> 31))
        return false;
    const uint32_t d = a > b ? a - b : b - a;
    return d <= ulp;
}

} // namespace

int main(int argc, char** argv) {
    std::string path;
    bool fault = false, wave64 = false, image_kernel = false, va_mode = false, float_inputs = false,
         nan_any = false;
    uint32_t tolerance_ulp = 0;
    double tolerance_abs = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--fault")
            fault = true;
        else if (a == "--wave64")
            wave64 = true;
        else if (a == "--va")
            va_mode = true;
        else if (a == "--float-inputs")
            float_inputs = true;
        else if (a == "--nan-any")
            nan_any = true;
        else if (a == "--tolerance-ulp" && i + 1 < argc)
            tolerance_ulp = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (a == "--tolerance-abs" && i + 1 < argc)
            tolerance_abs = std::atof(argv[++i]);
        else if (a == "--image-kernel")
            image_kernel = wave64 = true;
        else
            path = a;
    }
    const auto words = assemble(path, wave64);
    auto program = shader::rdna::decode(words);
    if (!program)
        die(1, "decode failed: " + program.error().message);
    const unsigned lanes = wave64 ? 64 : 32;
    shader::rdna::ComputeOptions options;
    options.wave_size = lanes;
    if (image_kernel) {
        options.user_sgprs = 5;
        options.tgid_sgpr[0] = 5;
        options.tgid_sgpr[1] = 6;
        options.tgid_sgpr[2] = 7;
        options.local_size[0] = 8;
        options.local_size[1] = 8;
        options.local_id_vgprs = 2;
    } else if (va_mode) {
        options.user_sgprs = 6;
        options.local_size[0] = lanes;
        options.va_table_spec_id = kVaSpecId;
        kBytes = 1 << 20;
    } else {
        options.user_sgprs = 2;
        options.local_size[0] = lanes;
    }
    auto spirv = shader::rdna::translate_compute(*program, options);
    if (!spirv)
        die(1, "translation failed: " + spirv.error());
    std::printf("program %s: %zu instructions, SPIR-V %zu words\n", path.c_str(), program->size(),
                spirv->size());

    // Vulkan device: buffer device addresses, 8-bit storage, 64-bit integers.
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
    auto have12 =
        vk<VkPhysicalDeviceVulkan12Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    auto havef =
        vk<VkPhysicalDeviceFeatures2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &have12);
    vkGetPhysicalDeviceFeatures2(phys, &havef);
    if (!have12.bufferDeviceAddress || !have12.storageBuffer8BitAccess || !have12.shaderInt8 ||
        !havef.features.shaderInt64)
        die(77, "needs bufferDeviceAddress, 8-bit storage, shaderInt8 and shaderInt64");
    std::printf("device %s, subgroup size %u, wave %u\n", p2.properties.deviceName,
                sub.subgroupSize, lanes);
    VkPhysicalDeviceMemoryProperties mem{};
    vkGetPhysicalDeviceMemoryProperties(phys, &mem);
    auto f12 =
        vk<VkPhysicalDeviceVulkan12Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    f12.bufferDeviceAddress = VK_TRUE;
    f12.storageBuffer8BitAccess = VK_TRUE;
    f12.shaderInt8 = VK_TRUE;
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
    rt::VaTable va_table;
    std::vector<uint32_t> va_init;
    for (size_t i = 0; i < init.size(); ++i)
        init[i] = static_cast<uint32_t>(i * 2654435761u) ^ 0x5a5a5a5au;
    std::vector<uint32_t> push;
    if (image_kernel) {
        if (((address + kTable) >> 32) != 0 || (address & 0xff) != 0)
            die(77, "the table must lie below 4 GiB and the buffer be 256-byte aligned (s4 is 32 "
                    "bits)");
        image_descriptor(&init[kTable / 4], address + kIn, kW, kH);
        image_descriptor(&init[kTable / 4 + 8], address + kOut, kW, kH);
        push = {0, 0, 0, 0, static_cast<uint32_t>(address + kTable)};
    } else if (va_mode) {
        // Pages of the device buffer; the table maps guest pages 0, 1, 2 to P1, P0, P1.
        for (size_t i = 0; i < 3 * 0x10000 / 4; ++i)
            init[i] = static_cast<uint32_t>(i * 2654435761u + 77u);
        va_table.init(reinterpret_cast<uint8_t*>(init.data()) + kVaTable, address + kVaTable, 2);
        if (!va_table.map(kGuest, 0x10000, address + kP1) ||
            !va_table.map(kGuest + 0x10000, 0x10000, address + kP0) ||
            !va_table.map(kGuest + 0x20000, 0x10000, address + kP1))
            die(1, "VaTable::map failed");
        va_init = init;
        const uint64_t invalid = 1ull << 48, unmapped = 0x500000000ull;
        push = {static_cast<uint32_t>(kGuest), static_cast<uint32_t>(kGuest >> 32),
                static_cast<uint32_t>(invalid), static_cast<uint32_t>(invalid >> 32),
                static_cast<uint32_t>(unmapped), static_cast<uint32_t>(unmapped >> 32)};
    } else {
        const uint64_t data = address + 256;
        init[0] = static_cast<uint32_t>(data);
        init[1] = static_cast<uint32_t>(data >> 32);
        for (size_t i = 64; i < 96; ++i) // the loads program's input: small integers
            init[i] = static_cast<uint32_t>(2 * (i - 64));
        if (float_inputs) {
            // dwords 64..95 (a) and 96..127 (b): special values first, then deterministic values in
            // [-8, 8) with fractions; no lane has both operands zero, none is denormal.
            const float a[12] = {0.0f, -0.0f, INFINITY, -INFINITY, NAN, 1.0f, -1.0f, 2.5f, 1e-3f, 100.0f, 3.0f, -7.25f};
            const float b[12] = {1.0f, 2.0f, -3.0f, INFINITY, 0.5f, NAN, -1.0f, -0.0f, 0.75f, -100.0f, 3.0f, 0.0f};
            uint32_t seed = 2463534242u;
            for (unsigned k = 0; k < 64; ++k) {
                float v;
                if (k % 32 < 12) {
                    v = k < 32 ? a[k] : b[k - 32];
                } else {
                    seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
                    v = static_cast<float>(static_cast<int32_t>(seed % 2048) - 1024) / 128.0f + 1.0f / 3.0f;
                }
                std::memcpy(&init[64 + k], &v, 4);
            }
        }
        push = {static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32)};
    }
    std::memcpy(map, init.data(), kBytes);

    // Pipeline: push constants = the user SGPRs.
    auto smci = vk<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    smci.codeSize = spirv->size() * 4;
    smci.pCode = spirv->data();
    VkShaderModule module{};
    check(vkCreateShaderModule(device, &smci, nullptr, &module), "vkCreateShaderModule");
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0,
                              static_cast<uint32_t>(push.size() * 4)};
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
    const uint64_t table_address = address + kVaTable;
    VkSpecializationMapEntry spec_entry{kVaSpecId, 0, 8};
    VkSpecializationInfo spec_info{1, &spec_entry, 8, &table_address};
    if (va_mode)
        cpci.stage.pSpecializationInfo = &spec_info;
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
    vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, range.size, push.data());
    const uint32_t gx = image_kernel ? kGroupsX : 1, gy = image_kernel ? kGroupsY : 1;
    vkCmdDispatch(cb, gx, gy, 1);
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
    if (va_mode) // the table is part of the init; compare mapped memory only (below)
        va_init.resize(kBytes / 4);

    // Reference: the interpreter, one wave per workgroup (image kernel: 64 threads = one wave64).
    std::vector<uint32_t> cpu = init;
    shader::rdna::Memory cpu_mem{
        [&](uint64_t a, void* out, uint32_t b) {
            if (va_mode) { // guest address: the CPU page table; unmapped reads give zeros
                const uint64_t dev = va_table.translate(a);
                if (dev == 0) {
                    std::memset(out, 0, b);
                    return true;
                }
                a = dev;
            }
            if (a < address || a + b > address + kBytes)
                return false;
            std::memcpy(out, reinterpret_cast<uint8_t*>(cpu.data()) + (a - address), b);
            return true;
        },
        [&](uint64_t a, const void* in, uint32_t b) {
            if (va_mode) { // unmapped stores go to the dummy page on the GPU: nothing is mapped
                const uint64_t dev = va_table.translate(a);
                if (dev == 0)
                    return true;
                a = dev;
            }
            if (a < address || a + b > address + kBytes)
                return false;
            std::memcpy(reinterpret_cast<uint8_t*>(cpu.data()) + (a - address), in, b);
            return true;
        },
        {},
        {}};
    for (uint32_t y = 0; y < gy; ++y)
        for (uint32_t x = 0; x < gx; ++x) {
            shader::rdna::Wave w;
            w.lanes = lanes;
            for (size_t i = 0; i < push.size(); ++i)
                w.s[i] = push[i];
            w.s[shader::rdna::op::kExecLo] = 0xffffffffu;
            if (wave64)
                w.s[shader::rdna::op::kExecHi] = 0xffffffffu;
            for (unsigned l = 0; l < lanes; ++l)
                w.v[0][l] = l;
            if (image_kernel) {
                w.s[5] = x;
                w.s[6] = y;
                w.s[7] = 0;
                for (unsigned l = 0; l < lanes; ++l) {
                    w.v[0][l] = l % 8;
                    w.v[1][l] = l / 8;
                }
            }
            auto r = shader::rdna::run(*program, w, cpu_mem);
            if (!r)
                die(1, "interpreter: " + r.error().message);
        }
    if (fault && (tolerance_ulp != 0 || tolerance_abs != 0 || nan_any)) // outside any tolerance
        cpu[40] ^= 0x40000000u;
    else if (fault)
        cpu[image_kernel ? kOut / 4 + 5 : va_mode ? (kP0 + 0x400) / 4 + 3 : 40] ^= 1u;

    size_t differ = 0;
    for (size_t i = 0; i < gpu.size(); ++i)
        if (gpu[i] != cpu[i] && !(va_mode && i * 4 >= kVaTable) &&
            !float_close(gpu[i], cpu[i], nan_any, tolerance_ulp, tolerance_abs)) { // (table + dummy page excluded)
            if (differ++ < 8)
                std::printf("dword %zu: GPU 0x%08x, interpreter 0x%08x\n", i, gpu[i], cpu[i]);
        }
    bool closed_form = true;
    if (image_kernel) // out(x, y) = (R, R, R, R) of in(x, y)
        for (uint32_t i = 0; i < kW * kH; ++i) {
            const uint32_t r = init[kIn / 4 + i] & 0xff;
            closed_form &= gpu[kOut / 4 + i] == r * 0x01010101u;
        }
    if (va_mode) {
        // Independent closed form (guest page 0 = P1, guest page 1 = P0, guest page 2 = P1):
        // the table region and the unmapped / invalid stores must leave everything else alone.
        std::vector<uint32_t> expect = va_init;
        const uint32_t boundary_last = va_init[(kP1 + 0xfffc) / 4], boundary_first = va_init[kP0 / 4];
        for (uint32_t l = 0; l < 32; ++l) {
            expect[(kP1) / 4 + l] = 0xa5a50000u | l; // store through the alias page
            expect[(kP0 + 0x400) / 4 + l] = boundary_last;
            expect[(kP0 + 0x480) / 4 + l] = boundary_first;
            expect[(kP0 + 0x500) / 4 + l] = 0; // invalid address
            expect[(kP0 + 0x580) / 4 + l] = 0; // unmapped address
            expect[(kP0 + 0x600) / 4 + l] = 0xa5a50000u | l; // alias read back
        }
        size_t bad = 0;
        for (size_t i = 0; i < gpu.size(); ++i)
            if (i * 4 < kVaTable && gpu[i] != expect[i] && bad++ < 8)
                std::printf("closed form dword %zu: GPU 0x%08x, expected 0x%08x\n", i, gpu[i], expect[i]);
        // The stores to the invalid and the unmapped address must have landed in the dummy page.
        const uint64_t dummy_off = va_table.dummy_device() - address;
        for (uint32_t l = 0; l < 32; ++l)
            if (gpu[dummy_off / 4 + l] != (0xa5a50000u | l)) {
                std::printf("dummy page dword %u is 0x%08x\n", l, gpu[dummy_off / 4 + l]);
                ++bad;
            }
        closed_form = bad == 0;
    }
    const bool modified = gpu != init;
    std::printf(
        "GPU wrote the buffer: %s; dwords differing from the interpreter: %zu; closed form: %s; "
        "validation messages: %u\n",
        modified ? "yes" : "NO", differ, (image_kernel || va_mode) ? (closed_form ? "yes" : "NO") : "n/a",
        g_messages);
    const bool pass = differ == 0 && modified && closed_form && g_messages == 0;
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
