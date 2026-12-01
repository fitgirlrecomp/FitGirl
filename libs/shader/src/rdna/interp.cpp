// RDNA2 CPU reference interpreter (interp.hpp). Semantics from AMD's RDNA2 ISA guide
// (instruction descriptions, chapters 4-12); wave32.
#include "interp.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <string_view>
#include <unordered_map>

namespace shader::rdna {
namespace {

float f(uint32_t u) {
    return std::bit_cast<float>(u);
}
uint32_t u(float x) {
    return std::bit_cast<uint32_t>(x);
}

// Inline constants and special operands (not SGPR / VGPR / literal).
bool constant(uint16_t code, uint32_t* out) {
    if (code == op::kZero) {
        *out = 0;
        return true;
    }
    if (code >= 129 && code <= 192) {
        *out = code - 128;
        return true;
    }
    if (code >= 193 && code <= 208) {
        *out = static_cast<uint32_t>(192 - static_cast<int>(code));
        return true;
    }
    static constexpr uint32_t kFloats[9] = {0x3f000000, 0xbf000000, 0x3f800000,
                                            0xbf800000, 0x40000000, 0xc0000000,
                                            0x40800000, 0xc0800000, 0x3e22f983};
    if (code >= 240 && code <= 248) {
        *out = kFloats[code - 240];
        return true;
    }
    return false;
}

struct Ctx {
    Wave& w;
    const Memory& mem;
    const Inst* in;
    std::string error;
    // DPP16: operand 0 of every lane, read from its source lane before the instruction writes
    // anything (the destination may be the source VGPR).
    std::array<uint32_t, Wave::kMaxLanes> dpp{};

    bool fail(const std::string& m) {
        if (error.empty())
            error = m;
        return false;
    }
    // Scalar read of an operand (SGPR, special, constant, literal). VGPR: error.
    uint32_t sread(uint16_t code) {
        uint32_t c = 0;
        if (code < 128)
            return w.s[code];
        if (constant(code, &c))
            return c;
        if (code == op::kLiteral)
            return in->literal;
        if (code == op::kScc)
            return w.scc ? 1 : 0;
        if (code == op::kVccz)
            return w.mask(op::kVccLo) == 0 ? 1 : 0;
        if (code == op::kExecz)
            return w.exec() == 0 ? 1 : 0;
        fail("unsupported scalar operand " + std::to_string(code));
        return 0;
    }
    uint32_t read(uint16_t code, unsigned lane) {
        if (code >= op::kVgpr)
            return w.v[code - op::kVgpr][lane];
        if (code == op::kDpp16 && in->dpp)
            return dpp[lane];
        return sread(code);
    }
    uint64_t sread64(uint16_t code) {
        if (code < 127)
            return w.s[code] | (uint64_t{w.s[code + 1]} << 32);
        uint32_t c = 0;
        if (constant(code, &c)) // integer inline constants sign-extend; float ones: not supported
            return code >= 240
                       ? (fail("64-bit float inline constant"), 0)
                       : static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(c)));
        if (code == op::kLiteral)
            return in->literal;
        fail("unsupported 64-bit scalar operand");
        return 0;
    }
    void swrite(uint16_t code, uint32_t v) {
        if (code < 128 && code != op::kNull)
            w.s[code] = v;
        else if (code != op::kNull)
            fail("scalar write to operand " + std::to_string(code));
    }
    bool active(unsigned lane) const { return (w.exec() >> lane) & 1; }
    unsigned lanes() const { return w.lanes; }
};

enum class K {
    // scalar
    s_mov_b32,
    s_mov_b64,
    s_movk_i32,
    s_add_u32,
    s_sub_u32,
    s_add_i32,
    s_sub_i32,
    s_addc_u32,
    s_and_b32,
    s_or_b32,
    s_xor_b32,
    s_andn2_b32,
    s_orn2_b32,
    s_lshl_b32,
    s_lshr_b32,
    s_ashr_i32,
    s_mul_i32,
    s_min_u32,
    s_max_u32,
    s_min_i32,
    s_max_i32,
    s_cselect_b32,
    s_bfm_b32,
    s_not_b32,
    s_brev_b32,
    s_and_saveexec_b32,
    s_or_saveexec_b32,
    s_andn2_saveexec_b32,
    s_cmp_eq_u32,
    s_cmp_lg_u32,
    s_cmp_lt_u32,
    s_cmp_le_u32,
    s_cmp_gt_u32,
    s_cmp_ge_u32,
    s_cmp_eq_i32,
    s_cmp_lg_i32,
    s_cmp_lt_i32,
    s_cmp_le_i32,
    s_cmp_gt_i32,
    s_cmp_ge_i32,
    s_and_b64,
    s_or_b64,
    s_xor_b64,
    s_andn2_b64,
    s_orn2_b64,
    s_not_b64,
    s_cselect_b64,
    s_and_saveexec_b64,
    s_or_saveexec_b64,
    s_andn2_saveexec_b64,
    s_wqm_b32,
    s_wqm_b64,
    s_bcnt1_i32_b32,
    s_bcnt1_i32_b64,
    s_cmp_eq_u64,
    s_cmp_lg_u64,
    v_readlane_b32,
    image_load,
    image_store,
    buffer_load,
    buffer_store,
    image_sample,
    v_bfrev_b32,
    s_bfe_u32,
    v_interp,
    exp,
    s_endpgm,
    s_branch,
    s_cbranch_scc0,
    s_cbranch_scc1,
    s_cbranch_vccz,
    s_cbranch_vccnz,
    s_cbranch_execz,
    s_cbranch_execnz,
    nop,
    s_load,
    s_buffer_load,
    // vector
    v_mov_b32,
    v_not_b32,
    v_cvt_f32_u32,
    v_cvt_f32_i32,
    v_cvt_u32_f32,
    v_cvt_i32_f32,
    v_readfirstlane_b32,
    v_add_nc_u32,
    v_sub_nc_u32,
    v_subrev_nc_u32,
    v_and_b32,
    v_or_b32,
    v_xor_b32,
    v_lshlrev_b32,
    v_lshrrev_b32,
    v_ashrrev_i32,
    v_add_f32,
    v_sub_f32,
    v_subrev_f32,
    v_mul_f32,
    v_min_f32,
    v_max_f32,
    v_cvt_pkrtz_f16_f32,
    tbuffer_load,
    v_fma_mix_f32,
    v_fma_mixlo_f16,
    v_fma_mixhi_f16,
    v_min_u32,
    v_max_u32,
    v_min_i32,
    v_max_i32,
    v_mul_u32_u24,
    v_cndmask_b32,
    v_fmac_f32,
    v_fma_f32,
    v_fmamk_f32,
    v_fmaak_f32,
    v_rcp_f32,
    v_sqrt_f32,
    v_rsq_f32,
    v_exp_f32,
    v_log_f32,
    v_fract_f32,
    v_sin_f32,
    v_cos_f32,
    v_max3_f32,
    v_min3_f32,
    v_med3_f32,
    v_bfi_b32,
    v_cvt_f32_ubyte0,
    v_cvt_f32_ubyte1,
    v_cvt_f32_ubyte2,
    v_cvt_f32_ubyte3,
    v_lshrrev_b64,
    v_lshl_add_u32,
    v_add3_u32,
    v_mul_lo_u32,
    v_mad_u32_u24,
    v_bfe_u32,
    v_and_or_b32,
    v_lshl_or_b32,
    v_add_co_u32,
    v_add_co_ci_u32,
    v_cmp,
    global_load,
    global_store,
    ds,
    s_barrier,
    // batch 1 (title compute census): scalar
    s_ext,  // SOP1 / SOP2 / SOPC by name (scalar_ext)
    s_sopk, // SOPK by name
    // vector
    v_ext,          // per-lane VOP1 / VOP2 / VOP3 by name (valu_ext)
    v_cmp_class,    // n: 0 f32, 1 f16; bit 5 cmpx
    v_writelane_b32,
    v_swap_b32,
    v_lshlrev_b64,
    buffer_store_format,
};

struct Entry {
    K k;
    unsigned n = 0; // dwords (loads/stores), compare kind
};

