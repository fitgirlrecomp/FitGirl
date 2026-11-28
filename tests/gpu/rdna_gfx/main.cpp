// GPU execution test of RDNA2 graphics stages (libs/shader/src/rdna, translate_stage): an RDNA2
// vertex and pixel shader are translated to SPIR-V and drawn into a 32x32 RGBA8 target with
// Vulkan dynamic rendering; the image must equal an independent CPU reference: the interpreter
// (interp.cpp) runs the VS for every vertex, an own rasterizer (pixel centers, edge functions;
// no pixel center may lie within 1e-3 pixel of an edge, so coverage cannot depend on tie rules)
// finds the covered pixels, and the interpreter runs the PS on them with barycentrics I, J and
// the vertices' parameters.
//
//   rdna-gfx VS PS [--interp] [--fault] [--reference-ps PS2]
//
// VS / PS: RDNA2 text (.s, assembled wave64 with llvm-mc-19) or raw code (.bin, from the
// title; outside the repository). Both use the title's VS ABI (decoded from its code and
// metadata): s[0:1] = table address, s2 = base vertex (0), s9 = table address (32 bits); table
// dword 0 = V# of the vertices (x, y, z, then two parameters; stride 20), dword 8 = V# of a 4x4
// matrix. PS: v0/v1 = barycentrics I/J (their values are not used: v_interp pairs read the
// interpolated inputs). Push constants: s0..s9 for both stages.
// Comparison: exact, or with --interp at most 1 per 8-bit channel (the GPU rasterizer and the
// CPU compute the interpolation with different arithmetic; justified tolerance, stated).
// --fault perturbs one reference pixel; --reference-ps runs another PS in the reference (a
// negative control on the program itself): either way the comparison must fail.
// Exit: 0 equal, 1 different / failure, 77 skip.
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

#include "../../../libs/shader/src/rdna/interp.hpp"
#include "../../../libs/shader/src/rdna/translate.hpp"

