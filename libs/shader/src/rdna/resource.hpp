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
#include <functional>
#include <utility>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "decode.hpp"

namespace shader::rdna {

// Vulkan enum values (vulkan_core.h) without a Vulkan dependency in the frontend.
namespace vkenum {
constexpr uint32_t kFormatR8Unorm = 9, kFormatR8Snorm = 10, kFormatR8G8Unorm = 16,
                   kFormatR8G8Snorm = 17, kFormatR8G8B8A8Unorm = 37, kFormatR8G8B8A8Snorm = 38,
                   kFormatR8G8B8A8Srgb = 43, kFormatA2B10G10R10UnormPack32 = 64,
                   kFormatR16Unorm = 70, kFormatR16Snorm = 71, kFormatR16Sfloat = 76,
                   kFormatR16G16Unorm = 77, kFormatR16G16Snorm = 78, kFormatR16G16Sfloat = 83,
                   kFormatR16G16B16A16Unorm = 91, kFormatR16G16B16A16Snorm = 92,
                   kFormatR16G16B16A16Sfloat = 97, kFormatR32Sfloat = 100,
                   kFormatR32G32Sfloat = 103, kFormatR32G32B32A32Sfloat = 109,
                   kFormatB10G11R11UfloatPack32 = 122, kFormatE5B9G9R9UfloatPack32 = 123,
                   kFormatBc1RgbaUnormBlock = 133, kFormatBc1RgbaSrgbBlock = 134,
                   kFormatBc2UnormBlock = 135, kFormatBc2SrgbBlock = 136,
                   kFormatBc3UnormBlock = 137, kFormatBc3SrgbBlock = 138,
                   kFormatBc4UnormBlock = 139, kFormatBc4SnormBlock = 140,
                   kFormatBc5UnormBlock = 141, kFormatBc5SnormBlock = 142,
                   kFormatBc6hUfloatBlock = 143, kFormatBc6hSfloatBlock = 144,
                   kFormatBc7UnormBlock = 145, kFormatBc7SrgbBlock = 146;
constexpr uint32_t kSwizzleZero = 1, kSwizzleOne = 2, kSwizzleR = 3; // G = 4, B = 5, A = 6
constexpr uint32_t kFilterNearest = 0, kFilterLinear = 1;
constexpr uint32_t kMipmapNearest = 0, kMipmapLinear = 1;
constexpr uint32_t kAddressRepeat = 0, kAddressMirroredRepeat = 1, kAddressClampToEdge = 2,
                   kAddressMirrorClampToEdge = 4;
} // namespace vkenum

struct TextureView {
    uint64_t address = 0; // texel data of mip 0 (linear rows of width texels; 3D: slices of
                          // width * height texels)
    uint32_t format = 0;  // VkFormat
    uint32_t texel_bytes = 0; // bytes per element: a texel, or a 4x4 block for BC formats
    uint32_t width = 0, height = 0;
    uint32_t swizzle[4] = {}; // VkComponentSwizzle for R, G, B, A (the T#'s dst_sel)
    uint32_t levels = 1;      // mip levels 0 .. levels - 1
    uint32_t layers = 1;      // array layers 0 .. layers - 1 (2D array T#s)
    bool arrayed = false;     // T# type 2D array (sampled by dim 2D_ARRAY instructions only)
    uint32_t depth = 1;       // T# type 3D: slices (DEPTH + 1)
    uint32_t view_type = 1;   // VkImageViewType: 1 2D, 2 3D, 5 2D array
};
// 2D, 3D (type 10: depth = DEPTH + 1, one level only) or 2D array (type 13: layers = DEPTH + 1,
// base array 0 only), linear (SW mode 0), base level 0 (where levels beyond 0 lie is the memory
// layout's business, not the descriptor's), the float-class GFX10 image formats of resource.cpp's
// table (UNORM / SNORM / FLOAT / SRGB, BC1-BC7). Linear rows are assumed to be `width` texels
// apart (the assumption the image_load path shares; the T# has no full pitch field for this case
// in table 45).
std::expected<TextureView, std::string> describe_texture(std::span<const uint32_t, 8> t);

struct SamplerState {
    uint32_t mag_filter = 0, min_filter = 0; // VkFilter
    uint32_t mipmap_mode = 0;                // VkSamplerMipmapMode
    uint32_t address[3] = {};                // VkSamplerAddressMode u, v, w
    float min_lod = 0, max_lod = 0, lod_bias = 0;
    // S# mip filter "none": sample the T#'s base level only (the view gets one level); the LOD
    // is still computed, clamped and selects the mag or min filter.
    bool base_level_only = false;
    // Anisotropic filtering: 1 = off, else 2^MAX_ANISO_RATIO (2..16), when the xy filters are
    // anisotropic. ANISO_THRESHOLD and ANISO_BIAS only tune how many samples the hardware takes;
    // Vulkan has no equivalent, so they are not honoured (approximation).
    float max_anisotropy = 1.0f;
};
// Point / bilinear / anisotropic (point or linear) mag and min filters, mip filter none / point /
// linear, clamp modes Wrap, Mirror, ClampLastTexel, MirrorOnceLastTexel, normalized coordinates,
// no reduction (filter_mode blend), no degamma, no coordinate truncation, no secondary LOD bias.
std::expected<SamplerState, std::string> describe_sampler(std::span<const uint32_t, 4> s);

// A scalar value the program computes from its user SGPRs, constants and memory, as a node of an
// expression: operands `a`..`d` are indices of earlier nodes (-1: unused). Scalar instructions
// only, so a value is the same for every lane of a draw and the CPU can compute it.
struct ExprNode {
    enum Op : uint32_t {
        constant,    // imm
        user,        // user SGPR number imm
        load,        // dword at (a | b << 32) + c + imm (s_load: c is the register offset)
        buffer_load, // dword at offset c + imm of the buffer whose V# dwords 0..2 are a, b, d
        add, sub, mul, shl, lshr, ashr, and_, or_, xor_,
        bfm,         // ((1 << (a & 31)) - 1) << (b & 31)
        bfe_u        // unsigned bit field of a: offset b & 31, width (b >> 16) & 127
    };
    uint32_t op = constant;
    int32_t a = -1, b = -1, c = -1, d = -1;
    uint32_t imm = 0;
    bool operator==(const ExprNode&) const = default;
};

// A sampled (image, sampler) pair: the nodes of the T#'s 8 dwords and the S#'s 4 dwords.
struct TextureBinding {
    int32_t image[8] = {};
    int32_t sampler[4] = {};
    bool arrayed = false; // sampled by dim 2D_ARRAY instructions (a 2D array view is bound)
    // MIMG dim of the instructions that sample the pair: 0 1D, 1 2D, 2 3D, 5 2D array. The SPIR-V
    // image type follows it, so the runtime binds a view of that type (VK_IMAGE_VIEW_TYPE_3D for
    // 2).
    uint8_t dim = 1;
    bool operator==(const TextureBinding&) const = default;
};
constexpr uint32_t kMaxTextureBindings = 8;

struct BindingSet {
    std::vector<ExprNode> nodes;
    std::vector<TextureBinding> bindings; // distinct pairs, in program order of first use
    std::vector<std::pair<uint32_t, uint32_t>> sites; // (image_sample byte offset, binding)
};
// Finds the descriptors of every reachable image_sample by dataflow over the program's blocks: a
// register is traceable where every path computed the same expression. Refused (with the sample
// and register): a descriptor that is not traceable, indirect jumps, more than
// kMaxTextureBindings pairs.
std::expected<BindingSet, std::string> find_texture_bindings(std::span<const Inst> program,
                                                             uint32_t user_sgprs);

// Reads one dword of guest memory; false when it cannot.
using ReadDword = std::function<bool(uint64_t address, uint32_t* out)>;
// Evaluates the nodes `roots` for the given user SGPR values. False when a node refers outside
// the list, a user SGPR is missing or a read fails. A buffer load past the V#'s records reads 0.
bool evaluate(std::span<const ExprNode> nodes, std::span<const int32_t> roots,
              std::span<const uint32_t> user_sgprs, const ReadDword& read, uint32_t* out);

} // namespace shader::rdna
