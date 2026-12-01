// RDNA2 resource descriptors seen from the Vulkan side (resource.hpp).
#include "resource.hpp"

#include "interp.hpp"

#include <set>

#include <map>

#include <array>
#include <cstring>
#include <string_view>

namespace shader::rdna {

namespace {

uint32_t field(std::span<const uint32_t> d, unsigned lo, unsigned width) { // bit range over dwords
    uint64_t v = 0;
    for (unsigned b = 0; b < width; ++b) {
        const unsigned bit = lo + b;
        v |= uint64_t{(d[bit / 32] >> (bit % 32)) & 1} << b;
    }
    return static_cast<uint32_t>(v);
}
std::unexpected<std::string> refuse(std::string_view what, uint32_t value) {
    return std::unexpected(std::string(what) + " " + std::to_string(value) + " not supported");
}

} // namespace

std::expected<TextureView, std::string> describe_texture(std::span<const uint32_t, 8> t) {
    TextureView v;
    const uint32_t type = field(t, 124, 4), sw = field(t, 116, 5), format = field(t, 52, 9);
    if (type != 9 && type != 10 && type != 13)
        return refuse("T# type (only 9 = 2D, 10 = 3D, 13 = 2D array)", type);
    if (sw != 0)
        return refuse("T# SW mode (tiled layouts need detiling; only 0 = linear)", sw);
    const uint32_t base_level = field(t, 108, 4), last_level = field(t, 112, 4);
    if (base_level != 0)
        return refuse("T# base level (only 0)", base_level);
    // GFX10 IMG_FORMAT -> VkFormat and bytes per element (a 4x4 block for BC): the inverse of
    // rt::rdna_image_format (Mesa gfx10-rsrc.json numbering; float-class formats only, an integer
    // one needs a uint / sint image the translator does not emit).
    struct FormatEntry {
        uint32_t img, vk, bytes;
        bool block;
    };
    static constexpr FormatEntry kFormats[] = {
        {1, vkenum::kFormatR8Unorm, 1, false},
        {2, vkenum::kFormatR8Snorm, 1, false},
        {7, vkenum::kFormatR16Unorm, 2, false},
        {8, vkenum::kFormatR16Snorm, 2, false},
        {13, vkenum::kFormatR16Sfloat, 2, false},
        {14, vkenum::kFormatR8G8Unorm, 2, false},
        {15, vkenum::kFormatR8G8Snorm, 2, false},
        {22, vkenum::kFormatR32Sfloat, 4, false},
        {23, vkenum::kFormatR16G16Unorm, 4, false},
        {24, vkenum::kFormatR16G16Snorm, 4, false},
        {29, vkenum::kFormatR16G16Sfloat, 4, false},
        {36, vkenum::kFormatB10G11R11UfloatPack32, 4, false},
        {50, vkenum::kFormatA2B10G10R10UnormPack32, 4, false},
        {56, vkenum::kFormatR8G8B8A8Unorm, 4, false},
        {57, vkenum::kFormatR8G8B8A8Snorm, 4, false},
        {64, vkenum::kFormatR32G32Sfloat, 8, false},
        {65, vkenum::kFormatR16G16B16A16Unorm, 8, false},
        {66, vkenum::kFormatR16G16B16A16Snorm, 8, false},
        {71, vkenum::kFormatR16G16B16A16Sfloat, 8, false},
        {77, vkenum::kFormatR32G32B32A32Sfloat, 16, false},
        {130, vkenum::kFormatR8G8B8A8Srgb, 4, false},
        {132, vkenum::kFormatE5B9G9R9UfloatPack32, 4, false},
        {169, vkenum::kFormatBc1RgbaUnormBlock, 8, true},
        {170, vkenum::kFormatBc1RgbaSrgbBlock, 8, true},
        {171, vkenum::kFormatBc2UnormBlock, 16, true},
        {172, vkenum::kFormatBc2SrgbBlock, 16, true},
        {173, vkenum::kFormatBc3UnormBlock, 16, true},
        {174, vkenum::kFormatBc3SrgbBlock, 16, true},
        {175, vkenum::kFormatBc4UnormBlock, 8, true},
        {176, vkenum::kFormatBc4SnormBlock, 8, true},
        {177, vkenum::kFormatBc5UnormBlock, 16, true},
        {178, vkenum::kFormatBc5SnormBlock, 16, true},
        {179, vkenum::kFormatBc6hUfloatBlock, 16, true},
        {180, vkenum::kFormatBc6hSfloatBlock, 16, true},
        {181, vkenum::kFormatBc7UnormBlock, 16, true},
        {182, vkenum::kFormatBc7SrgbBlock, 16, true},
    };
    const FormatEntry* entry = nullptr;
    for (const FormatEntry& e : kFormats)
        if (e.img == format)
            entry = &e;
    if (entry == nullptr)
        return refuse("T# data format (GFX10 IMG_FORMAT)", format);
    v.format = entry->vk;
    v.texel_bytes = entry->bytes;
    v.address = (uint64_t{field(t, 32, 8)} << 32 | t[0]) << 8;
    v.width = field(t, 62, 16) + 1;
    v.height = field(t, 78, 16) + 1;
    // Levels base .. last; no more than the full chain of the base size.
    uint32_t chain = 1;
    for (uint32_t m = v.width > v.height ? v.width : v.height; m > 1; m >>= 1)
        ++chain;
    v.levels = last_level + 1;
    // Word 4 (Mesa ac_build_gfx10_texture_descriptor: DEPTH_GFX10(depth) | BASE_ARRAY(first
    // layer); "depth is the last accessible layer on gfx9+"). DEPTH is 13 bits (GFX10.3 puts the
    // pitch's bits from 13 up in PITCH_MSB); bit positions DEPTH [140:128], PITCH_MSB [142:141],
    // BASE_ARRAY [156:144]: not quoted from a register header (hypothesis, see the handoff).
    const uint32_t depth = field(t, 128, 13), pitch_msb = field(t, 141, 2),
                   base_array = field(t, 144, 13);
    if (type == 13) {
        if (base_array != 0)
            return refuse("T# base array (only 0)", base_array);
        v.layers = depth + 1;
        v.arrayed = true;
        v.view_type = 5;
    } else if (type == 10) {
        // 3D: DEPTH is the depth - 1 (Mesa ac_build_gfx10_texture_descriptor: "depth - 1" for 3D;
        // hypothesis as for the other word-4 fields). Mipmapped 3D: where the levels' slices lie
        // is the layout's business, not handled.
        if (pitch_msb != 0 || base_array != 0)
            return refuse("T# 3D with PITCH_MSB / BASE_ARRAY set", pitch_msb | base_array);
        if (v.levels != 1)
            return refuse("T# 3D mip levels (only 1)", v.levels);
        v.depth = depth + 1;
        v.view_type = 2;
    } else if (depth != 0 || pitch_msb != 0) {
        // GFX10.3 2D: DEPTH and PITCH_MSB hold a custom pitch - 1 (in texels). Rows `width` texels
        // apart is all the layout path supports.
        const uint32_t pitch = ((pitch_msb << 13) | depth) + 1;
        if (pitch != v.width)
            return refuse("T# custom pitch (texels; only the width)", pitch);
    }
    if (v.levels > chain)
        return refuse("T# mip range (more levels than the size allows)", v.levels);
    for (unsigned c = 0; c < 4; ++c) {
        const uint32_t sel = field(t, 96 + 3 * c, 3);
        if (sel == 2 || sel == 3)
            return refuse("T# dst_sel", sel);
        v.swizzle[c] = sel == 0   ? vkenum::kSwizzleZero
                       : sel == 1 ? vkenum::kSwizzleOne
                                  : vkenum::kSwizzleR + (sel - 4);
    }
    return v;
}

std::expected<SamplerState, std::string> describe_sampler(std::span<const uint32_t, 4> s) {
    SamplerState r;
    for (unsigned k = 0; k < 3; ++k) {
        const uint32_t mode = field(s, 3 * k, 3);
        static constexpr uint32_t kMap[] = {vkenum::kAddressRepeat, vkenum::kAddressMirroredRepeat,
                                            vkenum::kAddressClampToEdge,
                                            vkenum::kAddressMirrorClampToEdge};
        if (mode > 3)
            return refuse("S# clamp mode (border modes not implemented)", mode);
        r.address[k] = kMap[mode];
    }
    const uint32_t ratio = field(s, 9, 3); // MAX_ANISO_RATIO: 0..4 = 1x..16x
    if (ratio > 4)
        return refuse("S# max aniso ratio", ratio);
    if (const uint32_t v = field(s, 15, 1))
        return refuse("S# force unnormalized", v);
    if (const uint32_t v = field(s, 19, 1))
        return refuse("S# mc coord trunc", v);
    if (const uint32_t v = field(s, 20, 1))
        return refuse("S# force degamma", v);
    if (const uint32_t v = field(s, 27, 1))
        return refuse("S# trunc coord", v);
    if (const uint32_t v = field(s, 29, 2))
        return refuse("S# filter_mode (min / max reduction)", v);
    if (const uint32_t v = field(s, 78, 6))
        return refuse("S# lod bias sec", v);
    const uint32_t mag = field(s, 84, 2), min = field(s, 86, 2), z = field(s, 88, 2),
                   mip = field(s, 90, 2);
    // XY filters: 0 point, 1 bilinear, 2 anisotropic point, 3 anisotropic linear.
    if (z != 0)
        return refuse("S# z filter", z);
    if (mip > 2)
        return refuse("S# mip filter", mip);
    r.mag_filter = mag == 0 || mag == 2 ? vkenum::kFilterNearest : vkenum::kFilterLinear;
    r.min_filter = min == 0 || min == 2 ? vkenum::kFilterNearest : vkenum::kFilterLinear;
    r.max_anisotropy = (mag >= 2 || min >= 2) && ratio != 0 ? static_cast<float>(1u << ratio) : 1.0f;
    r.mipmap_mode = mip == 2 ? vkenum::kMipmapLinear : vkenum::kMipmapNearest;
    r.min_lod = static_cast<float>(field(s, 32, 12)) / 256.0f; // u4.8
    r.max_lod = static_cast<float>(field(s, 44, 12)) / 256.0f;
    r.base_level_only = mip == 0;
    int32_t bias = static_cast<int32_t>(field(s, 64, 14)); // s6.8, bits 77:64
    if (bias & 0x2000)
        bias -= 0x4000;
    r.lod_bias = static_cast<float>(bias) / 256.0f;
    return r;
}

namespace {

constexpr size_t kMaxNodes = 4096;
constexpr unsigned kSgprs = 106;
using State = std::array<int32_t, kSgprs>; // node per SGPR, -1 unknown

std::optional<uint32_t> inline_constant(const Inst& in, uint16_t code) {
    if (code >= 128 && code <= 192)
        return code - 128u;
    if (code >= 193 && code <= 208)
        return static_cast<uint32_t>(-static_cast<int32_t>(code - 192));
    if (code == op::kNull)
        return 0u;
    if (code == op::kLiteral)
        return in.literal;
    return std::nullopt;
}

// VOP3b encodings (an SGPR destination besides vdst; decode.cpp is_vop3b).
bool vop3b(std::string_view n) {
    return n.find("_co_") != std::string_view::npos || n.ends_with("_co") ||
           n.starts_with("v_div_scale") || n.starts_with("v_mad_u64_u32") ||
           n.starts_with("v_mad_i64_i32");
}

unsigned smem_dwords(std::string_view n) {
    for (unsigned d : {16u, 8u, 4u, 2u})
        if (n.ends_with("x" + std::to_string(d)))
            return d;
    return 1;
}

// Hash-consed nodes: equal expressions get one index, so joins compare indices.
class Nodes {
public:
    int32_t make(uint32_t op, int32_t a = -1, int32_t b = -1, int32_t c = -1, int32_t d = -1,
                 uint32_t imm = 0) {
        const std::array<uint32_t, 6> key{op, static_cast<uint32_t>(a), static_cast<uint32_t>(b),
                                          static_cast<uint32_t>(c), static_cast<uint32_t>(d), imm};
        if (auto it = index_.find(key); it != index_.end())
            return it->second;
        if (list.size() >= kMaxNodes)
            return -1;
        list.push_back({op, a, b, c, d, imm});
        const auto n = static_cast<int32_t>(list.size() - 1);
        index_.emplace(key, n);
        return n;
    }
    int32_t constant(uint32_t v) { return make(ExprNode::constant, -1, -1, -1, -1, v); }
    std::vector<ExprNode> list;

private:
    std::map<std::array<uint32_t, 6>, int32_t> index_;
};

// A scalar ALU instruction whose sources are all known constants, evaluated by the CPU
// interpreter (the translator's execution oracle, so the semantics are those the GPU tests
// check): the destination dwords' values, the second one only when the instruction writes it.
// The title builds static S#s this way (s_bfm_b64 s[20:21], 2, 54; s_brev_b32). Not folded:
// instructions that read SCC, EXEC, M0, the PC or their own destination, and any whose SGPR
// sources (both dwords of a 64-bit one) are not constant nodes.
struct Folded {
    uint32_t value[2] = {};
    bool wide = false;
};
std::optional<Folded> fold(const Inst& in, const State& s, const Nodes& nodes) {
    const std::string_view n = in.name ? in.name : "";
    if ((in.format != Format::sop1 && in.format != Format::sop2) || in.dst >= kSgprs)
        return std::nullopt;
    for (std::string_view impure : {"exec", "s_getpc", "s_setpc", "s_swappc", "s_rfe", "s_movrel",
                                    "s_cselect", "s_addc", "s_subb", "s_cmov", "s_bitset",
                                    "s_cbranch", "s_cmp", "s_bitcmp"})
        if (n.find(impure) != std::string_view::npos)
            return std::nullopt;
    auto constant_node = [&](int32_t node) {
        return node >= 0 && nodes.list[static_cast<size_t>(node)].op == ExprNode::constant;
    };
    const bool wide_source = n.find("64") != std::string_view::npos;
    Wave w[2];
    const unsigned sources = in.format == Format::sop2 ? 2 : 1;
    for (unsigned k = 0; k < sources; ++k) {
        const uint16_t code = in.src[k];
        if (code >= kSgprs) {
            if (!inline_constant(in, code))
                return std::nullopt; // VCC, M0, EXEC, SCC, float constants: not folded
            continue;
        }
        for (unsigned d = 0; d < (wide_source ? 2u : 1u); ++d) {
            if (code + d >= kSgprs || !constant_node(s[code + d]))
                return std::nullopt;
            for (Wave& x : w)
                x.s[code + d] = nodes.list[static_cast<size_t>(s[code + d])].imm;
        }
    }
    // Two runs that differ in everything the sources do not set (other SGPRs, SCC, the dword
    // after the destination): equal results do not depend on them, and the second destination
    // dword is written only if it no longer holds its run's own filler.
    static const std::vector<Inst> end = [] {
        const uint32_t word = 0xbf810000u; // s_endpgm
        return decode(std::span<const uint32_t>(&word, 1)).value_or(std::vector<Inst>{});
    }();
    if (end.size() != 1)
        return std::nullopt;
    std::vector<Inst> program{in, end[0]};
    program[0].offset = 0;
    program[1].offset = in.dwords * 4u;
    constexpr uint32_t kFill[2] = {0x5a5a5a5au, 0xa5a5a5a5u}, kNext[2] = {0x13579bdfu, 0x2468ace0u};
    const unsigned next = in.dst + 1u;
    for (unsigned r = 0; r < 2; ++r) {
        for (unsigned code = 0; code < kSgprs; ++code)
            if (!constant_node(s[code]))
                w[r].s[code] = kFill[r];
        w[r].scc = r == 1;
        if (next < kSgprs)
            w[r].s[next] = kNext[r];
        if (!run(program, w[r], Memory{}, 4))
            return std::nullopt;
    }
    Folded f;
    f.value[0] = w[0].s[in.dst];
    if (w[1].s[in.dst] != f.value[0])
        return std::nullopt;
    if (next < kSgprs) {
        const bool written[2] = {w[0].s[next] != kNext[0], w[1].s[next] != kNext[1]};
        if (written[0] != written[1] || (written[0] && w[0].s[next] != w[1].s[next]))
            return std::nullopt;
        f.wide = written[0];
        f.value[1] = w[0].s[next];
    }
    return f;
}

// The effect of one instruction on the SGPR expressions.
void step(const Inst& in, State& s, Nodes& nodes) {
    const std::string_view n = in.name ? in.name : "";
    auto read = [&](uint16_t code) -> int32_t {
        if (code < kSgprs)
            return s[code];
        if (auto c = inline_constant(in, code))
            return nodes.constant(*c);
        return -1;
    };
    auto kill = [&](unsigned code, unsigned count) {
        for (unsigned k = 0; k < count; ++k)
            if (code + k < kSgprs)
                s[code + k] = -1;
    };
    auto write = [&](unsigned code, int32_t v) {
        if (code < kSgprs)
            s[code] = v;
    };
    if (in.format == Format::smem) {
        const unsigned count = smem_dwords(n);
        const bool buffer = n.starts_with("s_buffer_load_dword");
        const bool plain = n.starts_with("s_load_dword");
        int32_t a = -1, b = -1, d = -1;
        const int32_t offset = read(in.soffset);
        if ((buffer || plain) && in.sbase + (buffer ? 2u : 1u) < kSgprs) {
            a = s[in.sbase];
            b = s[in.sbase + 1u];
            if (buffer)
                d = s[in.sbase + 2u];
        }
        const bool known = offset >= 0 && a >= 0 && b >= 0 && (!buffer || d >= 0);
        kill(in.sdata, count);
        for (unsigned k = 0; known && k < count; ++k)
            write(in.sdata + k,
                  nodes.make(buffer ? ExprNode::buffer_load : ExprNode::load, a, b, offset, d,
                             static_cast<uint32_t>(in.mem_offset) + 4 * k));
        return;
    }
    if (in.format == Format::sop1 && (n == "s_mov_b32" || n == "s_mov_b64")) {
        const bool wide = n == "s_mov_b64";
        const int32_t lo = read(in.src[0]);
        int32_t hi = -1;
        if (wide) {
            if (in.src[0] + 1u < kSgprs)
                hi = s[in.src[0] + 1u];
            else if (auto c = inline_constant(in, in.src[0])) {
                if (in.src[0] != op::kLiteral) // inline: sign-extended
                    hi = nodes.constant((*c >> 31) ? ~0u : 0u);
                else if ((*c >> 31) == 0) // literal with bit 31 clear: upper dword 0
                    hi = nodes.constant(0);
            }
        }
        kill(in.dst, wide ? 2 : 1);
        write(in.dst, lo);
        if (wide)
            write(in.dst + 1u, hi);
        return;
    }
    if (in.format == Format::sopk && n == "s_movk_i32") {
        write(in.dst, nodes.constant(static_cast<uint32_t>(in.simm16)));
        return;
    }
    if (in.format == Format::sop2) {
        static const std::map<std::string_view, uint32_t> kOps{
            {"s_add_u32", ExprNode::add},  {"s_add_i32", ExprNode::add},
            {"s_sub_u32", ExprNode::sub},  {"s_sub_i32", ExprNode::sub},
            {"s_mul_i32", ExprNode::mul},  {"s_lshl_b32", ExprNode::shl},
            {"s_lshr_b32", ExprNode::lshr}, {"s_ashr_i32", ExprNode::ashr},
            {"s_and_b32", ExprNode::and_}, {"s_or_b32", ExprNode::or_},
            {"s_xor_b32", ExprNode::xor_}, {"s_bfm_b32", ExprNode::bfm},
            {"s_bfe_u32", ExprNode::bfe_u}};
        if (auto it = kOps.find(n); it != kOps.end()) {
            const int32_t a = read(in.src[0]), b = read(in.src[1]);
            write(in.dst, a >= 0 && b >= 0 ? nodes.make(it->second, a, b) : -1);
            return;
        }
        // Composed from the ops above (the title indexes descriptor tables with
        // s_pack_ll_b32_b16 of a user SGPR): RDNA2 ISA guide, SOP2 opcodes.
        const int32_t a = read(in.src[0]), b = read(in.src[1]);
        auto op = [&](uint32_t o, int32_t x, int32_t y) {
            return x >= 0 && y >= 0 ? nodes.make(o, x, y) : -1;
        };
        auto c = [&](uint32_t v) { return nodes.constant(v); };
        int32_t r = -2; // -2: not one of these
        if (n == "s_pack_ll_b32_b16") // D = {S1[15:0], S0[15:0]}
            r = op(ExprNode::or_, op(ExprNode::and_, a, c(0xffffu)), op(ExprNode::shl, b, c(16)));
        else if (n == "s_pack_lh_b32_b16") // D = {S1[31:16], S0[15:0]}
            r = op(ExprNode::or_, op(ExprNode::and_, a, c(0xffffu)),
                   op(ExprNode::and_, b, c(0xffff0000u)));
        else if (n == "s_pack_hh_b32_b16") // D = {S1[31:16], S0[31:16]}
            r = op(ExprNode::or_, op(ExprNode::lshr, a, c(16)),
                   op(ExprNode::and_, b, c(0xffff0000u)));
        else if (n == "s_andn2_b32")
            r = op(ExprNode::and_, a, op(ExprNode::xor_, b, c(~0u)));
        else if (n == "s_orn2_b32")
            r = op(ExprNode::or_, a, op(ExprNode::xor_, b, c(~0u)));
        else if (n == "s_lshl1_add_u32" || n == "s_lshl2_add_u32" || n == "s_lshl3_add_u32" ||
                 n == "s_lshl4_add_u32") // D = (S0 << N) + S1
            r = op(ExprNode::add, op(ExprNode::shl, a, c(static_cast<uint32_t>(n[6] - '0'))), b);
        if (r != -2) {
            write(in.dst, r);
            return;
        }
    }
    if (in.format == Format::sop1 && n == "s_not_b32") {
        const int32_t a = read(in.src[0]);
        write(in.dst, a >= 0 ? nodes.make(ExprNode::xor_, a, nodes.constant(~0u)) : -1);
        return;
    }
    if (auto f = fold(in, s, nodes)) {
        kill(in.dst, n.find("64") != std::string_view::npos || f->wide ? 2 : 1);
        write(in.dst, nodes.constant(f->value[0]));
        if (f->wide)
            write(in.dst + 1u, nodes.constant(f->value[1]));
        return;
    }
    // Any other SGPR write invalidates its destination (conservatively two SGPRs for 64-bit
    // results and lane masks; s_movrel* writes an M0-relative SGPR: everything).
    if (n.starts_with("s_movrel")) {
        kill(0, kSgprs);
        return;
    }
    const bool wide =
        n.find("64") != std::string_view::npos || n.find("x2") != std::string_view::npos;
    switch (in.format) {
    case Format::sop1:
    case Format::sop2:
    case Format::sopk:
        kill(in.dst, wide ? 2 : 1);
        break;
    case Format::vopc:
        break; // VCC (or EXEC): not an SGPR of the table
    case Format::vop1:
    case Format::vop3:
        if (n.find("readlane") != std::string_view::npos ||
            n.find("readfirstlane") != std::string_view::npos)
            kill(in.dst >= op::kVgpr ? in.dst - op::kVgpr : in.dst, 1);
        else if (in.format == Format::vop3 && in.dst < op::kVgpr)
            kill(in.dst, 2); // promoted compare: lane mask
        if (in.format == Format::vop3 && vop3b(n))
            kill(in.sdst, 2); // carry / lane mask out
        break;
    default:
        break;
    }
}

} // namespace

std::expected<BindingSet, std::string> find_texture_bindings(std::span<const Inst> program,
                                                             uint32_t user_sgprs) {
    BindingSet out;
    bool samples = false;
    for (const Inst& in : program)
        samples |= in.format == Format::mimg && in.name &&
                   std::string_view(in.name).starts_with("image_sample");
    if (!samples)
        return out;

    auto name = [](const Inst& in) { return std::string_view(in.name ? in.name : ""); };
    auto is_branch = [&](const Inst& in) {
        return in.format == Format::sopp &&
               (name(in) == "s_branch" || name(in).starts_with("s_cbranch_"));
    };
    std::map<uint32_t, size_t> at; // byte offset -> instruction index
    for (size_t i = 0; i < program.size(); ++i)
        at[program[i].offset] = i;
    std::set<size_t> leaders{0};
    std::map<size_t, size_t> target;
    for (size_t i = 0; i < program.size(); ++i) {
        const Inst& in = program[i];
        if (name(in) == "s_setpc_b64" || name(in) == "s_swappc_b64")
            return std::unexpected("indirect jump: descriptor provenance not supported");
        if (is_branch(in)) {
            const int64_t t = int64_t{in.offset} + 4 + int64_t{in.simm16} * 4;
            const auto it = at.find(static_cast<uint32_t>(t));
            if (t < 0 || it == at.end())
                return std::unexpected("branch target is not an instruction");
            target[i] = it->second;
            leaders.insert(it->second);
        }
        if ((is_branch(in) || name(in) == "s_endpgm") && i + 1 < program.size())
            leaders.insert(i + 1);
    }

    Nodes nodes;
    State entry;
    entry.fill(-1);
    for (uint32_t i = 0; i < user_sgprs && i < kSgprs; ++i)
        entry[i] = nodes.make(ExprNode::user, -1, -1, -1, -1, i);
    std::map<size_t, State> in_state{{0, entry}};
    std::set<size_t> work{0};
    auto block_end = [&](size_t first) {
        const auto next = leaders.upper_bound(first);
        return next == leaders.end() ? program.size() : *next;
    };
    auto join = [&](size_t block, const State& s) {
        auto it = in_state.find(block);
        if (it == in_state.end()) {
            in_state.emplace(block, s);
            work.insert(block);
            return;
        }
        bool changed = false;
        for (unsigned r = 0; r < kSgprs; ++r)
            if (it->second[r] >= 0 && it->second[r] != s[r]) {
                it->second[r] = -1;
                changed = true;
            }
        if (changed)
            work.insert(block);
    };
    // Terminates: after a block's first visit, joins only turn registers unknown.
    while (!work.empty()) {
        const size_t first = *work.begin();
        work.erase(work.begin());
        State s = in_state.at(first);
        const size_t end = block_end(first);
        for (size_t i = first; i < end; ++i)
            step(program[i], s, nodes);
        const Inst& last = program[end - 1];
        if (is_branch(last))
            join(target.at(end - 1), s);
        if (name(last) != "s_branch" && name(last) != "s_endpgm" && end < program.size())
            join(end, s);
    }

    // With the block states fixed, collect each sample's descriptors.
    for (const auto& [first, start] : in_state) {
        State s = start;
        for (size_t i = first; i < block_end(first); ++i) {
            const Inst& in = program[i];
            if (in.format == Format::mimg && name(in).starts_with("image_sample")) {
                TextureBinding b;
                auto take = [&](unsigned reg, int32_t* dst, unsigned count) {
                    if (reg + count > kSgprs)
                        return false;
                    for (unsigned k = 0; k < count; ++k)
                        if ((dst[k] = s[reg + k]) < 0)
                            return false;
                    return true;
                };
                const bool image = take(in.srsrc * 4u, b.image, 8);
                const bool sampler = take(in.ssamp * 4u, b.sampler, 4);
                if (!image || !sampler)
                    return std::unexpected(
                        std::string(name(in)) + " at byte " + std::to_string(in.offset) + ": " +
                        (!image ? "T# s[" + std::to_string(in.srsrc * 4u) + ":" +
                                      std::to_string(in.srsrc * 4u + 7) + "] "
                                : std::string()) +
                        (!sampler ? "S# s[" + std::to_string(in.ssamp * 4u) + ":" +
                                        std::to_string(in.ssamp * 4u + 3) + "] "
                                  : std::string()) +
                        "not traceable");
                b.arrayed = in.dim == 5;
                b.dim = in.dim;
                uint32_t index = 0;
                while (index < out.bindings.size() && !(out.bindings[index] == b))
                    ++index;
                if (index == out.bindings.size())
                    out.bindings.push_back(b);
                out.sites.emplace_back(in.offset, index);
            }
            step(in, s, nodes);
        }
    }
    if (out.bindings.size() > kMaxTextureBindings)
        return std::unexpected(std::to_string(out.bindings.size()) + " texture pairs: at most " +
                               std::to_string(kMaxTextureBindings));

    // Keep only the nodes the bindings use (operands precede their users, so order survives).
    std::vector<bool> used(nodes.list.size(), false);
    for (const auto& b : out.bindings) {
        for (int32_t r : b.image)
            used[static_cast<size_t>(r)] = true;
        for (int32_t r : b.sampler)
            used[static_cast<size_t>(r)] = true;
    }
    for (size_t i = nodes.list.size(); i-- > 0;)
        if (used[i])
            for (int32_t o : {nodes.list[i].a, nodes.list[i].b, nodes.list[i].c, nodes.list[i].d})
                if (o >= 0)
                    used[static_cast<size_t>(o)] = true;
    std::vector<int32_t> moved(nodes.list.size(), -1);
    for (size_t i = 0; i < nodes.list.size(); ++i) {
        if (!used[i])
            continue;
        ExprNode e = nodes.list[i];
        for (int32_t* o : {&e.a, &e.b, &e.c, &e.d})
            if (*o >= 0)
                *o = moved[static_cast<size_t>(*o)];
        moved[i] = static_cast<int32_t>(out.nodes.size());
        out.nodes.push_back(e);
    }
    for (auto& b : out.bindings) {
        for (int32_t& r : b.image)
            r = moved[static_cast<size_t>(r)];
        for (int32_t& r : b.sampler)
            r = moved[static_cast<size_t>(r)];
    }
    return out;
}

bool evaluate(std::span<const ExprNode> nodes, std::span<const int32_t> roots,
              std::span<const uint32_t> user_sgprs, const ReadDword& read, uint32_t* out) {
    // Only what the roots need, in node order (operands first).
    std::vector<bool> used(nodes.size(), false);
    for (int32_t r : roots) {
        if (r < 0 || static_cast<size_t>(r) >= nodes.size())
            return false;
        used[static_cast<size_t>(r)] = true;
    }
    for (size_t i = nodes.size(); i-- > 0;)
        if (used[i])
            for (int32_t o : {nodes[i].a, nodes[i].b, nodes[i].c, nodes[i].d})
                if (o >= 0) {
                    if (static_cast<size_t>(o) >= i)
                        return false;
                    used[static_cast<size_t>(o)] = true;
                }
    std::vector<uint32_t> value(nodes.size(), 0);
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (!used[i])
            continue;
        const ExprNode& e = nodes[i];
        auto v = [&](int32_t o) { return o >= 0 ? value[static_cast<size_t>(o)] : 0u; };
        const uint32_t a = v(e.a), b = v(e.b), c = v(e.c), d = v(e.d);
        uint32_t r = 0;
        switch (e.op) {
        case ExprNode::constant: r = e.imm; break;
        case ExprNode::user:
            if (e.imm >= user_sgprs.size())
                return false;
            r = user_sgprs[e.imm];
            break;
        case ExprNode::load: {
            const uint64_t address = ((uint64_t{a} | (uint64_t{b} << 32)) + c +
                                      static_cast<uint64_t>(static_cast<int32_t>(e.imm))) &
                                     ~uint64_t{3};
            if (!read(address, &r))
                return false;
            break;
        }
        case ExprNode::buffer_load: {
            const uint64_t base = a | (uint64_t{b & 0xffff} << 32);
            const uint64_t stride = (b >> 16) & 0x3fff;
            const uint64_t limit = stride != 0 ? stride * d : d; // as the translator
            const uint64_t offset = uint64_t{c} + e.imm;
            if (offset + 4 <= limit && !read((base + offset) & ~uint64_t{3}, &r))
                return false;
            break;
        }
        case ExprNode::add: r = a + b; break;
        case ExprNode::sub: r = a - b; break;
        case ExprNode::mul: r = a * b; break;
        case ExprNode::shl: r = a << (b & 31); break;
        case ExprNode::lshr: r = a >> (b & 31); break;
        case ExprNode::ashr:
            r = static_cast<uint32_t>(static_cast<int32_t>(a) >> (b & 31));
            break;
        case ExprNode::and_: r = a & b; break;
        case ExprNode::or_: r = a | b; break;
        case ExprNode::xor_: r = a ^ b; break;
        case ExprNode::bfm: r = ((1u << (a & 31)) - 1u) << (b & 31); break;
        case ExprNode::bfe_u: {
            const uint32_t offset = b & 31, width = (b >> 16) & 127;
            r = width == 0 ? 0 : width + offset >= 32 ? a >> offset
                                                      : (a >> offset) & ((1u << width) - 1u);
            break;
        }
        default:
            return false;
        }
        value[i] = r;
    }
    for (size_t k = 0; k < roots.size(); ++k)
        out[k] = value[static_cast<size_t>(roots[k])];
    return true;
}

} // namespace shader::rdna
