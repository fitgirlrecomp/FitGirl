/* C ABI of the shader translator (ADR-0004), for callers that cannot link C++: the freestanding
 * d3d12_xs.dll loads xshader.dll (MinGW-w64 build of libs/shader) and calls these through
 * GetProcAddress. Plain C types only; memory returned by the library is freed by the library.
 * The ABI is versioned: a caller checks xsh_abi_version() before anything else. */
#ifndef SHADER_C_H
#define SHADER_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(XSH_BUILD)
#define XSH_API __declspec(dllexport)
#else
#define XSH_API
#endif

#define XSH_ABI_VERSION 13u /* 13: compute workgroups (xsh_rdna_options.tg_size_sgpr / lds_bytes), 3D textures (xsh_rdna_texture.dim, xsh_texture_view.depth / view_type, xsh_describe_texture_sized); 12: xsh_rdna_options.param_copies, xsh_rdna_result.flat_copies; 11: xsh_rdna_result.user_sgpr_reads; 10: xsh_sampler_state.max_anisotropy; 9: 2D array textures (xsh_rdna_texture.arrayed, xsh_texture_view.layers / arrayed); 8: xsh_texture_view.levels (mipmaps); 7: descriptor expressions, several texture pairs (xsh_rdna_result layout changed), xsh_rdna_evaluate; 6: xsh_describe_texture / xsh_describe_sampler; 5: xsh_translate_rdna (RDNA2 stages); 4: checked graphics stage contract; 1-3 unchanged */

enum xsh_status {
    XSH_OK = 0,
    XSH_ERROR_ARGUMENT = 1,    /* null pointers or empty blob */
    XSH_ERROR_UNSUPPORTED = 2, /* source format without a frontend */
    XSH_ERROR_TRANSLATION = 3, /* the frontend rejected the shader */
    XSH_ERROR_INTERNAL = 4     /* out of memory or an exception */
};

/* Source formats (shader::SourceFormat). */
enum xsh_format { XSH_FORMAT_UNKNOWN = 0, XSH_FORMAT_DXIL = 1, XSH_FORMAT_DXBC = 2 };

typedef struct xsh_result {
    uint32_t status;       /* enum xsh_status */
    uint32_t format;       /* enum xsh_format, as detected */
    const uint32_t* words; /* SPIR-V, null unless status == XSH_OK */
    size_t word_count;
    const char* entry_point; /* null unless status == XSH_OK */
    const char* message;     /* diagnostics, never null ("" when none) */
} xsh_result;

XSH_API uint32_t xsh_abi_version(void);

/* Translates one shader blob. Always returns a result (null only when out of memory), to be
 * released with xsh_result_free. Thread-safe: no shared state between calls. */
XSH_API xsh_result* xsh_translate(const void* blob, size_t size);

XSH_API void xsh_result_free(xsh_result* result);

/* ABI 2: translation with the backend's root-signature layout (shader::RootBinding). */
enum xsh_root_kind {
    XSH_ROOT_CONSTANTS = 1,
    XSH_ROOT_CBV = 2,
    XSH_ROOT_SRV = 3,
    XSH_ROOT_UAV = 4,
    XSH_TABLE_SRV = 5,
    XSH_TABLE_UAV = 6,
    XSH_TEXTURE_2D = 7,
    XSH_SAMPLER = 8
};
typedef struct xsh_root_binding {
    uint32_t kind; /* enum xsh_root_kind */
    uint32_t space, reg;
    uint32_t index; /* root descriptor index, root-constant word offset, or set-0 table binding */
    uint32_t words; /* root constants only */
} xsh_root_binding;
typedef struct xsh_options {
    uint32_t size; /* sizeof(xsh_options) */
    uint32_t va_table_spec_id;
    uint32_t root_descriptor_count;
    uint32_t root_constant_words;
    const xsh_root_binding* bindings;
    uint32_t binding_count;
} xsh_options;

/* As xsh_translate, with `options` (null: the evaluation binding model, like xsh_translate). */
XSH_API xsh_result* xsh_translate_with(const void* blob, size_t size, const xsh_options* options);

