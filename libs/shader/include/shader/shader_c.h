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

#define XSH_ABI_VERSION 3u /* 3: xsh_translate_rdna; versions 1 and 2 functions unchanged */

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
    uint32_t status;         /* enum xsh_status */
    uint32_t format;         /* enum xsh_format, as detected */
    const uint32_t* words;   /* SPIR-V, null unless status == XSH_OK */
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
enum xsh_root_kind { XSH_ROOT_CONSTANTS = 1, XSH_ROOT_CBV = 2, XSH_ROOT_SRV = 3, XSH_ROOT_UAV = 4 };
typedef struct xsh_root_binding {
    uint32_t kind; /* enum xsh_root_kind */
    uint32_t space, reg;
    uint32_t index; /* root descriptor index, or root-constant word offset */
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

/* ABI 3: RDNA2 machine code (the title's own shaders) to SPIR-V, one stage at a time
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
} xsh_rdna_options;

/* Where a descriptor comes from, in terms of the stage's user SGPRs (rdna::DescriptorSource). */
enum xsh_rdna_desc_kind { XSH_DESC_USER_SGPRS = 0, XSH_DESC_TABLE32 = 1, XSH_DESC_TABLE64 = 2 };
typedef struct xsh_rdna_source {
    uint32_t kind; /* enum xsh_rdna_desc_kind */
    uint32_t sgpr, offset;
    int32_t index_sgpr; /* -1: none */
    uint32_t index_shift, dwords;
} xsh_rdna_source;
typedef struct xsh_rdna_texture {
    xsh_rdna_source image, sampler;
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
} xsh_rdna_result;

XSH_API xsh_rdna_result* xsh_translate_rdna(const void* code, size_t bytes,
                                            const xsh_rdna_options* options);
XSH_API void xsh_rdna_result_free(xsh_rdna_result* result);

#ifdef __cplusplus
}
#endif

#endif
