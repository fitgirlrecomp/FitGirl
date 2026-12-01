// Generic graphics execution over the same command buffers and retirement owners as compute.
// The explicit bridge is declared in xruntime_graphics.h; no console PSO layout is inferred.
#include <rt/diag.hpp>
#include <rt/guid.hpp>
#include <rt/spirv_stage.hpp>
#include <rt/texture_swizzle.hpp>

#include "../include/xruntime_graphics.h"
#include "objects.hpp"
#include "stats.hpp"
#include "recording.hpp"
extern "C" {
__declspec(dllimport) void* GetProcessHeap();
__declspec(dllimport) void* HeapAlloc(void*, rt::DWORD, size_t);
__declspec(dllimport) rt::BOOL HeapFree(void*, rt::DWORD, void*);
}
namespace d3d {
namespace {
using namespace rt::com;
constexpr HRESULT fail = static_cast<HRESULT>(0x80004005);
enum Kind { pipeline_kind, image_kind, sampler_kind, pool_kind, commands_kind };
struct Gpu {
    Object header;
    uint32_t refs;
    Kind kind;
    Object* root;
    VkPipeline pipeline;
    VkPipelineLayout layout;
    VkDescriptorSetLayout set_layout;
    VkImage image;
    VkImageView view;
    VkDeviceMemory memory;
    VkSampler sampler;
    VkDescriptorPool pool;
    VkCommandPool commands;
    VkBuffer buffer; // image_kind: the staging buffer of gathered texels (texture_image)
    VkDeviceMemory staging_memory; // its memory
    VkBuffer detiled; // image_kind: rows of detiled texels (texture_image, tiled T#s)
    VkDeviceMemory detiled_memory; // its memory
    XrgPipelineDesc desc;
    XrgImageDesc image_desc;
    bool borrowed; // image: the VkImage and its memory belong to `root` (a title resource)
    bool rdna;     // pipeline made from translated RDNA2 stages (no vertex input)
    bool rect_list;
};
constinit void* gpu_vtable[kSlots]{};
uint32_t add_ref(Gpu* p) {
    return __atomic_add_fetch(&p->refs, 1, __ATOMIC_RELAXED);
}
uint32_t release(Gpu* p) {
    const uint32_t left = __atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL);
    if (!left) {
        const auto& b = vkb::get();
        if (p->pipeline)
            b.destroy_pipeline(b.device, p->pipeline, nullptr);
        if (p->layout)
            b.destroy_pipeline_layout(b.device, p->layout, nullptr);
        if (p->set_layout)
            b.destroy_descriptor_set_layout(b.device, p->set_layout, nullptr);
        if (p->pool)
            b.destroy_descriptor_pool(b.device, p->pool, nullptr);
        if (p->commands)
            b.destroy_command_pool(b.device, p->commands, nullptr);
        if (p->sampler)
            b.destroy_sampler(b.device, p->sampler, nullptr);
        if (p->view)
            b.destroy_image_view(b.device, p->view, nullptr);
        if (p->image && !p->borrowed)
            b.destroy_image(b.device, p->image, nullptr);
        if (p->buffer)
            b.destroy_buffer(b.device, p->buffer, nullptr);
        if (p->staging_memory)
            b.free_memory(b.device, p->staging_memory, nullptr);
        if (p->detiled)
            b.destroy_buffer(b.device, p->detiled, nullptr);
        if (p->detiled_memory)
            b.free_memory(b.device, p->detiled_memory, nullptr);
        if (p->memory && !p->borrowed)
            b.free_memory(b.device, p->memory, nullptr);
        if (p->root) {
            using Release = uint32_t (*)(Object*);
            reinterpret_cast<Release>(p->root->vtable[2])(p->root);
        }
        HeapFree(GetProcessHeap(), 0, p);
    }
    return left;
}
HRESULT query(Gpu* p, const void* iid, void** out) {
    if (!out)
        return kPointer;
    *out = nullptr;
    if (!iid || (!rt::same(iid, rt::kIUnknown) &&
                 !(p->kind == pipeline_kind &&
                   (rt::same(iid, rt::guid("765a30f3-f624-4c6f-a828-ace948622445")) ||
                    rt::same(iid, rt::guid("c4fec28f-7966-4e95-9f94-f431cb56c3b8")) ||
                    rt::same(iid, rt::guid("905db94b-a00c-4140-9df5-2b64ca9ea357"))))))
        return kNoInterface;
    add_ref(p);
    *out = p;
    return kOk;
}
Gpu* object(void* p, Kind kind) {
    auto* g = static_cast<Gpu*>(p);
    return g && g->header.vtable == gpu_vtable && g->kind == kind ? g : nullptr;
}
HRESULT gpu_get_device(Gpu*, const void* iid, void** out) {
    using Query = HRESULT (*)(Object*, const void*, void**);
    auto* d = device();
    return reinterpret_cast<Query>(d->vtable[0])(d, iid, out);
}
HRESULT gpu_cached_blob(Gpu*, void** out) {
    if (!out)
        return kPointer;
    *out = nullptr;
    return static_cast<HRESULT>(0x80004001);
}
Gpu* make(Kind kind) {
    static constinit uint32_t once = 0;
    init_vtable_once(gpu_vtable, &once, [](void** v) {
        v[0] = reinterpret_cast<void*>(&query);
        v[1] = reinterpret_cast<void*>(&add_ref);
        v[2] = reinterpret_cast<void*>(&release);
        v[6] = reinterpret_cast<void*>(&object_set_name);
        v[7] = reinterpret_cast<void*>(&gpu_get_device);
        v[8] = reinterpret_cast<void*>(&gpu_cached_blob);
    });
    auto* p = static_cast<Gpu*>(HeapAlloc(GetProcessHeap(), 8, sizeof(Gpu)));
    if (p) {
        p->header = {gpu_vtable, "d3d12_xs.dll", "graphics-object", &rt::kIUnknown};
        p->refs = 1;
        p->kind = kind;
    }
    return p;
}
HRESULT rejected(CommandList* l, const char* why) {
    if (l && l->recording)
        l->ownership->valid = false;
    rt::Line().str("d3d12_xs.dll: graphics refused: ").str(why).emit();
    return fail;
}
// A draw refused before it is recorded: the command buffer stays consistent (at most a pipeline
// bind and push constants were recorded for it), so only that draw is dropped. rejected() marks
// the whole recording invalid, which made Close / Execute drop every other draw of the list (boot
// s14: 15438 bridge draws refused for incomplete state took whole lists, and with them the frames,
// down with them).
void skipped(const char* why) {
    static constinit uint64_t n = 0;
    stats::add(stats::kGraphicsDrawsSkipped);
    if (rt::should_log(rt::bump(&n), 16))
        rt::Line().str("d3d12_xs.dll: graphics draw skipped: ").str(why).emit();
}
HRESULT error(const char* where, VkResult result) {
    rt::Line().str("d3d12_xs.dll: graphics Vulkan failure ").str(where).kv("result", result).emit();
    return fail;
}
uint32_t memory_type(uint32_t bits) {
    const auto& b = vkb::get();
    for (uint32_t i = 0; i < b.memory.memoryTypeCount; ++i)
        if (bits & (1u << i))
            return i;
    return ~0u;
}
bool finite(float x) {
    return x == x && x <= 3.402823466e+38F && x >= -3.402823466e+38F;
}
bool shader_valid(const XrgShader& s) {
    return s.words && (reinterpret_cast<uint64_t>(s.words) & 3) == 0 && s.bytes >= 20 &&
           (s.bytes & 3) == 0 && s.bytes <= UINT32_MAX && s.words[0] == 0x07230203 && s.entry &&
           s.entry[0];
}
} // namespace
struct GraphicsState {
    Gpu *pipeline, *color, *depth, *texture, *sampler;
    VkBuffer vertex, index;
    uint64_t vertex_offset, index_offset;
    uint32_t vertex_bytes, stride, index_bytes, index_size;
    bool rendering, viewport, scissor, constants;
    uint32_t topology;
    uint8_t push[128];
};
namespace {
GraphicsState* state(CommandList* l) {
    if (!l || !l->recording || !l->ownership->valid)
        return nullptr;
    if (!l->graphics)
        l->graphics =
            static_cast<GraphicsState*>(HeapAlloc(GetProcessHeap(), 8, sizeof(GraphicsState)));
    if (!l->graphics)
        rejected(l, "graphics state allocation");
    return l->graphics;
}
bool hold(CommandList* l, const void* obj) {
    if (!recording_hold(l->ownership, obj)) {
        rejected(l, "retention allocation");
        return false;
    }
    return true;
}
bool outside(CommandList* l) {
    auto* s = state(l);
    return s && !s->rendering;
}
VkImageAspectFlags aspect(const Gpu* image) {
    return image->image_desc.format == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                            : VK_IMAGE_ASPECT_COLOR_BIT;
}
bool image_layout(const Gpu* image, uint32_t layout, bool source) {
    const uint32_t usage = image->image_desc.usage;
    switch (layout) {
    case VK_IMAGE_LAYOUT_UNDEFINED:
        return source;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
        return (usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
        return (usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        return (usage & VK_IMAGE_USAGE_SAMPLED_BIT) != 0;
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        return (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        return (usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;
    default:
        return false;
    }
}
bool descriptors(CommandList* l, GraphicsState* s) {
    Gpu* p = s->pipeline;
    if (!p->desc.textured)
        return true;
    if (!s->texture || !s->sampler || s->texture == s->color || s->texture == s->depth)
        return false;
    auto* snapshot = make(pool_kind);
    if (!snapshot)
        return false;
    const auto& b = vkb::get();
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1},
                                    {VK_DESCRIPTOR_TYPE_SAMPLER, 1}};
    VkDescriptorPoolCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    ci.maxSets = 1;
    ci.poolSizeCount = 2;
    ci.pPoolSizes = sizes;
    VkResult r = b.create_descriptor_pool(b.device, &ci, nullptr, &snapshot->pool);
    VkDescriptorSet set{};
    if (r == VK_SUCCESS) {
        VkDescriptorSetAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool = snapshot->pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &p->set_layout;
        r = b.allocate_descriptor_sets(b.device, &ai, &set);
    }
    if (r != VK_SUCCESS || !hold(l, snapshot)) {
        release(snapshot);
        return false;
    }
    VkDescriptorImageInfo image{};
    image.imageView = s->texture->view;
    image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDescriptorImageInfo sampler{};
    sampler.sampler = s->sampler->sampler;
    VkWriteDescriptorSet writes[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
    }
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[0].pImageInfo = &image;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    writes[1].pImageInfo = &sampler;
    b.update_descriptor_sets(b.device, 2, writes, 0, nullptr);
    b.cmd_bind_descriptor_sets(l->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->layout, 0, 1, &set, 0,
                               nullptr);
    release(snapshot);
    return true;
}
bool draw_state(CommandList* l) {
    auto* s = state(l);
    if (!s || !s->rendering || !s->pipeline || !s->vertex || !s->viewport || !s->scissor)
        return skipped("draw state incomplete"), false;
    const auto& d = s->pipeline->desc;
    if ((s->topology && s->topology != d.topology) || d.stride != s->stride ||
        d.color_format != s->color->image_desc.format ||
        d.depth_format != (s->depth ? s->depth->image_desc.format : 0) ||
        (d.push_bytes && !s->constants))
        return skipped("pipeline/attachment/vertex/constant mismatch"), false;
    l->ownership->indirect_addresses = true;
    if (!retain_gpu_allocations(l->ownership))
        return rejected(l, "indirect retention"), false;
    const auto& b = vkb::get();
    b.cmd_bind_pipeline(l->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s->pipeline->pipeline);
    if (!descriptors(l, s))
        return skipped("texture/sampler descriptor"), false;
    if (d.push_bytes)
        b.cmd_push_constants(l->cb, s->pipeline->layout,
                             VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                             d.push_bytes, s->push);
    return true;
}
} // namespace
bool graphics_pipeline_known(const void* pipeline) {
    return object(const_cast<void*>(pipeline), pipeline_kind) != nullptr;
}
bool graphics_try_set_pipeline(CommandList* l, const void* pipeline) {
    if (!graphics_pipeline_known(pipeline)) {
        if (l->graphics)
            l->graphics->pipeline = nullptr;
        return false;
    }
    auto* next = object(const_cast<void*>(pipeline), pipeline_kind);
    auto* old = l->graphics ? l->graphics->pipeline : nullptr;
    const bool preserve = l->graphics && l->graphics->constants && old && next->root &&
                          old->root == next->root && old->desc.push_bytes == next->desc.push_bytes;
    if (XRuntimeSetGraphicsPipeline(l, const_cast<void*>(pipeline)) == 0 && preserve)
        l->graphics->constants = true;
    return true;
}

bool graphics_pipeline_attach_root(void* pipeline, void* root) {
    auto* p = object(pipeline, pipeline_kind);
    if (!p || p->root || !root)
        return false;
    using AddRef = uint32_t (*)(Object*);
    auto* owner = static_cast<Object*>(root);
    reinterpret_cast<AddRef>(owner->vtable[1])(owner);
    p->root = owner;
    return true;
}
void graphics_viewports(CommandList* l, uint32_t count, const void* p) {
    if (count != 1) {
        rejected(l, "only one viewport supported");
        return;
    }
    XRuntimeSetViewport(l, static_cast<const XrgViewport*>(p));
}
void graphics_scissors(CommandList* l, uint32_t count, const void* p) {
    if (count != 1) {
        rejected(l, "only one scissor supported");
        return;
    }
    XRuntimeSetScissor(l, static_cast<const XrgScissor*>(p));
}
void graphics_topology(CommandList* l, uint32_t topology) {
    auto* s = state(l);
    if (!s || (topology != 4 && topology != 5)) {
        rejected(l, "unsupported IA topology");
        return;
    }
    s->topology =
        topology == 4 ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
}
void graphics_destroy(CommandList* l) {
    if (l->graphics)
        HeapFree(GetProcessHeap(), 0, l->graphics);
}
void graphics_reset(CommandList* l) {
    if (l->graphics)
        *l->graphics = {};
}
bool graphics_bridge_pipeline_bound(const CommandList* l) {
    return l->graphics && l->graphics->pipeline;
}
bool graphics_active(const CommandList* l) {
    return l->graphics && l->graphics->rendering;
}
void graphics_close(CommandList* l) {
    if (graphics_active(l)) {
        vkb::get().cmd_end_rendering(l->cb);
        l->graphics->rendering = false;
        rejected(l, "Close with unfinished rendering");
    }
}
void graphics_draw(CommandList* l, uint32_t count, uint32_t instances, uint32_t first,
                   uint32_t first_instance) {
    if (!count || !instances)
        return;
    if (!draw_state(l))
        return;
    auto* s = l->graphics;
    if ((uint64_t{first} + count) * s->stride > s->vertex_bytes) {
        rejected(l, "Draw vertex range");
        return;
    }
    vkb::get().cmd_draw(l->cb, count, instances, first, first_instance);
}
void graphics_draw_indexed(CommandList* l, uint32_t count, uint32_t instances, uint32_t first,
                           int32_t base, uint32_t first_instance) {
    if (!count || !instances)
        return;
    if (!draw_state(l))
        return;
    auto* s = l->graphics;
    if (!s->index || (uint64_t{first} + count) * s->index_size > s->index_bytes) {
        rejected(l, "DrawIndexed index range");
        return;
    }
    vkb::get().cmd_draw_indexed(l->cb, count, instances, first, base, first_instance);
}
} // namespace d3d
using namespace d3d;
extern "C" int32_t XRuntimeCreateGraphicsPipeline(const XrgPipelineDesc* d, void** out) {
    if (!out)
        return rt::com::kPointer;
    *out = nullptr;
    if (!d || d->size != sizeof(*d) || d->version != XRG_VERSION || !vkb::init())
        return fail;
    const auto& b = vkb::get();
    if (!b.graphics || !b.robust_buffers ||
        !rt::spirv_entry_stage(d->vertex.words, d->vertex.bytes, d->vertex.entry, 1) ||
        !rt::spirv_entry_stage(d->fragment.words, d->fragment.bytes, d->fragment.entry, 16) ||
        !shader_valid(d->vertex) || !shader_valid(d->fragment) || !d->stride ||
        d->stride > b.limits.maxVertexInputBindingStride || !d->attribute_count ||
        d->attribute_count > 8 || d->attribute_count > b.limits.maxVertexInputAttributes ||
        (d->topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST &&
         d->topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP) ||
        d->cull_mode > 3 || d->front_face > 1 || d->color_format != VK_FORMAT_R8G8B8A8_UNORM ||
        (d->depth_format && d->depth_format != VK_FORMAT_D32_SFLOAT) || d->depth_test > 1 ||
        d->depth_write > 1 || (d->depth_write && !d->depth_test) ||
        (d->depth_test && !d->depth_format) || d->depth_compare > 7 || d->blend_enable > 1 ||
        d->src_blend > 9 || d->dst_blend > 9 || d->src_alpha > 9 || d->dst_alpha > 9 ||
        d->blend_op > 4 || d->alpha_op > 4 || d->textured > 1 || (d->push_bytes & 3) ||
        d->push_bytes > 128 || d->push_bytes > b.max_push_constants)
        return fail;
    VkVertexInputAttributeDescription attributes[8]{};
    for (uint32_t i = 0; i < d->attribute_count; ++i) {
        const auto& a = d->attributes[i];
        uint32_t bytes = a.format == VK_FORMAT_R32G32_SFLOAT         ? 8
                         : a.format == VK_FORMAT_R32G32B32_SFLOAT    ? 12
                         : a.format == VK_FORMAT_R32G32B32A32_SFLOAT ? 16
                                                                     : 0;
        if (!bytes || (a.offset & 3) || a.offset > d->stride || bytes > d->stride - a.offset ||
            a.offset > b.limits.maxVertexInputAttributeOffset ||
            a.location >= b.limits.maxVertexInputAttributes)
            return fail;
        for (uint32_t j = 0; j < i; ++j)
            if (attributes[j].location == a.location)
                return fail;
        attributes[i] = {a.location, 0, static_cast<VkFormat>(a.format), a.offset};
    }
    Gpu* p = make(pipeline_kind);
    if (!p)
        return rt::com::kOutOfMemory;
    p->desc = *d;
    p->desc.vertex = {};
    p->desc.fragment = {};
    VkResult r = VK_SUCCESS;
    if (d->textured) {
        VkDescriptorSetLayoutBinding bindings[] = {
            {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
        VkDescriptorSetLayoutCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        ci.bindingCount = 2;
        ci.pBindings = bindings;
        r = b.create_descriptor_set_layout(b.device, &ci, nullptr, &p->set_layout);
    }
    VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                             d->push_bytes};
    VkPipelineLayoutCreateInfo layout{};
    layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout.setLayoutCount = d->textured ? 1 : 0;
    layout.pSetLayouts = &p->set_layout;
    layout.pushConstantRangeCount = d->push_bytes ? 1 : 0;
    layout.pPushConstantRanges = &push;
    if (r == VK_SUCCESS)
        r = b.create_pipeline_layout(b.device, &layout, nullptr, &p->layout);
    VkShaderModule modules[2]{};
    VkPipelineShaderStageCreateInfo stages[2]{};
    const XrgShader shaders[] = {d->vertex, d->fragment};
    const uint64_t table = va_table_device_address();
    VkSpecializationMapEntry table_entry{100, 0, 8};
    VkSpecializationInfo spec{1, &table_entry, 8, &table};
    for (uint32_t i = 0; i < 2 && r == VK_SUCCESS; ++i) {
        VkShaderModuleCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        ci.codeSize = shaders[i].bytes;
        ci.pCode = shaders[i].words;
        r = b.create_shader_module(b.device, &ci, nullptr, &modules[i]);
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        stages[i].module = modules[i];
        stages[i].pName = shaders[i].entry;
        stages[i].pSpecializationInfo = table ? &spec : nullptr;
    }
    VkVertexInputBindingDescription binding{0, d->stride, VK_VERTEX_INPUT_RATE_VERTEX};
    VkPipelineVertexInputStateCreateInfo vertex{};
    vertex.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertex.vertexBindingDescriptionCount = 1;
    vertex.pVertexBindingDescriptions = &binding;
    vertex.vertexAttributeDescriptionCount = d->attribute_count;
    vertex.pVertexAttributeDescriptions = attributes;
    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = static_cast<VkPrimitiveTopology>(d->topology);
    VkPipelineViewportStateCreateInfo viewport{};
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = d->cull_mode;
    raster.frontFace = static_cast<VkFrontFace>(d->front_face);
    raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depth.depthTestEnable = d->depth_test;
    depth.depthWriteEnable = d->depth_write;
    depth.depthCompareOp = static_cast<VkCompareOp>(d->depth_compare);
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.blendEnable = d->blend_enable;
    attachment.srcColorBlendFactor = static_cast<VkBlendFactor>(d->src_blend);
    attachment.dstColorBlendFactor = static_cast<VkBlendFactor>(d->dst_blend);
    attachment.colorBlendOp = static_cast<VkBlendOp>(d->blend_op);
    attachment.srcAlphaBlendFactor = static_cast<VkBlendFactor>(d->src_alpha);
    attachment.dstAlphaBlendFactor = static_cast<VkBlendFactor>(d->dst_alpha);
    attachment.alphaBlendOp = static_cast<VkBlendOp>(d->alpha_op);
    attachment.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = 1;
    blend.pAttachments = &attachment;
    VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamic_states;
    const auto color = static_cast<VkFormat>(d->color_format);
    VkPipelineRenderingCreateInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &color;
    rendering.depthAttachmentFormat = static_cast<VkFormat>(d->depth_format);
    VkGraphicsPipelineCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    ci.pNext = &rendering;
    ci.stageCount = 2;
    ci.pStages = stages;
    ci.pVertexInputState = &vertex;
    ci.pInputAssemblyState = &assembly;
    ci.pViewportState = &viewport;
    ci.pRasterizationState = &raster;
    ci.pMultisampleState = &ms;
    ci.pDepthStencilState = &depth;
    ci.pColorBlendState = &blend;
    ci.pDynamicState = &dynamic;
    ci.layout = p->layout;
    if (r == VK_SUCCESS)
        r = b.create_graphics_pipelines(b.device, VK_NULL_HANDLE, 1, &ci, nullptr, &p->pipeline);
    for (auto m : modules)
        if (m)
            b.destroy_shader_module(b.device, m, nullptr);
    if (r != VK_SUCCESS) {
        release(p);
        return error("CreateGraphicsPipelines", r);
    }
    *out = p;
    return 0;
}
extern "C" int32_t XRuntimeCreateImage(const XrgImageDesc* d, void** out) {
    if (!out)
        return rt::com::kPointer;
    *out = nullptr;
    if (!d || d->size != sizeof(*d) || !vkb::init())
        return fail;
    const auto& b = vkb::get();
    const uint32_t allowed = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                             VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                             VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (!b.graphics || !d->width || !d->height || d->width > b.max_image_dimension_2d ||
        d->height > b.max_image_dimension_2d || !d->usage ||
        !(d->usage & (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                      VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) ||
        (d->usage & ~allowed) ||
        (d->format != VK_FORMAT_R8G8B8A8_UNORM && d->format != VK_FORMAT_D32_SFLOAT) ||
        (d->format == VK_FORMAT_D32_SFLOAT
             ? (d->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
             : (d->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)))
        return fail;
    auto* p = make(image_kind);
    if (!p)
        return rt::com::kOutOfMemory;
    p->image_desc = *d;
    VkImageCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = static_cast<VkFormat>(d->format);
    ci.extent = {d->width, d->height, 1};
    ci.mipLevels = ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = d->usage;
    VkResult r = b.create_image(b.device, &ci, nullptr, &p->image);
    if (r == VK_SUCCESS) {
        VkMemoryRequirements req{};
        b.image_requirements(b.device, p->image, &req);
        VkMemoryAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = memory_type(req.memoryTypeBits);
        r = ai.memoryTypeIndex == ~0u ? VK_ERROR_FEATURE_NOT_PRESENT
                                      : b.allocate_memory(b.device, &ai, nullptr, &p->memory);
        if (r == VK_SUCCESS)
            r = b.bind_image(b.device, p->image, p->memory, 0);
    }
    if (r == VK_SUCCESS) {
        VkImageViewCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vi.image = p->image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = ci.format;
        vi.subresourceRange = {aspect(p), 0, 1, 0, 1};
        r = b.create_image_view(b.device, &vi, nullptr, &p->view);
    }
    if (r != VK_SUCCESS) {
        release(p);
        return error("CreateImage", r);
    }
    *out = p;
    return 0;
}
extern "C" int32_t XRuntimeCreateSampler(const XrgSamplerDesc* d, void** out) {
    if (!out)
        return rt::com::kPointer;
    *out = nullptr;
    if (!d || d->size != sizeof(*d) || d->filter > 1 || d->address_mode > 2 || !vkb::init())
        return fail;
    auto* p = make(sampler_kind);
    if (!p)
        return rt::com::kOutOfMemory;
    VkSamplerCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    ci.minFilter = ci.magFilter = static_cast<VkFilter>(d->filter);
    ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = ci.addressModeV = ci.addressModeW =
        static_cast<VkSamplerAddressMode>(d->address_mode);
    const auto& b = vkb::get();
    VkResult r = b.create_sampler(b.device, &ci, nullptr, &p->sampler);
    if (r != VK_SUCCESS) {
        release(p);
        return error("CreateSampler", r);
    }
    *out = p;
    return 0;
}
extern "C" int32_t XRuntimeTransitionImage(void* list, void* img, uint32_t old_layout,
                                           uint32_t new_layout) {
    auto* l = static_cast<CommandList*>(list);
    auto* p = object(img, image_kind);
    if (!outside(l) || !p || !image_layout(p, old_layout, true) ||
        !image_layout(p, new_layout, false))
        return rejected(l, "image transition");
    if (!hold(l, p))
        return fail;
    VkImageMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    barrier.srcStageMask =
        old_layout == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    barrier.srcAccessMask = old_layout == VK_IMAGE_LAYOUT_UNDEFINED
                                ? 0
                                : (VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    barrier.oldLayout = static_cast<VkImageLayout>(old_layout);
    barrier.newLayout = static_cast<VkImageLayout>(new_layout);
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = p->image;
    barrier.subresourceRange = {aspect(p), 0, 1, 0, 1};
    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &barrier;
    vkb::get().cmd_pipeline_barrier2(l->cb, &dep);
    return 0;
}
namespace {
int32_t copy_image(void* list, void* img, uint64_t address, uint64_t bytes, bool upload) {
    auto* l = static_cast<CommandList*>(list);
    auto* p = object(img, image_kind);
    VkBuffer buffer{};
    uint64_t offset = 0;
    const uint64_t required = p ? uint64_t{p->image_desc.width} * p->image_desc.height * 4 : 0;
    const uint32_t usage =
        upload ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (!outside(l) || !p || p->image_desc.format != VK_FORMAT_R8G8B8A8_UNORM ||
        !(p->image_desc.usage & usage) || !required || required != bytes ||
        !va_to_buffer(address, bytes, &buffer, &offset, l->ownership) || (offset & 3))
        return rejected(l, "image copy range");
    if (!hold(l, p))
        return fail;
    VkBufferImageCopy region{};
    region.bufferOffset = offset;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {p->image_desc.width, p->image_desc.height, 1};
    const auto& b = vkb::get();
    if (upload)
        b.cmd_copy_buffer_to_image(l->cb, buffer, p->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                                   &region);
    else
        b.cmd_copy_image_to_buffer(l->cb, p->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1,
                                   &region);
    return 0;
}
} // namespace
extern "C" int32_t XRuntimeUploadImage(void* l, void* i, uint64_t a, uint64_t n) {
    return copy_image(l, i, a, n, true);
}
extern "C" int32_t XRuntimeReadImage(void* l, void* i, uint64_t a, uint64_t n) {
    return copy_image(l, i, a, n, false);
}
extern "C" int32_t XRuntimeSetGraphicsPipeline(void* list, void* pipeline) {
    auto* l = static_cast<CommandList*>(list);
    auto* s = state(l);
    auto* p = object(pipeline, pipeline_kind);
    if (!s || !p)
        return rejected(l, "graphics pipeline");
    if (!hold(l, p))
        return fail;
    s->pipeline = p;
    s->constants = false;
    return 0;
}
extern "C" int32_t XRuntimeSetTexture(void* list, void* image, void* sampler) {
    auto* l = static_cast<CommandList*>(list);
    auto* s = state(l);
    auto* i = object(image, image_kind);
    auto* p = object(sampler, sampler_kind);
    if (!s || !i || !p || !(i->image_desc.usage & VK_IMAGE_USAGE_SAMPLED_BIT) ||
        i->image_desc.format != VK_FORMAT_R8G8B8A8_UNORM)
        return rejected(l, "texture/sampler");
    if (!hold(l, i) || !hold(l, p))
        return fail;
    s->texture = i;
    s->sampler = p;
    return 0;
}
extern "C" int32_t XRuntimeSetVertexBuffer(void* list, const XrgVertexView* v) {
    auto* l = static_cast<CommandList*>(list);
    auto* s = state(l);
    VkBuffer buffer{};
    uint64_t offset = 0;
    if (!s || !v || !v->bytes || !v->stride || v->bytes % v->stride || (v->address & 3) ||
        !va_to_buffer(v->address, v->bytes, &buffer, &offset, l->ownership))
        return rejected(l, "vertex buffer range");
    const VkDeviceSize size = v->bytes;
    vkb::get().cmd_bind_vertex_buffers2(l->cb, 0, 1, &buffer, &offset, &size, nullptr);
    s->vertex = buffer;
    s->vertex_offset = offset;
    s->vertex_bytes = v->bytes;
    s->stride = v->stride;
    return 0;
}
extern "C" int32_t XRuntimeSetIndexBuffer(void* list, const XrgIndexView* v) {
    auto* l = static_cast<CommandList*>(list);
    auto* s = state(l);
    VkBuffer buffer{};
    uint64_t offset = 0;
    const uint32_t size = v ? (v->format == 57 ? 2 : v->format == 42 ? 4 : 0) : 0;
    if (!s || !size || !v->bytes || v->bytes % size || v->address % size ||
        !va_to_buffer(v->address, v->bytes, &buffer, &offset, l->ownership))
        return rejected(l, "index buffer range");
    vkb::get().cmd_bind_index_buffer(l->cb, buffer, offset,
                                     size == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
    s->index = buffer;
    s->index_offset = offset;
    s->index_bytes = v->bytes;
    s->index_size = size;
    return 0;
}
extern "C" int32_t XRuntimeSetGraphicsConstants(void* list, const void* data, uint32_t bytes) {
    auto* l = static_cast<CommandList*>(list);
    auto* s = state(l);
    if (!s || !s->pipeline || !data || bytes != s->pipeline->desc.push_bytes)
        return rejected(l, "push constant size");
    __builtin_memcpy(s->push, data, bytes);
    s->constants = true;
    return 0;
}
extern "C" int32_t XRuntimeBeginRendering(void* list, void* color, void* depth,
                                          const float clear[4], float z) {
    auto* l = static_cast<CommandList*>(list);
    auto* s = state(l);
    auto* c = object(color, image_kind);
    auto* d = depth ? object(depth, image_kind) : nullptr;
    if (!s || s->rendering || !c || !clear ||
        !(c->image_desc.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
        (depth && (!d || !(d->image_desc.usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) ||
                   d->image_desc.width != c->image_desc.width ||
                   d->image_desc.height != c->image_desc.height)) ||
        !finite(z) || z < 0 || z > 1)
        return rejected(l, "render targets");
    for (unsigned i = 0; i < 4; ++i)
        if (!finite(clear[i]))
            return rejected(l, "clear color");
    if (!hold(l, c) || (d && !hold(l, d)))
        return fail;
    VkRenderingAttachmentInfo ca{};
    ca.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    ca.imageView = c->view;
    ca.imageLayout = c->borrowed ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    __builtin_memcpy(ca.clearValue.color.float32, clear, 16);
    VkRenderingAttachmentInfo da{};
    da.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    if (d) {
        da.imageView = d->view;
        da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        da.clearValue.depthStencil = {z, 0};
    }
    VkRenderingInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    info.renderArea.extent = {c->image_desc.width, c->image_desc.height};
    info.layerCount = 1;
    info.colorAttachmentCount = 1;
    info.pColorAttachments = &ca;
    info.pDepthAttachment = d ? &da : nullptr;
    vkb::get().cmd_begin_rendering(l->cb, &info);
    s->rendering = true;
    s->color = c;
    s->depth = d;
    s->viewport = s->scissor = false;
    return 0;
}
extern "C" int32_t XRuntimeEndRendering(void* list) {
    auto* l = static_cast<CommandList*>(list);
    auto* s = l && l->recording ? l->graphics : nullptr;
    if (!s || !s->rendering)
        return rejected(l, "EndRendering without BeginRendering");
    vkb::get().cmd_end_rendering(l->cb);
    s->rendering = false;
    return 0;
}
extern "C" int32_t XRuntimeSetViewport(void* list, const XrgViewport* v) {
    auto* l = static_cast<CommandList*>(list);
    auto* s = state(l);
    if (!s || !s->rendering || !v || !finite(v->x) || !finite(v->y) || !finite(v->width) ||
        !finite(v->height) || !finite(v->min_depth) || !finite(v->max_depth) || v->x < 0 ||
        v->y < 0 || v->width <= 0 || v->height <= 0 ||
        v->x + v->width > s->color->image_desc.width ||
        v->y + v->height > s->color->image_desc.height ||
        v->width > vkb::get().limits.maxViewportDimensions[0] ||
        v->height > vkb::get().limits.maxViewportDimensions[1] ||
        v->x + v->width > vkb::get().limits.viewportBoundsRange[1] ||
        v->y + v->height > vkb::get().limits.viewportBoundsRange[1] || v->min_depth < 0 ||
        v->max_depth > 1 || v->min_depth > v->max_depth)
        return rejected(l, "viewport");
    VkViewport vp{v->x, v->y, v->width, v->height, v->min_depth, v->max_depth};
    vkb::get().cmd_set_viewport(l->cb, 0, 1, &vp);
    s->viewport = true;
    return 0;
}
extern "C" int32_t XRuntimeSetScissor(void* list, const XrgScissor* r) {
    auto* l = static_cast<CommandList*>(list);
    auto* s = state(l);
    if (!s || !s->rendering || !r || r->left < 0 || r->top < 0 || r->right <= r->left ||
        r->bottom <= r->top || uint32_t(r->right) > s->color->image_desc.width ||
        uint32_t(r->bottom) > s->color->image_desc.height)
        return rejected(l, "scissor");
    VkRect2D rect{{r->left, r->top}, {uint32_t(r->right - r->left), uint32_t(r->bottom - r->top)}};
    vkb::get().cmd_set_scissor(l->cb, 0, 1, &rect);
    s->scissor = true;
    return 0;
}

// ---- RDNA2 draws (translated title stages) -------------------------------------------------------
//
// One render pass per draw over a borrowed title render target: its image stays in GENERAL
// (resource.cpp), the pass LOADs the existing contents (the title's earlier clears and draws are
// preserved) and STOREs them. Pipelines are built from the translated SPIR-V of both stages with an
// empty vertex input (the shaders fetch vertices from guest memory through V#), a 128-byte push
// block shared by both stages (their user SGPRs), the VA table spec constant (SpecId 100), and, for
// rect lists, the geometry shader of rect_list.geom. Blending is disabled and the write mask full:
// the title's blend state block is not decoded yet (LIMITATION).
#include "rect_list_geom_1.h"
#include "rect_list_geom_2.h"
#include "rect_list_geom_3.h"
#include "rect_list_geom_4.h"
#include "rect_list_geom_5.h"
#include "rect_list_geom_6.h"
#include "rect_list_geom_7.h"
#include "rect_list_geom_8.h"
namespace {
struct Words { const uint32_t* w; uint64_t bytes; };
constexpr Words kRectGs[8] = {{rect_list_geom_1, sizeof rect_list_geom_1}, {rect_list_geom_2, sizeof rect_list_geom_2}, {rect_list_geom_3, sizeof rect_list_geom_3}, {rect_list_geom_4, sizeof rect_list_geom_4}, {rect_list_geom_5, sizeof rect_list_geom_5}, {rect_list_geom_6, sizeof rect_list_geom_6}, {rect_list_geom_7, sizeof rect_list_geom_7}, {rect_list_geom_8, sizeof rect_list_geom_8}};
}
namespace d3d {
void* graphics_wrap_borrowed_image(void* owner, uint64_t image, uint32_t format, uint32_t width,
                                   uint32_t height) {
    auto* p = make(image_kind);
    if (!p)
        return nullptr;
    const auto& b = vkb::get();
    p->borrowed = true;
    p->image = reinterpret_cast<VkImage>(image);
    p->image_desc = {sizeof(XrgImageDesc), width, height, format,
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    VkImageViewCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = p->image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = static_cast<VkFormat>(format);
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (b.create_image_view(b.device, &vi, nullptr, &p->view) != VK_SUCCESS) {
        HeapFree(GetProcessHeap(), 0, p);
        return nullptr;
    }
    if (owner) { // keeps the resource (and with it the image) alive while this wrapper lives
        using AddRef = uint32_t (*)(Object*);
        auto* o = static_cast<Object*>(owner);
        reinterpret_cast<AddRef>(o->vtable[1])(o);
        p->root = o;
    }
    return p;
}

// A pipeline cached for a draw's state serves another draw with the same target and depth
// formats and depth writes (the read-only depth of a DSV turns writes off).
static bool rdna_pipeline_fits(const Gpu* p, const RdnaDraw& d) {
    return p->desc.color_format == d.format &&
           p->desc.depth_format == (d.depth_image ? d.depth_format : 0u) &&
           p->desc.depth_write == (d.depth_image ? d.depth.write : 0u);
}

static Gpu* create_rdna_pipeline(const RdnaDraw& d) {
    const auto& b = vkb::get();
    if (!b.graphics || (d.rect_list && (!b.geometry_shader || d.gs_params < 1 || d.gs_params > 8)) ||
        d.ps_textures > kMaxTextures)
        return nullptr;
    Gpu* p = make(pipeline_kind);
    if (!p)
        return nullptr;
    p->rdna = true;
    p->rect_list = d.rect_list;
    p->desc.color_format = d.format;
    p->desc.depth_format = d.depth_image ? d.depth_format : 0;
    p->desc.depth_write = d.depth_image ? d.depth.write : 0;
    p->desc.push_bytes = 128;
    VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 128};
    VkPipelineLayoutCreateInfo layout{};
    layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &push;
    VkResult r = VK_SUCCESS;
    p->desc.textured = d.ps_textures;
    if (d.ps_textures) { // the translator's bindings: set 0, pair i at 2 i (image), 2 i + 1 (sampler)
        VkDescriptorSetLayoutBinding bindings[2 * kMaxTextures]{};
        for (uint32_t i = 0; i < 2 * d.ps_textures; ++i)
            bindings[i] = {i, (i & 1) ? VK_DESCRIPTOR_TYPE_SAMPLER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                           1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo sl{};
        sl.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        sl.bindingCount = 2 * d.ps_textures;
        sl.pBindings = bindings;
        VkDescriptorBindingFlags flags[2 * kMaxTextures];
        for (auto& f : flags)
            f = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
        VkDescriptorSetLayoutBindingFlagsCreateInfo fi{};
        fi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
        fi.bindingCount = sl.bindingCount;
        fi.pBindingFlags = flags;
        if (b.update_after_bind) {
            sl.pNext = &fi;
            sl.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
        }
        r = b.create_descriptor_set_layout(b.device, &sl, nullptr, &p->set_layout);
        layout.setLayoutCount = 1;
        layout.pSetLayouts = &p->set_layout;
    }
    if (r == VK_SUCCESS)
        r = b.create_pipeline_layout(b.device, &layout, nullptr, &p->layout);
    VkShaderModule modules[3]{};
    VkPipelineShaderStageCreateInfo stages[3]{};
    struct Src {
        const uint32_t* words;
        uint64_t bytes;
        VkShaderStageFlagBits stage;
    } src[3] = {{d.vs, d.vs_bytes, VK_SHADER_STAGE_VERTEX_BIT},
                {d.rect_list ? kRectGs[d.gs_params - 1].w : nullptr, d.rect_list ? kRectGs[d.gs_params - 1].bytes : 0, VK_SHADER_STAGE_GEOMETRY_BIT},
                {d.ps, d.ps_bytes, VK_SHADER_STAGE_FRAGMENT_BIT}};
    const uint64_t table = va_table_device_address();
    VkSpecializationMapEntry table_entry{100, 0, 8};
    VkSpecializationInfo spec{1, &table_entry, 8, &table};
    uint32_t n = 0;
    for (const auto& s : src) {
        if (s.stage == VK_SHADER_STAGE_GEOMETRY_BIT && !d.rect_list)
            continue;
        VkShaderModuleCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        ci.codeSize = s.bytes;
        ci.pCode = s.words;
        if (r == VK_SUCCESS)
            r = b.create_shader_module(b.device, &ci, nullptr, &modules[n]);
        stages[n].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[n].stage = s.stage;
        stages[n].module = modules[n];
        stages[n].pName = "main";
        // Only the translated title stages read guest memory.
        stages[n].pSpecializationInfo = (s.stage != VK_SHADER_STAGE_GEOMETRY_BIT && table) ? &spec : nullptr;
        ++n;
    }
    VkPipelineVertexInputStateCreateInfo vertex{};
    vertex.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{};
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    // Rect lists are not culled (whether the hardware culls RECTLIST primitives is not
    // established; the emulation's strip also reverses the input winding).
    raster.cullMode = d.rect_list ? VK_CULL_MODE_NONE : d.cull_mode;
    raster.frontFace = static_cast<VkFrontFace>(d.front_face);
    raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    if (d.depth_image) {
        depth.depthTestEnable = VK_TRUE;
        depth.depthWriteEnable = d.depth.write;
        depth.depthCompareOp = static_cast<VkCompareOp>(d.depth.compare);
    }
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.blendEnable = d.blend.enable;
    attachment.srcColorBlendFactor = static_cast<VkBlendFactor>(d.blend.src);
    attachment.dstColorBlendFactor = static_cast<VkBlendFactor>(d.blend.dst);
    attachment.colorBlendOp = static_cast<VkBlendOp>(d.blend.op);
    attachment.srcAlphaBlendFactor = static_cast<VkBlendFactor>(d.blend.src_alpha);
    attachment.dstAlphaBlendFactor = static_cast<VkBlendFactor>(d.blend.dst_alpha);
    attachment.alphaBlendOp = static_cast<VkBlendOp>(d.blend.alpha_op);
    attachment.colorWriteMask = d.blend.write_mask;
    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = 1;
    blend.pAttachments = &attachment;
    // Non-rect pipelines take the topology per draw (list or strip: one topology class, so one
    // pipeline serves both); the rect list's geometry shader needs a list.
    VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                       VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                                       VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = !d.rect_list && b.cmd_set_primitive_topology ? 4 : 3;
    dynamic.pDynamicStates = dynamic_states;
    const auto color = static_cast<VkFormat>(d.format);
    VkPipelineRenderingCreateInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &color;
    if (d.depth_image) {
        rendering.depthAttachmentFormat = static_cast<VkFormat>(d.depth_format);
        if (depth_stencil_aspects(rendering.depthAttachmentFormat) & VK_IMAGE_ASPECT_STENCIL_BIT)
            rendering.stencilAttachmentFormat = rendering.depthAttachmentFormat;
    }
    VkGraphicsPipelineCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    ci.pNext = &rendering;
    ci.stageCount = n;
    ci.pStages = stages;
    ci.pVertexInputState = &vertex;
    ci.pInputAssemblyState = &assembly;
    ci.pViewportState = &viewport;
    ci.pRasterizationState = &raster;
    ci.pMultisampleState = &ms;
    ci.pDepthStencilState = &depth;
    ci.pColorBlendState = &blend;
    ci.pDynamicState = &dynamic;
    ci.layout = p->layout;
    if (r == VK_SUCCESS)
        r = b.create_graphics_pipelines(b.device, VK_NULL_HANDLE, 1, &ci, nullptr, &p->pipeline);
    for (auto m : modules)
        if (m)
            b.destroy_shader_module(b.device, m, nullptr);
    if (r != VK_SUCCESS) {
        error("CreateGraphicsPipelines (RDNA)", r);
        release(p);
        return nullptr;
    }
    return p;
}

// Samplers are few and shared (maxSamplerAllocationCount is small): one VkSampler per distinct
// state, kept for the device's lifetime.
struct CachedSampler {
    SamplerState state;
    VkSampler sampler;
};
constexpr uint32_t kMaxSamplers = 128;
constinit CachedSampler g_samplers[kMaxSamplers] = {};
constinit uint32_t g_sampler_count = 0;
constinit void* g_sampler_lock = nullptr;
extern "C" {
__declspec(dllimport) void AcquireSRWLockExclusive(void*);
__declspec(dllimport) void ReleaseSRWLockExclusive(void*);
}

// Word comparison (no CRT); SamplerState is ten 4-byte fields without padding.
static bool same_state(const SamplerState& a, const SamplerState& b) {
    static_assert(sizeof(SamplerState) == 44);
    const auto* x = reinterpret_cast<const uint32_t*>(&a);
    const auto* y = reinterpret_cast<const uint32_t*>(&b);
    for (unsigned i = 0; i < sizeof(SamplerState) / 4; ++i)
        if (x[i] != y[i])
            return false;
    return true;
}
static VkSampler sampler_for(const SamplerState& s) {
    const auto& b = vkb::get();
    // Mirror-once needs samplerMirrorClampToEdge, which is not enabled.
    for (uint32_t a : s.address)
        if (a > VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE)
            return VK_NULL_HANDLE;
    if (s.max_anisotropy > 1.0f && !b.sampler_anisotropy)
        return VK_NULL_HANDLE; // the device has no samplerAnisotropy: the draw is refused
    VkSampler found = VK_NULL_HANDLE;
    AcquireSRWLockExclusive(&g_sampler_lock);
    for (uint32_t i = 0; i < g_sampler_count && !found; ++i)
        if (same_state(g_samplers[i].state, s))
            found = g_samplers[i].sampler;
    if (!found && g_sampler_count < kMaxSamplers) {
        VkSamplerCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        ci.magFilter = static_cast<VkFilter>(s.mag_filter);
        ci.minFilter = static_cast<VkFilter>(s.min_filter);
        ci.mipmapMode = static_cast<VkSamplerMipmapMode>(s.mipmap_mode);
        ci.addressModeU = static_cast<VkSamplerAddressMode>(s.address[0]);
        ci.addressModeV = static_cast<VkSamplerAddressMode>(s.address[1]);
        ci.addressModeW = static_cast<VkSamplerAddressMode>(s.address[2]);
        ci.mipLodBias = s.lod_bias;
        ci.minLod = s.min_lod;
        // One level per view: "base level only" and the LOD range agree on level 0.
        ci.maxLod = s.base_level_only ? (s.min_lod > 0.25f ? s.min_lod : 0.25f) : s.max_lod;
        // Anisotropic filtering (S# MAX_ANISO_RATIO with anisotropic xy filters), clamped to the
        // device limit; without samplerAnisotropy the sampler is refused instead (below).
        if (s.max_anisotropy > 1.0f) {
            ci.anisotropyEnable = VK_TRUE;
            ci.maxAnisotropy = s.max_anisotropy < b.max_sampler_anisotropy ? s.max_anisotropy
                                                                           : b.max_sampler_anisotropy;
        }
        if (b.create_sampler(b.device, &ci, nullptr, &found) == VK_SUCCESS)
            g_samplers[g_sampler_count++] = {s, found};
        else
            found = VK_NULL_HANDLE;
    }
    ReleaseSRWLockExclusive(&g_sampler_lock);
    return found;
}

// Detiling of textures in the console's tiled layout (rt/texture_swizzle.hpp; detile.comp, one
// pipeline for the device, made on first use): guest memory -> rows of elements, by buffer device
// address. The push constants are detile.comp's Params, 76 bytes at the offsets glslang assigns.
#include "detile_comp.h"
struct DetileParams {
    uint64_t src, dst;
    uint32_t width, height, dst_pitch, element_log2, log2_block, block_w_log2, block_h_log2, pitch_blocks, tail,
        tail_x, tail_y;
    uint32_t pattern[4];
};
static_assert(__builtin_offsetof(DetileParams, pattern) == 60);
constexpr uint32_t kDetileParamBytes = 76;
constinit void* g_detile_lock = nullptr;
constinit VkPipeline g_detile = VK_NULL_HANDLE;
constinit VkPipelineLayout g_detile_layout = VK_NULL_HANDLE;
constinit bool g_detile_failed = false;

bool detile_pipeline(VkPipeline* pipeline, VkPipelineLayout* layout) {
    const auto& b = vkb::get();
    AcquireSRWLockExclusive(&g_detile_lock);
    if (g_detile == VK_NULL_HANDLE && !g_detile_failed) {
        VkResult r = b.buffer_device_address ? VK_SUCCESS : VK_ERROR_FEATURE_NOT_PRESENT;
        const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, kDetileParamBytes};
        if (r == VK_SUCCESS) {
            VkPipelineLayoutCreateInfo li{};
            li.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            li.pushConstantRangeCount = 1;
            li.pPushConstantRanges = &range;
            r = b.create_pipeline_layout(b.device, &li, nullptr, &g_detile_layout);
        }
        VkShaderModule module = VK_NULL_HANDLE;
        if (r == VK_SUCCESS) {
            VkShaderModuleCreateInfo mi{};
            mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            mi.codeSize = sizeof detile_comp;
            mi.pCode = detile_comp;
            r = b.create_shader_module(b.device, &mi, nullptr, &module);
        }
        if (r == VK_SUCCESS) {
            VkComputePipelineCreateInfo ci{};
            ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            ci.stage.module = module;
            ci.stage.pName = "main";
            ci.layout = g_detile_layout;
            r = b.create_compute_pipelines(b.device, VK_NULL_HANDLE, 1, &ci, nullptr, &g_detile);
            b.destroy_shader_module(b.device, module, nullptr);
        }
        if (r != VK_SUCCESS) {
            g_detile_failed = true;
            rt::Line().str("d3d12_xs.dll: detile pipeline FAILED (tiled textures are refused)")
                .kv("VkResult", static_cast<uint32_t>(r)).kv("bda", b.buffer_device_address).emit();
        }
    }
    *pipeline = g_detile;
    *layout = g_detile_layout;
    ReleaseSRWLockExclusive(&g_detile_lock);
    return *pipeline != VK_NULL_HANDLE;
}

// A buffer the detile pass reads or writes by device address, with its own memory.
bool address_buffer(uint64_t bytes, VkBufferUsageFlags usage, VkBuffer* out, VkDeviceMemory* memory) {
    const auto& b = vkb::get();
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = bytes;
    bi.usage = usage | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (b.create_buffer(b.device, &bi, nullptr, out) != VK_SUCCESS) {
        *out = VK_NULL_HANDLE;
        return false;
    }
    VkMemoryRequirements req{};
    b.buffer_memory_requirements(b.device, *out, &req);
    VkMemoryAllocateFlagsInfo flags{};
    flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.pNext = &flags;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = memory_type(req.memoryTypeBits);
    if (ai.memoryTypeIndex == ~0u || b.allocate_memory(b.device, &ai, nullptr, memory) != VK_SUCCESS) {
        *memory = VK_NULL_HANDLE;
        return false;
    }
    return b.bind_buffer_memory(b.device, *out, *memory, 0) == VK_SUCCESS;
}

uint64_t device_address(VkBuffer buffer) {
    const auto& b = vkb::get();
    VkBufferDeviceAddressInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    ai.buffer = buffer;
    return b.buffer_device_address_of(b.device, &ai);
}

// Rows of detiled elements of one level: dwords per row (elements of under 4 bytes pack into
// dwords; the padding is zero) and bytes, 16-byte aligned (a BC block), per level and layer.
uint32_t detiled_pitch_dwords(const rt::TiledLayout& r, uint32_t level) {
    return static_cast<uint32_t>((uint64_t{r.levels[level].width} << r.element_log2) + 3) / 4;
}
uint64_t detiled_level_bytes(const rt::TiledLayout& r, uint32_t level) {
    return (uint64_t{detiled_pitch_dwords(r, level)} * 4 * r.levels[level].height + 15) & ~uint64_t{15};
}

// One texture of a draw, held by the recording. For guest texels: a new image filled by a copy
// from the imported guest buffer, recorded here (before the render pass), so the data read is what
// the memory holds when the list executes. For a render target resource: a view of its image
// (GENERAL layout). Null on failure; the returned object stays alive with the recording.
static Gpu* texture_image(CommandList* l, VkCommandBuffer cb, const RdnaDraw::Texture& t) {
    const auto& b = vkb::get();
    // A 3D pair (resolve_texture: never a render target): a VK_IMAGE_TYPE_3D image, its 3D view.
    const bool volume = t.view.view_type == VK_IMAGE_VIEW_TYPE_3D;
    Gpu* image = make(image_kind);
    if (!image)
        return nullptr;
    image->image_desc = {sizeof(XrgImageDesc), t.view.width, t.view.height, t.view.format,
                         VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VkResult r = VK_SUCCESS;
    if (t.image) {
        image->borrowed = true;
        image->image = reinterpret_cast<VkImage>(t.image);
        auto* o = static_cast<Object*>(t.owner);
        reinterpret_cast<uint32_t (*)(Object*)>(o->vtable[1])(o);
        image->root = o;
    } else {
        VkImageCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ci.imageType = volume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
        ci.format = static_cast<VkFormat>(t.view.format);
        ci.extent = {t.view.width, t.view.height, volume ? t.view.depth : 1};
        ci.mipLevels = t.view.levels;
        ci.arrayLayers = t.view.layers;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = image->image_desc.usage;
        const bool fits =
            volume ? t.view.width <= b.max_image_dimension_3d &&
                         t.view.height <= b.max_image_dimension_3d &&
                         t.view.depth >= 1 && t.view.depth <= b.max_image_dimension_3d &&
                         t.view.layers == 1
                   : t.view.width <= b.max_image_dimension_2d &&
                         t.view.height <= b.max_image_dimension_2d && t.view.layers >= 1 &&
                         t.view.layers <= b.max_image_array_layers;
        r = fits ? b.create_image(b.device, &ci, nullptr, &image->image)
                 : VK_ERROR_FORMAT_NOT_SUPPORTED;
        if (r == VK_SUCCESS) {
            VkMemoryRequirements req{};
            b.image_requirements(b.device, image->image, &req);
            VkMemoryAllocateInfo ai{};
            ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = memory_type(req.memoryTypeBits);
            r = b.allocate_memory(b.device, &ai, nullptr, &image->memory);
            if (r == VK_SUCCESS)
                r = b.bind_image(b.device, image->image, image->memory, 0);
        }
    }
    if (r == VK_SUCCESS) {
        VkImageViewCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vi.image = image->image;
        vi.viewType = volume         ? VK_IMAGE_VIEW_TYPE_3D
                      : t.view.arrayed ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                       : VK_IMAGE_VIEW_TYPE_2D;
        vi.format = static_cast<VkFormat>(t.view.format);
        vi.components = {static_cast<VkComponentSwizzle>(t.view.swizzle[0]),
                         static_cast<VkComponentSwizzle>(t.view.swizzle[1]),
                         static_cast<VkComponentSwizzle>(t.view.swizzle[2]),
                         static_cast<VkComponentSwizzle>(t.view.swizzle[3])};
        // AMD mip filter "none" samples the base level only, whatever the LOD clamp says: the view
        // then exposes level 0 alone (the sampler's LOD range still picks the mag or min filter).
        const uint32_t view_levels = t.image || t.sampler.base_level_only ? 1 : t.view.levels;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, view_levels, 0,
                               t.image ? 1 : t.view.layers};
        r = b.create_image_view(b.device, &vi, nullptr, &image->view);
    }
    const bool held = r == VK_SUCCESS && hold(l, image);
    release(image); // the recording holds it now
    if (!held)
        return nullptr;
    if (!t.image) {
        VkImageMemoryBarrier ib{};
        ib.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ib.image = image->image;
        ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, t.view.levels, 0, t.view.layers};
        VkMemoryBarrier mb{};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b.cmd_pipeline_barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                               VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 1, &ib);
        // One copy per (layer, level), batched; subresource layer * levels + level of the guest
        // layout (rt/texture_layout.hpp). A null texture has no texels: its swizzle reads zero.
        rt::TextureShape shape{};
        if (!t.null_texture && (t.view.levels > 16 || !guest_texture_shape(t.view, &shape)))
            return nullptr;
        // Gathered texels (rdna_draw.cpp gather_texels): the pieces are copied, in order, into a
        // staging buffer the image object owns; the image copy then reads that buffer from 0.
        // The staging memory is a separate allocation: it is freed with the image object, after
        // the recording retires (the image's own memory, when it has one, stays in `memory`).
        VkBuffer source = reinterpret_cast<VkBuffer>(t.buffer);
        uint64_t base = t.offset;
        VkDeviceMemory staging_memory = VK_NULL_HANDLE;
        if (t.gather_count != 0 && t.sw_mode != 0) {
            // Read by the detile pass below: addressable.
            const bool ok = address_buffer(t.gather_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                           &image->buffer, &image->staging_memory);
            if (!ok)
                return nullptr; // held by the recording: released with it
        } else if (t.gather_count != 0) {
            VkBufferCreateInfo bi{};
            bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            bi.size = t.gather_bytes;
            bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            if (b.create_buffer(b.device, &bi, nullptr, &image->buffer) != VK_SUCCESS) {
                image->buffer = VK_NULL_HANDLE;
                return nullptr; // held by the recording: released with it
            }
            VkMemoryRequirements req{};
            b.buffer_memory_requirements(b.device, image->buffer, &req);
            VkMemoryAllocateInfo ai{};
            ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = memory_type(req.memoryTypeBits);
            if (ai.memoryTypeIndex == ~0u || b.allocate_memory(b.device, &ai, nullptr, &staging_memory) != VK_SUCCESS)
                return nullptr;
            if (b.bind_buffer_memory(b.device, image->buffer, staging_memory, 0) != VK_SUCCESS) {
                b.free_memory(b.device, staging_memory, nullptr);
                return nullptr;
            }
            image->staging_memory = staging_memory;
        }
        if (t.gather_count != 0) {
            uint64_t dst = 0;
            for (uint32_t k = 0; k < t.gather_count; ++k) {
                const VkBufferCopy piece{t.gather[k].offset, dst, t.gather[k].bytes};
                b.cmd_copy_buffer(cb, reinterpret_cast<VkBuffer>(t.gather[k].buffer), image->buffer, 1, &piece);
                dst += t.gather[k].bytes;
            }
            VkMemoryBarrier gb{};
            gb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            gb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            gb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            b.cmd_pipeline_barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &gb,
                                   0, nullptr, 0, nullptr);
            source = image->buffer;
            base = 0;
        }
        // Tiled texels (t.sw_mode, rt/texture_swizzle.hpp): every level of every layer is detiled by
        // a compute pass into rows of elements in a second buffer (detiled_level_bytes apart, in
        // layer-major order), which the copy below reads with the rows' pitch. The layout is the
        // whole resource's (t.tiled_mips levels); the view copies its own levels.
        rt::TiledLayout tiled{};
        const bool detile = t.sw_mode != 0 && !t.null_texture;
        if (detile) {
            rt::TextureShape whole = shape;
            whole.mip_levels = static_cast<uint16_t>(t.tiled_mips);
            VkPipeline pipeline = VK_NULL_HANDLE;
            VkPipelineLayout layout = VK_NULL_HANDLE;
            if (!rt::tiled_layout(whole, t.sw_mode, &tiled) || !detile_pipeline(&pipeline, &layout))
                return nullptr;
            uint64_t total = 0;
            for (uint32_t level = 0; level < t.view.levels; ++level)
                total += detiled_level_bytes(tiled, level);
            total *= t.view.layers;
            if (!address_buffer(total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &image->detiled, &image->detiled_memory))
                return nullptr;
            const uint64_t from = device_address(source) + base, to = device_address(image->detiled);
            if (from == 0 || to == 0)
                return nullptr;
            VkMemoryBarrier mb{};
            mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            b.cmd_pipeline_barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1,
                                   &mb, 0, nullptr, 0, nullptr);
            b.cmd_bind_pipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
            DetileParams p{};
            p.element_log2 = tiled.element_log2;
            p.log2_block = tiled.log2_block;
            while ((1u << p.block_w_log2) < tiled.block_w)
                ++p.block_w_log2;
            while ((1u << p.block_h_log2) < tiled.block_h)
                ++p.block_h_log2;
            __builtin_memcpy(p.pattern, tiled.pattern, sizeof p.pattern);
            uint64_t out = 0;
            for (uint32_t layer = 0; layer < t.view.layers; ++layer)
                for (uint32_t level = 0; level < t.view.levels; ++level) {
                    const rt::TiledLevel& lv = tiled.levels[level];
                    p.src = from + uint64_t{layer} * tiled.slice_bytes + lv.offset;
                    p.dst = to + out;
                    p.width = lv.width;
                    p.height = lv.height;
                    p.dst_pitch = detiled_pitch_dwords(tiled, level);
                    p.pitch_blocks = lv.pitch_blocks;
                    p.tail = lv.in_tail ? 1 : 0;
                    p.tail_x = lv.tail_x;
                    p.tail_y = lv.tail_y;
                    b.cmd_push_constants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, kDetileParamBytes, &p);
                    b.cmd_dispatch(cb, (p.dst_pitch + 63) / 64, p.height, 1);
                    out += detiled_level_bytes(tiled, level);
                }
            mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            b.cmd_pipeline_barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb,
                                   0, nullptr, 0, nullptr);
            source = image->detiled;
            base = 0;
            stats::add(stats::kTexturesDetiled);
        }
        constexpr uint32_t kBatch = 64;
        VkBufferImageCopy copies[kBatch]{};
        uint32_t n = 0;
        uint64_t detiled_at = 0;
        for (uint32_t layer = 0; layer < (t.null_texture ? 0u : t.view.layers); ++layer)
            for (uint32_t level = 0; level < t.view.levels; ++level) {
                rt::SubresourceLayout at{};
                if (!rt::subresource_layout(shape, layer * t.view.levels + level, &at))
                    return nullptr;
                const uint32_t w = t.view.width >> level, h = t.view.height >> level;
                copies[n].bufferOffset = base + at.offset;
                copies[n].bufferRowLength = 0;
                if (detile) { // rows of the detiled level (detile above), in texels
                    const uint32_t texels_per_element = shape.format != 0 ? rt::format_info(shape.format).block : 1;
                    copies[n].bufferOffset = detiled_at;
                    copies[n].bufferRowLength = ((detiled_pitch_dwords(tiled, level) * 4) >> tiled.element_log2) *
                                                texels_per_element;
                    detiled_at += detiled_level_bytes(tiled, level);
                }
                copies[n].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, layer, 1};
                // A 3D level's slices follow one another in the layout (at.depth of them).
                copies[n].imageExtent = {w ? w : 1, h ? h : 1, volume ? at.depth : 1};
                if (++n == kBatch || (layer + 1 == t.view.layers && level + 1 == t.view.levels)) {
                    b.cmd_copy_buffer_to_image(cb, source, image->image,
                                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, n, copies);
                    n = 0;
                }
            }
        ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        ib.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b.cmd_pipeline_barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                               &ib);
    }
    return image;
}