// Compare kinds: low 3 bits relation (0 lt, 1 eq, 2 le, 3 gt, 4 ne, 5 ge), bits 3-4 type
// (0 u32, 1 i32, 2 f32), bit 5 cmpx.
const std::unordered_map<std::string_view, Entry>& table() {
    static const auto t = [] {
        std::unordered_map<std::string_view, Entry> m;
#define S(x) m[#x] = {K::x}
        S(s_mov_b32);
        S(s_mov_b64);
        S(s_movk_i32);
        S(s_add_u32);
        S(s_sub_u32);
        S(s_add_i32);
        S(s_sub_i32);
        S(s_addc_u32);
        S(s_and_b32);
        S(s_or_b32);
        S(s_xor_b32);
        S(s_andn2_b32);
        S(s_orn2_b32);
        S(s_lshl_b32);
        S(s_lshr_b32);
        S(s_ashr_i32);
        S(s_mul_i32);
        S(s_min_u32);
        S(s_max_u32);
        S(s_min_i32);
        S(s_max_i32);
        S(s_cselect_b32);
        S(s_bfm_b32);
        S(s_not_b32);
        S(s_brev_b32);
        S(s_and_saveexec_b32);
        S(s_or_saveexec_b32);
        S(s_andn2_saveexec_b32);
        S(s_cmp_eq_u32);
        S(s_cmp_lg_u32);
        S(s_cmp_lt_u32);
        S(s_cmp_le_u32);
        S(s_cmp_gt_u32);
        S(s_cmp_ge_u32);
        S(s_cmp_eq_i32);
        S(s_cmp_lg_i32);
        S(s_cmp_lt_i32);
        S(s_cmp_le_i32);
        S(s_cmp_gt_i32);
        S(s_cmp_ge_i32);
        S(s_endpgm);
        S(s_branch);
        S(s_cbranch_scc0);
        S(s_cbranch_scc1);
        S(s_cbranch_vccz);
        S(s_cbranch_vccnz);
        S(s_cbranch_execz);
        S(s_cbranch_execnz);
        S(s_and_b64);
        S(s_or_b64);
        S(s_xor_b64);
        S(s_andn2_b64);
        S(s_orn2_b64);
        S(s_not_b64);
        S(s_cselect_b64);
        S(s_and_saveexec_b64);
        S(s_or_saveexec_b64);
        S(s_andn2_saveexec_b64);
        S(s_wqm_b32);
        S(s_wqm_b64);
        S(s_bcnt1_i32_b32);
        S(s_bcnt1_i32_b64);
        S(s_cmp_eq_u64);
        S(s_cmp_lg_u64);
        S(v_readlane_b32);
        S(image_load);
        S(image_store);
        S(v_bfrev_b32);
        m["image_sample"] = {K::image_sample, 0};
        m["image_sample_lz"] = {K::image_sample, 1};
        m["image_sample_l"] = {K::image_sample, 2};
        S(s_bfe_u32);
        m["s_setprio"] = {K::nop};
        S(exp);
        for (const char* nm : {"v_interp_p1_f32", "v_interp_p2_f32", "v_interp_mov_f32"})
            m[nm] = {K::v_interp};
        static constexpr const char* kBl[] = {"buffer_load_dword", "buffer_load_dwordx2",
                                              "buffer_load_dwordx3", "buffer_load_dwordx4"};
        static constexpr const char* kBs[] = {"buffer_store_dword", "buffer_store_dwordx2",
                                              "buffer_store_dwordx3", "buffer_store_dwordx4"};
        for (unsigned i = 0; i < 4; ++i) {
            m[kBl[i]] = {K::buffer_load, i + 1};
            m[kBs[i]] = {K::buffer_store, i + 1};
        }
        S(v_mov_b32);
        S(v_not_b32);
        S(v_cvt_f32_u32);
        S(v_cvt_f32_i32);
        S(v_cvt_u32_f32);
        S(v_cvt_i32_f32);
        S(v_readfirstlane_b32);
        S(v_add_nc_u32);
        S(v_sub_nc_u32);
        S(v_subrev_nc_u32);
        S(v_and_b32);
        S(v_or_b32);
        S(v_xor_b32);
        S(v_lshlrev_b32);
        S(v_lshrrev_b32);
        S(v_ashrrev_i32);
        S(v_add_f32);
        S(v_sub_f32);
        S(v_subrev_f32);
        S(v_mul_f32);
        S(v_min_f32);
        S(v_max_f32);
        S(v_cvt_pkrtz_f16_f32);
        m["tbuffer_load_format_x"] = {K::tbuffer_load, 1};
        m["tbuffer_load_format_xy"] = {K::tbuffer_load, 2};
        m["tbuffer_load_format_xyz"] = {K::tbuffer_load, 3};
        m["tbuffer_load_format_xyzw"] = {K::tbuffer_load, 4};
        // MUBUF format loads / stores: the element format is the V#'s (dword 3 bits 18:12)
        m["buffer_load_format_x"] = {K::tbuffer_load, 1};
        m["buffer_load_format_xy"] = {K::tbuffer_load, 2};
        m["buffer_load_format_xyz"] = {K::tbuffer_load, 3};
        m["buffer_load_format_xyzw"] = {K::tbuffer_load, 4};
        m["buffer_store_format_x"] = {K::buffer_store_format, 1};
        m["buffer_store_format_xy"] = {K::buffer_store_format, 2};
        m["buffer_store_format_xyz"] = {K::buffer_store_format, 3};
        m["buffer_store_format_xyzw"] = {K::buffer_store_format, 4};
        S(v_fma_mix_f32);
        S(v_fma_mixlo_f16);
        S(v_fma_mixhi_f16);
        S(v_min_u32);
        S(v_max_u32);
        S(v_min_i32);
        S(v_max_i32);
        S(v_mul_u32_u24);
        S(v_cndmask_b32);
        S(v_fmac_f32);
        S(v_fma_f32);
        S(v_fmamk_f32);
        S(v_fmaak_f32);
        S(v_rcp_f32);
        S(v_sqrt_f32);
        S(v_rsq_f32);
        S(v_exp_f32);
        S(v_log_f32);
        S(v_fract_f32);
        S(v_sin_f32);
        S(v_cos_f32);
        S(v_max3_f32);
        S(v_min3_f32);
        S(v_med3_f32);
        S(v_bfi_b32);
        S(v_cvt_f32_ubyte0);
        S(v_cvt_f32_ubyte1);
        S(v_cvt_f32_ubyte2);
        S(v_cvt_f32_ubyte3);
        S(v_lshrrev_b64);
        S(v_lshl_add_u32);
        S(v_add3_u32);
        S(v_mul_lo_u32);
        S(v_mad_u32_u24);
        S(v_bfe_u32);
        S(v_and_or_b32);
        S(v_lshl_or_b32);
        S(v_add_co_u32);
        S(v_add_co_ci_u32);
        S(s_barrier);
        S(v_writelane_b32);
        S(v_swap_b32);
        S(v_lshlrev_b64);
#undef S
        for (const char* n :
             {"s_mul_hi_u32", "s_mul_hi_i32", "s_lshl1_add_u32", "s_lshl2_add_u32", "s_lshl3_add_u32",
              "s_lshl4_add_u32", "s_nor_b32", "s_nand_b32", "s_xnor_b32", "s_nor_b64", "s_nand_b64",
              "s_xnor_b64", "s_andn2_wrexec_b32", "s_andn2_wrexec_b64", "s_bfm_b64",
              "s_pack_ll_b32_b16", "s_pack_lh_b32_b16", "s_pack_hh_b32_b16", "s_ff1_i32_b32",
              "s_ff1_i32_b64", "s_lshl_b64", "s_lshr_b64", "s_ashr_i64", "s_absdiff_i32",
              "s_bitcmp0_b32", "s_bitcmp1_b32", "s_bitset0_b32", "s_bitset1_b32"})
            m[n] = {K::s_ext};
        for (const char* n : {"s_mulk_i32", "s_addk_i32", "s_cmpk_eq_i32", "s_cmpk_lg_i32",
                              "s_cmpk_gt_i32", "s_cmpk_ge_i32", "s_cmpk_lt_i32", "s_cmpk_le_i32",
                              "s_cmpk_eq_u32", "s_cmpk_lg_u32", "s_cmpk_gt_u32", "s_cmpk_ge_u32",
                              "s_cmpk_lt_u32", "s_cmpk_le_u32"})
            m[n] = {K::s_sopk};
        for (const char* n :
             {"v_mul_hi_u32", "v_mul_hi_i32", "v_mad_u32_u16", "v_add_lshl_u32", "v_or3_b32",
              "v_xor3_b32", "v_med3_i32", "v_med3_u32", "v_max3_i32", "v_max3_u32", "v_min3_i32",
              "v_min3_u32", "v_trunc_f32", "v_ceil_f32", "v_floor_f32", "v_rndne_f32", "v_ffbl_b32",
              "v_ffbh_u32", "v_ffbh_i32", "v_cvt_f32_f16", "v_mul_legacy_f32", "v_mbcnt_lo_u32_b32",
              "v_mbcnt_hi_u32_b32"})
            m[n] = {K::v_ext};
        m["v_cmp_class_f32"] = {K::v_cmp_class, 0};
        m["v_cmp_class_f16"] = {K::v_cmp_class, 1};
        m["v_cmpx_class_f32"] = {K::v_cmp_class, 32};
        m["v_cmpx_class_f16"] = {K::v_cmp_class, 33};
        // LDS (ds_exec decides by name; GDS, permutes and append / consume are not modelled)
        for (const char* n :
             {"ds_read_b32", "ds_read_b64", "ds_read_b96", "ds_read_b128", "ds_read_u8",
              "ds_read_i8", "ds_read_u16", "ds_read_i16", "ds_read_u8_d16", "ds_read_u8_d16_hi",
              "ds_read_i8_d16", "ds_read_i8_d16_hi", "ds_read_u16_d16", "ds_read_u16_d16_hi",
              "ds_read2_b32", "ds_read2_b64", "ds_read2st64_b32", "ds_read2st64_b64",
              "ds_write_b8", "ds_write_b16", "ds_write_b32", "ds_write_b64", "ds_write_b96",
              "ds_write_b128", "ds_write_b8_d16_hi", "ds_write_b16_d16_hi", "ds_write2_b32",
              "ds_write2_b64", "ds_write2st64_b32", "ds_write2st64_b64", "ds_add_u32",
              "ds_sub_u32", "ds_rsub_u32", "ds_inc_u32", "ds_dec_u32", "ds_min_i32",
              "ds_max_i32", "ds_min_u32", "ds_max_u32", "ds_and_b32", "ds_or_b32", "ds_xor_b32",
              "ds_add_rtn_u32", "ds_sub_rtn_u32", "ds_rsub_rtn_u32", "ds_inc_rtn_u32",
              "ds_dec_rtn_u32", "ds_min_rtn_i32", "ds_max_rtn_i32", "ds_min_rtn_u32",
              "ds_max_rtn_u32", "ds_and_rtn_b32", "ds_or_rtn_b32", "ds_xor_rtn_b32",
              "ds_wrxchg_rtn_b32", "ds_cmpst_b32", "ds_cmpst_rtn_b32"})
            m[n] = {K::ds};
        for (const char* n : {"s_nop", "s_waitcnt", "s_inst_prefetch", "s_clause", "v_nop",
                              "s_waitcnt_vscnt", "s_waitcnt_vmcnt", "s_waitcnt_lgkmcnt",
                              "s_waitcnt_expcnt", "s_dcache_inv", "s_code_end", "s_waitcnt_depctr"})
            m[n] = {K::nop};
        static constexpr const char* kLoads[] = {"s_load_dword", "s_load_dwordx2", "s_load_dwordx4",
                                                 "s_load_dwordx8", "s_load_dwordx16"};
        static constexpr const char* kBufLoads[] = {
            "s_buffer_load_dword", "s_buffer_load_dwordx2", "s_buffer_load_dwordx4",
            "s_buffer_load_dwordx8", "s_buffer_load_dwordx16"};
        for (unsigned i = 0; i < 5; ++i) {
            m[kLoads[i]] = {K::s_load, 1u << i};
            m[kBufLoads[i]] = {K::s_buffer_load, 1u << i};
        }
        static constexpr const char* kGl[] = {"global_load_dword", "global_load_dwordx2",
                                              "global_load_dwordx3", "global_load_dwordx4"};
        static constexpr const char* kGs[] = {"global_store_dword", "global_store_dwordx2",
                                              "global_store_dwordx3", "global_store_dwordx4"};
        for (unsigned i = 0; i < 4; ++i) {
            m[kGl[i]] = {K::global_load, i + 1};
            m[kGs[i]] = {K::global_store, i + 1};
        }
        // v_cmp(x)_<rel>_<type>
        static constexpr const char* kRel[] = {"lt", "eq", "le", "gt", "ne", "ge"};
        static constexpr const char* kType[] = {"u32", "i32", "f32"};
        static std::vector<std::string> names; // owns the keys
        names.reserve(128);
        for (unsigned x = 0; x < 2; ++x)
            for (unsigned r = 0; r < 6; ++r)
                for (unsigned ty = 0; ty < 3; ++ty) {
                    const char* rel =
                        (ty == 2 && r == 4) ? "lg" : kRel[r]; // f32 "not equal": lg (ordered)
                    names.push_back(std::string(x ? "v_cmpx_" : "v_cmp_") + rel + "_" + kType[ty]);
                    m[names.back()] = {K::v_cmp, r | (ty << 3) | (x << 5)};
                }
        // f32: negated relations (true when unordered), ordered, unordered.
        static constexpr const char* kNeg[] = {"nlt", "neq", "nle", "ngt", "nlg", "nge"};
        for (unsigned x = 0; x < 2; ++x) {
            const std::string p = x ? "v_cmpx_" : "v_cmp_";
            for (unsigned r = 0; r < 6; ++r) {
                names.push_back(p + kNeg[r] + "_f32");
                m[names.back()] = {K::v_cmp, r | (2u << 3) | (x << 5) | 64u};
            }
            names.push_back(p + "o_f32");
            m[names.back()] = {K::v_cmp, 6u | (2u << 3) | (x << 5)};
            names.push_back(p + "u_f32");
            m[names.back()] = {K::v_cmp, 7u | (2u << 3) | (x << 5)};
        }
        return m;
    }();
    return t;
}

// T# (image resource, AMD RDNA2 ISA guide table 45) fields used by image_load / image_store.
// f32 -> f16 rounding toward zero, by search: the largest-magnitude f16 whose exact value does
// not exceed |x| (f16 values decode exactly in a float); overflow gives the largest finite f16
// (IEEE round toward zero), NaN a quiet NaN, infinities stay infinite.
struct BufFormat {
    uint8_t id, channels, bits, nfmt; // nfmt: 0 UNORM, 1 SNORM, 2 USCALED, 3 SSCALED, 4 UINT,
                                      // 5 SINT, 6 FLOAT
};
constexpr BufFormat kBufFormats[] = {
#include "buf_formats.inc"
};
const BufFormat* buf_format(unsigned id) {
    for (const auto& f : kBufFormats)
        if (f.id == id)
            return &f;
    return nullptr;
}

float f16_value(uint32_t h) {
    const uint32_t e = (h >> 10) & 31, m = h & 1023;
    if (e == 31) // infinity or NaN
        return m != 0 ? std::numeric_limits<float>::quiet_NaN()
                      : ((h & 0x8000) ? -std::numeric_limits<float>::infinity()
                                      : std::numeric_limits<float>::infinity());
    const float v =
        e == 0 ? std::ldexp(static_cast<float>(m), -24)
               : std::ldexp(1.0f + static_cast<float>(m) / 1024.0f, static_cast<int>(e) - 15);
    return (h & 0x8000) ? -v : v;
}
uint32_t f16_toward_zero(float x) {
    const uint32_t sign = std::signbit(x) ? 0x8000u : 0u;
    if (std::isnan(x))
        return sign | 0x7e00u;
    if (std::isinf(x))
        return sign | 0x7c00u;
    const float a = std::fabs(x);
    uint32_t lo = 0, hi = 0x7bff; // f16 magnitudes, ordered as their codes
    while (lo < hi) {
        const uint32_t mid = (lo + hi + 1) / 2;
        if (f16_value(mid) <= a)
            lo = mid;
        else
            hi = mid - 1;
    }
    return sign | lo;
}

// f32 -> f16 rounded to nearest, ties to even, found by comparing the distances to the two
// neighbouring f16 values (an independent method from the SPIR-V translator's integer
// arithmetic). Overflow: beyond the midpoint (65520) between the largest finite f16 and 2^16 the
// result is infinity.
uint32_t f16_nearest_even(float x) {
    const uint32_t sign = std::signbit(x) ? 0x8000u : 0u;
    if (std::isnan(x))
        return sign | 0x7e00u;
    if (std::isinf(x))
        return sign | 0x7c00u;
    const double a = std::fabs(static_cast<double>(x));
    const uint32_t lo = f16_toward_zero(std::fabs(x)); // largest magnitude <= a
    const double v_lo = f16_value(lo);
    const uint32_t hi = lo + 1;
    const double v_hi = hi == 0x7c00 ? 65536.0 : f16_value(hi);
    const double d_lo = a - v_lo, d_hi = v_hi - a;
    uint32_t pick = lo;
    if (d_hi < d_lo || (d_hi == d_lo && (lo & 1)))
        pick = hi;
    return sign | pick;
}

struct ImageDesc {
    uint64_t base;
    uint32_t format, width, height, sel[4], sw_mode, type;
};
ImageDesc image_desc(const Wave& w, uint16_t sgpr) {
    const uint32_t* d = &w.s[sgpr];
    ImageDesc t{};
    t.base = ((uint64_t{d[1] & 0xff} << 32) | d[0]) << 8;
    t.format = (d[1] >> 20) & 0x1ff;
    t.width = ((d[1] >> 30) | ((d[2] & 0x3fff) << 2)) + 1;
    t.height = ((d[2] >> 14) & 0xffff) + 1;
    for (unsigned c = 0; c < 4; ++c)
        t.sel[c] = (d[3] >> (3 * c)) & 7;
    t.sw_mode = (d[3] >> 20) & 0x1f;
    t.type = d[3] >> 28;
    return t;
}
// Bytes per texel of the supported data formats (table 47), 0 otherwise.
unsigned texel_bytes(uint32_t format) {
    switch (format) {
    case 1:
        return 1; // 8_UNORM
    case 20:
        return 4; // 32_UINT
    case 22:
        return 4; // 32_FLOAT
    case 56:
        return 4; // 8_8_8_8_UNORM
    case 71:
        return 8; // 16_16_16_16_FLOAT
    case 77:
        return 16; // 32_32_32_32_FLOAT
    default:
        return 0;
    }
}

