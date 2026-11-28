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
};

struct Wave {
    static constexpr unsigned kLanes = 32;
    std::array<uint32_t, 128> s{}; // operand codes 0..127: SGPRs, VCC_LO/HI, M0, EXEC_LO/HI
    bool scc = false;
    std::array<std::array<uint32_t, kLanes>, 256> v{};
    uint32_t exec() const { return s[op::kExecLo]; }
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
