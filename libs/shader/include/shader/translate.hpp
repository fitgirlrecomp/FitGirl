// Shader translation to SPIR-V for the Vulkan backend (ADR-0006).
//
// The library is native (Linux) code. It detects the source format of a shader blob and hands it
// to the frontend for that format. Frontends today: DXIL in a DXBC container (dxil-spirv, patched
// for the Xbox intrinsics). Other formats are detected and reported as unsupported, so a new
// frontend can be added without changing callers.
//
// The binding model (how D3D registers map to Vulkan descriptors) belongs to the caller: today it
// is the fixed evaluation model below; the backend's root-signature mapping replaces it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace shader {

enum class SourceFormat {
    unknown,
    dxil, // DXBC container with a DXIL part (SM 6.x)
    dxbc, // DXBC container with SHDR/SHEX (SM 4/5), no DXIL
};
const char* name(SourceFormat format);

struct ContainerInfo {
    SourceFormat format = SourceFormat::unknown;
    std::vector<std::string> parts; // four-character codes, in container order
};
// Reads the container header and part table (bounds-checked). Never throws.
ContainerInfo inspect(std::span<const std::byte> blob);

// One root parameter of a D3D12 root signature, as the backend lays it out: root descriptors
// (CBV/SRV/UAV) become 64-bit device addresses at the start of the push constant block, in the
// order of `index`; root constants follow them, `index` being the word offset.
enum class RootKind : uint32_t {
    constants = 1,
    cbv = 2,
    srv = 3,
    uav = 4,
    table_srv = 5,
    table_uav = 6,
    texture_2d = 7,
    sampler = 8
};
struct RootBinding {
    RootKind kind;
    uint32_t space, reg;
    uint32_t index; // root descriptor index, or root-constant word offset
    uint32_t words; // root constants only
};

struct Options {
    // Without root bindings, the evaluation binding model: SRV t<n> space s -> set s, binding n;
    // UAV u<n> space s -> set s, binding 64 + n; raw and structured buffers as storage buffers.
    uint32_t ssbo_alignment = 4;
    uint32_t graphics_stage = 0; // bounded graphics contract, Vulkan vertex=1 / fragment=16
    // With them every shader resource must match a root binding. ABI 3 table_srv/table_uav
    // select one bounded storage-buffer binding in set 0; texture/array tables remain unsupported.
    bool use_root_bindings = false;
    std::vector<RootBinding> root;
    uint32_t root_descriptors = 0, root_constant_words = 0;
    // SpecId of the 64-bit page-table address for raw guest addresses (0: identity).
    uint32_t va_table_spec_id = 0;
};

struct Spirv {
    std::vector<uint32_t> words;
    std::string entry_point;
    uint32_t stage = 0; // Vulkan stage bit, 0 when unknown
};

struct Error {
    std::string message; // the frontend's own diagnostics, joined
};

std::expected<Spirv, Error> translate(std::span<const std::byte> blob, const Options& options);

} // namespace shader
