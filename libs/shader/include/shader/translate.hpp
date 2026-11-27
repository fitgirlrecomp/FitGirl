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

struct Options {
    // Evaluation binding model: SRV t<n> space s -> set s, binding n; UAV u<n> space s -> set s,
    // binding 64 + n; raw and structured buffers as storage buffers.
    uint32_t ssbo_alignment = 4;
};

struct Spirv {
    std::vector<uint32_t> words;
    std::string entry_point;
};

struct Error {
    std::string message; // the frontend's own diagnostics, joined
};

std::expected<Spirv, Error> translate(std::span<const std::byte> blob, const Options& options);

} // namespace shader
