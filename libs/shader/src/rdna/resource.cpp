// RDNA2 resource descriptors seen from the Vulkan side (resource.hpp).
#include "resource.hpp"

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
    if (type != 9)
        return refuse("T# type (only 9 = 2D)", type);
    if (sw != 0)
        return refuse("T# SW mode (tiled layouts need detiling; only 0 = linear)", sw);
    const uint32_t base_level = field(t, 108, 4), last_level = field(t, 112, 4);
    if (base_level != 0 || last_level != 0)
        return refuse("T# mip range (base_level << 4 | last_level; only one level)",
                      base_level << 4 | last_level);
    switch (format) { // table 47
    case 1:
        v.format = vkenum::kFormatR8Unorm, v.texel_bytes = 1;
        break;
    case 22:
        v.format = vkenum::kFormatR32Sfloat, v.texel_bytes = 4;
        break;
    case 56:
        v.format = vkenum::kFormatR8G8B8A8Unorm, v.texel_bytes = 4;
        break;
    case 77:
        v.format = vkenum::kFormatR32G32B32A32Sfloat, v.texel_bytes = 16;
        break;
    default:
        return refuse("T# data format (table 47)", format);
    }
    v.address = (uint64_t{field(t, 32, 8)} << 32 | t[0]) << 8;
    v.width = field(t, 62, 16) + 1;
    v.height = field(t, 78, 16) + 1;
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
    if (const uint32_t v = field(s, 9, 3))
        return refuse("S# max aniso ratio", v);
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
    if (mag > 1)
        return refuse("S# xy mag filter (anisotropic)", mag);
    if (min > 1)
        return refuse("S# xy min filter (anisotropic)", min);
    if (z != 0)
        return refuse("S# z filter", z);
    if (mip > 2)
        return refuse("S# mip filter", mip);
    r.mag_filter = mag == 0 ? vkenum::kFilterNearest : vkenum::kFilterLinear;
    r.min_filter = min == 0 ? vkenum::kFilterNearest : vkenum::kFilterLinear;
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

std::optional<uint64_t> descriptor_address(const DescriptorSource& src,
                                           std::span<const uint32_t> s) {
    if (src.kind == DescriptorSource::Kind::user_sgprs)
        return std::nullopt;
    uint64_t base = s[src.sgpr];
    if (src.kind == DescriptorSource::Kind::table64)
        base |= uint64_t{s[src.sgpr + 1]} << 32;
    uint64_t off = src.offset;
    if (src.index_sgpr >= 0)
        off += uint64_t{s[static_cast<unsigned>(src.index_sgpr)]} << src.index_shift;
    return base + off;
}

namespace {

// Abstract value of an SGPR during the provenance walk.
struct Val {
    enum K : uint8_t { unknown, user, constant, shl_user, desc } k = unknown;
    uint32_t a = 0, b = 0; // user: SGPR; constant: value; shl_user: SGPR, shift; desc: id, dword
};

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

} // namespace