/* ABI 4 bounded graphics contract: POSITION0 float2 -> location 0, TEXCOORD0 float2
 * -> vertex location 1, interstage TEXCOORD0 -> location 0. Separate sampled 2D image
 * and sampler root bindings, no arrays. expected_stage uses Vulkan stage bits 1/16.
 * Unsupported semantics/stages/resources fail translation. Does not decode RDNA metadata. */
XSH_API xsh_result* xsh_translate_graphics(const void* blob, size_t size, const xsh_options* root,
                                           uint32_t expected_stage);
XSH_API uint32_t xsh_result_stage(const xsh_result* result); /* Vulkan stage bits; 0 unknown */

/* ABI 5: RDNA2 machine code (the title's own shaders) to SPIR-V, one stage at a time
 * (libs/shader/src/rdna/translate.hpp). `code` is the stage's program as dumped from the pipeline
 * (it ends at its first s_code_end). The caller supplies what the pipeline's metadata says:
 * user SGPR count, push constant word offset, wave size. */
enum xsh_rdna_stage { XSH_RDNA_COMPUTE = 1, XSH_RDNA_VERTEX = 2, XSH_RDNA_FRAGMENT = 3 };
typedef struct xsh_rdna_options {
    uint32_t size; /* sizeof(xsh_rdna_options) */
    uint32_t stage; /* enum xsh_rdna_stage */
    uint32_t push_offset; /* first push constant word of this stage's user SGPRs */
    uint32_t user_sgprs;  /* push constant words copied to s0.. */
    uint32_t wave_size;   /* 32 or 64 */
    uint32_t bary_i, bary_j; /* fragment: VGPRs of the center barycentrics */
    int32_t tgid_sgpr[3];    /* compute: SGPRs receiving the workgroup id (-1: none) */
    uint32_t local_size[3];  /* compute */
    uint32_t local_id_vgprs; /* compute */
    uint32_t va_table_spec_id; /* SpecId of the 64-bit guest-VA page table address (0: identity) */
    uint32_t param_copies; /* ABI 12, vertex: EXP PARAMn with bit n also writes location 16 + n */
    int32_t tg_size_sgpr;  /* ABI 13, compute: SGPR of the thread-group word (RSRC2.TG_SIZE_EN;
                              -1: none): wave index << 6 | waves in the workgroup */
    uint32_t lds_bytes;    /* ABI 13, compute: LDS of a workgroup (RSRC2.LDS_SIZE * 512) */
} xsh_rdna_options;
/* An ABI 12 caller passes size == XSH_RDNA_OPTIONS_SIZE_12: tg_size_sgpr is -1, lds_bytes 0, its
 * result's textures have the ABI 12 layout (no dim), and pairs sampled as 3D are refused. */
#define XSH_RDNA_OPTIONS_SIZE_12 64u

/* A value a stage computes from its user SGPRs, constants and memory (rdna::ExprNode): `a`..`d`
 * are indices of earlier nodes (-1: unused). */
typedef struct xsh_rdna_node {
    uint32_t op;
    int32_t a, b, c, d;
    uint32_t imm;
} xsh_rdna_node;
/* One (image, sampler) pair: the nodes of the T#'s 8 dwords and the S#'s 4. Pair i is set 0
 * bindings 2 i (sampled image) and 2 i + 1 (sampler). The array stride is sizeof of the caller's
 * ABI: 52 bytes for an ABI 12 caller (see XSH_RDNA_OPTIONS_SIZE_12), 56 from ABI 13. */
#define XSH_MAX_TEXTURES 8
typedef struct xsh_rdna_texture {
    int32_t image[8];
    int32_t sampler[4];
    uint32_t arrayed; /* ABI 9: sampled as a 2D array (bind a 2D array view) */
    uint32_t dim;     /* ABI 13: MIMG dim the pair is sampled with: 1 2D, 2 3D (OpTypeImage Dim3D:
                         bind a VK_IMAGE_VIEW_TYPE_3D view), 5 2D array */
} xsh_rdna_texture;

