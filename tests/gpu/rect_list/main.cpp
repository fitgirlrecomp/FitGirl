// Rect list emulation on the GPU (libs/runtime/d3d12_xs/rect_list.geom): three vertices v0, v1, v2
// (v1 the corner between v0 and v2) drawn as a triangle list through the geometry shader must
// cover the whole parallelogram, with every vertex output interpolated affinely. Reference: for
// every pixel center, solve P = v0 + a (v1 - v0) + b (v2 - v1) in framebuffer space (independent of
// the shader's strip emission); the pixel is covered when 0 <= a, b <= 1 and its attributes are
// A0 + a (A1 - A0) + b (A2 - A1). No pixel center lies within 0.01 of an edge.
//   rect-list [--fault] [--no-gs] [--flat]
// --fault perturbs the expectation; --no-gs draws the plain triangle (the fourth corner missing);
// --flat reads attribute 1 flat at location 1 and through its flat copy at 17 (rect_flat.frag):
// both must be v0's value on every covered pixel (the provoking vertex of both emitted triangles).
// Exit: 0 equal, 1 different / failure, 77 skip.
#include <volk.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <string>
#include <vector>

#include "rect_flat_fs.h"
#include "rect_fs.h"
#include "rect_gs.h"
#include "rect_vs.h"

namespace {
[[noreturn]] void die(int code, const std::string& what) {
    std::fprintf(stderr, "rect-list: %s\n", what.c_str());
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
VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                          const VkDebugUtilsMessengerCallbackDataEXT* d, void*) {
    ++g_messages;
    std::printf("validation: %s\n", d->pMessage ? d->pMessage : "");
    return VK_FALSE;
}
constexpr uint32_t kSize = 32;
} // namespace