uint32_t bitreverse32(uint32_t x) {
    uint32_t r = 0;
    for (unsigned i = 0; i < 32; ++i)
        r |= ((x >> i) & 1u) << (31 - i);
    return r;
}

bool compare(unsigned kind, uint32_t a, uint32_t b) {
    const unsigned rel = kind & 7, ty = (kind >> 3) & 3;
    auto rel_of = [&](auto x, auto y) {
        switch (rel) {
        case 0:
            return x < y;
        case 1:
            return x == y;
        case 2:
            return x <= y;
        case 3:
            return x > y;
        case 4:
            return ty == 2 ? (x < y || x > y) : x != y; // f32 lg: ordered not-equal
        default:
            return x >= y;
        }
    };
    if (ty == 0)
        return rel_of(a, b);
    if (ty == 1)
        return rel_of(static_cast<int32_t>(a), static_cast<int32_t>(b));
    const float x = f(a), y = f(b);
    if (rel == 6)
        return x == x && y == y;
    if (rel == 7)
        return x != x || y != y;
    return (kind & 64) ? !rel_of(x, y) : rel_of(x, y);
}

// SDWA operand select: byte / word extracted (zero- or sign-extended), or the whole dword.
uint32_t sdwa_src(const Inst& in, unsigned i, uint32_t x) {
    if (!in.sdwa)
        return x;
    const unsigned sel = in.sdwa_sel[i];
    if (sel >= 6)
        return x;
    const unsigned bits = sel < 4 ? 8 : 16, shift = sel < 4 ? 8 * sel : 16 * (sel - 4);
    const uint32_t v = (x >> shift) & ((1u << bits) - 1);
    return in.sdwa_sext[i] && ((v >> (bits - 1)) & 1) ? v | ~((1u << bits) - 1) : v;
}
// SDWA destination select: the result's low bits go to the selected byte / word; the other bits
// are zero, the sign of the written part, or the old value.
uint32_t sdwa_dst(const Inst& in, uint32_t old, uint32_t r) {
    if (!in.sdwa || in.dst_sel >= 6)
        return r;
    const unsigned bits = in.dst_sel < 4 ? 8 : 16,
                   shift = in.dst_sel < 4 ? 8 * in.dst_sel : 16 * (in.dst_sel - 4);
    const uint32_t field = ((1u << bits) - 1) << shift, v = (r << shift) & field;
    if (in.dst_unused == 2)
        return (old & ~field) | v;
    if (in.dst_unused == 1 && ((r >> (bits - 1)) & 1) && shift + bits < 32)
        return v | (~0u << (shift + bits)); // sign above the field (bits below stay zero)
    return v;
}

// DPP16 source lane of `lane` (RDNA2 ISA guide, DPP_CTRL): quad_perm (lane i of each quad of four
// reads lane sel_i of its quad, sel_i = DPP_CTRL[2i+1:2i]), row_mirror (lane i of each row of 16
// reads lane 15 - i) and row_half_mirror (of each half row of 8: lane 7 - i). -1: the other
// controls (row shifts and rotates, which have lanes outside the row, row_share, row_xmask).
int dpp_source(const Inst& in, unsigned lane) {
    const unsigned c = in.dpp_ctrl;
    if (c <= 0xff)
        return static_cast<int>((lane & ~3u) | ((c >> (2 * (lane & 3))) & 3));
    if (c == 0x140)
        return static_cast<int>((lane & ~15u) | (15 - (lane & 15)));
    if (c == 0x141)
        return static_cast<int>((lane & ~7u) | (7 - (lane & 7)));
    return -1;
}
// VOP3 float source modifiers: abs then neg (bit per source).
uint32_t fmod_src(const Inst& in, unsigned i, uint32_t x) {
    if (in.format != Format::vop3 && !in.sdwa && !in.dpp)
        return x;
    if ((in.abs >> i) & 1)
        x &= 0x7fffffffu;
    if ((in.neg >> i) & 1)
        x ^= 0x80000000u;
    return x;
}
uint32_t fmod_dst(const Inst& in, uint32_t x) {
    if (in.format != Format::vop3 && !in.sdwa)
        return x;
    float r = f(x);
    if (in.omod == 1)
        r *= 2.0f;
    else if (in.omod == 2)
        r *= 4.0f;
    else if (in.omod == 3)
        r *= 0.5f;
    if (in.clamp)
        r = std::fmin(std::fmax(r, 0.0f), 1.0f);
    return u(r);
}

// Floating-point class index (V_CMP_CLASS bit numbers, AMD RDNA2 ISA guide): 0 signaling NaN,
// 1 quiet NaN, 2 -inf, 3 -normal, 4 -denormal, 5 -0, 6 +0, 7 +denormal, 8 +normal, 9 +inf.
unsigned fp_class(uint32_t bits, unsigned exp_bits, unsigned man_bits) {
    const uint32_t sign = (bits >> (exp_bits + man_bits)) & 1;
    const uint32_t e = (bits >> man_bits) & ((1u << exp_bits) - 1), m = bits & ((1u << man_bits) - 1);
    if (e == (1u << exp_bits) - 1)
        return m == 0 ? (sign ? 2 : 9) : ((m >> (man_bits - 1)) & 1) ? 1 : 0;
    if (e == 0)
        return m == 0 ? (sign ? 5 : 6) : (sign ? 4 : 7);
    return sign ? 3 : 8;
}

// Batch-1 per-lane VALU instructions, by name: x, y, z the (SDWA-selected) sources, fx..fz the
// float sources with VOP3 abs / neg. Integer results unless *is_float (then omod / clamp apply).
bool valu_ext(const Inst& in, std::string_view n, unsigned lane, uint32_t x, uint32_t y, uint32_t z,
              float fx, float fy, float fz, uint32_t* r, bool* is_float) {
    (void)fz;
    auto smin = [](uint32_t a, uint32_t b) {
        return static_cast<int32_t>(a) < static_cast<int32_t>(b) ? a : b;
    };
    auto smax = [](uint32_t a, uint32_t b) {
        return static_cast<int32_t>(a) > static_cast<int32_t>(b) ? a : b;
    };
    if (n == "v_mul_hi_u32") {
        *r = static_cast<uint32_t>((uint64_t{x} * y) >> 32);
    } else if (n == "v_mul_hi_i32") {
        *r = static_cast<uint32_t>(static_cast<uint64_t>(int64_t{static_cast<int32_t>(x)} *
                                                         static_cast<int32_t>(y)) >> 32);
    } else if (n == "v_mad_u32_u16") { // op_sel bits 0 / 1 pick the high half of S0 / S1
        const uint32_t a = (in.opsel & 1) ? x >> 16 : x & 0xffff, b = (in.opsel & 2) ? y >> 16 : y & 0xffff;
        *r = a * b + z;
    } else if (n == "v_add_lshl_u32") {
        *r = (x + y) << (z & 31);
    } else if (n == "v_or3_b32") {
        *r = x | y | z;
    } else if (n == "v_xor3_b32") {
        *r = x ^ y ^ z;
    } else if (n == "v_med3_i32") {
        *r = smax(smin(x, y), smin(smax(x, y), z));
    } else if (n == "v_med3_u32") {
        *r = std::max(std::min(x, y), std::min(std::max(x, y), z));
    } else if (n == "v_max3_i32") {
        *r = smax(smax(x, y), z);
    } else if (n == "v_max3_u32") {
        *r = std::max(std::max(x, y), z);
    } else if (n == "v_min3_i32") {
        *r = smin(smin(x, y), z);
    } else if (n == "v_min3_u32") {
        *r = std::min(std::min(x, y), z);
    } else if (n == "v_trunc_f32" || n == "v_ceil_f32" || n == "v_floor_f32" || n == "v_rndne_f32") {
        const float v = n == "v_trunc_f32"  ? std::trunc(fx)
                        : n == "v_ceil_f32" ? std::ceil(fx)
                        : n == "v_floor_f32" ? std::floor(fx)
                                             : std::nearbyint(fx); // default mode: to nearest even
        *r = u(v);
        *is_float = true;
    } else if (n == "v_ffbl_b32") {
        *r = x == 0 ? 0xffffffffu : static_cast<uint32_t>(std::countr_zero(x));
    } else if (n == "v_ffbh_u32") {
        *r = x == 0 ? 0xffffffffu : static_cast<uint32_t>(std::countl_zero(x));
    } else if (n == "v_ffbh_i32") { // first bit that differs from the sign, from the MSB
        const uint32_t v = static_cast<int32_t>(x) < 0 ? ~x : x;
        *r = v == 0 ? 0xffffffffu : static_cast<uint32_t>(std::countl_zero(v)) - 1;
    } else if (n == "v_cvt_f32_f16") { // VOP3 op_sel bit 0: the high half; abs / neg on f16
        uint32_t h = (in.format == Format::vop3 && (in.opsel & 1)) ? x >> 16 : x & 0xffff;
        if (in.format == Format::vop3) {
            if (in.abs & 1)
                h &= 0x7fff;
            if (in.neg & 1)
                h ^= 0x8000;
        }
        *r = u(f16_value(h));
        *is_float = true;
    } else if (n == "v_mul_legacy_f32") { // DX9: 0 times anything (inf, NaN) is +0
        *r = (fx == 0.0f || fy == 0.0f) ? 0u : u(fx * fy);
        *is_float = true;
    } else if (n == "v_mbcnt_lo_u32_b32") { // bits of S0 below this lane (lanes 0..31) + S1
        const uint32_t below = lane >= 32 ? ~0u : (lane == 0 ? 0u : (~0u >> (32 - lane)));
        *r = static_cast<uint32_t>(std::popcount(x & below)) + y;
    } else if (n == "v_mbcnt_hi_u32_b32") { // lanes 32..63 of the thread mask
        const uint32_t below = lane < 32 ? 0u : (lane == 32 ? 0u : (~0u >> (64 - lane)));
        *r = static_cast<uint32_t>(std::popcount(x & below)) + y;
    } else {
        return false;
    }
    return true;
}

// Batch-1 scalar instructions (SOP1 / SOP2 / SOPC), by name; a and b are the source values.
bool scalar_ext(Ctx& c, const Inst& in, std::string_view n, uint32_t a, uint32_t b) {
    Wave& w = c.w;
    const uint16_t d = in.dst;
    if (n == "s_mul_hi_u32") {
        c.swrite(d, static_cast<uint32_t>((uint64_t{a} * b) >> 32));
    } else if (n == "s_mul_hi_i32") {
        const int64_t r = int64_t{static_cast<int32_t>(a)} * static_cast<int32_t>(b);
        c.swrite(d, static_cast<uint32_t>(static_cast<uint64_t>(r) >> 32));
    } else if (n.starts_with("s_lshl") && n.ends_with("_add_u32")) { // (a << k) + b, SCC carry
        const uint64_t r = (uint64_t{a} << (n[6] - '0')) + b;
        c.swrite(d, static_cast<uint32_t>(r));
        w.scc = (r >> 32) != 0;
    } else if (n == "s_nor_b32" || n == "s_nand_b32" || n == "s_xnor_b32") {
        const uint32_t r = n == "s_nor_b32" ? ~(a | b) : n == "s_nand_b32" ? ~(a & b) : ~(a ^ b);
        c.swrite(d, r);
        w.scc = r != 0;
    } else if (n == "s_nor_b64" || n == "s_nand_b64" || n == "s_xnor_b64" || n == "s_bfm_b64" ||
               n == "s_lshl_b64" || n == "s_lshr_b64" || n == "s_ashr_i64") {
        uint64_t r;
        if (n == "s_lshl_b64" || n == "s_lshr_b64" || n == "s_ashr_i64") {
            const uint64_t x = c.sread64(in.src[0]);
            const unsigned sh = b & 63;
            r = n == "s_lshl_b64"   ? x << sh
                : n == "s_lshr_b64" ? x >> sh
                                    : static_cast<uint64_t>(static_cast<int64_t>(x) >> sh);
        } else if (n == "s_bfm_b64") { // ((1 << S0[5:0]) - 1) << S1[5:0]; SCC unchanged
            const unsigned width = a & 63;
            r = ((width == 0 ? 0 : (~0ull >> (64 - width)))) << (b & 63);
        } else {
            const uint64_t x = c.sread64(in.src[0]), y = c.sread64(in.src[1]);
            r = n == "s_nor_b64" ? ~(x | y) : n == "s_nand_b64" ? ~(x & y) : ~(x ^ y);
        }
        c.swrite(d, static_cast<uint32_t>(r));
        c.swrite(d + 1, static_cast<uint32_t>(r >> 32));
        if (n != "s_bfm_b64")
            w.scc = r != 0;
    } else if (n == "s_andn2_wrexec_b32" || n == "s_andn2_wrexec_b64") {
        // EXEC = S0 & ~EXEC; D = EXEC; SCC = EXEC != 0
        const bool wide = n.ends_with("b64");
        const uint64_t x = wide ? c.sread64(in.src[0]) : a;
        const uint64_t ex = x & ~(wide ? w.exec() : w.s[op::kExecLo]);
        if (wide) {
            w.s[op::kExecLo] = static_cast<uint32_t>(ex);
            w.s[op::kExecHi] = static_cast<uint32_t>(ex >> 32);
            c.swrite(d, static_cast<uint32_t>(ex));
            c.swrite(d + 1, static_cast<uint32_t>(ex >> 32));
        } else {
            w.s[op::kExecLo] = static_cast<uint32_t>(ex);
            c.swrite(d, static_cast<uint32_t>(ex));
        }
        w.scc = ex != 0;
    } else if (n == "s_pack_ll_b32_b16") {
        c.swrite(d, (a & 0xffff) | (b << 16));
    } else if (n == "s_pack_lh_b32_b16") {
        c.swrite(d, (a & 0xffff) | (b & 0xffff0000u));
    } else if (n == "s_pack_hh_b32_b16") {
        c.swrite(d, (a >> 16) | (b & 0xffff0000u));
    } else if (n == "s_ff1_i32_b32") { // SCC unchanged
        c.swrite(d, a == 0 ? 0xffffffffu : static_cast<uint32_t>(std::countr_zero(a)));
    } else if (n == "s_ff1_i32_b64") {
        const uint64_t x = c.sread64(in.src[0]);
        c.swrite(d, x == 0 ? 0xffffffffu : static_cast<uint32_t>(std::countr_zero(x)));
    } else if (n == "s_absdiff_i32") {
        const int64_t r = int64_t{static_cast<int32_t>(a)} - static_cast<int32_t>(b);
        const uint32_t v = static_cast<uint32_t>(r < 0 ? -r : r);
        c.swrite(d, v);
        w.scc = v != 0;
    } else if (n == "s_bitcmp0_b32" || n == "s_bitcmp1_b32") {
        w.scc = ((a >> (b & 31)) & 1) == (n == "s_bitcmp1_b32" ? 1u : 0u);
    } else if (n == "s_bitset0_b32" || n == "s_bitset1_b32") { // D[S0[4:0]] = 0 / 1
        const uint32_t old = c.sread(d), bit = 1u << (a & 31);
        c.swrite(d, n == "s_bitset1_b32" ? old | bit : old & ~bit);
    } else {
        return c.fail(std::string("scalar instruction not modelled: ") + std::string(n));
    }
    return true;
}

