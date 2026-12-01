// RDNA2 (gfx10.3) instruction decoder: the first stage of the RDNA2 -> SPIR-V frontend.
//
// Encodings and field positions: AMD "RDNA 2" Instruction Set Architecture Reference Guide
// (2020-12-01, gpuopen.com). Opcode names: opcodes.inc, generated from llvm-mc (AMD's AMDGPU
// backend) by tools/rdna-tables/gen_opcodes.py; llvm-mc is also the test oracle
// (tests/test_rdna_decode.cpp). Own code (MIT).
//
// Scope: every format is framed (its length found, literal / DPP / SDWA / MIMG NSA dwords
// included) so a program decodes without losing sync; fields are decoded for the formats the
// translator needs. Unknown opcodes keep their format and length and have name == nullptr.
#pragma once

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace shader::rdna {

enum class Format : uint8_t {
    sop2,
    sopk,
    sop1,
    sopc,
    sopp,
    smem,
    vop2,
    vop1,
    vopc,
    vop3,
    vop3p,
    vintrp,
    ds,
    flat,
    global,
    scratch,
    mubuf,
    mtbuf,
    mimg,
    exp
};
const char* format_name(Format f);

// Operand codes (9 bits, as in the encodings): 0-105 SGPR, 106/107 VCC_LO/HI, 124 M0, 125 NULL,
// 126/127 EXEC_LO/HI, 128 zero, 129-192 integers 1..64, 193-208 -1..-16, 240-248 float
// constants, 250 DPP16, 233 DPP8, 234 DPP8 with FI, 249 SDWA, 251 VCCZ, 252 EXECZ, 253 SCC,
// 255 literal, 256-511 VGPR 0-255.
namespace op {
inline constexpr uint16_t kVccLo = 106, kVccHi = 107, kM0 = 124, kNull = 125, kExecLo = 126,
                          kExecHi = 127, kZero = 128, kDpp8 = 233, kDpp8Fi = 234, kSdwa = 249,
                          kDpp16 = 250, kVccz = 251, kExecz = 252, kScc = 253, kLiteral = 255, kVgpr = 256;
}

struct Inst {
    uint32_t offset = 0; // bytes from the start of the program
    Format format{};
    uint16_t opcode = 0;        // within the format (VOP3: the 10-bit VOP3 opcode)
    uint8_t dwords = 1;         // total length, extra dwords included
    const char* name = nullptr; // llvm-mc mnemonic without _e32/_e64; null: unknown opcode
    uint32_t word[2] = {0, 0};
    bool has_literal = false;
    uint32_t literal = 0;
    bool dpp = false, sdwa = false;
    uint32_t extra = 0; // the DPP / SDWA dword
    // SDWA of VOP1 / VOP2 (resolved from `extra`; src[0] / src[1] then name the real operands, and
    // neg / abs / clamp / omod hold its modifiers): operand select 0..3 BYTE_n, 4/5 WORD_0/1,
    // 6 DWORD; sign extension; destination select and unused bits (0 zero, 1 sign, 2 preserve).
    uint8_t sdwa_sel[2] = {6, 6};
    bool sdwa_sext[2] = {false, false};
    uint8_t dst_sel = 6, dst_unused = 0;
    // DPP16 of VOP1 / VOP2 / VOPC (resolved from `extra`; src[0] stays op::kDpp16, so a reader
    // of operand 0 gets the lane-permuted value while src[1] naming the same VGPR does not):
    // the source VGPR number, DPP_CTRL (0x00-0xff quad_perm, 0x101-0x12f row shifts / rotate,
    // 0x140 row_mirror, 0x141 row_half_mirror, 0x150-0x16f row_share / row_xmask), FI (read
    // inactive lanes), BOUND_CTRL, the src0 / src1 neg / abs bits (bit 0 src0 neg, 1 src0 abs,
    // 2 src1 neg, 3 src1 abs), and the row / bank write masks.
    uint16_t dpp_vgpr = 0, dpp_ctrl = 0;
    bool dpp_fi = false, dpp_bc = false;
    uint8_t dpp_mods = 0, dpp_row_mask = 0xf, dpp_bank_mask = 0xf;

    // ALU fields (SOP*, VOP*): sdst/vdst as operand codes (a VGPR destination is 256 + n).
    uint16_t dst = 0, sdst = 0, src[3] = {0, 0, 0};
    int32_t simm16 = 0;                            // SOPK / SOPP
    uint8_t abs = 0, neg = 0, omod = 0, opsel = 0; // VOP3 modifiers (bit per source)
    uint8_t opsel_hi = 0, neg_hi = 0;               // VOP3P: opsel_hi[2:0], neg_hi[2:0] (abs for mix)
    bool clamp = false;

    // SMEM: sdata, sbase (SGPR pair index * 2), offset (21-bit signed), soffset (operand or 125)
    // GLOBAL / FLAT / SCRATCH: vdst, data, addr (VGPR numbers), saddr (operand code, 125 = off),
    //   offset (12-bit signed); MUBUF / MTBUF: vdata, vaddr, srsrc (SGPR / 4), soffset, offset,
    //   offen, idxen; MIMG: vdata, vaddr, srsrc, ssamp, dmask, dim. DS: vaddr (addr), vdata (data0),
//   src[1] (data1, VGPR number), dst (256 + vdst), offset (offset1 << 8 | offset0), gds.
    uint16_t sdata = 0, sbase = 0, soffset = 0, vdata = 0, vaddr = 0, saddr = 0, srsrc = 0,
             ssamp = 0;
    // MIMG NSA (word 0 bits 2:1 extra dwords): address VGPR k >= 1 is byte k - 1 of those dwords
    // instead of vaddr + k (use mimg_address).
    uint8_t nsa_dwords = 0;
    uint8_t nsa[12] = {};
    int32_t mem_offset = 0;
    bool glc = false, slc = false, dlc = false, offen = false, idxen = false;
    bool gds = false; // DS: the global data share instead of LDS
    uint8_t dmask = 0, dim = 0;
};
// Address VGPR k (0-based, without the 256 operand offset) of a MIMG instruction.
inline uint16_t mimg_address(const Inst& in, unsigned k) {
    return k == 0 || in.nsa_dwords == 0 ? static_cast<uint16_t>(in.vaddr + k)
                                        : static_cast<uint16_t>(in.nsa[k - 1]);
}


struct DecodeError {
    uint32_t offset;
    std::string message;
};

// Why a DPP instruction is outside the subset the interpreter and the translator implement
// (nullptr: inside): DPP16 of VOP1 / VOP2 / VOPC with quad_perm, row_mirror or row_half_mirror,
// FI set (every source lane is read whatever its EXEC bit; these controls have no lane outside
// its row, so BOUND_CTRL never applies), full row / bank masks, no DPP neg / abs. Lane semantics
// are implemented separately by each (the interpreter is the translator's oracle).
const char* dpp_refusal(const Inst& in);

// Decodes the whole program (byte size a multiple of 4).
std::expected<std::vector<Inst>, DecodeError> decode(std::span<const uint32_t> words);

} // namespace shader::rdna