bool graphics_write_textures(CommandList* l, VkCommandBuffer cb, VkDescriptorSet set,
                             const RdnaDraw::Texture* textures, uint32_t count) {
    const auto& b = vkb::get();
    if (count == 0 || count > kMaxTextures)
        return false;
    VkDescriptorImageInfo infos[2 * kMaxTextures]{};
    for (uint32_t i = 0; i < count; ++i) {
        infos[2 * i + 1].sampler = sampler_for(textures[i].sampler);
        Gpu* image = infos[2 * i + 1].sampler ? texture_image(l, cb, textures[i]) : nullptr;
        if (!image)
            return false;
        infos[2 * i].imageView = image->view;
        infos[2 * i].imageLayout = textures[i].image ? VK_IMAGE_LAYOUT_GENERAL
                                                     : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    VkWriteDescriptorSet writes[2 * kMaxTextures]{};
    for (uint32_t i = 0; i < 2 * count; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = (i & 1) ? VK_DESCRIPTOR_TYPE_SAMPLER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        writes[i].pImageInfo = &infos[i];
    }
    b.update_descriptor_sets(b.device, 2 * count, writes, 0, nullptr);
    return true;
}

// The descriptor set of a textured draw, with everything it refers to held by the recording.
static VkDescriptorSet textured_set(CommandList* l, Gpu* pipeline, const RdnaDraw& d) {
    const auto& b = vkb::get();
    Gpu* pool = make(pool_kind);
    if (!pool)
        return VK_NULL_HANDLE;
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, d.ps_textures},
                                    {VK_DESCRIPTOR_TYPE_SAMPLER, d.ps_textures}};
    VkDescriptorPoolCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    ci.flags = b.update_after_bind ? VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT : 0;
    ci.maxSets = 1;
    ci.poolSizeCount = 2;
    ci.pPoolSizes = sizes;
    VkDescriptorSet set{};
    VkResult r = b.create_descriptor_pool(b.device, &ci, nullptr, &pool->pool);
    if (r == VK_SUCCESS) {
        VkDescriptorSetAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool = pool->pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &pipeline->set_layout;
        r = b.allocate_descriptor_sets(b.device, &ai, &set);
    }
    const bool held = r == VK_SUCCESS && hold(l, pool);
    release(pool);
    return held && graphics_write_textures(l, l->cb, set, d.textures, d.ps_textures) ? set : VK_NULL_HANDLE;
}