// SOPK: D op simm16 (sign-extended for _i32, zero-extended for _u32).
bool sopk_ext(Ctx& c, const Inst& in, std::string_view n) {
    const uint32_t dv = c.sread(in.dst);
    const uint32_t k = n.ends_with("_u32") ? static_cast<uint32_t>(in.simm16) & 0xffff
                                           : static_cast<uint32_t>(in.simm16);
    if (n == "s_mulk_i32") {
        c.swrite(in.dst, dv * k);
    } else if (n == "s_addk_i32") {
        const int64_t r = int64_t{static_cast<int32_t>(dv)} + static_cast<int32_t>(k);
        c.swrite(in.dst, static_cast<uint32_t>(r));
        c.w.scc = r != static_cast<int32_t>(r);
    } else { // s_cmpk_<rel>_<type>
        const std::string_view rel = n.substr(7, 2);
        const bool sgn = n.ends_with("i32");
        const int64_t x = sgn ? int64_t{static_cast<int32_t>(dv)} : int64_t{dv};
        const int64_t y = sgn ? int64_t{static_cast<int32_t>(k)} : int64_t{k};
        c.w.scc = rel == "eq" ? x == y : rel == "lg" ? x != y : rel == "gt" ? x > y
                : rel == "ge" ? x >= y : rel == "lt" ? x < y : x <= y;
    }
    return true;
}

// LDS instructions (AMD RDNA2 ISA guide, chapter 11 "Data Share Operations"): address =
// VGPR addr + offset (16 bits, offset1:offset0); read2 / write2: offset0 and offset1 count
// elements (x 64 for st64). Lanes in ascending order (the hardware's order of conflicting writes
// or returning atomics to one address is not modelled).
bool ds_exec(Ctx& c, const Inst& in, std::string_view n, const Memory& memory) {
    Wave& w = c.w;
    if (in.gds)
        return c.fail("GDS not modelled");
    if (memory.lds == nullptr)
        return c.fail("ds_* without LDS");
    auto in_range = [&](uint32_t a, uint32_t bytes) {
        return uint64_t{a} + bytes <= memory.lds_bytes;
    };
    auto load = [&](uint32_t a, uint32_t bytes, uint32_t* out) { // little endian, 1/2/4 bytes
        if (a % bytes != 0)
            return c.fail("misaligned LDS access");
        *out = 0;
        if (in_range(a, bytes))
            std::memcpy(out, memory.lds + a, bytes);
        return true;
    };
    auto put = [&](uint32_t a, uint32_t bytes, uint32_t v) {
        if (a % bytes != 0)
            return c.fail("misaligned LDS access");
        if (in_range(a, bytes))
            std::memcpy(memory.lds + a, &v, bytes);
        return true;
    };
    const uint32_t offset = static_cast<uint32_t>(in.mem_offset) & 0xffff;
    const uint32_t off0 = offset & 0xff, off1 = offset >> 8;
    const uint16_t vdst = static_cast<uint16_t>(in.dst - op::kVgpr), d0 = in.vdata, d1 = in.src[1];
    const bool two = n.starts_with("ds_read2") || n.starts_with("ds_write2");
    for (unsigned lane = 0; lane < w.lanes; ++lane) {
        if (!c.active(lane))
            continue;
        const uint32_t base = w.v[in.vaddr][lane];
        if (two) {
            const bool b64 = n.ends_with("b64");
            const uint32_t size = b64 ? 8 : 4, scale = size * (n.find("st64") != n.npos ? 64 : 1);
            const uint32_t a[2] = {base + off0 * scale, base + off1 * scale};
            for (unsigned k = 0; k < 2; ++k)
                for (unsigned i = 0; i < size / 4; ++i) {
                    if (n.starts_with("ds_read2")) {
                        uint32_t v = 0;
                        if (!load(a[k] + 4 * i, 4, &v))
                            return false;
                        w.v[vdst + k * (size / 4) + i][lane] = v;
                    } else if (!put(a[k] + 4 * i, 4, w.v[(k ? d1 : d0) + i][lane])) {
                        return false;
                    }
                }
            continue;
        }
        const uint32_t a = base + offset;
        if (n.starts_with("ds_read_")) {
            const std::string_view t = n.substr(8);
            if (t == "b32" || t == "b64" || t == "b96" || t == "b128") {
                const unsigned count = t == "b32" ? 1 : t == "b64" ? 2 : t == "b96" ? 3 : 4;
                for (unsigned i = 0; i < count; ++i) {
                    uint32_t v = 0;
                    if (!load(a + 4 * i, 4, &v))
                        return false;
                    w.v[vdst + i][lane] = v;
                }
                continue;
            }
            const bool byte = t.starts_with("u8") || t.starts_with("i8");
            const bool sign = t.starts_with("i");
            uint32_t v = 0;
            if (!load(a, byte ? 1 : 2, &v))
                return false;
            if (sign)
                v = byte ? static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(v)))
                         : static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(v)));
            uint32_t& r = w.v[vdst][lane];
            if (t.ends_with("_d16_hi"))
                r = (r & 0xffffu) | (v << 16);
            else if (t.ends_with("_d16"))
                r = (r & 0xffff0000u) | (v & 0xffffu);
            else
                r = v;
            continue;
        }
        if (n.starts_with("ds_write_")) {
            const std::string_view t = n.substr(9);
            const uint32_t data = w.v[d0][lane];
            if (t == "b8" || t == "b8_d16_hi") {
                if (!put(a, 1, t == "b8" ? data & 0xff : (data >> 16) & 0xff))
                    return false;
            } else if (t == "b16" || t == "b16_d16_hi") {
                if (!put(a, 2, t == "b16" ? data & 0xffff : data >> 16))
                    return false;
            } else {
                const unsigned count = t == "b32" ? 1 : t == "b64" ? 2 : t == "b96" ? 3 : 4;
                for (unsigned i = 0; i < count; ++i)
                    if (!put(a + 4 * i, 4, w.v[d0 + i][lane]))
                        return false;
            }
            continue;
        }
        // 32-bit atomics: tmp = LDS[a]; LDS[a] = f(tmp, data0[, data1]); _rtn: vdst = tmp.
        uint32_t tmp = 0;
        if (!load(a, 4, &tmp))
            return false;
        const uint32_t x = w.v[d0][lane], y = w.v[d1][lane];
        std::string_view op = n.substr(3);
        const bool rtn = op.find("_rtn_") != op.npos;
        op = op.substr(0, op.find('_'));
        const bool sgn = n.ends_with("i32");
        uint32_t r = 0;
        if (op == "add")
            r = tmp + x;
        else if (op == "sub")
            r = tmp - x;
        else if (op == "rsub")
            r = x - tmp;
        else if (op == "inc")
            r = tmp >= x ? 0 : tmp + 1;
        else if (op == "dec")
            r = (tmp == 0 || tmp > x) ? x : tmp - 1;
        else if (op == "min")
            r = sgn ? static_cast<uint32_t>(std::min(static_cast<int32_t>(tmp), static_cast<int32_t>(x)))
                    : std::min(tmp, x);
        else if (op == "max")
            r = sgn ? static_cast<uint32_t>(std::max(static_cast<int32_t>(tmp), static_cast<int32_t>(x)))
                    : std::max(tmp, x);
        else if (op == "and")
            r = tmp & x;
        else if (op == "or")
            r = tmp | x;
        else if (op == "xor")
            r = tmp ^ x;
        else if (op == "wrxchg")
            r = x;
        else if (op == "cmpst") // DATA0 is the compare value, DATA1 the new value
            r = tmp == x ? y : tmp;
        else
            return c.fail("LDS atomic not modelled");
        if (!put(a, 4, r))
            return false;
        if (rtn)
            w.v[vdst][lane] = tmp;
    }
    return true;
}

std::expected<RunStats, RunError> run_impl(std::span<const Inst> program, Wave& wave,
                                           const Memory& memory, uint64_t limit, bool workgroup);

} // namespace

std::expected<RunStats, RunError> run(std::span<const Inst> program, Wave& wave,
                                      const Memory& memory, uint64_t limit) {
    wave.pc = 0;
    wave.done = false;
    return run_impl(program, wave, memory, limit, false);
}

std::expected<RunStats, RunError> run_workgroup(std::span<const Inst> program, std::span<Wave> waves,
                                                const Memory& memory, uint64_t limit) {
    RunStats total;
    while (true) {
        bool any = false;
        for (Wave& w : waves) {
            if (w.done)
                continue;
            any = true;
            auto r = run_impl(program, w, memory, limit - std::min(limit, total.executed), true);
            if (!r)
                return r;
            total.executed += r->executed;
        }
        if (!any)
            return total;
    }
}