namespace {

[[noreturn]] void die(int code, const std::string& what) {
    std::fprintf(stderr, "rdna-gfx: %s\n", what.c_str());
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
std::vector<uint32_t> assemble(const std::string& path) {
    namespace fs = std::filesystem;
    if (path.ends_with(".bin"))
        return read_words(path);
    const std::string stem =
        (fs::temp_directory_path() / ("rdna-gfx-" + std::to_string(::getpid()))).string();
    const std::vector<std::string> as{
        "llvm-mc-19",    "-arch=amdgcn", "-mcpu=gfx1030", "-mattr=+wavefrontsize64",
        "-filetype=obj", "-o",           stem + ".o",     path};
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
std::vector<shader::rdna::Inst> program_of(const std::string& path) {
    auto d = shader::rdna::decode(assemble(path));
    if (!d)
        die(1, path + ": decode failed: " + d.error().message);
    for (size_t i = 0; i < d->size(); ++i) // the program ends at its first s_code_end
        if ((*d)[i].name && std::string((*d)[i].name) == "s_code_end") {
            d->resize(i);
            break;
        }
    return *d;
}
float f16(uint16_t h) {
    const uint32_t s = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023;
    float v = e == 0 ? std::ldexp(static_cast<float>(m), -24)
              : e == 31
                  ? INFINITY
                  : std::ldexp(1.0f + static_cast<float>(m) / 1024.0f, static_cast<int>(e) - 15);
    return s ? -v : v;
}
uint8_t unorm8(float v) {
    v = std::fmin(std::fmax(v, 0.0f), 1.0f);
    return static_cast<uint8_t>(std::floor(v * 255.0f + 0.5f));
}

constexpr uint32_t kSize = 32;
constexpr VkDeviceSize kBytes = 4096;
constexpr uint32_t kVerts = 256, kMatrix = 512; // byte offsets in the buffer (table at 0)

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> paths;
    bool fault = false, interp = false;
    std::string reference_ps;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--fault")
            fault = true;
        else if (a == "--interp")
            interp = true;
        else if (a == "--reference-ps" && i + 1 < argc)
            reference_ps = argv[++i];
        else
            paths.push_back(a);
    }
    if (paths.size() != 2)
        die(1, "usage: rdna-gfx VS PS [--interp] [--fault]");
    const auto vs = program_of(paths[0]), ps = program_of(paths[1]);
    const auto ref_ps = reference_ps.empty() ? ps : program_of(reference_ps);
    shader::rdna::ComputeOptions vo, fo;
    vo.stage = shader::rdna::Stage::vertex;
    fo.stage = shader::rdna::Stage::fragment;
    vo.wave_size = fo.wave_size = 64;
    vo.user_sgprs = fo.user_sgprs = 10;
    auto vt = shader::rdna::translate_stage(vs, vo);
    if (!vt)
        die(1, "VS translation failed: " + vt.error());
    auto ft = shader::rdna::translate_stage(ps, fo);
    if (!ft)
        die(1, "PS translation failed: " + ft.error());
    // Stage interface agreement: every PS input must be a VS output.
    if ((ft->io.smooth | ft->io.flat) & ~vt->io.params)
        die(1, "PS reads inputs the VS does not write");
    if (!vt->io.position || !(ft->io.colors & 1))
        die(1, "the VS must write POS0 and the PS MRT0");
    std::printf("VS %zu instructions (params 0x%x), PS %zu instructions (smooth 0x%x flat 0x%x "
                "colors 0x%x kill %d)\n",
                vs.size(), vt->io.params, ps.size(), ft->io.smooth, ft->io.flat, ft->io.colors,
                ft->io.kills);

    // Geometry (NDC, z 0.5) and parameters: a triangle that avoids pixel-center ties.
    const float pos[3][3] = {{-0.9f, -0.8f, 0.5f}, {0.85f, -0.3f, 0.5f}, {-0.2f, 0.95f, 0.5f}};
    const float par[3][2] = {{0.1f, 0.9f}, {0.8f, 0.2f}, {0.5f, 0.6f}};

    // Vulkan device (1.3 dynamic rendering, buffer device addresses).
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
    const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    if (sub.subgroupSize != 32 || (sub.supportedOperations & need) != need ||
        (sub.supportedStages & stages) != stages)
        die(77, "needs subgroup size 32 with ballot and shuffle in vertex and fragment stages");
    std::printf("device %s\n", p2.properties.deviceName);
    VkPhysicalDeviceMemoryProperties mem{};
    vkGetPhysicalDeviceMemoryProperties(phys, &mem);
    auto f13 =
        vk<VkPhysicalDeviceVulkan13Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
    f13.dynamicRendering = VK_TRUE;
    auto f12 = vk<VkPhysicalDeviceVulkan12Features>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13);
    f12.bufferDeviceAddress = VK_TRUE;
    f12.storageBuffer8BitAccess = VK_TRUE;
    f12.shaderInt8 = VK_TRUE;
    auto f2 = vk<VkPhysicalDeviceFeatures2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12);
    f2.features.shaderInt64 = VK_TRUE;
    f2.features.vertexPipelineStoresAndAtomics = VK_TRUE;
    f2.features.fragmentStoresAndAtomics = VK_TRUE;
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
    auto memtype = [&](uint32_t bits, VkMemoryPropertyFlags want) {
        for (uint32_t i = 0; i < mem.memoryTypeCount; ++i)
            if ((bits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & want) == want)
                return i;
        die(1, "no memory type");
    };

    // Buffer with the table, the vertices and the matrix (host-visible, device address).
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
    mai.memoryTypeIndex = memtype(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory memory{};
    check(vkAllocateMemory(device, &mai, nullptr, &memory), "vkAllocateMemory");
    check(vkBindBufferMemory(device, buffer, memory, 0), "vkBindBufferMemory");
    void* map = nullptr;
    check(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &map), "vkMapMemory");
    auto bai = vk<VkBufferDeviceAddressInfo>(VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO);
    bai.buffer = buffer;
    const uint64_t address = vkGetBufferDeviceAddress(device, &bai);
    if ((address >> 32) != 0)
        die(77, "the table must lie below 4 GiB (s9 holds 32 bits)");
    std::vector<uint32_t> init(kBytes / 4, 0);
    auto vsharp = [&](uint32_t* d, uint64_t base, uint32_t stride, uint32_t records) {
        d[0] = static_cast<uint32_t>(base);
        d[1] = static_cast<uint32_t>((base >> 32) & 0xffff) | (stride << 16);
        d[2] = records;
        d[3] = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (1u << 28); // dst_sel RGBA, OOB_SELECT 1
    };
    vsharp(&init[0], address + kVerts, 20, 3);
    vsharp(&init[8], address + kMatrix, 0, 64);
    for (unsigned v = 0; v < 3; ++v) {
        float rec[5] = {pos[v][0], pos[v][1], pos[v][2], par[v][0], par[v][1]};
        std::memcpy(&init[kVerts / 4 + 5 * v], rec, 20);
    }
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    std::memcpy(&init[kMatrix / 4], identity, 64);
    std::memcpy(map, init.data(), kBytes);
    const uint32_t push[10] = {static_cast<uint32_t>(address), 0, 0, 0, 0, 0, 0, 0, 0,
                               static_cast<uint32_t>(address)};

    // Render target and readback buffer.
    auto imci = vk<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    imci.imageType = VK_IMAGE_TYPE_2D;
    imci.format = VK_FORMAT_R8G8B8A8_UNORM;
    imci.extent = {kSize, kSize, 1};
    imci.mipLevels = imci.arrayLayers = 1;
    imci.samples = VK_SAMPLE_COUNT_1_BIT;
    imci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage image{};
    check(vkCreateImage(device, &imci, nullptr, &image), "vkCreateImage");
    vkGetImageMemoryRequirements(device, image, &req);
    auto imai = vk<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    imai.allocationSize = req.size;
    imai.memoryTypeIndex = memtype(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory image_memory{};
    check(vkAllocateMemory(device, &imai, nullptr, &image_memory), "vkAllocateMemory");
    check(vkBindImageMemory(device, image, image_memory, 0), "vkBindImageMemory");
    auto ivci = vk<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    ivci.image = image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = imci.format;
    ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view{};
    check(vkCreateImageView(device, &ivci, nullptr, &view), "vkCreateImageView");
    auto rbci = vk<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    rbci.size = kSize * kSize * 4;
    rbci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer readback{};
    check(vkCreateBuffer(device, &rbci, nullptr, &readback), "vkCreateBuffer");
    vkGetBufferMemoryRequirements(device, readback, &req);
    auto rmai = vk<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    rmai.allocationSize = req.size;
    rmai.memoryTypeIndex = memtype(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                           VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory readback_memory{};
    check(vkAllocateMemory(device, &rmai, nullptr, &readback_memory), "vkAllocateMemory");
    check(vkBindBufferMemory(device, readback, readback_memory, 0), "vkBindBufferMemory");
    void* rmap = nullptr;
    check(vkMapMemory(device, readback_memory, 0, VK_WHOLE_SIZE, 0, &rmap), "vkMapMemory");

    // Pipeline.
    auto module = [&](const std::vector<uint32_t>& words) {
        auto smci = vk<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        smci.codeSize = words.size() * 4;
        smci.pCode = words.data();
        VkShaderModule m{};
        check(vkCreateShaderModule(device, &smci, nullptr, &m), "vkCreateShaderModule");
        return m;
    };
    VkShaderModule vsm = module(vt->spirv), fsm = module(ft->spirv);
    VkPushConstantRange range{stages, 0, sizeof push};
    auto plci = vk<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &range;
    VkPipelineLayout layout{};
    check(vkCreatePipelineLayout(device, &plci, nullptr, &layout), "vkCreatePipelineLayout");
    VkPipelineShaderStageCreateInfo st[2] = {
        vk<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO),
        vk<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO)};
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    st[0].module = vsm;
    st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    st[1].module = fsm;
    st[1].pName = "main";
    auto vin = vk<VkPipelineVertexInputStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    auto ia = vk<VkPipelineInputAssemblyStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport viewport{0, 0, static_cast<float>(kSize), static_cast<float>(kSize), 0, 1};
    VkRect2D scissor{{0, 0}, {kSize, kSize}};
    auto vp = vk<VkPipelineViewportStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    vp.viewportCount = vp.scissorCount = 1;
    vp.pViewports = &viewport;
    vp.pScissors = &scissor;
    auto rs = vk<VkPipelineRasterizationStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1;
    auto ms = vk<VkPipelineMultisampleStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = 0xf;
    auto cb = vk<VkPipelineColorBlendStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    cb.attachmentCount = 1;
    cb.pAttachments = &blend;
    auto rinfo =
        vk<VkPipelineRenderingCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
    rinfo.colorAttachmentCount = 1;
    rinfo.pColorAttachmentFormats = &imci.format;
    auto gpci =
        vk<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rinfo);
    gpci.stageCount = 2;
    gpci.pStages = st;
    gpci.pVertexInputState = &vin;
    gpci.pInputAssemblyState = &ia;
    gpci.pViewportState = &vp;
    gpci.pRasterizationState = &rs;
    gpci.pMultisampleState = &ms;
    gpci.pColorBlendState = &cb;
    gpci.layout = layout;
    VkPipeline pipeline{};
    check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gpci, nullptr, &pipeline),
          "vkCreateGraphicsPipelines");

    // Draw.
    auto cpi = vk<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    VkCommandPool pool{};
    check(vkCreateCommandPool(device, &cpi, nullptr, &pool), "vkCreateCommandPool");
    auto cbai = vk<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    cbai.commandPool = pool;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cmd{};
    check(vkAllocateCommandBuffers(device, &cbai, &cmd), "vkAllocateCommandBuffers");
    auto cbbi = vk<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    check(vkBeginCommandBuffer(cmd, &cbbi), "vkBeginCommandBuffer");
    auto barrier = [&](VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst,
                       VkPipelineStageFlags s0, VkPipelineStageFlags s1) {
        auto b = vk<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
        b.oldLayout = from;
        b.newLayout = to;
        b.srcAccessMask = src;
        b.dstAccessMask = dst;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange = ivci.subresourceRange;
        vkCmdPipelineBarrier(cmd, s0, s1, 0, 0, nullptr, 0, nullptr, 1, &b);
    };
    barrier(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    auto att = vk<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    att.imageView = view;
    att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.clearValue.color = {{0.0f, 0.0f, 0.0f, 0.0f}};
    auto ri = vk<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    ri.renderArea = scissor;
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &att;
    vkCmdBeginRendering(cmd, &ri);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdPushConstants(cmd, layout, stages, 0, sizeof push, push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
    barrier(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {kSize, kSize, 1};
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &copy);
    auto mb = vk<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb,
                         0, nullptr, 0, nullptr);
    check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
    auto si = vk<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    check(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE), "vkQueueSubmit");
    check(vkQueueWaitIdle(queue), "vkQueueWaitIdle");
    std::vector<uint32_t> gpu(kSize * kSize);
    std::memcpy(gpu.data(), rmap, gpu.size() * 4);

    // ---- CPU reference ----
    std::vector<uint32_t> cpu_mem = init;
    shader::rdna::Memory m{
        [&](uint64_t a, void* out, uint32_t b) {
            if (a < address || a + b > address + kBytes)
                return false;
            std::memcpy(out, reinterpret_cast<uint8_t*>(cpu_mem.data()) + (a - address), b);
            return true;
        },
        [&](uint64_t, const void*, uint32_t) { return false; },
        {},
        {}};
    // VS: one wave, lanes 0..2 = vertices.
    float clip[3][4] = {};
    float param[3][32][4] = {};
    {
        shader::rdna::Wave w;
        w.lanes = 64;
        for (unsigned i = 0; i < 10; ++i)
            w.s[i] = push[i];
        w.s[shader::rdna::op::kExecLo] = 0x7;
        for (unsigned l = 0; l < 3; ++l)
            w.v[0][l] = l;
        m.exports = [&](unsigned lane, unsigned target, const uint32_t v[4], unsigned en, bool,
                        bool, bool, bool exec) {
            if (!exec || lane >= 3)
                return;
            for (unsigned k = 0; k < 4; ++k) {
                if (!((en >> k) & 1))
                    continue;
                float x;
                std::memcpy(&x, &v[k], 4);
                if (target == 12)
                    clip[lane][k] = x;
                else if (target >= 32 && target < 64)
                    param[lane][target - 32][k] = x;
            }
        };
        auto r = shader::rdna::run(vs, w, m);
        if (!r)
            die(1, "VS interpreter: " + r.error().message);
    }
    // Rasterize: framebuffer coordinates, pixel centers, edge functions.
    float sx[3], sy[3];
    for (unsigned v = 0; v < 3; ++v) {
        sx[v] = (clip[v][0] / clip[v][3] + 1.0f) * 0.5f * kSize;
        sy[v] = (clip[v][1] / clip[v][3] + 1.0f) * 0.5f * kSize;
    }
    auto edge = [&](unsigned a, unsigned b, float px, float py) {
        return (sx[b] - sx[a]) * (py - sy[a]) - (sy[b] - sy[a]) * (px - sx[a]);
    };
    const float area = edge(0, 1, sx[2], sy[2]);
    std::vector<uint32_t> cpu(kSize * kSize, 0);
    std::vector<unsigned> pixels;
    std::vector<float> bi, bj;
    for (uint32_t y = 0; y < kSize; ++y)
        for (uint32_t x = 0; x < kSize; ++x) {
            const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
            const float w0 = edge(1, 2, px, py) / area, w1 = edge(2, 0, px, py) / area,
                        w2 = edge(0, 1, px, py) / area;
            const float margin = 1e-3f / std::fabs(area) * 64.0f;
            if (std::fabs(w0) < margin || std::fabs(w1) < margin || std::fabs(w2) < margin)
                die(1, "a pixel center lies on an edge: change the test triangle");
            if (w0 > 0 && w1 > 0 && w2 > 0) {
                pixels.push_back(y * kSize + x);
                bi.push_back(
                    w1); // I: weight of vertex 1, J: of vertex 2 (w = 1: linear = perspective)
                bj.push_back(w2);
            }
        }
    // PS: waves of 32 pixels (the upper half absent, as on the GPU).
    for (size_t first = 0; first < pixels.size(); first += 32) {
        const size_t count = std::min<size_t>(32, pixels.size() - first);
        shader::rdna::Wave w;
        w.lanes = 64;
        for (unsigned i = 0; i < 10; ++i)
            w.s[i] = push[i];
        w.s[shader::rdna::op::kExecLo] = count == 32 ? ~0u : ((1u << count) - 1);
        for (unsigned l = 0; l < count; ++l) {
            float i = bi[first + l], j = bj[first + l];
            std::memcpy(&w.v[0][l], &i, 4);
            std::memcpy(&w.v[1][l], &j, 4);
        }
        m.attribute = [&](unsigned, unsigned attr, unsigned chan, float p[3]) {
            for (unsigned v = 0; v < 3; ++v)
                p[v] = param[v][attr][chan];
            return true;
        };
        std::vector<float> rgba(32 * 4, 0.0f);
        std::vector<bool> killed(32, false);
        m.exports = [&](unsigned lane, unsigned target, const uint32_t v[4], unsigned en,
                        bool compr, bool done, bool vm, bool exec) {
            if (lane >= count)
                return;
            if (target == 0 && exec) {
                float c[4];
                for (unsigned k = 0; k < 4; ++k) {
                    if (compr)
                        c[k] = f16(static_cast<uint16_t>(v[k / 2] >> (16 * (k % 2))));
                    else
                        std::memcpy(&c[k], &v[k], 4);
                    if ((en >> k) & 1)
                        rgba[lane * 4 + k] = c[k];
                }
            }
            if (done && vm && !exec)
                killed[lane] = true;
        };
        auto r = shader::rdna::run(ref_ps, w, m);
        if (!r)
            die(1, "PS interpreter: " + r.error().message);
        for (unsigned l = 0; l < count; ++l)
            if (!killed[l])
                cpu[pixels[first + l]] = uint32_t{unorm8(rgba[l * 4])} |
                                         (uint32_t{unorm8(rgba[l * 4 + 1])} << 8) |
                                         (uint32_t{unorm8(rgba[l * 4 + 2])} << 16) |
                                         (uint32_t{unorm8(rgba[l * 4 + 3])} << 24);
    }
    if (fault)
        cpu[pixels[pixels.size() / 2]] ^= 0x00000080u;

    // Compare.
    size_t differ = 0;
    int worst = 0;
    for (uint32_t i = 0; i < kSize * kSize; ++i) {
        int d = 0;
        for (unsigned k = 0; k < 4; ++k)
            d = std::max(d, std::abs(static_cast<int>((gpu[i] >> (8 * k)) & 0xff) -
                                     static_cast<int>((cpu[i] >> (8 * k)) & 0xff)));
        worst = std::max(worst, d);
        if (d > (interp ? 1 : 0) && differ++ < 8)
            std::printf("pixel (%u, %u): GPU 0x%08x, reference 0x%08x\n", i % kSize, i / kSize,
                        gpu[i], cpu[i]);
    }
    std::printf("covered pixels %zu; pixels differing beyond %d: %zu (largest channel difference "
                "%d); validation messages: %u\n",
                pixels.size(), interp ? 1 : 0, differ, worst, g_messages);
    const bool pass = differ == 0 && !pixels.empty() && g_messages == 0;
    std::printf("result %s\n", pass ? "PASS" : "FAIL");
    vkDeviceWaitIdle(device);
    vkDestroyPipeline(device, pipeline, nullptr);
    vkDestroyPipelineLayout(device, layout, nullptr);
    vkDestroyShaderModule(device, vsm, nullptr);
    vkDestroyShaderModule(device, fsm, nullptr);
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyImageView(device, view, nullptr);
    vkDestroyImage(device, image, nullptr);
    vkFreeMemory(device, image_memory, nullptr);
    vkDestroyBuffer(device, readback, nullptr);
    vkFreeMemory(device, readback_memory, nullptr);
    vkDestroyBuffer(device, buffer, nullptr);
    vkFreeMemory(device, memory, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroyDebugUtilsMessengerEXT(instance, messenger, nullptr);
    vkDestroyInstance(instance, nullptr);
    return pass ? 0 : 1;
}