VkCommandBuffer graphics_prologue(CommandList* l) {
    const auto& b = vkb::get();
    Gpu* p = make(commands_kind);
    if (!p)
        return VK_NULL_HANDLE;
    VkCommandPoolCreateInfo pi{};
    pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pi.queueFamilyIndex = b.queue_family;
    VkCommandBuffer cb{};
    VkResult r = b.create_command_pool(b.device, &pi, nullptr, &p->commands);
    if (r == VK_SUCCESS) {
        VkCommandBufferAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        ai.commandPool = p->commands;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        r = b.allocate_command_buffers(b.device, &ai, &cb);
    }
    if (r == VK_SUCCESS) {
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        r = b.begin_command_buffer(cb, &bi);
    }
    const bool held = r == VK_SUCCESS && hold(l, p);
    release(p);
    return held ? cb : VK_NULL_HANDLE;
}

static void record_rdna_draw(VkCommandBuffer cb, Gpu* cached, Gpu* target, const RdnaDraw& d,
                             VkDescriptorSet set, VkImageView depth_view = VK_NULL_HANDLE) {
    const auto& b = vkb::get();
    VkRenderingAttachmentInfo ca{};
    ca.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    ca.imageView = target->view;
    ca.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; // preserve the contents rendered / cleared before
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    info.renderArea.extent = {d.width, d.height};
    info.layerCount = 1;
    info.colorAttachmentCount = 1;
    info.pColorAttachments = &ca;
    VkRenderingAttachmentInfo da{};
    da.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    if (d.depth_image) {
        da.imageView = depth_view;
        da.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        da.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        info.pDepthAttachment = &da;
        // D32S8: the same view is the stencil attachment (its contents loaded and kept).
        if (depth_stencil_aspects(static_cast<VkFormat>(d.depth_format)) & VK_IMAGE_ASPECT_STENCIL_BIT)
            info.pStencilAttachment = &da;
    }
    VkMemoryBarrier mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.cmd_pipeline_barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           0, 1, &mb, 0, nullptr, 0, nullptr);
    b.cmd_begin_rendering(cb, &info);
    b.cmd_bind_pipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, cached->pipeline);
    if (set)
        b.cmd_bind_descriptor_sets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, cached->layout, 0, 1, &set,
                                   0, nullptr);
    // D3D clip space has +y up; Vulkan's has +y down: a negative viewport height flips it.
    VkViewport vp{d.viewport[0], d.viewport[1] + d.viewport[3], d.viewport[2], -d.viewport[3],
                  d.viewport[4], d.viewport[5]};
    b.cmd_set_viewport(cb, 0, 1, &vp);
    VkRect2D rect{{d.scissor[0], d.scissor[1]},
                  {static_cast<uint32_t>(d.scissor[2] - d.scissor[0]),
                   static_cast<uint32_t>(d.scissor[3] - d.scissor[1])}};
    b.cmd_set_scissor(cb, 0, 1, &rect);
    b.cmd_set_blend_constants(cb, d.blend_constants);
    if (!d.rect_list && b.cmd_set_primitive_topology)
        b.cmd_set_primitive_topology(cb, d.strip ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP
                                                 : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    b.cmd_push_constants(cb, cached->layout,
                         VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 128, d.push);
    if (d.indexed) {
        b.cmd_bind_index_buffer(cb, reinterpret_cast<VkBuffer>(d.index_buffer), d.index_offset,
                                static_cast<VkIndexType>(d.index_type));
        b.cmd_draw_indexed(cb, d.vertex_count, d.instances, d.first_vertex, d.vertex_offset,
                           d.first_instance);
    } else {
        b.cmd_draw(cb, d.vertex_count, d.instances, d.first_vertex, d.first_instance);
    }
    b.cmd_end_rendering(cb);
    b.cmd_pipeline_barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           0, 1, &mb, 0, nullptr, 0, nullptr);
}

