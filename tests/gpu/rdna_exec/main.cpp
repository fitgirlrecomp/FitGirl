// GPU execution test of the RDNA2 -> SPIR-V translator (libs/shader/src/rdna): an RDNA2 program
// is decoded, translated and dispatched on the GPU; the resulting buffer must equal, byte for
// byte, what the CPU reference interpreter (interp.cpp, written independently of the translator)
// produces from the same program and initial state.
//
//   rdna-exec PROGRAM [--wave64] [--image-kernel] [--fault]
//   rdna-exec PROGRAM [--wave64] --compute X,Y,Z [--groups GX,GY,GZ] [--lds BYTES] [--tg-size]
//             [--mutate lds-small|whole-waves] [--fault]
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
// --compute: workgroups of X*Y*Z threads (any count: the last wave may be partial), GX*GY*GZ of
//   them; s[0:1] = buffer address, s2/s3/s4 = workgroup id, s5 = thread-group word (--tg-size),
//   v0/v1/v2 = local x/y/z, LDS of BYTES. The reference runs every workgroup's waves together
//   (interp run_workgroup: shared LDS, s_barrier). --mutate changes only the GPU translation, as
//   a negative control that must be detected: lds-small (LDS of 256 bytes) or whole-waves (the
//   workgroup rounded up to whole waves, so the missing lanes of the last wave run).
// Requirements: subgroup size 32, buffer device addresses, 8-bit storage, subgroup ballot and
// shuffle in compute. --fault perturbs one byte of the reference: the comparison must fail.
// Exit: 0 equal, 1 different or failure, 77 skip (no tools, no GPU, unsuitable device).
#include <harness/process.hpp>

#include <volk.h>

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <bit>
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
#include "../../../libs/shader/src/rdna/resource.hpp"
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
// --images3d layout: three 8x6x5 RGBA8 images (960 bytes each)
constexpr uint32_t kImgA = 0x400, kImgB = 0x800, kImgC = 0xc00, kImgBytes = 8 * 6 * 5 * 4;

// T# of a linear 2D 8_8_8_8_UNORM image (AMD RDNA2 ISA guide, table 45), dst_sel RGBA.
void image_descriptor(uint32_t* d, uint64_t base, uint32_t width, uint32_t height) {
    std::memset(d, 0, 32);
    const uint64_t b = base >> 8;
    d[0] = static_cast<uint32_t>(b);
    d[1] = static_cast<uint32_t>((b >> 32) & 0xff) | (56u << 20) | (((width - 1) & 3) << 30);
    d[2] = ((width - 1) >> 2) | ((height - 1) << 14);
    d[3] = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (9u << 28); // dst_sel R G B A, linear, type 2D
}