typedef struct xsh_rdna_result {
    xsh_result base; /* first member: xsh_result_free is not valid here, use xsh_rdna_result_free */
    uint32_t stage;
    uint32_t params;      /* vertex: output locations written */
    uint32_t position;    /* vertex: POS0 written */
    uint32_t smooth, flat; /* fragment: input locations */
    uint32_t colors;      /* fragment: color targets written */
    uint32_t depth, kills;
    uint32_t push_words;  /* push constant words read */
    uint32_t texture_count;
    const xsh_rdna_texture* textures;
    uint32_t node_count;
    const xsh_rdna_node* nodes;
    uint32_t user_sgpr_reads; /* ABI 11: user SGPRs s0..s31 read before written (mask) */
    uint32_t flat_copies; /* ABI 12, fragment: attributes whose flat reads use location 16 + n */
} xsh_rdna_result;

XSH_API xsh_rdna_result* xsh_translate_rdna(const void* code, size_t bytes,
                                            const xsh_rdna_options* options);
XSH_API void xsh_rdna_result_free(xsh_rdna_result* result);

/* ABI 7: the values of the nodes `roots` (at most 16) for the given user SGPRs. `read` returns
 * non-zero and the dword at a guest address, or zero when it cannot. XSH_OK, or an error status
 * (bad node list, missing user SGPR, failed read). */
typedef int (*xsh_read_dword)(void* context, uint64_t address, uint32_t* out);
XSH_API uint32_t xsh_rdna_evaluate(const xsh_rdna_node* nodes, uint32_t node_count,
                                   const int32_t* roots, uint32_t root_count,
                                   const uint32_t* user_sgprs, uint32_t user_count,
                                   xsh_read_dword read, void* context, uint32_t* out);

/* ABI 6: RDNA2 image (T#, 8 dwords) and sampler (S#, 4 dwords) descriptors as what a Vulkan image
 * view and sampler need (libs/shader/src/rdna/resource.hpp: the supported subset). Values are
 * Vulkan enum values. Return XSH_OK, or an error status with the refused field named in
 * `message` (truncated to message_bytes; may be null). */
typedef struct xsh_texture_view {
    uint64_t address; /* texel data of mip 0: linear rows of `width` texels */
    uint32_t format, texel_bytes, width, height;
    uint32_t swizzle[4]; /* VkComponentSwizzle for R, G, B, A */
    uint32_t levels;     /* mip levels from 0 */
    uint32_t layers, arrayed; /* ABI 9: array layers from 0; T# type 2D array */
    uint32_t depth;     /* ABI 13: slices of a 3D T# (type 10); 1 otherwise */
    uint32_t view_type; /* ABI 13: VkImageViewType: 1 2D, 2 3D, 5 2D array */
} xsh_texture_view;
#define XSH_TEXTURE_VIEW_SIZE_12 56u /* xsh_texture_view up to `arrayed` (ABIs 9..12) */
typedef struct xsh_sampler_state {
    uint32_t mag_filter, min_filter, mipmap_mode;
    uint32_t address[3]; /* VkSamplerAddressMode u, v, w */
    float min_lod, max_lod, lod_bias;
    uint32_t base_level_only;
    float max_anisotropy; /* ABI 10: 1 = no anisotropic filtering, else 2, 4, 8 or 16 */
} xsh_sampler_state;
XSH_API uint32_t xsh_describe_texture(const uint32_t* descriptor, xsh_texture_view* out,
                                      char* message, size_t message_bytes);
/* ABI 13: as xsh_describe_texture, writing `view_bytes` of *out (XSH_TEXTURE_VIEW_SIZE_12 or
 * sizeof(xsh_texture_view)). 3D T#s need the ABI 13 size. xsh_describe_texture itself keeps
 * writing XSH_TEXTURE_VIEW_SIZE_12 bytes and refuses 3D T#s, so ABI 9..12 callers stay safe. */
XSH_API uint32_t xsh_describe_texture_sized(const uint32_t* descriptor, xsh_texture_view* out,
                                            size_t view_bytes, char* message, size_t message_bytes);
XSH_API uint32_t xsh_describe_sampler(const uint32_t* descriptor, xsh_sampler_state* out,
                                      char* message, size_t message_bytes);

#ifdef __cplusplus
}
#endif

#endif