bool graphics_rdna_draw(CommandList* l, const RdnaDraw& d) {
    if (!l || !l->recording || !l->ownership->valid)
        return false;
    Gpu*& cached = *reinterpret_cast<Gpu**>(&d.cache[d.rect_list ? 1 : 0]);
    if (cached && !rdna_pipeline_fits(cached, d)) {
        release(cached);
        cached = nullptr;
    }
    if (!cached)
        cached = create_rdna_pipeline(d);
    if (!cached)
        return false;
    auto* target = static_cast<Gpu*>(graphics_wrap_borrowed_image(d.owner, d.image, d.format, d.width, d.height));
    if (!target)
        return false;
    const bool held = hold(l, cached) && hold(l, target);
    release(target); // the recording holds it now
    if (!held)
        return false;
    l->ownership->indirect_addresses = true; // shaders read guest memory through the VA table
    if (!retain_gpu_allocations(l->ownership))
        return rejected(l, "RDNA draw retention"), false;
    VkDescriptorSet set{};
    if (d.ps_textures) {
        set = textured_set(l, cached, d);
        if (!set)
            return false;
        if (d.set_out)
            *d.set_out = set;
    }
    VkImageView depth_view = VK_NULL_HANDLE;
    if (d.depth_image) {
        // A view of the borrowed depth image, held (with the resource) by the recording.
        Gpu* z = make(image_kind);
        if (!z)
            return false;
        z->borrowed = true;
        z->image = reinterpret_cast<VkImage>(d.depth_image);
        auto* o = static_cast<Object*>(d.depth_owner);
        reinterpret_cast<uint32_t (*)(Object*)>(o->vtable[1])(o);
        z->root = o;
        VkImageViewCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vi.image = z->image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = static_cast<VkFormat>(d.depth_format);
        vi.subresourceRange = {depth_stencil_aspects(vi.format), d.depth_mip, 1, d.depth_layer, 1};
        const bool ok = vkb::get().create_image_view(vkb::get().device, &vi, nullptr, &z->view) == VK_SUCCESS &&
                        hold(l, z);
        depth_view = z->view;
        release(z);
        if (!ok)
            return false;
    }
    record_rdna_draw(l->cb, cached, target, d, set, depth_view);
    return true;
}
// Diagnostic (D3D12XS_RDNA_IMMEDIATE=1): executes the same draw at once in a private command buffer
// and waits, so a title-originated draw can be observed even when the boot stops before the list
// is submitted. The recorded draw of the title's list is unaffected.
bool graphics_rdna_draw_immediate(const RdnaDraw& d, uint32_t mode) {
    const auto& b = vkb::get();
    if (d.ps_textures || d.depth_image) // the diagnostic path has no recording to hold these
        return false;
    Gpu*& cached = *reinterpret_cast<Gpu**>(&d.cache[d.rect_list ? 1 : 0]);
    if (cached && !rdna_pipeline_fits(cached, d)) {
        release(cached);
        cached = nullptr;
    }
    if (!cached)
        cached = create_rdna_pipeline(d);
    auto* target = static_cast<Gpu*>(graphics_wrap_borrowed_image(d.owner, d.image, d.format, d.width, d.height));
    if (!cached || !target) {
        if (target)
            release(target);
        return false;
    }
    static constinit VkCommandPool pool = VK_NULL_HANDLE;
    if (!pool) {
        VkCommandPoolCreateInfo pi{};
        pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pi.queueFamilyIndex = b.queue_family;
        if (b.create_command_pool(b.device, &pi, nullptr, &pool) != VK_SUCCESS) {
            release(target);
            return false;
        }
    }
    VkCommandBufferAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool = pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cb{};
    VkResult r = b.allocate_command_buffers(b.device, &ai, &cb);
    if (r == VK_SUCCESS) {
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        r = b.begin_command_buffer(cb, &bi);
        if (r == VK_SUCCESS) {
            if (mode >= 2) { // prefill with an opaque magenta so a draw that covers the pixels is visible
                VkClearColorValue magenta{};
                magenta.float32[0] = 1.0f;
                magenta.float32[2] = 1.0f;
                magenta.float32[3] = 1.0f;
                VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                b.cmd_clear_color_image(cb, target->image, VK_IMAGE_LAYOUT_GENERAL, &magenta, 1, &range);
            }
            if (mode != 3) // mode 3 is the negative control: prefill without the draw
                record_rdna_draw(cb, cached, target, d, VK_NULL_HANDLE);
            r = b.end_command_buffer(cb);
        }
        if (r == VK_SUCCESS) {
            VkCommandBufferSubmitInfo cbs{};
            cbs.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
            cbs.commandBuffer = cb;
            VkSubmitInfo2 si{};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
            si.commandBufferInfoCount = 1;
            si.pCommandBufferInfos = &cbs;
            r = vkb::submit_and_wait(&si, 1);
        }
        b.free_command_buffers(b.device, pool, 1, &cb);
    }
    release(target);
    return r == VK_SUCCESS;
}

void graphics_release_pipeline(void* gpu) {
    if (gpu)
        release(static_cast<Gpu*>(gpu));
}
} // namespace d3d
