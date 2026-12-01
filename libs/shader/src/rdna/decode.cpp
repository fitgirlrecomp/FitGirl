// RDNA2 decoder (decode.hpp). Field positions from AMD's RDNA2 ISA guide, chapter 13
// ("Microcode Formats").
#include "decode.hpp"

#include <array>
#include <cstring>
#include <string_view>

namespace shader::rdna {
namespace {

struct Tables {
    std::array<const char*, 1024> name[20]{};
    Tables() {
#define RDNA_OPCODE(fmt, opcode, mnemonic) set(#fmt, opcode, mnemonic);
#include "opcodes.inc"
#undef RDNA_OPCODE
    }
    void set(const char* fmt, unsigned opcode, const char* mnemonic) {
        static constexpr std::pair<const char*, Format> kMap[] = {
            {"SOP2", Format::sop2},     {"SOPK", Format::sopk},   {"SOP1", Format::sop1},
            {"SOPC", Format::sopc},     {"SOPP", Format::sopp},   {"SMEM", Format::smem},
            {"VOP2", Format::vop2},     {"VOP1", Format::vop1},   {"VOPC", Format::vopc},
            {"VOP3", Format::vop3},     {"VOP3P", Format::vop3p}, {"DS", Format::ds},
            {"GLOBAL", Format::global}, {"MUBUF", Format::mubuf}, {"MIMG", Format::mimg}};
        for (const auto& [n, f] : kMap)
            if (std::strcmp(n, fmt) == 0 && opcode < 1024)
                name[static_cast<int>(f)][opcode] = mnemonic;
    }
    const char* get(Format f, unsigned opcode) const {
        return opcode < 1024 ? name[static_cast<int>(f)][opcode] : nullptr;
    }
};
const Tables& tables() {
    static const Tables t;
    return t;
}

constexpr uint32_t bits(uint32_t w, unsigned hi, unsigned lo) {
    return (w >> lo) & ((hi - lo == 31) ? 0xffffffffu : ((1u << (hi - lo + 1)) - 1));
}
constexpr int32_t sext(uint32_t v, unsigned width) {
    const uint32_t m = 1u << (width - 1);
    return static_cast<int32_t>((v ^ m) - m);
}
bool contains(const char* s, const char* part) {
    return s != nullptr && std::strstr(s, part) != nullptr;
}

// VOP3 name: promoted VOPC (0..255), VOP2 (0x100 + op, op < 0x40), VOP1 (0x180 + op), else
// the VOP3 table.
const char* vop3_name(unsigned op) {
    const Tables& t = tables();
    if (const char* n = t.get(Format::vop3, op))
        return n;
    if (op < 0x100)
        return t.get(Format::vopc, op);
    if (op < 0x140)
        return t.get(Format::vop2, op - 0x100);
    if (op >= 0x180 && op < 0x200)
        return t.get(Format::vop1, op - 0x180);
    return nullptr;
}

// VOP3 encodings with a scalar destination in bits 14:8 (VOP3b).
bool is_vop3b(const char* n) {
    return n != nullptr &&
           (contains(n, "_co_u32") || contains(n, "_co_ci_u32") || contains(n, "v_div_scale") ||
            contains(n, "v_mad_u64_u32") || contains(n, "v_mad_i64_i32"));
}

} // namespace

const char* format_name(Format f) {
    static constexpr const char* kNames[] = {
        "SOP2",  "SOPK",   "SOP1", "SOPC", "SOPP",   "SMEM",    "VOP2",  "VOP1",  "VOPC", "VOP3",
        "VOP3P", "VINTRP", "DS",   "FLAT", "GLOBAL", "SCRATCH", "MUBUF", "MTBUF", "MIMG", "EXP"};
    return kNames[static_cast<int>(f)];
}

std::expected<std::vector<Inst>, DecodeError> decode(std::span<const uint32_t> words) {
    const Tables& t = tables();
    std::vector<Inst> out;
    for (size_t at = 0; at < words.size();) {
        Inst in;
        in.offset = static_cast<uint32_t>(at * 4);
        const uint32_t w = words[at];
        const uint32_t w1 = at + 1 < words.size() ? words[at + 1] : 0;
        in.word[0] = w;
        unsigned base = 1; // dwords before a literal / DPP / SDWA dword
        bool literal = false;
        auto fail = [&](const char* why) {
            return std::unexpected(DecodeError{in.offset, why});
        };
        if ((w >> 31) == 0) { // VOP2, VOPC, VOP1
            const uint32_t top = w >> 25;
            in.src[0] = static_cast<uint16_t>(bits(w, 8, 0));
            if (top == 0x3e) {
                in.format = Format::vopc;
                in.opcode = static_cast<uint16_t>(bits(w, 24, 17));
                in.src[1] = static_cast<uint16_t>(256 + bits(w, 16, 9));
                in.dst = op::kVccLo;
            } else if (top == 0x3f) {
                in.format = Format::vop1;
                in.opcode = static_cast<uint16_t>(bits(w, 16, 9));
                in.dst = static_cast<uint16_t>(256 + bits(w, 24, 17));
            } else {
                in.format = Format::vop2;
                in.opcode = static_cast<uint16_t>(bits(w, 30, 25));
                in.dst = static_cast<uint16_t>(256 + bits(w, 24, 17));
                in.src[1] = static_cast<uint16_t>(256 + bits(w, 16, 9));
            }
            in.name = t.get(in.format, in.opcode);
            // VOP2 with an implicit literal on gfx10.3: v_fmamk/fmaak_f32 (0x2c, 0x2d) and _f16
            // (0x37, 0x38).
            literal = in.src[0] == op::kLiteral ||
                      (in.format == Format::vop2 && (in.opcode == 0x2c || in.opcode == 0x2d ||
                                                     in.opcode == 0x37 || in.opcode == 0x38));
            if (w == 0) // the zero word (padding after s_code_end): llvm-mc's v_illegal
                in.name = "v_illegal";
            in.dpp = in.src[0] == op::kDpp16 || in.src[0] == op::kDpp8 || in.src[0] == op::kDpp8Fi;
            in.sdwa = in.src[0] == op::kSdwa;
        } else if ((w >> 30) == 0b10) { // scalar ALU
            if ((w >> 28) == 0b1011) {
                const uint32_t top9 = w >> 23;
                if (top9 == 0x17d) {
                    in.format = Format::sop1;
                    in.opcode = static_cast<uint16_t>(bits(w, 15, 8));
                    in.dst = static_cast<uint16_t>(bits(w, 22, 16));
                    in.src[0] = static_cast<uint16_t>(bits(w, 7, 0));
                    literal = in.src[0] == op::kLiteral;
                } else if (top9 == 0x17e) {
                    in.format = Format::sopc;
                    in.opcode = static_cast<uint16_t>(bits(w, 22, 16));
                    in.src[0] = static_cast<uint16_t>(bits(w, 7, 0));
                    in.src[1] = static_cast<uint16_t>(bits(w, 15, 8));
                    literal = in.src[0] == op::kLiteral || in.src[1] == op::kLiteral;
                } else if (top9 == 0x17f) {
                    in.format = Format::sopp;
                    in.opcode = static_cast<uint16_t>(bits(w, 22, 16));
                    in.simm16 = sext(bits(w, 15, 0), 16);
                } else {
                    in.format = Format::sopk;
                    in.opcode = static_cast<uint16_t>(bits(w, 27, 23));
                    in.dst = static_cast<uint16_t>(bits(w, 22, 16));
                    in.simm16 = sext(bits(w, 15, 0), 16);
                }
            } else {
                in.format = Format::sop2;
                in.opcode = static_cast<uint16_t>(bits(w, 29, 23));
                in.dst = static_cast<uint16_t>(bits(w, 22, 16));
                in.src[0] = static_cast<uint16_t>(bits(w, 7, 0));
                in.src[1] = static_cast<uint16_t>(bits(w, 15, 8));
                literal = in.src[0] == op::kLiteral || in.src[1] == op::kLiteral;
            }
            in.name = t.get(in.format, in.opcode);
            if (in.format == Format::sopk && in.name != nullptr && contains(in.name, "imm32"))
                literal = true;
        } else {
            const uint32_t top6 = w >> 26;
            base = 2;
            in.word[1] = w1;
            switch (top6) {
            case 0b110010: // VINTRP
                in.format = Format::vintrp;
                base = 1;
                in.opcode = static_cast<uint16_t>(bits(w, 17, 16));
                in.dst = static_cast<uint16_t>(256 + bits(w, 25, 18));
                in.src[0] = static_cast<uint16_t>(256 + bits(w, 7, 0));
                in.simm16 = static_cast<int32_t>(bits(w, 15, 8)); // attr << 2 | chan
                static constexpr const char* kInterp[] = {"v_interp_p1_f32", "v_interp_p2_f32",
                                                          "v_interp_mov_f32", nullptr};
                in.name = kInterp[in.opcode];
                break;
            case 0b110011: // VOP3P
                in.format = Format::vop3p;
                in.opcode = static_cast<uint16_t>(bits(w, 22, 16));
                in.dst = static_cast<uint16_t>(256 + bits(w, 7, 0));
                in.clamp = bits(w, 15, 15) != 0;
                in.src[0] = static_cast<uint16_t>(bits(w1, 8, 0));
                in.src[1] = static_cast<uint16_t>(bits(w1, 17, 9));
                in.src[2] = static_cast<uint16_t>(bits(w1, 26, 18));
                in.neg = static_cast<uint8_t>(bits(w1, 31, 29));
                in.neg_hi = static_cast<uint8_t>(bits(w, 10, 8));
                in.opsel = static_cast<uint8_t>(bits(w, 13, 11));
                in.opsel_hi = static_cast<uint8_t>(bits(w1, 28, 27) | (bits(w, 14, 14) << 2));
                in.name = t.get(in.format, in.opcode);
                literal = in.src[0] == op::kLiteral || in.src[1] == op::kLiteral ||
                          in.src[2] == op::kLiteral;
                break;
            case 0b110101: { // VOP3 (a and b)
                in.format = Format::vop3;
                in.opcode = static_cast<uint16_t>(bits(w, 25, 16));
                in.name = vop3_name(in.opcode);
                in.src[0] = static_cast<uint16_t>(bits(w1, 8, 0));
                in.src[1] = static_cast<uint16_t>(bits(w1, 17, 9));
                in.src[2] = static_cast<uint16_t>(bits(w1, 26, 18));
                in.omod = static_cast<uint8_t>(bits(w1, 28, 27));
                in.neg = static_cast<uint8_t>(bits(w1, 31, 29));
                in.clamp = bits(w, 15, 15) != 0;
                if (in.opcode < 0x100) // promoted VOPC: scalar destination in the vdst field
                    in.dst = static_cast<uint16_t>(bits(w, 7, 0));
                else
                    in.dst = static_cast<uint16_t>(256 + bits(w, 7, 0));
                if (is_vop3b(in.name)) {
                    in.sdst = static_cast<uint16_t>(bits(w, 14, 8));
                } else {
                    in.abs = static_cast<uint8_t>(bits(w, 10, 8));
                    in.opsel = static_cast<uint8_t>(bits(w, 14, 11));
                }
                literal = in.src[0] == op::kLiteral || in.src[1] == op::kLiteral ||
                          in.src[2] == op::kLiteral;
                break;
            }
            case 0b110110: // DS
                in.format = Format::ds;
                in.opcode = static_cast<uint16_t>(bits(w, 25, 18));
                in.mem_offset = static_cast<int32_t>(bits(w, 15, 0));
                in.gds = bits(w, 17, 17) != 0;
                in.vaddr = static_cast<uint16_t>(bits(w1, 7, 0));
                in.vdata = static_cast<uint16_t>(bits(w1, 15, 8));
                in.src[1] = static_cast<uint16_t>(bits(w1, 23, 16)); // data1
                in.dst = static_cast<uint16_t>(256 + bits(w1, 31, 24));
                in.name = t.get(in.format, in.opcode);
                break;
            case 0b110111: { // FLAT / SCRATCH / GLOBAL
                const uint32_t seg = bits(w, 15, 14);
                in.format = seg == 2 ? Format::global : seg == 1 ? Format::scratch : Format::flat;
                in.opcode = static_cast<uint16_t>(bits(w, 24, 18));
                in.slc = bits(w, 17, 17) != 0;
                in.glc = bits(w, 16, 16) != 0;
                in.dlc = bits(w, 12, 12) != 0;
                in.mem_offset =
                    seg == 0 ? static_cast<int32_t>(bits(w, 11, 0)) : sext(bits(w, 11, 0), 12);
                in.vaddr = static_cast<uint16_t>(bits(w1, 7, 0));
                in.vdata = static_cast<uint16_t>(bits(w1, 15, 8));
                in.saddr = static_cast<uint16_t>(bits(w1, 22, 16));
                in.dst = static_cast<uint16_t>(256 + bits(w1, 31, 24));
                // GLOBAL names (from the table); FLAT / SCRATCH share the opcode numbers with
                // a flat_ / scratch_ prefix (not tabulated: the name stays null for them).
                in.name = in.format == Format::global ? t.get(Format::global, in.opcode) : nullptr;
                break;
            }
            case 0b111000:   // MUBUF
            case 0b111010: { // MTBUF
                const bool typed = top6 == 0b111010;
                in.format = typed ? Format::mtbuf : Format::mubuf;
                in.opcode = static_cast<uint16_t>(
                    typed ? (bits(w, 18, 16) | (bits(w1, 21, 21) << 3)) : bits(w, 24, 18));
                in.mem_offset = static_cast<int32_t>(bits(w, 11, 0));
                in.offen = bits(w, 12, 12) != 0;
                in.idxen = bits(w, 13, 13) != 0;
                in.glc = bits(w, 14, 14) != 0;
                in.dlc = bits(w, 15, 15) != 0;
                in.vaddr = static_cast<uint16_t>(bits(w1, 7, 0));
                in.vdata = static_cast<uint16_t>(bits(w1, 15, 8));
                in.srsrc = static_cast<uint16_t>(bits(w1, 20, 16));
                in.slc = bits(w1, 22, 22) != 0;
                in.soffset = static_cast<uint16_t>(bits(w1, 31, 24));
                in.dim = static_cast<uint8_t>(typed ? bits(w, 25, 19) : 0); // MTBUF format
                if (typed) {
                    static constexpr const char* kTyped[16] = {
                        "tbuffer_load_format_x",        "tbuffer_load_format_xy",
                        "tbuffer_load_format_xyz",      "tbuffer_load_format_xyzw",
                        "tbuffer_store_format_x",       "tbuffer_store_format_xy",
                        "tbuffer_store_format_xyz",     "tbuffer_store_format_xyzw",
                        "tbuffer_load_format_d16_x",    "tbuffer_load_format_d16_xy",
                        "tbuffer_load_format_d16_xyz",  "tbuffer_load_format_d16_xyzw",
                        "tbuffer_store_format_d16_x",   "tbuffer_store_format_d16_xy",
                        "tbuffer_store_format_d16_xyz", "tbuffer_store_format_d16_xyzw"};
                    in.name = kTyped[in.opcode & 15];
                } else {
                    in.name = t.get(Format::mubuf, in.opcode);
                }
                break;
            }
            case 0b111100: // MIMG
                in.format = Format::mimg;
                in.opcode = static_cast<uint16_t>(bits(w, 24, 18) | (bits(w, 0, 0) << 7));
                in.dim = static_cast<uint8_t>(bits(w, 5, 3));
                in.dlc = bits(w, 7, 7) != 0;
                in.dmask = static_cast<uint8_t>(bits(w, 11, 8));
                in.glc = bits(w, 13, 13) != 0;
                in.slc = bits(w, 25, 25) != 0;
                in.vaddr = static_cast<uint16_t>(bits(w1, 7, 0));
                in.vdata = static_cast<uint16_t>(bits(w1, 15, 8));
                in.srsrc = static_cast<uint16_t>(bits(w1, 20, 16));
                in.ssamp = static_cast<uint16_t>(bits(w1, 25, 21));
                base = 2 + bits(w, 2, 1); // NSA: extra address dwords
                in.name = t.get(Format::mimg, in.opcode);
                break;
            case 0b111101: // SMEM
                in.format = Format::smem;
                in.opcode = static_cast<uint16_t>(bits(w, 25, 18));
                in.glc = bits(w, 16, 16) != 0;
                in.dlc = bits(w, 14, 14) != 0;
                in.sdata = static_cast<uint16_t>(bits(w, 12, 6));
                in.sbase = static_cast<uint16_t>(bits(w, 5, 0) * 2);
                in.mem_offset = sext(bits(w1, 20, 0), 21);
                in.soffset = static_cast<uint16_t>(bits(w1, 31, 25));
                in.name = t.get(Format::smem, in.opcode);
                break;
            case 0b111110: // EXP
                in.format = Format::exp;
                in.opcode = static_cast<uint16_t>(bits(w, 9, 4)); // target
                in.dmask = static_cast<uint8_t>(bits(w, 3, 0));   // enable
                in.src[0] = static_cast<uint16_t>(256 + bits(w1, 7, 0));
                in.src[1] = static_cast<uint16_t>(256 + bits(w1, 15, 8));
                in.src[2] = static_cast<uint16_t>(256 + bits(w1, 23, 16));
                in.sdata = static_cast<uint16_t>(256 + bits(w1, 31, 24)); // vsrc3
                in.glc = bits(w, 11, 11) != 0;                            // done
                in.slc = bits(w, 10, 10) != 0;                            // compr
                in.dlc = bits(w, 12, 12) != 0;                            // vm
                in.name = "exp";
                break;
            default:
                return fail("unknown instruction format");
            }
        }
        unsigned length = base;
        if (in.format == Format::mimg && base > 2) {
            if (at + base > words.size())
                return fail("MIMG NSA dwords past the end");
            in.nsa_dwords = static_cast<uint8_t>(base - 2);
            for (unsigned k = 0; k < 4u * in.nsa_dwords; ++k)
                in.nsa[k] = static_cast<uint8_t>(words[at + 2 + k / 4] >> (8 * (k % 4)));
        }
        if (in.dpp || in.sdwa) {
            if (at + length >= words.size())
                return fail("DPP / SDWA dword past the end");
            in.extra = words[at + length];
            ++length;
            if (in.dpp && in.src[0] == op::kDpp16) { // VOP_DPP16 dword (RDNA2 ISA guide 6.2.2)
                const uint32_t x = in.extra;
                in.dpp_vgpr = static_cast<uint16_t>(x & 0xff);
                in.dpp_ctrl = static_cast<uint16_t>((x >> 8) & 0x1ff);
                in.dpp_fi = ((x >> 18) & 1) != 0;
                in.dpp_bc = ((x >> 19) & 1) != 0;
                in.dpp_mods = static_cast<uint8_t>((x >> 20) & 0xf);
                // as VOP3 / SDWA modifiers: bit per source
                in.neg = static_cast<uint8_t>(((x >> 20) & 1) | (((x >> 22) & 1) << 1));
                in.abs = static_cast<uint8_t>(((x >> 21) & 1) | (((x >> 23) & 1) << 1));
                in.dpp_bank_mask = static_cast<uint8_t>((x >> 24) & 0xf);
                in.dpp_row_mask = static_cast<uint8_t>(x >> 28);
            }
            if (in.sdwa && (in.format == Format::vop1 || in.format == Format::vop2)) {
                const uint32_t x = in.extra;
                in.src[0] = static_cast<uint16_t>((x & 0xff) + (((x >> 23) & 1) ? 0 : op::kVgpr));
                if (in.format == Format::vop2 && ((x >> 31) & 1))
                    in.src[1] = static_cast<uint16_t>(in.src[1] - op::kVgpr); // src1 is an SGPR
                in.dst_sel = static_cast<uint8_t>((x >> 8) & 7);
                in.dst_unused = static_cast<uint8_t>((x >> 11) & 3);
                in.clamp = ((x >> 13) & 1) != 0;
                in.omod = static_cast<uint8_t>((x >> 14) & 3);
                in.sdwa_sel[0] = static_cast<uint8_t>((x >> 16) & 7);
                in.sdwa_sext[0] = ((x >> 19) & 1) != 0;
                in.sdwa_sel[1] = static_cast<uint8_t>((x >> 24) & 7);
                in.sdwa_sext[1] = ((x >> 27) & 1) != 0;
                in.neg = static_cast<uint8_t>(((x >> 20) & 1) | (((x >> 28) & 1) << 1));
                in.abs = static_cast<uint8_t>(((x >> 21) & 1) | (((x >> 29) & 1) << 1));
            }
        }
        if (literal) {
            if (at + length >= words.size())
                return fail("literal past the end");
            in.has_literal = true;
            in.literal = words[at + length];
            ++length;
        }
        if (at + length > words.size())
            return fail("instruction past the end");
        in.dwords = static_cast<uint8_t>(length);
        out.push_back(in);
        at += length;
    }
    return out;
}

const char* dpp_refusal(const Inst& in) {
    if (in.src[0] != op::kDpp16)
        return "DPP8 not supported";
    if (in.format != Format::vop1 && in.format != Format::vop2 && in.format != Format::vopc)
        return "DPP outside VOP1 / VOP2 / VOPC";
    if (in.dpp_ctrl > 0xff && in.dpp_ctrl != 0x140 && in.dpp_ctrl != 0x141)
        return "DPP control not supported (quad_perm, row_mirror, row_half_mirror only)";
    if (!in.dpp_fi)
        return "DPP without fi (fetch inactive) not supported";
    if (in.dpp_row_mask != 0xf || in.dpp_bank_mask != 0xf)
        return "DPP row / bank mask not supported";
    // neg / abs: only where both apply them as VOP3 float source modifiers (fmod_src /
    // vop3_fsrc); the title uses them on v_add_f32, v_max_f32 and v_cmp(x)_gt_f32.
    if (in.dpp_mods != 0) {
        const std::string_view n = in.name ? in.name : "";
        const bool f32 = n == "v_add_f32" || n == "v_sub_f32" || n == "v_subrev_f32" ||
                         n == "v_mul_f32" || n == "v_max_f32" || n == "v_min_f32" ||
                         ((n.starts_with("v_cmp_") || n.starts_with("v_cmpx_")) &&
                          n.ends_with("_f32") && n.find("class") == std::string_view::npos);
        if (!f32)
            return "DPP neg / abs modifiers not supported on this instruction";
    }
    return nullptr;
}

} // namespace shader::rdna
