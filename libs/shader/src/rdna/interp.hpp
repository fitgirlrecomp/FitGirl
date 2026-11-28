// CPU reference interpreter for RDNA2 programs (wave32): the execution oracle of the RDNA2 ->
// SPIR-V frontend. Written from the instruction descriptions of AMD's RDNA2 ISA guide and
// independent of the translator, so GPU results of translated programs are compared with it.
//
// Model: one wave of 32 lanes; 106 SGPRs plus VCC, M0, EXEC (wave32: the low halves), SCC; up
// to 256 VGPRs per lane; memory is a caller-provided flat byte array addressed by 64-bit
// addresses (`Memory`). Unsupported instructions stop with an error naming them: never a silent
// no-op.
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <span>
#include <string>

#include "decode.hpp"

namespace shader::rdna {

struct Memory {
    // Reads/writes `bytes` at a 64-bit address; false when out of range (the run stops).
    std::function<bool(uint64_t address, void* out, uint32_t bytes)> read;
    std::function<bool(uint64_t address, const void* in, uint32_t bytes)> write;
    // Graphics stages (optional). attribute: the three vertex values P0, P1, P2 of channel `chan`
    // of parameter `attr` for `lane` (AMD interpolation: p1: D = (P1 - P0) * I + P0,
    // p2: D = (P2 - P0) * J + D; mov: P0, P10 or P20 by its source field). exports: an `exp`
    // for one lane: target (0-7 MRT, 8 MRTZ, 12-15 POS0-3, 32-63 PARAM0-31), the four 32-bit
    // sources with `enable` bits, compr (two f16 per source), and whether the lane's EXEC bit was
    // set (vm exports with it clear kill the pixel).
    std::function<bool(unsigned lane, unsigned attr, unsigned chan, float p[3])> attribute;
    std::function<void(unsigned lane, unsigned target, const uint32_t v[4], unsigned enable,
                       bool compr, bool done, bool vm, bool exec)>
        exports;
};

struct Wave {
    static constexpr unsigned kMaxLanes = 64;
    unsigned lanes = 32;           // wave size: 32 or 64 (EXEC and VCC are then SGPR pairs)
    std::array<uint32_t, 128> s{}; // operand codes 0..127: SGPRs, VCC_LO/HI, M0, EXEC_LO/HI
    bool scc = false;
    std::array<std::array<uint32_t, kMaxLanes>, 256> v{};
    // A lane mask held at `code` (an SGPR pair in wave64).
    uint64_t mask(uint16_t code) const {
        return s[code] | (lanes == 64 && code < 127 ? uint64_t{s[code + 1]} << 32 : 0);
    }
    void set_mask(uint16_t code, uint64_t m) {
        if (code < 128 && code != op::kNull)
            s[code] = static_cast<uint32_t>(m);
        if (lanes == 64 && code < 127 && code != op::kNull)
            s[code + 1] = static_cast<uint32_t>(m >> 32);
    }
    uint64_t exec() const { return mask(op::kExecLo); }
};

struct RunError {
    uint32_t offset;
    std::string message;
};
struct RunStats {
    uint64_t executed = 0;
};

// Runs `program` from its first instruction until s_endpgm. At most `limit` instructions.
std::expected<RunStats, RunError> run(std::span<const Inst> program, Wave& wave,
                                      const Memory& memory, uint64_t limit = 1u << 24);

} // namespace shader::rdna