int main(int argc, char** argv) {
    bool fault = false, no_gs = false, flat = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--fault")
            fault = true;
        else if (std::string(argv[i]) == "--no-gs")
            no_gs = true;
        else if (std::string(argv[i]) == "--flat")
            flat = true;
    }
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
    if (!phys)
        die(77, "no discrete GPU");
    VkPhysicalDeviceFeatures2 f2{};
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    vkGetPhysicalDeviceFeatures2(phys, &f2);
    if (!f2.features.geometryShader)
        die(77, "no geometry shader");
    auto f13 = vk<VkPhysicalDeviceVulkan13Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
    f13.dynamicRendering = VK_TRUE;
    VkPhysicalDeviceFeatures2 en{};
    en.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    en.pNext = &f13;
    en.features.geometryShader = VK_TRUE;
    float prio = 1;
    auto qci = vk<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
    qci.queueFamilyIndex = 0;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    auto dci = vk<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &en);
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    VkDevice device{};
    check(vkCreateDevice(phys, &dci, nullptr, &device), "vkCreateDevice");
    volkLoadDevice(device);
    VkQueue queue{};
    vkGetDeviceQueue(device, 0, 0, &queue);
    VkPhysicalDeviceMemoryProperties mem{};
    vkGetPhysicalDeviceMemoryProperties(phys, &mem);
    auto find = [&](uint32_t bits, VkMemoryPropertyFlags want) {
        for (uint32_t i = 0; i < mem.memoryTypeCount; ++i)
            if ((bits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & want) == want)
                return i;
        die(77, "no memory type");
    };
    // Target image and readback buffer.
    auto imci = vk<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    imci.imageType = VK_IMAGE_TYPE_2D;
    imci.format = VK_FORMAT_R8G8B8A8_UNORM;
    imci.extent = {kSize, kSize, 1};
    imci.mipLevels = imci.arrayLayers = 1;
    imci.samples = VK_SAMPLE_COUNT_1_BIT;
    imci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage image{};
    check(vkCreateImage(device, &imci, nullptr, &image), "vkCreateImage");
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device, image, &req);
    auto mai = vk<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = find(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory imem{};
    check(vkAllocateMemory(device, &mai, nullptr, &imem), "alloc image");
    check(vkBindImageMemory(device, image, imem, 0), "bind image");
    auto vci = vk<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    vci.image = image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = VK_FORMAT_R8G8B8A8_UNORM;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view{};
    check(vkCreateImageView(device, &vci, nullptr, &view), "view");
    auto bci = vk<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    bci.size = kSize * kSize * 4;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer rb{};
    check(vkCreateBuffer(device, &bci, nullptr, &rb), "buffer");
    vkGetBufferMemoryRequirements(device, rb, &req);
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = find(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory bmem{};
    check(vkAllocateMemory(device, &mai, nullptr, &bmem), "alloc buffer");
    check(vkBindBufferMemory(device, rb, bmem, 0), "bind buffer");
    void* map = nullptr;
    check(vkMapMemory(device, bmem, 0, VK_WHOLE_SIZE, 0, &map), "map");
    // Pipeline: VS (push constants) [GS] FS.
    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT, 0, 144};
    auto plci = vk<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &range;
    VkPipelineLayout layout{};
    check(vkCreatePipelineLayout(device, &plci, nullptr, &layout), "layout");
    auto mod = [&](const uint32_t* w, size_t bytes) {
        auto ci = vk<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        ci.codeSize = bytes;
        ci.pCode = w;
        VkShaderModule m{};
        check(vkCreateShaderModule(device, &ci, nullptr, &m), "shader module");
        return m;
    };
    VkShaderModule vs = mod(rect_vs, sizeof rect_vs), gs = mod(rect_gs, sizeof rect_gs),
                 fs = flat ? mod(rect_flat_fs, sizeof rect_flat_fs) : mod(rect_fs, sizeof rect_fs);
    VkPipelineShaderStageCreateInfo stages[3]{};
    uint32_t sc = 0;
    auto stage = [&](VkShaderStageFlagBits s, VkShaderModule m) {
        stages[sc] = vk<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
        stages[sc].stage = s;
        stages[sc].module = m;
        stages[sc].pName = "main";
        ++sc;
    };
    stage(VK_SHADER_STAGE_VERTEX_BIT, vs);
    if (!no_gs)
        stage(VK_SHADER_STAGE_GEOMETRY_BIT, gs);
    stage(VK_SHADER_STAGE_FRAGMENT_BIT, fs);
    auto vin = vk<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    auto ia = vk<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    auto vp = vk<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    VkViewport viewport{0, 0, kSize, kSize, 0, 1};
    VkRect2D scissor{{0, 0}, {kSize, kSize}};
    vp.viewportCount = vp.scissorCount = 1;
    vp.pViewports = &viewport;
    vp.pScissors = &scissor;
    auto rs = vk<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1;
    auto ms = vk<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState att{};
    att.colorWriteMask = 15;
    auto cb = vk<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    cb.attachmentCount = 1;
    cb.pAttachments = &att;
    VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;
    auto pr = vk<VkPipelineRenderingCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
    pr.colorAttachmentCount = 1;
    pr.pColorAttachmentFormats = &fmt;
    auto gci = vk<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &pr);
    gci.stageCount = sc;
    gci.pStages = stages;
    gci.pVertexInputState = &vin;
    gci.pInputAssemblyState = &ia;
    gci.pViewportState = &vp;
    gci.pRasterizationState = &rs;
    gci.pMultisampleState = &ms;
    gci.pColorBlendState = &cb;
    gci.layout = layout;
    VkPipeline pipeline{};
    check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gci, nullptr, &pipeline), "pipeline");
    // Vertices (NDC): v0 top-left, v1 bottom-left, v2 bottom-right of the rectangle [-0.5, 0.5]^2
    // (Vulkan: y down, so "top" is y = -0.5 here; the geometry only needs v1 between v0 and v2).
    struct Push {
        float pos[3][4], a0[3][4], a1[3][4];
    } push = {{{-0.5f, -0.5f, 0, 1}, {-0.5f, 0.5f, 0, 1}, {0.5f, 0.5f, 0, 1}},
              {{0.0f, 0.0f, 0, 0}, {0.0f, 1.0f, 0, 0}, {1.0f, 1.0f, 0, 0}},
              {{0.2f, 0.7f, 0, 0}, {0.4f, 0.1f, 0, 0}, {0.9f, 0.5f, 0, 0}}};
    auto cpi = vk<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    VkCommandPool pool{};
    check(vkCreateCommandPool(device, &cpi, nullptr, &pool), "pool");
    auto cbai = vk<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    cbai.commandPool = pool;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cmd{};
    check(vkAllocateCommandBuffers(device, &cbai, &cmd), "cmd");
    auto bi = vk<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    check(vkBeginCommandBuffer(cmd, &bi), "begin");
    auto ib = vk<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
    ib.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ib.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = image;
    ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
    auto ca = vk<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    ca.imageView = view;
    ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    ca.clearValue.color = {{0.0f, 0.0f, 0.0f, 0.0f}};
    auto ri = vk<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    ri.renderArea = {{0, 0}, {kSize, kSize}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &ca;
    vkCmdBeginRendering(cmd, &ri);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof push, &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
    ib.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    ib.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {kSize, kSize, 1};
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb, 1, &copy);
    check(vkEndCommandBuffer(cmd), "end");
    auto si = vk<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    check(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE), "submit");
    check(vkQueueWaitIdle(queue), "wait");
    // Reference.
    const auto* px = static_cast<const uint8_t*>(map);
    auto fbx = [](float ndc) { return (ndc + 1.0f) * 0.5f * kSize; };
    float vx[3], vy[3];
    for (int i = 0; i < 3; ++i) {
        vx[i] = fbx(push.pos[i][0]);
        vy[i] = fbx(push.pos[i][1]);
    }
    const float e1x = vx[1] - vx[0], e1y = vy[1] - vy[0], e2x = vx[2] - vx[1], e2y = vy[2] - vy[1];
    const float det = e1x * e2y - e1y * e2x;
    size_t covered = 0, bad = 0, wrong_cover = 0;
    int max_diff = 0;
    for (uint32_t y = 0; y < kSize; ++y)
        for (uint32_t x = 0; x < kSize; ++x) {
            const float dx = static_cast<float>(x) + 0.5f - vx[0], dy = static_cast<float>(y) + 0.5f - vy[0];
            const float a = (dx * e2y - dy * e2x) / det, b = (e1x * dy - e1y * dx) / det;
            const float margin = 0.01f;
            if (std::fabs(a) < margin || std::fabs(a - 1) < margin || std::fabs(b) < margin || std::fabs(b - 1) < margin) {
                if (a > -1 && a < 2 && b > -1 && b < 2) // near an edge of the rectangle: only the
                    die(1, "a pixel center lies on an edge: change the test rectangle"); // test geometry
            }
            const bool in = a >= 0 && a <= 1 && b >= 0 && b <= 1;
            uint8_t want[4] = {0, 0, 0, 0};
            if (in) {
                ++covered;
                const float u = 0.0f + a * (0.0f - 0.0f) + b * 1.0f;  // a0.x: 0, 0, 1
                const float v = 0.0f + a * 1.0f + b * 0.0f;           // a0.y: 0, 1, 1
                const float w = 0.2f + a * (0.4f - 0.2f) + b * (0.9f - 0.4f);
                auto un = [](float f) { return static_cast<uint8_t>(std::floor(std::fmin(std::fmax(f, 0.0f), 1.0f) * 255.0f + 0.5f)); };
                // a0.x: v0 0, v1 0, v2 1 -> along (a,b): 0 + a (0 - 0) + b (1 - 0); a0.y: 0, 1, 1.
                want[0] = un(u);
                want[1] = un(v);
                want[2] = un(w);
                want[3] = 255;
                if (flat) { // rect_flat.frag: (a0.x smooth, a1.x flat, a1.y flat copy, 1)
                    want[1] = un(push.a1[0][0]);
                    want[2] = un(push.a1[0][1]);
                }
            }
            if (fault && x == 16 && y == 16)
                want[0] ^= 0x40;
            const uint8_t* got = px + 4 * (y * kSize + x);
            for (int c = 0; c < 4; ++c) {
                const int d = std::abs(static_cast<int>(got[c]) - static_cast<int>(want[c]));
                max_diff = d > max_diff ? d : max_diff;
                if (d > 1) {
                    if (bad++ < 6)
                        std::printf("pixel (%u,%u) channel %d: GPU %u, expected %u\n", x, y, c, got[c], want[c]);
                    if (in != (got[3] == 255))
                        ++wrong_cover;
                }
            }
        }
    std::printf("covered pixels (reference) %zu; channels differing by more than 1: %zu (wrong coverage %zu); largest difference %d; validation messages %u\n",
                covered, bad, wrong_cover, max_diff, g_messages);
    const bool pass = bad == 0 && g_messages == 0 && covered == 16 * 16 - 0;
    std::printf("result %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