std::expected<std::vector<TextureBinding>, std::string>
find_texture_bindings(std::span<const Inst> program, uint32_t user_sgprs) {
    std::array<Val, 106> s{};
    for (uint32_t i = 0; i < user_sgprs && i < s.size(); ++i)
        s[i] = {Val::user, i, 0};
    std::vector<DescriptorSource> loads; // desc ids
    std::vector<TextureBinding> out;
    bool control_flow = false;
    auto val_of = [&](const Inst& in, uint16_t code) -> Val {
        if (code < s.size())
            return s[code];
        if (auto c = inline_constant(in, code))
            return {Val::constant, *c, 0};
        return {};
    };
    auto kill = [&](uint16_t code, unsigned n) {
        for (unsigned k = 0; k < n; ++k)
            if (code + k < s.size())
                s[code + k] = {};
    };
    // The descriptor in SGPRs first..first+n-1, if they hold one load's dwords 0..n-1 or n
    // consecutive user SGPRs.
    auto source_of = [&](unsigned first, unsigned n) -> std::optional<DescriptorSource> {
        if (first + n > s.size())
            return std::nullopt;
        const Val v0 = s[first];
        for (unsigned k = 0; k < n; ++k) {
            const Val v = s[first + k];
            if (v0.k == Val::desc && (v.k != Val::desc || v.a != v0.a || v.b != k))
                return std::nullopt;
            if (v0.k == Val::user && (v.k != Val::user || v.a != v0.a + k))
                return std::nullopt;
        }
        if (v0.k == Val::desc) {
            DescriptorSource d = loads[v0.a];
            d.dwords = n;
            return d;
        }
        if (v0.k == Val::user)
            return DescriptorSource{DescriptorSource::Kind::user_sgprs, v0.a, 0, -1, 0, n};
        if (v0.k == Val::constant) {
            // Every dword was built by the code from constants (s_mov with literals): the
            // descriptor is a compile-time constant of the shader.
            DescriptorSource d;
            d.kind = DescriptorSource::Kind::literal;
            d.dwords = n;
            for (unsigned k = 0; k < n; ++k) {
                if (s[first + k].k != Val::constant)
                    return std::nullopt;
                d.literal[k] = s[first + k].a;
            }
            return d;
        }
        return std::nullopt;
    };
    for (const Inst& in : program) {
        const std::string_view n = in.name ? in.name : "";
        if (in.format == Format::sopp) {
            if (n == "s_branch" || n.starts_with("s_cbranch") || n == "s_setpc_b64")
                control_flow = true;
            continue;
        }
        if (in.format == Format::mimg && n.starts_with("image_sample")) {
            if (control_flow)
                return std::unexpected(
                    std::string(n) + " at byte " + std::to_string(in.offset) +
                    ": descriptor provenance through control flow not supported");
            auto image = source_of(in.srsrc * 4u, 8), sampler = source_of(in.ssamp * 4u, 4);
            if (!image || !sampler)
                return std::unexpected(
                    std::string(n) + " at byte " + std::to_string(in.offset) + ": " +
                    (!image ? "T# s[" + std::to_string(in.srsrc * 4u) + ":" +
                                  std::to_string(in.srsrc * 4u + 7) + "] "
                            : std::string()) +
                    (!sampler ? "S# s[" + std::to_string(in.ssamp * 4u) + ":" +
                                    std::to_string(in.ssamp * 4u + 3) + "] "
                              : std::string()) +
                    "not traceable to user SGPRs");
            const TextureBinding b{*image, *sampler};
            bool seen = false;
            for (const auto& e : out)
                seen |= e == b;
            if (!seen)
                out.push_back(b);
            continue;
        }
        if (in.format == Format::smem) {
            const unsigned count = smem_dwords(n);
            const bool load = n.starts_with("s_load_dword");
            auto trace = [&]() -> std::optional<DescriptorSource> {
                if (!load || in.sbase + 1u >= s.size())
                    return std::nullopt;
                const Val lo = s[in.sbase], hi = s[in.sbase + 1u];
                const Val off = val_of(in, in.soffset); // NULL: constant 0
                DescriptorSource d;
                if (lo.k == Val::user && hi.k == Val::constant && hi.a == 0)
                    d.kind = DescriptorSource::Kind::table32, d.sgpr = lo.a;
                else if (lo.k == Val::user && hi.k == Val::user && hi.a == lo.a + 1)
                    d.kind = DescriptorSource::Kind::table64, d.sgpr = lo.a;
                else
                    return std::nullopt;
                d.offset = static_cast<uint32_t>(in.mem_offset);
                if (off.k == Val::constant)
                    d.offset += off.a;
                else if (off.k == Val::user)
                    d.index_sgpr = static_cast<int>(off.a);
                else if (off.k == Val::shl_user)
                    d.index_sgpr = static_cast<int>(off.a), d.index_shift = off.b;
                else
                    return std::nullopt;
                return d;
            };
            const std::optional<DescriptorSource> src = trace();
            kill(in.sdata, count);
            if (src) {
                loads.push_back(*src);
                for (unsigned k = 0; k < count && in.sdata + k < s.size(); ++k)
                    s[in.sdata + k] = {Val::desc, static_cast<uint32_t>(loads.size() - 1), k};
            }
            continue;
        }
        if (in.format == Format::sop1 && (n == "s_mov_b32" || n == "s_mov_b64")) {
            const unsigned w = n == "s_mov_b64" ? 2 : 1;
            Val v[2] = {val_of(in, in.src[0]), {}};
            if (w == 2) {
                if (in.src[0] < s.size() - 1)
                    v[1] = s[in.src[0] + 1];
                else if (v[0].k == Val::constant && in.src[0] != op::kLiteral) // sign-extended
                    v[1] = {Val::constant, (v[0].a >> 31) ? ~0u : 0u, 0};
                else if (v[0].k == Val::constant && (v[0].a >> 31) == 0) // literal: upper dword 0
                    v[1] = {Val::constant, 0, 0};
                else
                    v[0] = {};
            }
            kill(in.dst, w);
            for (unsigned k = 0; k < w; ++k)
                if (in.dst + k < s.size())
                    s[in.dst + k] = v[k];
            continue;
        }
        if (in.format == Format::sopk && n == "s_movk_i32") {
            kill(in.dst, 1);
            if (in.dst < s.size())
                s[in.dst] = {Val::constant, static_cast<uint32_t>(in.simm16), 0};
            continue;
        }
        if (in.format == Format::sop2 && n == "s_bfm_b32") { // ((1 << (a & 31)) - 1) << (b & 31)
            const Val a = val_of(in, in.src[0]), b = val_of(in, in.src[1]);
            Val r;
            if (a.k == Val::constant && b.k == Val::constant)
                r = {Val::constant, ((1u << (a.a & 31)) - 1u) << (b.a & 31), 0};
            kill(in.dst, 1);
            if (in.dst < s.size())
                s[in.dst] = r;
            continue;
        }
        if (in.format == Format::sop2 && n == "s_lshl_b32") {
            const Val a = val_of(in, in.src[0]), b = val_of(in, in.src[1]);
            Val r;
            if (b.k == Val::constant && a.k == Val::user)
                r = {Val::shl_user, a.a, b.a & 31};
            else if (b.k == Val::constant && a.k == Val::constant)
                r = {Val::constant, a.a << (b.a & 31), 0};
            kill(in.dst, 1);
            if (in.dst < s.size())
                s[in.dst] = r;
            continue;
        }
        // Any other SGPR write invalidates its destination (conservatively two SGPRs for 64-bit
        // results and lane masks; s_movrel* writes an M0-relative SGPR: everything).
        if (n.starts_with("s_movrel")) {
            kill(0, static_cast<unsigned>(s.size()));
            continue;
        }
        const bool wide =
            n.find("64") != std::string_view::npos || n.find("x2") != std::string_view::npos;
        switch (in.format) {
        case Format::sop1:
        case Format::sop2:
        case Format::sopk:
            kill(in.dst, wide ? 2 : 1);
            break;
        case Format::vop1:
        case Format::vop3:
            if (n.find("readlane") != std::string_view::npos ||
                n.find("readfirstlane") != std::string_view::npos)
                kill(static_cast<uint16_t>(in.dst >= op::kVgpr ? in.dst - op::kVgpr : in.dst), 1);
            else if (in.format == Format::vop3 && in.dst < op::kVgpr)
                kill(in.dst, 2); // promoted compare: lane mask
            if (in.format == Format::vop3 && vop3b(n))
                kill(in.sdst, 2); // carry / lane mask out
            break;
        default:
            break;
        }
    }
    return out;
}

} // namespace shader::rdna