namespace {
std::expected<RunStats, RunError> run_impl(std::span<const Inst> program, Wave& wave,
                                           const Memory& memory, uint64_t limit, bool workgroup) {
    std::unordered_map<uint32_t, size_t> at_offset;
    for (size_t i = 0; i < program.size(); ++i)
        at_offset[program[i].offset] = i;
    RunStats stats;
    size_t pc = wave.pc;
    const auto& tab = table();
    while (true) {
        if (pc >= program.size())
            return std::unexpected(RunError{0, "ran past the end of the program"});
        if (stats.executed++ >= limit)
            return std::unexpected(RunError{program[pc].offset, "instruction limit reached"});
        const Inst& in = program[pc];
        Ctx c{wave, memory, &in, {}};
        auto err = [&](const std::string& m) {
            return std::unexpected(RunError{in.offset, m});
        };
        if (in.name == nullptr)
            return err("unknown opcode");
        const auto it = tab.find(in.name);
        if (it == tab.end())
            return err(std::string("not supported by the interpreter: ") + in.name);
        if (in.sdwa && in.format != Format::vop1 && in.format != Format::vop2)
            return err(std::string("DPP / SDWA not supported: ") + in.name);
        if (in.dpp) {
            if (const char* why = dpp_refusal(in))
                return err(std::string(why) + ": " + in.name);
            for (unsigned lane = 0; lane < wave.lanes; ++lane)
                c.dpp[lane] = wave.v[in.dpp_vgpr][static_cast<unsigned>(dpp_source(in, lane))];
        }
        if (in.sdwa && (in.dst_unused == 3 || in.sdwa_sel[0] == 7 || in.sdwa_sel[1] == 7 ||
                        in.dst_sel == 7))
            return err(std::string("reserved SDWA field: ") + in.name);
        const Entry e = it->second;
        size_t next = pc + 1;
        auto branch = [&](bool taken) -> bool {
            if (!taken)
                return true;
            const int64_t target = static_cast<int64_t>(in.offset) + 4 + int64_t{in.simm16} * 4;
            const auto t = at_offset.find(static_cast<uint32_t>(target));
            if (t == at_offset.end())
                return c.fail("branch target is not an instruction");
            next = t->second;
            return true;
        };
        const uint16_t d = in.dst;
        uint32_t a = 0, b = 0;
        if (in.format == Format::sop2 || in.format == Format::sopc || in.format == Format::sop1) {
            a = c.sread(in.src[0]);
            if (in.format != Format::sop1)
                b = c.sread(in.src[1]);
        }
        switch (e.k) {
        case K::nop:
            break;
        case K::s_endpgm:
            wave.done = true;
            return stats;
        case K::s_barrier:
            if (workgroup) {
                wave.pc = next;
                stats.barrier = true;
                return stats;
            }
            break;
        case K::ds:
            ds_exec(c, in, in.name, memory);
            break;
        case K::s_ext:
            scalar_ext(c, in, in.name, a, b);
            break;
        case K::s_sopk:
            sopk_ext(c, in, in.name);
            break;
        case K::v_writelane_b32: { // VGPR[lane S1] = S0, whatever EXEC
            if (d < op::kVgpr)
                return err("v_writelane_b32 destination");
            const unsigned lane = c.sread(in.src[1]) & (wave.lanes - 1);
            wave.v[d - op::kVgpr][lane] = c.sread(in.src[0]);
            break;
        }
        case K::v_swap_b32: { // VOP1: vdst <-> src0 (VGPRs), active lanes
            if (d < op::kVgpr || in.src[0] < op::kVgpr)
                return err("v_swap_b32 operands");
            for (unsigned lane = 0; lane < wave.lanes; ++lane)
                if (c.active(lane))
                    std::swap(wave.v[d - op::kVgpr][lane], wave.v[in.src[0] - op::kVgpr][lane]);
            break;
        }
        case K::v_cmp_class: { // bit class(S0) of S1; f16: the low half of S0
            uint64_t mask = 0;
            const bool h = (e.n & 1) != 0;
            for (unsigned lane = 0; lane < wave.lanes; ++lane) {
                if (!c.active(lane))
                    continue;
                uint32_t x = c.read(in.src[0], lane);
                if (in.format == Format::vop3) { // abs / neg on the sign bit
                    const uint32_t sb = h ? 0x8000u : 0x80000000u;
                    if (in.abs & 1)
                        x &= ~sb;
                    if (in.neg & 1)
                        x ^= sb;
                }
                const unsigned cls = h ? fp_class(x & 0xffff, 5, 10) : fp_class(x, 8, 23);
                if ((c.read(in.src[1], lane) >> cls) & 1)
                    mask |= uint64_t{1} << lane;
            }
            if (e.n & 32)
                wave.set_mask(op::kExecLo, mask);
            else
                wave.set_mask(in.format == Format::vop3 ? d : op::kVccLo, mask);
            break;
        }
        case K::s_mov_b32:
            c.swrite(d, a);
            break;
        case K::s_mov_b64: {
            const uint64_t x = c.sread64(in.src[0]);
            c.swrite(d, static_cast<uint32_t>(x));
            c.swrite(d + 1, static_cast<uint32_t>(x >> 32));
            break;
        }
        case K::s_movk_i32:
            c.swrite(d, static_cast<uint32_t>(in.simm16));
            break;
        case K::s_add_u32: {
            const uint64_t r = uint64_t{a} + b;
            c.swrite(d, static_cast<uint32_t>(r));
            wave.scc = r >> 32;
            break;
        }
        case K::s_addc_u32: {
            const uint64_t r = uint64_t{a} + b + (wave.scc ? 1 : 0);
            c.swrite(d, static_cast<uint32_t>(r));
            wave.scc = r >> 32;
            break;
        }
        case K::s_sub_u32:
            c.swrite(d, a - b);
            wave.scc = b > a;
            break;
        case K::s_add_i32: {
            const int64_t r = int64_t{static_cast<int32_t>(a)} + static_cast<int32_t>(b);
            c.swrite(d, static_cast<uint32_t>(r));
            wave.scc = r != static_cast<int32_t>(r);
            break;
        }
        case K::s_sub_i32: {
            const int64_t r = int64_t{static_cast<int32_t>(a)} - static_cast<int32_t>(b);
            c.swrite(d, static_cast<uint32_t>(r));
            wave.scc = r != static_cast<int32_t>(r);
            break;
        }
        case K::s_and_b32:
            c.swrite(d, a & b);
            wave.scc = (a & b) != 0;
            break;
        case K::s_or_b32:
            c.swrite(d, a | b);
            wave.scc = (a | b) != 0;
            break;
        case K::s_xor_b32:
            c.swrite(d, a ^ b);
            wave.scc = (a ^ b) != 0;
            break;
        case K::s_andn2_b32:
            c.swrite(d, a & ~b);
            wave.scc = (a & ~b) != 0;
            break;
        case K::s_orn2_b32:
            c.swrite(d, a | ~b);
            wave.scc = (a | ~b) != 0;
            break;
        case K::s_lshl_b32: {
            const uint32_t r = a << (b & 31);
            c.swrite(d, r);
            wave.scc = r != 0;
            break;
        }
        case K::s_lshr_b32: {
            const uint32_t r = a >> (b & 31);
            c.swrite(d, r);
            wave.scc = r != 0;
            break;
        }
        case K::s_ashr_i32: {
            const uint32_t r = static_cast<uint32_t>(static_cast<int32_t>(a) >> (b & 31));
            c.swrite(d, r);
            wave.scc = r != 0;
            break;
        }
        case K::s_mul_i32:
            c.swrite(d, a * b);
            break;
        case K::s_min_u32:
            c.swrite(d, a < b ? a : b);
            wave.scc = a < b;
            break;
        case K::s_max_u32:
            c.swrite(d, a > b ? a : b);
            wave.scc = a > b;
            break;
        case K::s_min_i32: {
            const bool l = static_cast<int32_t>(a) < static_cast<int32_t>(b);
            c.swrite(d, l ? a : b);
            wave.scc = l;
            break;
        }
        case K::s_max_i32: {
            const bool g = static_cast<int32_t>(a) > static_cast<int32_t>(b);
            c.swrite(d, g ? a : b);
            wave.scc = g;
            break;
        }
        case K::s_cselect_b32:
            c.swrite(d, wave.scc ? a : b);
            break;
        case K::s_bfm_b32:
            c.swrite(d, ((1u << (a & 31)) - 1) << (b & 31));
            break;
        case K::s_brev_b32: { // SCC unchanged
            uint32_t r = 0;
            for (unsigned k = 0; k < 32; ++k)
                r |= ((a >> k) & 1u) << (31 - k);
            c.swrite(d, r);
            break;
        }
        case K::s_not_b32:
            c.swrite(d, ~a);
            wave.scc = ~a != 0;
            break;
        case K::s_and_saveexec_b32:
        case K::s_or_saveexec_b32:
        case K::s_andn2_saveexec_b32: {
            const uint32_t old = wave.s[op::kExecLo];
            const uint32_t ex = e.k == K::s_and_saveexec_b32  ? (a & old)
                                : e.k == K::s_or_saveexec_b32 ? (a | old)
                                                              : (a & ~old);
            c.swrite(d, old);
            wave.s[op::kExecLo] = ex;
            wave.scc = ex != 0;
            break;
        }
        case K::s_cmp_eq_u32:
        case K::s_cmp_eq_i32:
            wave.scc = a == b;
            break;
        case K::s_cmp_lg_u32:
        case K::s_cmp_lg_i32:
            wave.scc = a != b;
            break;
        case K::s_cmp_lt_u32:
            wave.scc = a < b;
            break;
        case K::s_cmp_le_u32:
            wave.scc = a <= b;
            break;
        case K::s_cmp_gt_u32:
            wave.scc = a > b;
            break;
        case K::s_cmp_ge_u32:
            wave.scc = a >= b;
            break;
        case K::s_cmp_lt_i32:
            wave.scc = static_cast<int32_t>(a) < static_cast<int32_t>(b);
            break;
        case K::s_cmp_le_i32:
            wave.scc = static_cast<int32_t>(a) <= static_cast<int32_t>(b);
            break;
        case K::s_cmp_gt_i32:
            wave.scc = static_cast<int32_t>(a) > static_cast<int32_t>(b);
            break;
        case K::s_cmp_ge_i32:
            wave.scc = static_cast<int32_t>(a) >= static_cast<int32_t>(b);
            break;
        case K::s_branch:
            branch(true);
            break;
        case K::s_cbranch_scc0:
            branch(!wave.scc);
            break;
        case K::s_cbranch_scc1:
            branch(wave.scc);
            break;
        case K::s_cbranch_vccz:
            branch(wave.mask(op::kVccLo) == 0);
            break;
        case K::s_cbranch_vccnz:
            branch(wave.mask(op::kVccLo) != 0);
            break;
        case K::s_cbranch_execz:
            branch(wave.exec() == 0);
            break;
        case K::s_cbranch_execnz:
            branch(wave.exec() != 0);
            break;
        case K::s_and_b64:
        case K::s_or_b64:
        case K::s_xor_b64:
        case K::s_andn2_b64:
        case K::s_orn2_b64:
        case K::s_cselect_b64:
        case K::s_cmp_eq_u64:
        case K::s_cmp_lg_u64: {
            const uint64_t x = c.sread64(in.src[0]), y = c.sread64(in.src[1]);
            uint64_t r = 0;
            switch (e.k) {
            case K::s_and_b64:
                r = x & y;
                break;
            case K::s_or_b64:
                r = x | y;
                break;
            case K::s_xor_b64:
                r = x ^ y;
                break;
            case K::s_andn2_b64:
                r = x & ~y;
                break;
            case K::s_orn2_b64:
                r = x | ~y;
                break;
            case K::s_cselect_b64:
                r = wave.scc ? x : y;
                break;
            case K::s_cmp_eq_u64:
                wave.scc = x == y;
                break;
            default:
                wave.scc = x != y;
                break;
            }
            if (e.k == K::s_cmp_eq_u64 || e.k == K::s_cmp_lg_u64)
                break;
            c.swrite(d, static_cast<uint32_t>(r));
            c.swrite(static_cast<uint16_t>(d + 1), static_cast<uint32_t>(r >> 32));
            if (e.k != K::s_cselect_b64)
                wave.scc = r != 0;
            break;
        }
        case K::s_not_b64:
        case K::s_wqm_b64:
        case K::s_wqm_b32:
        case K::s_bcnt1_i32_b32:
        case K::s_bcnt1_i32_b64: {
            const bool wide =
                e.k == K::s_not_b64 || e.k == K::s_wqm_b64 || e.k == K::s_bcnt1_i32_b64;
            const uint64_t x = wide ? c.sread64(in.src[0]) : a;
            uint64_t r = 0;
            if (e.k == K::s_not_b64) {
                r = ~x;
            } else if (e.k == K::s_wqm_b64 ||
                       e.k == K::s_wqm_b32) { // a quad with any lane set: all 4
                for (unsigned q = 0; q < (wide ? 64u : 32u); q += 4)
                    if ((x >> q) & 0xf)
                        r |= uint64_t{0xf} << q;
            } else {
                r = static_cast<uint64_t>(std::popcount(x));
            }
            c.swrite(d, static_cast<uint32_t>(r));
            if (e.k == K::s_not_b64 || e.k == K::s_wqm_b64)
                c.swrite(static_cast<uint16_t>(d + 1), static_cast<uint32_t>(r >> 32));
            wave.scc = r != 0;
            break;
        }
        case K::s_and_saveexec_b64:
        case K::s_or_saveexec_b64:
        case K::s_andn2_saveexec_b64: {
            const uint64_t x = c.sread64(in.src[0]);
            const uint64_t old = wave.s[op::kExecLo] | (uint64_t{wave.s[op::kExecHi]} << 32);
            const uint64_t ex = e.k == K::s_and_saveexec_b64  ? (x & old)
                                : e.k == K::s_or_saveexec_b64 ? (x | old)
                                                              : (x & ~old);
            c.swrite(d, static_cast<uint32_t>(old));
            c.swrite(static_cast<uint16_t>(d + 1), static_cast<uint32_t>(old >> 32));
            wave.s[op::kExecLo] = static_cast<uint32_t>(ex);
            wave.s[op::kExecHi] = static_cast<uint32_t>(ex >> 32);
            wave.scc = ex != 0;
            break;
        }
        case K::s_bfe_u32: { // offset src1[4:0], width src1[22:16]
            const uint32_t off = b & 31, width = (b >> 16) & 0x7f;
            const uint32_t r =
                width == 0 ? 0 : (a >> off) & (width >= 32 ? ~0u : ((1u << width) - 1));
            c.swrite(d, r);
            wave.scc = r != 0;
            break;
        }
        case K::image_sample: {
            // 2D / 3D sampling of a linear one-level T# (image_load's formats) with the S# in 4
            // SGPRs, decoded here from the raw fields (AMD RDNA2 ISA guide, tables 45 and 46) and
            // filtered with Vulkan's formulas (texel coordinates, wrapping, linear weights):
            // point or (tri)linear mag / min filters (S# Z_FILTER 0: the z axis follows them),
            // clamp modes Wrap, Mirror, ClampLastTexel, MirrorOnceLastTexel. Any other field
            // value is refused, by name.
            // LOD (Vulkan's scale factor; it only selects mag (lambda <= 0) or min, one level):
            // image_sample: from coarse derivatives of the quad's coordinate VGPRs (lanes 4q + 1
            // and 4q + 2 minus 4q, whatever their EXEC bits: see the translator's emit_sample),
            // plus the S# LOD bias; image_sample_l: the LOD VGPR after the coordinates plus the
            // S# LOD bias (Vulkan's rule for an explicit LOD; whether AMD adds LOD_BIAS to a user
            // LOD is not verified); image_sample_lz: 0. Then clamped to the S# min / max LOD.
            const ImageDesc t = image_desc(wave, static_cast<uint16_t>(in.srsrc * 4));
            const uint32_t* smp = &wave.s[in.ssamp * 4];
            const uint32_t* tw = &wave.s[in.srsrc * 4];
            const bool three = in.dim == 2;
            const uint32_t clamp[3] = {smp[0] & 7, (smp[0] >> 3) & 7, (smp[0] >> 6) & 7};
            const uint32_t mag = (smp[2] >> 20) & 3, min = (smp[2] >> 22) & 3;
            const unsigned bpp = texel_bytes(t.format);
            if (in.dim != 1 && !three)
                return err("image_sample: only 2D and 3D");
            if (t.type != (three ? 10u : 9u) || t.sw_mode != 0 || bpp == 0 || t.format == 20)
                return err("image_sample: T# type / tiled layout / format not supported");
            if (((tw[3] >> 12) & 0xff) != 0)
                return err("image_sample: T# with more than one mip level");
            if (mag > 1 || min > 1 || clamp[0] > 3 || clamp[1] > 3 || (three && clamp[2] > 3))
                return err("image_sample: S# anisotropic filters or border clamp");
            const uint32_t depth = three ? (tw[4] & 0x1fff) + 1 : 1;
            const unsigned coords = three ? 3 : 2;
            const float min_lod = static_cast<float>(smp[1] & 0xfff) / 256.0f;
            const float max_lod = static_cast<float>((smp[1] >> 12) & 0xfff) / 256.0f;
            int32_t bias_raw = static_cast<int32_t>(smp[2] & 0x3fff); // s6.8, bits 77:64
            if (bias_raw & 0x2000)
                bias_raw -= 0x4000;
            const float bias = static_cast<float>(bias_raw) / 256.0f;
            const bool implicit = e.n == 0;
            if (implicit && (wave.lanes % 4) != 0)
                return err("image_sample: implicit LOD needs whole quads");
            if ((smp[0] &
                 ((7u << 9) | (1u << 15) | (1u << 19) | (1u << 20) | (1u << 27) | (3u << 29))) ||
                ((smp[2] >> 14) & 0x3f) || ((smp[2] >> 24) & 3))
                return err(
                    "image_sample: S# aniso / unnormalized / truncation / degamma / reduction / "
                    "secondary bias / z filter");
            for (unsigned k = 0; k < 4; ++k)
                if (t.sel[k] == 2 || t.sel[k] == 3)
                    return err("image_sample: T# dst_sel 2 / 3");
            auto wrap = [](int64_t i, int64_t size, uint32_t mode) -> int64_t {
                auto mirror = [](int64_t n) {
                    return n >= 0 ? n : -(1 + n);
                };
                switch (mode) {
                case 0:
                    return ((i % size) + size) % size; // repeat
                case 1:
                    return (size - 1) - mirror((((i % (2 * size)) + 2 * size) % (2 * size)) - size);
                case 2:
                    return std::clamp<int64_t>(i, 0, size - 1); // edge
                default:
                    return std::clamp<int64_t>(mirror(i), 0, size - 1); // mirror once
                }
            };
            auto fetch = [&](int64_t x, int64_t y, int64_t z, float out[4]) -> bool {
                x = wrap(x, t.width, clamp[0]);
                y = wrap(y, t.height, clamp[1]);
                z = three ? wrap(z, depth, clamp[2]) : 0;
                uint8_t raw[16] = {};
                if (!memory.read(t.base + ((static_cast<uint64_t>(z) * t.height + static_cast<uint64_t>(y)) *
                                               t.width +
                                           static_cast<uint64_t>(x)) *
                                              bpp,
                                 raw, bpp))
                    return false;
                float wv[4];
                std::memcpy(wv, raw, 16);
                out[0] = out[1] = out[2] = 0;
                out[3] = 1;
                switch (t.format) {
                case 1:
                    out[0] = static_cast<float>(raw[0]) / 255.0f;
                    break;
                case 22:
                    out[0] = wv[0];
                    break;
                case 56:
                    for (unsigned k = 0; k < 4; ++k)
                        out[k] = static_cast<float>(raw[k]) / 255.0f;
                    break;
                default:
                    std::memcpy(out, wv, 16);
                    break; // 77
                }
                return true;
            };
            const float size[3] = {static_cast<float>(t.width), static_cast<float>(t.height),
                                   static_cast<float>(depth)};
            // All lanes sample before any result is written: the destination may overlap the
            // coordinate VGPRs that other lanes of the quad still need for derivatives.
            std::vector<std::array<uint32_t, 4>> result(wave.lanes);
            for (unsigned lane = 0; lane < wave.lanes; ++lane) {
                if (!c.active(lane))
                    continue;
                float uvw[3] = {0, 0, 0};
                for (unsigned k = 0; k < coords; ++k)
                    uvw[k] = f(wave.v[mimg_address(in, k)][lane]) * size[k];
                float lambda = 0;
                if (implicit) {
                    const unsigned q = lane & ~3u;
                    auto coord = [&](unsigned l, unsigned k) {
                        return f(wave.v[mimg_address(in, k)][l]) * size[k];
                    };
                    float dx = 0, dy = 0;
                    for (unsigned k = 0; k < coords; ++k) {
                        const float ga = coord(q + 1, k) - coord(q, k), gb = coord(q + 2, k) - coord(q, k);
                        dx += ga * ga;
                        dy += gb * gb;
                    }
                    lambda = std::log2(std::fmax(std::sqrt(dx), std::sqrt(dy))) + bias;
                } else if (e.n == 2) {
                    lambda = f(wave.v[mimg_address(in, coords)][lane]) + bias;
                }
                lambda = std::clamp(lambda, min_lod, max_lod);
                const uint32_t filter = lambda <= 0 ? mag : min;
                float ch[4];
                if (filter == 0) {
                    if (!fetch(static_cast<int64_t>(std::floor(uvw[0])), static_cast<int64_t>(std::floor(uvw[1])),
                               static_cast<int64_t>(std::floor(uvw[2])), ch))
                        return err("image sample out of memory");
                } else {
                    int64_t i0[3];
                    float wgt[3];
                    for (unsigned k = 0; k < 3; ++k) {
                        const float x = uvw[k] - 0.5f;
                        i0[k] = static_cast<int64_t>(std::floor(x));
                        wgt[k] = k < coords ? x - std::floor(x) : 0.0f;
                    }
                    for (unsigned k = 0; k < 4; ++k)
                        ch[k] = 0;
                    for (unsigned corner = 0; corner < (three ? 8u : 4u); ++corner) {
                        float q[4];
                        if (!fetch(i0[0] + (corner & 1), i0[1] + ((corner >> 1) & 1),
                                   i0[2] + ((corner >> 2) & 1), q))
                            return err("image sample out of memory");
                        float wq = 1;
                        for (unsigned k = 0; k < coords; ++k)
                            wq *= ((corner >> k) & 1) ? wgt[k] : 1 - wgt[k];
                        for (unsigned k = 0; k < 4; ++k)
                            ch[k] += wq * q[k];
                    }
                }
                for (unsigned k = 0; k < 4; ++k) {
                    const uint32_t sel = t.sel[k];
                    result[lane][k] = u(sel == 0 ? 0.0f : sel == 1 ? 1.0f : ch[sel - 4]);
                }
            }
            for (unsigned lane = 0; lane < wave.lanes; ++lane) {
                if (!c.active(lane))
                    continue;
                unsigned out = 0;
                for (unsigned k = 0; k < 4; ++k)
                    if ((in.dmask >> k) & 1)
                        wave.v[in.vdata + out++][lane] = result[lane][k];
            }
            break;
        }
        case K::buffer_store_format: {
            // MUBUF format store: the V#'s format; the first min(n, channels) components from
            // the VGPRs. Conversions: 32-bit components as they are, 16_FLOAT to nearest even,
            // 8 / 16-bit UNORM as clamp(x, 0, 1) * max rounded half up (as image_store;
            // HYPOTHESIS: the hardware's rounding is not stated). Other formats: not modelled.
            const uint32_t* v = &wave.s[in.srsrc * 4];
            const unsigned fmt_id = (v[3] >> 12) & 0x7f;
            const BufFormat* fmt = buf_format(fmt_id);
            if (fmt == nullptr && fmt_id == 0) // INVALID: dropped (as the translator)
                break;
            if (fmt == nullptr || !(fmt->bits == 32 || (fmt->bits == 16 && fmt->nfmt == 6) || fmt->nfmt == 0))
                return err("buffer_store_format with an unsupported format id " + std::to_string(fmt_id));
            if ((v[1] >> 31) & 1)
                return err("swizzled buffer (V# swizzle enable) not supported");
            const uint64_t base = v[0] | (uint64_t{v[1] & 0xffff} << 32);
            const uint32_t stride = (v[1] >> 16) & 0x3fff, records = v[2], oob = (v[3] >> 28) & 3;
            const uint32_t soff = in.soffset == op::kNull ? 0 : c.sread(in.soffset);
            const unsigned width = fmt->bits / 8, element = width * fmt->channels;
            for (unsigned lane = 0; lane < wave.lanes; ++lane) {
                if (!c.active(lane))
                    continue;
                const uint32_t index = in.idxen ? wave.v[in.vaddr][lane] : 0;
                const uint32_t voff = in.offen ? wave.v[in.vaddr + (in.idxen ? 1 : 0)][lane] : 0;
                const uint64_t offset = uint64_t{voff} + static_cast<uint32_t>(in.mem_offset);
                const bool out = oob == 0   ? (index >= records || offset >= stride)
                                 : oob == 1 ? index >= records
                                 : oob == 2 ? records == 0
                                            : (stride != 0 ? index >= records : offset + element > records);
                if (out)
                    continue;
                const uint64_t at = base + soff + uint64_t{index} * stride + offset;
                for (unsigned k = 0; k < e.n && k < fmt->channels; ++k) {
                    const uint32_t x = wave.v[in.vdata + k][lane];
                    uint32_t raw = x;
                    if (fmt->nfmt == 0) {
                        const float cl = std::fmin(std::fmax(f(x), 0.0f), 1.0f); // NaN -> 0
                        raw = static_cast<uint32_t>(std::floor(cl * static_cast<float>((1u << fmt->bits) - 1) + 0.5f));
                    } else if (fmt->bits == 16) {
                        raw = f16_nearest_even(f(x));
                    }
                    if (!memory.write(at + uint64_t{k} * width, &raw, width))
                        return err("buffer store out of memory");
                }
            }
            break;
        }
        case K::tbuffer_load: {
            // MTBUF typed load (ISA guide: typed buffer loads): address and range check as the
            // untyped loads; the element is `channels` components of `bits` bits in the
            // instruction's BUF_FMT, converted by nfmt; components the format lacks are 0 and the
            // fourth 1 (1.0 for UNORM/SNORM/SCALED/FLOAT, integer 1 for UINT/SINT); then the V#
            // dst_sel (dword 3 bits 11:0: 0 -> 0, 1 -> 1, 4..7 -> X..W) picks each result.
            const uint32_t* v = &wave.s[in.srsrc * 4];
            const unsigned fmt_id = in.format == Format::mubuf ? (v[3] >> 12) & 0x7f : in.dim;
            const BufFormat* fmt = buf_format(fmt_id);
            if (fmt == nullptr && in.format == Format::mubuf && fmt_id == 0) {
                // V# format 0 (INVALID): every component 0 (HYPOTHESIS: as a null descriptor;
                // the translator does the same)
                for (unsigned lane = 0; lane < wave.lanes; ++lane)
                    if (c.active(lane))
                        for (unsigned k = 0; k < e.n; ++k)
                            wave.v[in.vdata + k][lane] = 0;
                break;
            }
            if (fmt == nullptr)
                return err("typed buffer load with an unsupported format id " + std::to_string(fmt_id));
            const uint64_t base = v[0] | (uint64_t{v[1] & 0xffff} << 32);
            const uint32_t stride = (v[1] >> 16) & 0x3fff, records = v[2], oob = (v[3] >> 28) & 3;
            if ((v[1] >> 31) & 1)
                return err("swizzled buffer (V# swizzle enable) not supported");
            const uint32_t soff = in.soffset == op::kNull ? 0 : c.sread(in.soffset);
            const unsigned width = fmt->bits / 8, element = width * fmt->channels;
            for (unsigned lane = 0; lane < wave.lanes; ++lane) {
                if (!c.active(lane))
                    continue;
                const uint32_t index = in.idxen ? wave.v[in.vaddr][lane] : 0;
                const uint32_t voff = in.offen ? wave.v[in.vaddr + (in.idxen ? 1 : 0)][lane] : 0;
                const uint64_t offset = uint64_t{voff} + static_cast<uint32_t>(in.mem_offset);
                bool out = false;
                switch (oob) {
                case 0:
                    out = index >= records || offset >= stride;
                    break;
                case 1:
                    out = index >= records;
                    break;
                case 2:
                    out = records == 0;
                    break;
                default:
                    out = stride != 0 ? index >= records : offset + element > records;
                    break;
                }
                const uint64_t at = base + soff + uint64_t{index} * stride + offset;
                const bool integer = fmt->nfmt == 4 || fmt->nfmt == 5;
                uint32_t comp[6] = {0, 0, 0, integer ? 1u : u(1.0f), 0, integer ? 1u : u(1.0f)};
                // comp[0..3] = X..W after defaults; comp[4] = 0, comp[5] = 1 (dst_sel 0 / 1)
                comp[3] = integer ? 1u : u(1.0f);
                comp[4] = 0;
                comp[5] = integer ? 1u : u(1.0f);
                if (out) {
                    comp[0] = comp[1] = comp[2] = comp[3] = 0;
                } else {
                    for (unsigned k = 0; k < fmt->channels; ++k) {
                        uint8_t raw[4] = {};
                        if (!memory.read(at + uint64_t{k} * width, raw, width))
                            return err("typed buffer load out of memory");
                        uint32_t x = 0;
                        for (unsigned byte = 0; byte < width; ++byte)
                            x |= uint32_t{raw[byte]} << (8 * byte);
                        const unsigned bits = fmt->bits;
                        const int32_t sx = bits == 32
                                               ? static_cast<int32_t>(x)
                                               : static_cast<int32_t>(x << (32 - bits)) >>
                                                     (32 - bits);
                        switch (fmt->nfmt) {
                        case 0:
                            comp[k] = u(static_cast<float>(x) *
                                        static_cast<float>(1.0 / double((1ull << bits) - 1)));
                            break;
                        case 1:
                            comp[k] = u(std::fmax(
                                static_cast<float>(sx) *
                                    static_cast<float>(1.0 / double((1ull << (bits - 1)) - 1)),
                                -1.0f));
                            break;
                        case 2:
                            comp[k] = u(static_cast<float>(x));
                            break;
                        case 3:
                            comp[k] = u(static_cast<float>(sx));
                            break;
                        case 4:
                            comp[k] = x;
                            break;
                        case 5:
                            comp[k] = static_cast<uint32_t>(sx);
                            break;
                        default: // FLOAT
                            comp[k] = bits == 16 ? u(f16_value(x)) : x;
                            break;
                        }
                    }
                    for (unsigned k = fmt->channels; k < 3; ++k)
                        comp[k] = 0;
                }
                for (unsigned k = 0; k < e.n; ++k) {
                    const unsigned sel = (v[3] >> (3 * k)) & 7;
                    wave.v[in.vdata + k][lane] = sel == 0 ? comp[4] : sel == 1 ? comp[5]
                                                  : sel >= 4 && sel <= 7 ? comp[sel - 4] : 0u;
                }
            }
            break;
        }
        case K::buffer_load:
        case K::buffer_store: {
            // V# (AMD RDNA2 ISA guide, table 37): linear (swizzle disabled) addressing
            // base + soffset + index * stride + offset; range check by OOB_SELECT (table 35); out
            // of range reads 0, writes are dropped.
            const uint32_t* v = &wave.s[in.srsrc * 4];
            const uint64_t base = v[0] | (uint64_t{v[1] & 0xffff} << 32);
            const uint32_t stride = (v[1] >> 16) & 0x3fff, records = v[2], oob = (v[3] >> 28) & 3;
            if ((v[1] >> 31) & 1)
                return err("swizzled buffer (V# swizzle enable) not supported");
            const uint32_t soff = in.soffset == op::kNull ? 0 : c.sread(in.soffset);
            for (unsigned lane = 0; lane < wave.lanes; ++lane) {
                if (!c.active(lane))
                    continue;
                const uint32_t index = in.idxen ? wave.v[in.vaddr][lane] : 0;
                const uint32_t voff = in.offen ? wave.v[in.vaddr + (in.idxen ? 1 : 0)][lane] : 0;
                const uint64_t offset = uint64_t{voff} + static_cast<uint32_t>(in.mem_offset);
                const uint64_t payload = 4ull * e.n;
                bool out = false;
                switch (oob) {
                case 0:
                    out = index >= records || offset >= stride;
                    break;
                case 1:
                    out = index >= records;
                    break;
                case 2:
                    out = records == 0;
                    break;
                default:
                    out = stride != 0 ? index >= records : offset + payload > records;
                    break;
                }
                const uint64_t at = base + soff + uint64_t{index} * stride + offset;
                for (unsigned k = 0; k < e.n; ++k) {
                    if (e.k == K::buffer_load) {
                        uint32_t x = 0;
                        if (!out && !memory.read(at + 4ull * k, &x, 4))
                            return err("buffer load out of memory");
                        wave.v[in.vdata + k][lane] = x;
                    } else if (!out &&
                               !memory.write(at + 4ull * k, &wave.v[in.vdata + k][lane], 4)) {
                        return err("buffer store out of memory");
                    }
                }
            }
            break;
        }
        case K::v_interp: {
            // VINTRP: attr = simm16 >> 2, chan = simm16 & 3; p1/p2 use the barycentric in src0.
            if (!memory.attribute)
                return err("v_interp without an attribute source (not a pixel shader run)");
            const unsigned attr = static_cast<unsigned>(in.simm16) >> 2,
                           chan = static_cast<unsigned>(in.simm16) & 3;
            for (unsigned lane = 0; lane < wave.lanes; ++lane) {
                if (!c.active(lane))
                    continue;
                float p[3];
                if (!memory.attribute(lane, attr, chan, p))
                    return err("attribute not provided");
                uint32_t& dv = wave.v[in.dst - op::kVgpr][lane];
                if (in.opcode == 0) // p1
                    dv = u(std::fma(p[1] - p[0], f(wave.v[in.src[0] - op::kVgpr][lane]), p[0]));
                else if (in.opcode == 1) // p2
                    dv = u(std::fma(p[2] - p[0], f(wave.v[in.src[0] - op::kVgpr][lane]), f(dv)));
                else { // mov: source field 0 P10, 1 P20, 2 P0
                    const unsigned sel = (in.src[0] - op::kVgpr) & 3;
                    dv = u(sel == 2 ? p[0] : sel == 0 ? p[1] - p[0] : p[2] - p[0]);
                }
            }
            break;
        }
        case K::exp: {
            if (!memory.exports)
                return err("exp without an export sink");
            for (unsigned lane = 0; lane < wave.lanes; ++lane) {
                uint32_t v[4];
                const uint16_t src[4] = {in.src[0], in.src[1], in.src[2], in.sdata};
                for (unsigned k = 0; k < 4; ++k)
                    v[k] = wave.v[src[k] - op::kVgpr][lane];
                memory.exports(lane, in.opcode, v, in.dmask, in.slc, in.glc, in.dlc,
                               c.active(lane));
            }
            break;
        }
        case K::image_load:
        case K::image_store: {
            // Linear (SW mode 0) 1D / 2D / 3D / 2D array images: texel (x, y, z) at
            // base + ((z * height + y) * width + x) * bytes, z the slice (3D) or layer (2D
            // array) from the third address VGPR, bounded by T# DEPTH + 1. Loads: texel -> 4
            // channels (missing: 0, 0, 0, 1), dst_sel, then one VGPR per dmask bit; out of bounds
            // reads 0. Stores: one VGPR per dmask bit, written to those channels; out of bounds
            // is dropped.
            const ImageDesc t = image_desc(wave, static_cast<uint16_t>(in.srsrc * 4));
            const unsigned bpp = texel_bytes(t.format);
            if (t.sw_mode != 0)
                return err("image with a tiled layout (SW mode " + std::to_string(t.sw_mode) + ")");
            if (bpp == 0)
                return err("image data format not supported: " + std::to_string(t.format));
            if (in.dim > 2 && in.dim != 5)
                return err("image dimension not supported: " + std::to_string(in.dim));
            const bool layered = in.dim == 2 || in.dim == 5;
            const uint32_t depth = (wave.s[in.srsrc * 4 + 4] & 0x1fff) + 1;
            for (unsigned lane = 0; lane < wave.lanes; ++lane) {
                if (!c.active(lane))
                    continue;
                const uint32_t x = wave.v[in.vaddr][lane];
                const uint32_t y = in.dim != 0 ? wave.v[mimg_address(in, 1)][lane] : 0;
                const uint32_t z = layered ? wave.v[mimg_address(in, 2)][lane] : 0;
                const bool inside = x < t.width && y < t.height && (!layered || z < depth);
                const uint64_t at =
                    t.base + ((uint64_t{z} * t.height + y) * t.width + x) * bpp;
                uint32_t ch[4] = {0, 0, 0, 0x3f800000};
                if (e.k == K::image_load) {
                    if (inside) {
                        uint8_t raw[16] = {};
                        if (!memory.read(at, raw, bpp))
                            return err("image load out of memory");
                        uint32_t wv[4];
                        std::memcpy(wv, raw, 16);
                        switch (t.format) {
                        case 1:
                            ch[0] = u(static_cast<float>(raw[0]) / 255.0f);
                            break;
                        case 20:
                        case 22:
                            ch[0] = wv[0];
                            if (t.format == 20)
                                ch[3] = 1;
                            break;
                        case 56:
                            for (unsigned k = 0; k < 4; ++k)
                                ch[k] = u(static_cast<float>(raw[k]) / 255.0f);
                            break;
                        case 71: // four f16, R in the low half of the first dword
                            for (unsigned k = 0; k < 4; ++k)
                                ch[k] = u(f16_value((wv[k / 2] >> (16 * (k % 2))) & 0xffffu));
                            break;
                        case 77:
                            std::memcpy(ch, wv, 16);
                            break;
                        }
                    } else {
                        ch[3] = 0; // out of bounds: all zero
                    }
                    uint32_t sw[4];
                    for (unsigned k = 0; k < 4; ++k) {
                        const uint32_t s = t.sel[k];
                        sw[k] = s == 0   ? 0
                                : s == 1 ? (t.format == 20 ? 1u : 0x3f800000u)
                                : s >= 4 ? (inside ? ch[s - 4] : 0)
                                         : 0;
                    }
                    unsigned out = 0;
                    for (unsigned k = 0; k < 4; ++k)
                        if ((in.dmask >> k) & 1)
                            wave.v[in.vdata + out++][lane] = sw[k];
                } else {
                    unsigned src = 0;
                    for (unsigned k = 0; k < 4; ++k)
                        if ((in.dmask >> k) & 1)
                            ch[k] = wave.v[in.vdata + src++][lane];
                    if (!inside)
                        continue;
                    uint8_t raw[16] = {};
                    auto unorm8 = [](uint32_t bits) {
                        const float v = std::fmin(std::fmax(f(bits), 0.0f), 1.0f);
                        return static_cast<uint8_t>(std::floor(v * 255.0f + 0.5f));
                    };
                    switch (t.format) {
                    case 1:
                        raw[0] = unorm8(ch[0]);
                        break;
                    case 20:
                    case 22:
                        std::memcpy(raw, ch, 4);
                        break;
                    case 56:
                        for (unsigned k = 0; k < 4; ++k)
                            raw[k] = unorm8(ch[k]);
                        break;
                    case 71: { // f32 -> f16 rounded to nearest even (as buffer_store_format; HYPOTHESIS
                               // for image stores: the RDNA2 guide does not state the rounding)
                        uint16_t h[4];
                        for (unsigned k = 0; k < 4; ++k)
                            h[k] = static_cast<uint16_t>(f16_nearest_even(f(ch[k])));
                        std::memcpy(raw, h, 8);
                        break;
                    }
                    case 77:
                        std::memcpy(raw, ch, 16);
                        break;
                    }
                    if (!memory.write(at, raw, bpp))
                        return err("image store out of memory");
                }
            }
            break;
        }
        case K::v_readlane_b32: { // VOP3: scalar destination in the vdst field, lane from src1
            const unsigned lane = c.sread(in.src[1]) & (wave.lanes - 1);
            c.swrite(static_cast<uint16_t>(d - op::kVgpr), c.read(in.src[0], lane));
            break;
        }
        case K::s_load:
        case K::s_buffer_load: {
            uint64_t addr = 0;
            uint64_t limit_bytes = ~0ull;
            if (e.k == K::s_load) {
                addr = wave.s[in.sbase] | (uint64_t{wave.s[in.sbase + 1]} << 32);
            } else { // V#: base address 47:0, num_records in dword 2 (bytes when stride is 0)
                addr = wave.s[in.sbase] | (uint64_t{wave.s[in.sbase + 1] & 0xffff} << 32);
                const uint64_t stride = (wave.s[in.sbase + 1] >> 16) & 0x3fff;
                // bytes when the stride is 0, else elements of `stride` bytes (see the translator)
                limit_bytes = stride != 0 ? stride * wave.s[in.sbase + 2] : wave.s[in.sbase + 2];
            }
            uint64_t off = static_cast<uint64_t>(static_cast<int64_t>(in.mem_offset));
            if (in.soffset != op::kNull)
                off += c.sread(in.soffset);
            for (unsigned i = 0; i < e.n; ++i) {
                uint32_t v = 0;
                const uint64_t o = off + 4ull * i;
                if (o + 4 <= limit_bytes && !memory.read(addr + o, &v, 4))
                    return err("scalar load out of memory");
                c.swrite(static_cast<uint16_t>(in.sdata + i), o + 4 <= limit_bytes ? v : 0);
            }
            break;
        }
        case K::global_load:
        case K::global_store: {
            for (unsigned lane = 0; lane < wave.lanes; ++lane) {
                if (!c.active(lane))
                    continue;
                uint64_t addr = 0;
                if (in.saddr != op::kNull && in.saddr != 0x7f) // saddr + 32-bit VGPR offset
                    addr = (wave.s[in.saddr] | (uint64_t{wave.s[in.saddr + 1]} << 32)) +
                           wave.v[in.vaddr][lane];
                else
                    addr = wave.v[in.vaddr][lane] | (uint64_t{wave.v[in.vaddr + 1][lane]} << 32);
                addr += static_cast<uint64_t>(static_cast<int64_t>(in.mem_offset));
                for (unsigned i = 0; i < e.n; ++i) {
                    if (e.k == K::global_load) {
                        uint32_t v = 0;
                        if (!memory.read(addr + 4ull * i, &v, 4))
                            return err("global load out of memory");
                        wave.v[in.dst - op::kVgpr + i][lane] = v;
                    } else if (!memory.write(addr + 4ull * i, &wave.v[in.vdata + i][lane], 4)) {
                        return err("global store out of memory");
                    }
                }
            }
            break;
        }
        case K::v_readfirstlane_b32: {
            const unsigned lane =
                wave.exec() ? static_cast<unsigned>(std::countr_zero(wave.exec())) : 0u;
            c.swrite(d >= op::kVgpr ? static_cast<uint16_t>(d - op::kVgpr) : d,
                     c.read(in.src[0], lane));
            break;
        }
        case K::v_cmp: {
            uint64_t mask = 0;
            for (unsigned lane = 0; lane < wave.lanes; ++lane)
                if (c.active(lane) && compare(e.n, fmod_src(in, 0, c.read(in.src[0], lane)),
                                              fmod_src(in, 1, c.read(in.src[1], lane))))
                    mask |= uint64_t{1} << lane;
            if (e.n & 32) // v_cmpx: EXEC (gfx10: and no other destination)
                wave.set_mask(op::kExecLo, mask);
            else
                wave.set_mask(in.format == Format::vop3 ? d : op::kVccLo, mask);
            break;
        }
        case K::v_add_co_u32:
        case K::v_add_co_ci_u32: {
            uint64_t carry_out = 0;
            const uint16_t sd = in.format == Format::vop3 ? in.sdst : op::kVccLo;
            const uint16_t cin_code = in.format == Format::vop3 ? in.src[2] : op::kVccLo;
            const uint64_t carry_in =
                e.k == K::v_add_co_ci_u32
                    ? (cin_code < 128 ? wave.mask(cin_code) : c.sread(cin_code))
                    : 0;
            for (unsigned lane = 0; lane < wave.lanes; ++lane) {
                if (!c.active(lane))
                    continue;
                const uint64_t r = uint64_t{c.read(in.src[0], lane)} + c.read(in.src[1], lane) +
                                   ((carry_in >> lane) & 1);
                wave.v[d - op::kVgpr][lane] = static_cast<uint32_t>(r);
                carry_out |= (r >> 32) << lane;
            }
            wave.set_mask(sd, carry_out);
            break;
        }
        case K::v_fma_mix_f32:
        case K::v_fma_mixlo_f16:
        case K::v_fma_mixhi_f16: {
            // VOP3P mix (see the translator): sources f32 or a chosen f16 half (op_sel_hi /
            // op_sel), abs (neg_hi) then neg, fma in float (single rounding: std::fma), clamp.
            if (d < op::kVgpr)
                return err(std::string("VALU destination is not a VGPR: ") + in.name);
            for (unsigned k = 0; k < 3; ++k)
                if (((in.opsel_hi >> k) & 1) && in.src[k] >= 240 && in.src[k] <= 248)
                    return err("v_fma_mix with an inline float constant read as f16");
            for (unsigned lane = 0; lane < wave.lanes; ++lane) {
                if (!c.active(lane))
                    continue;
                float v[3];
                for (unsigned k = 0; k < 3; ++k) {
                    const uint32_t raw = c.read(in.src[k], lane);
                    float x;
                    if ((in.opsel_hi >> k) & 1)
                        x = f16_value(((in.opsel >> k) & 1) ? raw >> 16 : raw & 0xffff);
                    else
                        x = f(raw);
                    if ((in.neg_hi >> k) & 1)
                        x = std::fabs(x);
                    if ((in.neg >> k) & 1)
                        x = -x;
                    v[k] = x;
                }
                float r = std::fma(v[0], v[1], v[2]);
                if (in.clamp)
                    r = std::fmin(std::fmax(r, 0.0f), 1.0f);
                uint32_t& dst = wave.v[d - op::kVgpr][lane];
                if (e.k == K::v_fma_mix_f32)
                    dst = u(r);
                else if (e.k == K::v_fma_mixlo_f16)
                    dst = (dst & 0xffff0000u) | f16_nearest_even(r);
                else
                    dst = (dst & 0xffffu) | (f16_nearest_even(r) << 16);
            }
            break;
        }
        case K::v_lshlrev_b64:
        case K::v_lshrrev_b64: { // D.u64 = S1.u64 >> (S0 & 63) (lshl: <<)
            if (d < op::kVgpr || d + 1 >= op::kVgpr + 256)
                return err("v_lshrrev_b64 destination");
            for (unsigned lane = 0; lane < wave.lanes; ++lane) {
                if (!c.active(lane))
                    continue;
                const uint32_t shift = c.read(in.src[0], lane) & 63;
                uint64_t v;
                if (in.src[1] >= op::kVgpr)
                    v = wave.v[in.src[1] - op::kVgpr][lane] |
                        (uint64_t{wave.v[in.src[1] - op::kVgpr + 1][lane]} << 32);
                else
                    v = c.sread64(in.src[1]);
                v = e.k == K::v_lshlrev_b64 ? v << shift : v >> shift;
                wave.v[d - op::kVgpr][lane] = static_cast<uint32_t>(v);
                wave.v[d - op::kVgpr + 1][lane] = static_cast<uint32_t>(v >> 32);
            }
            break;
        }
        default: { // per-lane VALU writing a VGPR
            if (d < op::kVgpr)
                return err(std::string("VALU destination is not a VGPR: ") + in.name);
            const uint16_t vcc_code =
                in.format == Format::vop3 && e.k == K::v_cndmask_b32 ? in.src[2] : op::kVccLo;
            const uint64_t vcc = vcc_code < 128 ? wave.mask(vcc_code) : c.sread(vcc_code);
            for (unsigned lane = 0; lane < wave.lanes; ++lane) {
                if (!c.active(lane))
                    continue;
                const uint32_t x = sdwa_src(in, 0, c.read(in.src[0], lane));
                const uint32_t y =
                    in.format == Format::vop1 ? 0 : sdwa_src(in, 1, c.read(in.src[1], lane));
                const uint32_t z = in.format == Format::vop3 ? c.read(in.src[2], lane) : 0;
                const float fx = f(fmod_src(in, 0, x)), fy = f(fmod_src(in, 1, y)),
                            fz = f(fmod_src(in, 2, z));
                uint32_t& out = wave.v[d - op::kVgpr][lane];
                uint32_t r = 0;
                bool is_float = false;
                switch (e.k) {
                case K::v_mov_b32:
                    r = x;
                    break;
                case K::v_not_b32:
                    r = ~x;
                    break;
                case K::v_cvt_f32_u32:
                    r = u(static_cast<float>(x));
                    is_float = true;
                    break;
                case K::v_cvt_f32_i32:
                    r = u(static_cast<float>(static_cast<int32_t>(x)));
                    is_float = true;
                    break;
                case K::v_cvt_u32_f32:
                    r = fx != fx || fx <= 0   ? 0
                        : fx >= 4294967296.0f ? 0xffffffffu
                                              : static_cast<uint32_t>(fx);
                    break;
                case K::v_cvt_i32_f32:
                    r = fx != fx               ? 0
                        : fx >= 2147483648.0f  ? 0x7fffffff
                        : fx <= -2147483648.0f ? 0x80000000u
                                               : static_cast<uint32_t>(static_cast<int32_t>(fx));
                    break;
                case K::v_add_nc_u32:
                    r = x + y;
                    break;
                case K::v_sub_nc_u32:
                    r = x - y;
                    break;
                case K::v_subrev_nc_u32:
                    r = y - x;
                    break;
                case K::v_and_b32:
                    r = x & y;
                    break;
                case K::v_or_b32:
                    r = x | y;
                    break;
                case K::v_xor_b32:
                    r = x ^ y;
                    break;
                case K::v_lshlrev_b32:
                    r = y << (x & 31);
                    break;
                case K::v_lshrrev_b32:
                    r = y >> (x & 31);
                    break;
                case K::v_ashrrev_i32:
                    r = static_cast<uint32_t>(static_cast<int32_t>(y) >> (x & 31));
                    break;
                case K::v_add_f32:
                    r = u(fx + fy);
                    is_float = true;
                    break;
                case K::v_sub_f32:
                    r = u(fx - fy);
                    is_float = true;
                    break;
                case K::v_subrev_f32:
                    r = u(fy - fx);
                    is_float = true;
                    break;
                case K::v_mul_f32:
                    r = u(fx * fy);
                    is_float = true;
                    break;
                case K::v_min_f32:
                    r = u(std::fmin(fx, fy));
                    is_float = true;
                    break;
                case K::v_cvt_pkrtz_f16_f32:
                    if (in.clamp || in.omod)
                        return err("v_cvt_pkrtz_f16_f32 with clamp / omod");
                    r = f16_toward_zero(fx) | (f16_toward_zero(fy) << 16);
                    break;
                case K::v_max_f32:
                    r = u(std::fmax(fx, fy));
                    is_float = true;
                    break;
                case K::v_min_u32:
                    r = x < y ? x : y;
                    break;
                case K::v_max_u32:
                    r = x > y ? x : y;
                    break;
                case K::v_min_i32:
                    r = static_cast<int32_t>(x) < static_cast<int32_t>(y) ? x : y;
                    break;
                case K::v_max_i32:
                    r = static_cast<int32_t>(x) > static_cast<int32_t>(y) ? x : y;
                    break;
                case K::v_bfrev_b32:
                    r = bitreverse32(x);
                    break;
                case K::v_mul_u32_u24:
                    r = (x & 0xffffff) * (y & 0xffffff);
                    break;
                case K::v_cndmask_b32:
                    r = ((vcc >> lane) & 1) ? y : x;
                    break;
                case K::v_fmac_f32:
                    r = u(std::fma(fx, fy, f(out)));
                    is_float = true;
                    break;
                case K::v_fma_f32:
                    r = u(std::fma(fx, fy, fz));
                    is_float = true;
                    break;
                case K::v_fmamk_f32: // D = S0 * K + S1 (K: the literal)
                    r = u(std::fma(fx, f(in.literal), fy));
                    is_float = true;
                    break;
                case K::v_fmaak_f32: // D = S0 * S1 + K
                    r = u(std::fma(fx, fy, f(in.literal)));
                    is_float = true;
                    break;
                case K::v_rcp_f32:
                    r = u(1.0f / fx);
                    is_float = true;
                    break;
                case K::v_sqrt_f32:
                    r = u(std::sqrt(fx));
                    is_float = true;
                    break;
                case K::v_rsq_f32: // 1 / sqrt: -0 -> -inf, +inf -> 0, negatives -> NaN
                    r = u(static_cast<float>(1.0 / std::sqrt(static_cast<double>(fx))));
                    is_float = true;
                    break;
                case K::v_exp_f32:
                    r = u(std::exp2(fx));
                    is_float = true;
                    break;
                case K::v_log_f32:
                    r = u(std::log2(fx));
                    is_float = true;
                    break;
                case K::v_fract_f32: // in [0, 1): clamped below 1.0
                    r = u(std::fmin(fx - std::floor(fx), f(0x3f7fffffu)));
                    if (fx != fx || std::isinf(fx))
                        r = 0x7fc00000u;
                    is_float = true;
                    break;
                case K::v_sin_f32: // the argument is in revolutions
                case K::v_cos_f32: {
                    const double t = static_cast<double>(fx) - std::nearbyint(static_cast<double>(fx));
                    const double angle = 6.283185307179586 * t;
                    r = u(static_cast<float>(e.k == K::v_sin_f32 ? std::sin(angle) : std::cos(angle)));
                    if (fx != fx || std::isinf(fx))
                        r = 0x7fc00000u;
                    is_float = true;
                    break;
                }
                case K::v_max3_f32:
                    r = u(std::fmax(std::fmax(fx, fy), fz));
                    is_float = true;
                    break;
                case K::v_min3_f32:
                    r = u(std::fmin(std::fmin(fx, fy), fz));
                    is_float = true;
                    break;
                case K::v_med3_f32:
                    r = u(std::fmax(std::fmin(fx, fy), std::fmin(std::fmax(fx, fy), fz)));
                    is_float = true;
                    break;
                case K::v_bfi_b32:
                    r = (x & y) | (~x & z);
                    break;
                case K::v_cvt_f32_ubyte0:
                case K::v_cvt_f32_ubyte1:
                case K::v_cvt_f32_ubyte2:
                case K::v_cvt_f32_ubyte3: {
                    const unsigned byte = e.k == K::v_cvt_f32_ubyte0   ? 0
                                          : e.k == K::v_cvt_f32_ubyte1 ? 1
                                          : e.k == K::v_cvt_f32_ubyte2 ? 2
                                                                       : 3;
                    r = u(static_cast<float>((x >> (8 * byte)) & 0xff));
                    is_float = true;
                    break;
                }
                case K::v_lshl_add_u32:
                    r = (x << (y & 31)) + z;
                    break;
                case K::v_add3_u32:
                    r = x + y + z;
                    break;
                case K::v_mul_lo_u32:
                    r = x * y;
                    break;
                case K::v_mad_u32_u24:
                    r = (x & 0xffffff) * (y & 0xffffff) + z;
                    break;
                case K::v_bfe_u32: {
                    const uint32_t w = z & 31, o = y & 31;
                    r = w == 0 ? 0 : (x >> o) & ((w == 32) ? ~0u : ((1u << w) - 1));
                    break;
                }
                case K::v_and_or_b32:
                    r = (x & y) | z;
                    break;
                case K::v_lshl_or_b32:
                    r = (x << (y & 31)) | z;
                    break;
                case K::v_ext:
                    if (!valu_ext(in, in.name, lane, x, y, z, fx, fy, fz, &r, &is_float))
                        return err(std::string("not supported by the interpreter: ") + in.name);
                    break;
                default:
                    return err(std::string("not supported by the interpreter: ") + in.name);
                }
                out = sdwa_dst(in, out, is_float ? fmod_dst(in, r) : r);
            }
            break;
        }
        }
        if (!c.error.empty())
            return err(c.error + " (" + in.name + ")");
        pc = next;
    }
}
} // namespace

} // namespace shader::rdna
