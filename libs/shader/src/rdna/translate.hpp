// RDNA2 (wave32) -> SPIR-V translator, compute stage: the second stage of the RDNA2 frontend.
//
// Model (faithful by construction, optimisation later):
//  - one invocation per lane, one subgroup per wave: requires subgroup size 32 with full
//    subgroups (NVIDIA: always; elsewhere VK_EXT_subgroup_size_control) and a workgroup size that
//    is a multiple of 32;
//  - every register used is a Function variable (SGPRs, VCC, M0, EXEC, SCC, VGPRs); scalar
//    registers hold the same value in every invocation of a subgroup;
//  - RDNA2 branches are scalar (uniform), so control flow is a dispatcher loop over the program
//    counter (loop { switch (pc) { case block: ... } }) that every invocation of a subgroup runs
//    in lockstep; subgroup operations (ballot for lane masks) therefore always see the whole wave;
//  - EXEC is per-lane predication: VGPR writes select the old value for inactive lanes, memory
//    accesses sit in a structured if on the lane's EXEC bit;
//  - memory: 64-bit addresses used as PhysicalStorageBuffer pointers (identity: device
//    addresses; guest-VA translation through the d3d12_xs VA table is a later option).
// Initial state: s[0 .. user_sgprs) from push constants (32-bit words), the workgroup id in the
// SGPRs named by tgid_sgpr (if >= 0), v0 = local invocation index, EXEC = all lanes, others 0.
// Instructions outside the supported subset fail translation with their name.
#pragma once

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include "decode.hpp"
#include "resource.hpp"

namespace shader::rdna {

enum class Stage : uint8_t { compute, vertex, fragment };

struct ComputeOptions {
    // SpecId of the 64-bit device address of the guest VA page table (rt::VaTable); every guest
    // memory access is translated through it. 0: guest addresses are device addresses.
    uint32_t va_table_spec_id = 0;
    // compute: as below. vertex / fragment (translate_stage): one invocation per lane; the
    // title's VS/PS are wave64 in code and run with the upper half of the wave absent (EXEC and
    // lane masks have a zero upper half), which check_partial_wave64 must accept first.
    Stage stage = Stage::compute;
    uint32_t push_offset = 0;            // first push constant word of this stage's user SGPRs
    uint16_t bary_i = 0, bary_j = 1;     // fragment: VGPRs of the center barycentrics (I, J)
    uint32_t user_sgprs = 0;             // push constant words copied to s0..
    int tgid_sgpr[3] = {-1, -1, -1};     // SGPR receiving WorkgroupId.x/y/z
    uint32_t local_size[3] = {32, 1, 1}; // threads: a multiple of the wave size
    uint32_t local_id_vgprs = 1; // v0 = x, v1 = y, v2 = z (COMPUTE_PGM_RSRC2.TIDIG_COMP_CNT + 1)
    // 32, or 64: two logical lanes per invocation (lane l and l + 32 of a wave in invocation l of
    // one 32-wide subgroup; every VGPR exists per half, EXEC/VCC are SGPR pairs). The Vulkan
    // workgroup then has half the threads.
    uint32_t wave_size = 32;
    // vertex: EXP PARAMn with bit n set also writes output location 16 + n (the flat copy a pixel
    // shader reads when it reads attribute n both flat and interpolated: flat_copies below).
    uint32_t param_copies = 0;
};

std::expected<std::vector<uint32_t>, std::string> translate_compute(std::span<const Inst> program,
                                                                    const ComputeOptions& options);

// What a translated stage needs from the backend (Sol's graphics bridge contract: stage I/O by
// location, push constants shared by VS and FS).
struct StageInterface {
    Stage stage = Stage::compute;
    uint32_t params = 0;           // vertex: output locations written (EXP PARAMn -> location n)
    bool position = false;         // vertex: POS0 written
    uint32_t smooth = 0, flat = 0; // fragment: input locations, perspective-smooth / flat
    // fragment: attributes read both flat and interpolated. Vulkan gives a location one
    // interpolation, so their flat reads use location 16 + n (bit 16 + n of `flat`); the vertex
    // stage must write that copy (ComputeOptions::param_copies).
    uint32_t flat_copies = 0;
    uint32_t colors = 0;           // fragment: color targets written (EXP MRTn -> location n)
    bool depth = false;            // fragment: MRTZ depth export (FragDepth)
    bool kills = false;            // fragment: may discard (EXP with VM and the lane's EXEC clear)
    uint32_t push_words = 0;       // push constant words read (push_offset + user_sgprs)
    // User SGPRs s0..s31 the program reads before writing them (user_sgpr_reads below).
    uint32_t user_sgpr_reads = 0;
    // Sampled textures: pair i is bound by the runtime as set 0 binding 2 i (VkImageView from
    // describe_texture of its T#, dst_sel as the component mapping) and 2 i + 1 (VkSampler from
    // describe_sampler of its S#). The descriptors' dwords are expressions over this stage's user
    // SGPRs and memory (resource.hpp evaluate).
    std::vector<TextureBinding> textures;
    std::vector<ExprNode> nodes;
};
struct StageResult {
    std::vector<uint32_t> spirv;
    StageInterface io;
};
std::expected<StageResult, std::string> translate_stage(std::span<const Inst> program,
                                                        const ComputeOptions& options);

// Running a wave64 graphics program with only 32 lanes present is valid only when no
// instruction observes lanes 32..63 or the wave's composition. Refused (named in the error):
// v_readlane/v_writelane with a lane that is not a constant below 32, s_bcnt*, s_ff*, s_flbit*,
// v_mbcnt_*, ds_permute/bpermute/swizzle, ds_append/consume, GWS.
std::expected<void, std::string> check_partial_wave64(std::span<const Inst> program);

// The SGPRs s0..s31 a program may read before writing them, as a mask. Conservative: a write
// shields later reads only in the straight-line code before the first branch. Reads that only
// feed M0 (the primitive mask, directly or through one SGPR copy) are not counted: the
// translator does not use M0 (Vulkan interpolates). LIMITATION: in VALU instructions an s0 read
// is seen only in src0 (unused source fields decode as s0).
uint32_t user_sgpr_reads(std::span<const Inst> program);

} // namespace shader::rdna