// T# of a linear 3D (type 10) or 2D array (type 13) 8_8_8_8_UNORM image: word 4 DEPTH = depth or
// layers - 1.
void image_descriptor_layered(uint32_t* d, uint64_t base, uint32_t width, uint32_t height,
                              uint32_t depth, uint32_t type) {
    image_descriptor(d, base, width, height);
    d[3] = (d[3] & 0x0fffffffu) | (type << 28);
    d[4] = depth - 1;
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
    bool compute = false, tg_size = false, closed_lds = false, images3d = false, image_f16 = false;
    uint32_t local[3] = {32, 1, 1}, groups[3] = {1, 1, 1}, lds_bytes = 0;
    std::string mutate, dump_spirv, texture3d;
    auto triple = [](const char* t, uint32_t* out) {
        if (std::sscanf(t, "%u,%u,%u", &out[0], &out[1], &out[2]) != 3)
            die(2, std::string("expected X,Y,Z: ") + t);
    };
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
        else if (a == "--compute" && i + 1 < argc)
            compute = true, triple(argv[++i], local);
        else if (a == "--groups" && i + 1 < argc)
            triple(argv[++i], groups);
        else if (a == "--lds" && i + 1 < argc)
            lds_bytes = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (a == "--tg-size")
            tg_size = true;
        else if (a == "--closed-form-lds")
            closed_lds = true;
        else if (a == "--images3d")
            images3d = true;
        else if (a == "--image-f16")
            image_f16 = true;
        else if (a == "--texture3d" && i + 1 < argc)
            texture3d = argv[++i];
        else if (a == "--bytes" && i + 1 < argc) // buffer size (default 8 KiB)
            kBytes = static_cast<VkDeviceSize>(std::atoll(argv[++i]));
        else if (a == "--dump-spirv" && i + 1 < argc)
            dump_spirv = argv[++i];
        else if (a == "--mutate" && i + 1 < argc)
            mutate = argv[++i];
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
    } else if (compute) {
        options.user_sgprs = 2;
        for (int k = 0; k < 3; ++k) {
            options.tgid_sgpr[k] = 2 + k;
            options.local_size[k] = local[k];
        }
        options.tg_size_sgpr = tg_size ? 5 : -1;
        options.local_id_vgprs = 3;
        options.lds_bytes = lds_bytes;
    } else if (va_mode) {
        options.user_sgprs = 6;
        options.local_size[0] = lanes;
        options.va_table_spec_id = kVaSpecId;
        kBytes = 1 << 20;
    } else {
        options.user_sgprs = 2;
        options.local_size[0] = lanes;
    }
    if (!texture3d.empty()) {
        if (!compute || (texture3d != "point" && texture3d != "linear"))
            die(2, "--texture3d point|linear needs --compute");
        kBytes = 16384;
    }
    shader::rdna::ComputeOptions gpu_options = options; // what the GPU runs (--mutate)
    if (mutate == "lds-small")
        gpu_options.lds_bytes = 256;
    else if (mutate == "whole-waves")
        gpu_options.local_size[0] = (local[0] * local[1] * local[2] + lanes - 1) / lanes * lanes,
        gpu_options.local_size[1] = gpu_options.local_size[2] = 1;
    else if (!mutate.empty())
        die(2, "unknown --mutate " + mutate);
    if (mutate == "whole-waves" && (local[1] != 1 || local[2] != 1))
        die(2, "--mutate whole-waves needs a one-dimensional workgroup");
    // --texture3d: the stage translation, with the texture pairs the runtime must bind.
    shader::rdna::StageInterface io;
    std::expected<std::vector<uint32_t>, std::string> spirv;
    if (!texture3d.empty()) {
        auto st = shader::rdna::translate_stage(*program, gpu_options);
        if (st) {
            io = st->io;
            spirv = std::move(st->spirv);
        } else {
            spirv = std::unexpected(st.error());
        }
    } else {
        spirv = shader::rdna::translate_compute(*program, gpu_options);
    }
    if (!spirv)
        die(1, "translation failed: " + spirv.error());
    if (!texture3d.empty() && (io.textures.size() != 1 || io.textures[0].dim != 2))
        die(1, "expected one 3D texture pair");
    std::printf("program %s: %zu instructions, SPIR-V %zu words\n", path.c_str(), program->size(),
                spirv->size());
    { // spirv-val first: an invalid module can crash the driver's compiler
        namespace fs = std::filesystem;
        const std::string f =
            (fs::temp_directory_path() / ("rdna-exec-" + std::to_string(::getpid()) + ".spv")).string();
        std::ofstream(f, std::ios::binary)
            .write(reinterpret_cast<const char*>(spirv->data()), static_cast<std::streamsize>(spirv->size() * 4));
        const std::vector<std::string> val{"spirv-val", "--target-env", "vulkan1.3", f};
        auto v = harness::process::run_capture(val, std::chrono::seconds(60));
        fs::remove(f);
        if (v && v->exit_code != 0)
            die(1, "spirv-val rejects the translation: " + v->out);
    }
    if (!dump_spirv.empty()) { // the module only, no GPU work
        std::ofstream(dump_spirv, std::ios::binary)
            .write(reinterpret_cast<const char*>(spirv->data()), static_cast<std::streamsize>(spirv->size() * 4));
        return 0;
    }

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
    if (lds_bytes > p2.properties.limits.maxComputeSharedMemorySize)
        die(77, "LDS larger than maxComputeSharedMemorySize");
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
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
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
        if (images3d) { // image3d.s: A (3D input), B (3D output), C (2D array output), 8x6x5
            if ((address & 0xff) != 0)
                die(77, "the buffer must be 256-byte aligned (T# base addresses)");
            image_descriptor_layered(&init[0x100 / 4], address + kImgA, 8, 6, 5, 10);
            image_descriptor_layered(&init[0x120 / 4], address + kImgB, 8, 6, 5, 10);
            image_descriptor_layered(&init[0x140 / 4], address + kImgC, 8, 6, 5, 13);
        }
        if (image_f16) { // image_f16.s: A (2D 8x4 16_16_16_16_FLOAT input), B (output, same shape)
            if ((address & 0xff) != 0)
                die(77, "the buffer must be 256-byte aligned (T# base addresses)");
            image_descriptor(&init[0x100 / 4], address + kImgA, 8, 4);
            image_descriptor(&init[0x120 / 4], address + kImgB, 8, 4);
            for (uint32_t t : {0x100u, 0x120u})
                init[t / 4 + 1] = (init[t / 4 + 1] & ~(0x1ffu << 20)) | (71u << 20);
            // A's 128 halves: zeros, one, infinities, NaN, denormals (min, max), the smallest and
            // largest normals, then deterministic finite values.
            const uint16_t special[12] = {0x0000, 0x8000, 0x3c00, 0xbc00, 0x7c00, 0xfc00,
                                          0x7e00, 0x0001, 0x03ff, 0x0400, 0x7bff, 0x3555};
            uint32_t seed = 88172645u;
            for (unsigned k = 0; k < 128; ++k) {
                uint16_t h;
                if (k < 12) {
                    h = special[k];
                } else {
                    do {
                        seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
                        h = static_cast<uint16_t>(seed);
                    } while ((h & 0x7c00) == 0x7c00); // finite only
                }
                std::memcpy(reinterpret_cast<uint8_t*>(init.data()) + kImgA + 2 * k, &h, 2);
            }
        }
        if (!texture3d.empty()) { // sample3d.s: T# (3D 8x6x5 RGBA8 at kImgA), S#, c
            if ((address & 0xff) != 0)
                die(77, "the buffer must be 256-byte aligned (T# base addresses)");
            image_descriptor_layered(&init[0x100 / 4], address + kImgA, 8, 6, 5, 10);
            const uint32_t filter = texture3d == "linear" ? 1u : 0u;
            init[0x160 / 4] = 2u | (2u << 3) | (2u << 6); // clamp to edge (ClampLastTexel) u, v, w
            init[0x160 / 4 + 1] = 0;                      // min / max LOD 0
            init[0x160 / 4 + 2] = (filter << 20) | (filter << 22); // mag, min; mip filter none
            init[0x160 / 4 + 3] = 0;
            const float c = texture3d == "linear" ? 0.3f : 0.5f;
            std::memcpy(&init[0x180 / 4], &c, 4);
        }
    }
    std::memcpy(map, init.data(), kBytes);

    // --texture3d: the image view and sampler the runtime would create for the pair, from the T#
    // and S# the binding's nodes evaluate to (the frontend's contract: resource.hpp).
    VkImage tex_image{};
    VkDeviceMemory tex_memory{};
    VkImageView tex_view{};
    VkSampler tex_sampler{};
    VkDescriptorSetLayout set_layout{};
    VkDescriptorPool desc_pool{};
    VkDescriptorSet desc_set{};
    shader::rdna::TextureView view{};
    if (!texture3d.empty()) {
        const auto& b = io.textures[0];
        int32_t roots[12];
        std::memcpy(roots, b.image, sizeof b.image);
        std::memcpy(roots + 8, b.sampler, sizeof b.sampler);
        uint32_t desc_words[12];
        auto read = [&](uint64_t a, uint32_t* out) {
            if (a < address || a + 4 > address + kBytes || (a & 3))
                return false;
            *out = init[(a - address) / 4];
            return true;
        };
        if (!shader::rdna::evaluate(io.nodes, roots, push, read, desc_words))
            die(1, "texture binding: descriptor evaluation failed");
        auto tv = shader::rdna::describe_texture(std::span<const uint32_t, 8>(desc_words, 8));
        auto sm = shader::rdna::describe_sampler(std::span<const uint32_t, 4>(desc_words + 8, 4));
        if (!tv || !sm)
            die(1, "texture binding: " + (tv ? sm.error() : tv.error()));
        view = *tv;
        if (view.view_type != 2 || view.levels != 1)
            die(1, "texture binding: expected a one-level 3D view");
        auto ici3 = vk<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        ici3.imageType = VK_IMAGE_TYPE_3D;
        ici3.format = static_cast<VkFormat>(view.format);
        ici3.extent = {view.width, view.height, view.depth};
        ici3.mipLevels = 1;
        ici3.arrayLayers = 1;
        ici3.samples = VK_SAMPLE_COUNT_1_BIT;
        ici3.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici3.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        check(vkCreateImage(device, &ici3, nullptr, &tex_image), "vkCreateImage");
        VkMemoryRequirements ireq{};
        vkGetImageMemoryRequirements(device, tex_image, &ireq);
        auto imai = vk<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        imai.allocationSize = ireq.size;
        imai.memoryTypeIndex = ~0u;
        for (uint32_t i = 0; i < mem.memoryTypeCount && imai.memoryTypeIndex == ~0u; ++i)
            if ((ireq.memoryTypeBits & (1u << i)) &&
                (mem.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                imai.memoryTypeIndex = i;
        check(vkAllocateMemory(device, &imai, nullptr, &tex_memory), "vkAllocateMemory(image)");
        check(vkBindImageMemory(device, tex_image, tex_memory, 0), "vkBindImageMemory");
        auto ivci = vk<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        ivci.image = tex_image;
        ivci.viewType = static_cast<VkImageViewType>(view.view_type);
        ivci.format = ici3.format;
        ivci.components = {static_cast<VkComponentSwizzle>(view.swizzle[0]),
                           static_cast<VkComponentSwizzle>(view.swizzle[1]),
                           static_cast<VkComponentSwizzle>(view.swizzle[2]),
                           static_cast<VkComponentSwizzle>(view.swizzle[3])};
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        check(vkCreateImageView(device, &ivci, nullptr, &tex_view), "vkCreateImageView");
        auto sci = vk<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
        sci.magFilter = static_cast<VkFilter>(sm->mag_filter);
        sci.minFilter = static_cast<VkFilter>(sm->min_filter);
        sci.mipmapMode = static_cast<VkSamplerMipmapMode>(sm->mipmap_mode);
        sci.addressModeU = static_cast<VkSamplerAddressMode>(sm->address[0]);
        sci.addressModeV = static_cast<VkSamplerAddressMode>(sm->address[1]);
        sci.addressModeW = static_cast<VkSamplerAddressMode>(sm->address[2]);
        sci.mipLodBias = sm->lod_bias;
        sci.minLod = sm->min_lod;
        sci.maxLod = sm->max_lod;
        check(vkCreateSampler(device, &sci, nullptr, &tex_sampler), "vkCreateSampler");
        VkDescriptorSetLayoutBinding lb[2] = {
            {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
        auto dslci = vk<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        dslci.bindingCount = 2;
        dslci.pBindings = lb;
        check(vkCreateDescriptorSetLayout(device, &dslci, nullptr, &set_layout), "vkCreateDescriptorSetLayout");
        VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1}, {VK_DESCRIPTOR_TYPE_SAMPLER, 1}};
        auto dpci = vk<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        dpci.maxSets = 1;
        dpci.poolSizeCount = 2;
        dpci.pPoolSizes = ps;
        check(vkCreateDescriptorPool(device, &dpci, nullptr, &desc_pool), "vkCreateDescriptorPool");
        auto dsai = vk<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        dsai.descriptorPool = desc_pool;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts = &set_layout;
        check(vkAllocateDescriptorSets(device, &dsai, &desc_set), "vkAllocateDescriptorSets");
        VkDescriptorImageInfo dii{VK_NULL_HANDLE, tex_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo dsi{tex_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        VkWriteDescriptorSet wr[2] = {vk<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET),
                                      vk<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET)};
        wr[0].dstSet = wr[1].dstSet = desc_set;
        wr[0].dstBinding = 0;
        wr[1].dstBinding = 1;
        wr[0].descriptorCount = wr[1].descriptorCount = 1;
        wr[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        wr[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        wr[0].pImageInfo = &dii;
        wr[1].pImageInfo = &dsi;
        vkUpdateDescriptorSets(device, 2, wr, 0, nullptr);
    }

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
    if (set_layout != VK_NULL_HANDLE) {
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &set_layout;
    }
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
    if (tex_image != VK_NULL_HANDLE) { // texels (linear rows / slices) from the buffer
        auto to_dst = vk<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
        to_dst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        to_dst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        to_dst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        to_dst.srcQueueFamilyIndex = to_dst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_dst.image = tex_image;
        to_dst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                             nullptr, 0, nullptr, 1, &to_dst);
        VkBufferImageCopy copy{};
        copy.bufferOffset = view.address - address;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {view.width, view.height, view.depth};
        vkCmdCopyBufferToImage(cb, buffer, tex_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        auto to_read = to_dst;
        to_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        to_read.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        to_read.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        to_read.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                             nullptr, 0, nullptr, 1, &to_read);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &desc_set, 0, nullptr);
    }
    const uint32_t gx = image_kernel ? kGroupsX : groups[0], gy = image_kernel ? kGroupsY : groups[1],
                   gz = groups[2];
    vkCmdDispatch(cb, gx, gy, gz);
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
    if (compute) { // every workgroup: its waves together, with their LDS
        const uint32_t threads = local[0] * local[1] * local[2];
        const uint32_t waves = (threads + lanes - 1) / lanes;
        for (uint32_t z = 0; z < gz; ++z)
            for (uint32_t y = 0; y < gy; ++y)
                for (uint32_t x = 0; x < gx; ++x) {
                    std::vector<uint8_t> lds(lds_bytes, 0);
                    cpu_mem.lds = lds.data();
                    cpu_mem.lds_bytes = lds_bytes;
                    std::vector<shader::rdna::Wave> ws(waves);
                    for (uint32_t w = 0; w < waves; ++w) {
                        auto& wv = ws[w];
                        wv.lanes = lanes;
                        wv.s[0] = push[0];
                        wv.s[1] = push[1];
                        wv.s[2] = x, wv.s[3] = y, wv.s[4] = z;
                        if (tg_size)
                            wv.s[5] = (w << 6) | waves;
                        uint64_t exec = 0;
                        for (unsigned l = 0; l < lanes; ++l) {
                            const uint32_t t = w * lanes + l;
                            if (t < threads)
                                exec |= uint64_t{1} << l;
                            wv.v[0][l] = t % local[0];
                            wv.v[1][l] = (t / local[0]) % local[1];
                            wv.v[2][l] = t / (local[0] * local[1]);
                        }
                        wv.set_mask(shader::rdna::op::kExecLo, exec);
                    }
                    auto r = shader::rdna::run_workgroup(*program, ws, cpu_mem);
                    if (!r)
                        die(1, "interpreter: " + r.error().message);
                }
    }
    for (uint32_t y = 0; y < gy && !compute; ++y)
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
    if (texture3d == "point") {
        // Texel centres, point filter: both samples are A(x, y, z) / 255 per channel, exactly.
        size_t bad = 0;
        for (uint32_t z = 0; z < 5; ++z)
            for (uint32_t y = 0; y < 6; ++y)
                for (uint32_t x = 0; x < 8; ++x) {
                    const uint32_t a = init[(kImgA + ((z * 6 + y) * 8 + x) * 4) / 4];
                    for (uint32_t k = 0; k < 8; ++k) {
                        float g;
                        std::memcpy(&g, &gpu[(0x1000 + ((z * 6 + y) * 8 + x) * 32) / 4 + k], 4);
                        const float e = static_cast<float>((a >> (8 * (k % 4))) & 0xff) / 255.0f;
                        if (g != e && bad++ < 8)
                            std::printf("closed form (%u, %u, %u) channel %u: GPU %.9g expected %.9g\n",
                                        x, y, z, k, g, e);
                    }
                }
        closed_form = bad == 0;
    }
    if (image_f16) {
        // Independent of the interpreter and the translator (image_f16.s): the compiler's _Float16
        // conversions (f16 -> f32 exact, f32 -> f16 round to nearest even).
        size_t bad = 0;
        for (uint32_t l = 0; l < 32; ++l)
            for (uint32_t k = 0; k < 4; ++k) {
                uint16_t a = 0, b = 0;
                std::memcpy(&a, reinterpret_cast<const uint8_t*>(init.data()) + kImgA + 8 * l + 2 * k, 2);
                std::memcpy(&b, reinterpret_cast<const uint8_t*>(gpu.data()) + kImgB + 8 * l + 2 * k, 2);
                const float af = static_cast<float>(std::bit_cast<_Float16>(a));
                float got = 0, scale = 0;
                std::memcpy(&got, &gpu[0x1000 / 4 + 4 * l + k], 4);
                std::memcpy(&scale, &init[64 + l], 4);
                const uint16_t want_b = std::bit_cast<uint16_t>(static_cast<_Float16>(af * scale));
                const bool nan_a = af != af, nan_b = (want_b & 0x7c00) == 0x7c00 && (want_b & 0x3ff) != 0;
                const bool ok = (nan_a ? got != got : std::bit_cast<uint32_t>(got) == std::bit_cast<uint32_t>(af)) &&
                                (nan_b ? (b & 0x7c00) == 0x7c00 && (b & 0x3ff) != 0 : b == want_b);
                if (!ok && bad++ < 8)
                    std::printf("closed form lane %u channel %u: A 0x%04x -> %g (got %g), x %g -> 0x%04x (got 0x%04x)\n",
                                l, k, a, af, got, scale, want_b, b);
            }
        closed_form = bad == 0;
    }
    if (images3d) {
        // Independent of the interpreter (image3d.s): texel bytes of A moved to B and C.
        auto texel = [&](const std::vector<uint32_t>& m, uint32_t img, uint32_t x, uint32_t y, uint32_t z) {
            return m[(img + ((z * 6 + y) * 8 + x) * 4) / 4];
        };
        size_t bad = 0;
        for (uint32_t z = 0; z < 5; ++z)
            for (uint32_t y = 0; y < 6; ++y)
                for (uint32_t x = 0; x < 8; ++x) {
                    const uint32_t a = texel(init, kImgA, x, y, z);
                    const uint32_t b = texel(gpu, kImgB, x, y, 4 - z);
                    const uint32_t cz = texel(gpu, kImgC, x, y, z);
                    const uint32_t c_expect = z + 3 < 5 ? texel(init, kImgA, x, y, z + 3) : 0u;
                    float rb[2];
                    std::memcpy(rb, &gpu[(0x1000 + ((z * 6 + y) * 8 + x) * 8) / 4], 8);
                    const bool ok = b == a && cz == c_expect &&
                                    rb[0] == static_cast<float>(a & 0xff) / 255.0f &&
                                    rb[1] == static_cast<float>((a >> 16) & 0xff) / 255.0f;
                    if (!ok && bad++ < 8)
                        std::printf("closed form texel (%u, %u, %u): A 0x%08x B 0x%08x C 0x%08x "
                                    "(expected 0x%08x) r %g b %g\n",
                                    x, y, z, a, b, cz, c_expect, rb[0], rb[1]);
                }
        // Nothing written past C (the dropped store to layer z + 5).
        for (uint32_t i = (kImgC + kImgBytes) / 4; i < 0x1000 / 4; ++i)
            if (gpu[i] != init[i] && bad++ < 8)
                std::printf("dword %u past C written: 0x%08x\n", i, gpu[i]);
        closed_form = bad == 0;
    }
    if (closed_lds) {
        // lds_w32.s / lds_w64.s (80 threads, 2 workgroups): independent of the interpreter.
        uint32_t mx = 0;
        for (uint32_t t = 0; t < 80; ++t)
            mx = std::max(mx, t ^ 0x35u);
        const uint32_t waves = (80 + lanes - 1) / lanes;
        size_t bad = 0;
        for (uint32_t g = 0; g < 2; ++g)
            for (uint32_t t = 0; t < 80; ++t) {
                const uint32_t j = (t + 37) % 80;
                const uint32_t expect[8] = {3 * j + 1, 79 * 80 / 2, mx, (j ^ 0x5au) & 0xff,
                                            (j * 257) & 0xffff, (t / 8) % 5,
                                            ((t / lanes) << 6) | waves, t};
                for (uint32_t k = 0; k < 8; ++k) {
                    const size_t i = (g * 80 + t) * 8 + k;
                    if (gpu[i] != expect[k] && bad++ < 8)
                        std::printf("closed form dword %zu: GPU 0x%08x, expected 0x%08x\n", i, gpu[i], expect[k]);
                }
            }
        closed_form = bad == 0;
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
        modified ? "yes" : "NO", differ, (image_kernel || va_mode || closed_lds || images3d || image_f16 || texture3d == "point") ? (closed_form ? "yes" : "NO") : "n/a",
        g_messages);
    const bool pass = differ == 0 && modified && closed_form && g_messages == 0;
    std::printf("result %s\n", pass ? "PASS" : "FAIL");
    vkDestroyPipeline(device, pipeline, nullptr);
    vkDestroyPipelineLayout(device, layout, nullptr);
    if (tex_image != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(device, desc_pool, nullptr);
        vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
        vkDestroySampler(device, tex_sampler, nullptr);
        vkDestroyImageView(device, tex_view, nullptr);
        vkDestroyImage(device, tex_image, nullptr);
        vkFreeMemory(device, tex_memory, nullptr);
    }
    vkDestroyShaderModule(device, module, nullptr);
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyBuffer(device, buffer, nullptr);
    vkFreeMemory(device, memory, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroyDebugUtilsMessengerEXT(instance, messenger, nullptr);
    vkDestroyInstance(instance, nullptr);
    return pass ? 0 : 1;
}
