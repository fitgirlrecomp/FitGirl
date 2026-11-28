/* Layer-owned graphics bridge, version 1. This is not a console ABI declaration.
 * Enum values for formats, topology, blending and comparison are Vulkan values.
 * Shaders are caller-owned SPIR-V, copied/consumed before CreatePipeline returns.
 * One vertex binding, one RGBA8 target, optional D32 depth, and one sampled 2D image
 * (set 0 binding 0) plus separate sampler (set 0 binding 1). No descriptor arrays.
 * Objects implement IUnknown lifetime. Command recordings retain every GPU object.
 * Image layouts are explicit Vulkan layouts, ordered by the caller across submissions.
 * All command calls require this runtime's live recording CommandList. Failure poisons
 * the recording, so Close fails and the queue cannot submit partial invalid work. */
#ifndef XRUNTIME_GRAPHICS_H
#define XRUNTIME_GRAPHICS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define XRG_VERSION 1u
typedef struct XrgShader {
    const uint32_t* words;
    uint64_t bytes;
    const char* entry;
} XrgShader;
typedef struct XrgAttribute {
    uint32_t location, format, offset;
} XrgAttribute;
typedef struct XrgPipelineDesc {
    uint32_t size, version;
    XrgShader vertex, fragment;
    uint32_t stride, attribute_count;
    XrgAttribute attributes[8];
    uint32_t topology, cull_mode, front_face;
    uint32_t color_format, depth_format;
    uint32_t depth_test, depth_write, depth_compare;
    uint32_t blend_enable, src_blend, dst_blend, blend_op;
    uint32_t src_alpha, dst_alpha, alpha_op;
    uint32_t push_bytes, textured;
} XrgPipelineDesc;
typedef struct XrgImageDesc {
    uint32_t size, width, height, format, usage;
} XrgImageDesc;
typedef struct XrgSamplerDesc {
    uint32_t size, filter, address_mode;
} XrgSamplerDesc;
typedef struct XrgVertexView {
    uint64_t address;
    uint32_t bytes, stride;
} XrgVertexView;
typedef struct XrgIndexView {
    uint64_t address;
    uint32_t bytes, format;
} XrgIndexView; /* DXGI R16_UINT=57/R32_UINT=42 */
typedef struct XrgViewport {
    float x, y, width, height, min_depth, max_depth;
} XrgViewport;
typedef struct XrgScissor {
    int32_t left, top, right, bottom;
} XrgScissor;
int32_t XRuntimeCreateGraphicsPipeline(const XrgPipelineDesc*, void**);
int32_t XRuntimeCreateImage(const XrgImageDesc*, void**);
int32_t XRuntimeCreateSampler(const XrgSamplerDesc*, void**);
int32_t XRuntimeTransitionImage(void* list, void* image, uint32_t old_layout, uint32_t new_layout);
int32_t XRuntimeUploadImage(void* list, void* image, uint64_t source, uint64_t bytes);
int32_t XRuntimeReadImage(void* list, void* image, uint64_t destination, uint64_t bytes);
int32_t XRuntimeSetGraphicsPipeline(void* list, void* pipeline);
int32_t XRuntimeSetTexture(void* list, void* image, void* sampler);
int32_t XRuntimeSetVertexBuffer(void* list, const XrgVertexView*);
int32_t XRuntimeSetIndexBuffer(void* list, const XrgIndexView*);
int32_t XRuntimeSetGraphicsConstants(void* list, const void*, uint32_t bytes);
int32_t XRuntimeBeginRendering(void* list, void* color, void* depth, const float clear_rgba[4],
                               float clear_depth);
int32_t XRuntimeEndRendering(void* list);
int32_t XRuntimeSetViewport(void* list, const XrgViewport*);
int32_t XRuntimeSetScissor(void* list, const XrgScissor*);
#ifdef __cplusplus
}
#endif
#endif
