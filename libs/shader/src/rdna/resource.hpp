// RDNA2 resource descriptors seen from the Vulkan side (the RDNA2 frontend's half of the
// texture-binding contract with the runtime / graphics bridge).
//
//  - describe_texture / describe_sampler turn a T# (8 dwords; AMD RDNA2 ISA guide, table 45 and
//    data formats table 47) and an S# (4 dwords, table 46) into what a VkImageView and a
//    VkSampler need; any field value outside the supported subset is refused with its name and
//    value, never approximated.
//  - find_texture_bindings finds, for every image_sample of a program, where its T# and S# come
//    from in terms of the stage's user SGPRs (which the runtime knows at draw time): the SGPRs
//    themselves, or a descriptor table whose address is in user SGPRs, at a constant byte
//    offset plus an optional user SGPR shifted left. A sample whose descriptors cannot be traced
//    (control flow before it, an untracked write) is refused.
#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "decode.hpp"

namespace shader::rdna {

// Vulkan enum values (vulkan_core.h) without a Vulkan dependency in the frontend.
namespace vkenum {
constexpr uint32_t kFormatR8Unorm = 9, kFormatR8G8B8A8Unorm = 37, kFormatR32Sfloat = 100,
                   kFormatR32G32B32A32Sfloat = 109;
constexpr uint32_t kSwizzleZero = 1, kSwizzleOne = 2, kSwizzleR = 3; // G = 4, B = 5, A = 6
constexpr uint32_t kFilterNearest = 0, kFilterLinear = 1;
constexpr uint32_t kMipmapNearest = 0, kMipmapLinear = 1;
constexpr uint32_t kAddressRepeat = 0, kAddressMirroredRepeat = 1, kAddressClampToEdge = 2,
                   kAddressMirrorClampToEdge = 4;
} // namespace vkenum

struct TextureView {
    uint64_t address = 0; // texel data of mip 0 (linear rows of width texels)
    uint32_t format = 0;  // VkFormat
    uint32_t texel_bytes = 0;
    uint32_t width = 0, height = 0;
    uint32_t swizzle[4] = {}; // VkComponentSwizzle for R, G, B, A (the T#'s dst_sel)
};
// 2D, linear (SW mode 0), one mip level, data formats 8_UNORM, 32_FLOAT, 8_8_8_8_UNORM,
// 32_32_32_32_FLOAT. Linear rows are assumed to be `width` texels apart (the assumption the
// image_load path shares; the T# has no full pitch field for this case in table 45).
std::expected<TextureView, std::string> describe_texture(std::span<const uint32_t, 8> t);

struct SamplerState {
    uint32_t mag_filter = 0, min_filter = 0; // VkFilter
    uint32_t mipmap_mode = 0;                // VkSamplerMipmapMode
    uint32_t address[3] = {};                // VkSamplerAddressMode u, v, w
    float min_lod = 0, max_lod = 0, lod_bias = 0;
    // S# mip filter "none": sample the T#'s base level only (the view gets one level); the LOD
    // is still computed, clamped and selects the mag or min filter.
    bool base_level_only = false;
};
// Point / bilinear mag and min filters, mip filter none / point / linear, clamp modes Wrap,
// Mirror, ClampLastTexel, MirrorOnceLastTexel, normalized coordinates, no anisotropy, no
// reduction (filter_mode blend), no degamma, no coordinate truncation, no secondary LOD bias.
std::expected<SamplerState, std::string> describe_sampler(std::span<const uint32_t, 4> s);

// Where a descriptor comes from, in terms of the stage's user SGPRs.
struct DescriptorSource {
    enum class Kind : uint8_t { user_sgprs, table32, table64, literal };
    Kind kind = Kind::user_sgprs;
    uint32_t sgpr = 0;   // user_sgprs: first SGPR of the descriptor; table32: SGPR with the
                         // table's address (upper 32 bits 0); table64: first SGPR of the pair;
                         // literal: unused
    uint32_t offset = 0; // table: constant byte offset
    int index_sgpr = -1; // table: + (s[index_sgpr] << index_shift), when >= 0
    uint32_t index_shift = 0;
    uint32_t dwords = 0; // 8 (T#) or 4 (S#)
    uint32_t literal[8] = {}; // literal: the descriptor's dwords, built by the code from constants
    bool operator==(const DescriptorSource&) const = default;
};
// The address of the descriptor for the given user SGPR values; nullopt for user_sgprs.
std::optional<uint64_t> descriptor_address(const DescriptorSource& src,
                                           std::span<const uint32_t> user_sgprs);

struct TextureBinding {
    DescriptorSource image, sampler;
    bool operator==(const TextureBinding&) const = default;
};
// One entry per distinct (T#, S#) pair sampled, in program order of first use.
std::expected<std::vector<TextureBinding>, std::string>
find_texture_bindings(std::span<const Inst> program, uint32_t user_sgprs);

} // namespace shader::rdna
