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

#define XSH_ABI_VERSION 4u /* 4: checked graphics stage contract; ABI 1/2/3 remain compatible */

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

#ifdef __cplusplus
}
#endif

#endif
