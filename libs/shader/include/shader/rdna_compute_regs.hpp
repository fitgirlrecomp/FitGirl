/* Compute dispatch registers of an RDNA2 compute pipeline, decoded from the console pipeline's
   first descriptor blob ("blob a", 28 bytes). Header only (C++), no dependencies beyond
   <stdint.h>: used by d3d12_xs (PE, no CRT) and by the native corpus tools.

   Layout, observed on every compute pipeline of the title (2680 in boot s15, all 28 bytes, the
   same two header words):
     w0 0x4005cf00, w1 0x6c090102  header (meaning not decoded; checked)
     w2 0
     w3 COMPUTE_NUM_THREAD_X | COMPUTE_NUM_THREAD_Y << 16
     w4 COMPUTE_NUM_THREAD_Z in the low 16 bits; bit 20 set on some pipelines. Bit 20 selects
        wave32 (as the DISPATCH_INITIATOR CS_W32_EN bit), from the code of all 2665 compute
        programs of boot s15-tgt5 (tools/rdna-compute-census): none of the 1524 with it uses EXEC
        or VCC as a 64-bit pair, and 1476 use the wave32 forms on exec_lo / vcc_lo; without it,
        851 of 1141 use the 64-bit forms. Workgroup sizes agree (1399 of the bit-20 programs are a
        multiple of 32 threads but not of 64). Inferred from the code, not from a register
        reference.
     w5 COMPUTE_PGM_RSRC1
     w6 COMPUTE_PGM_RSRC2
   RSRC2 fields (AMD RDNA2 register reference): bit 0 SCRATCH_EN, bits 1-5 USER_SGPR, bits 7-9
   TGID_X/Y/Z_EN, bit 10 TG_SIZE_EN, bits 11-12 TIDIG_COMP_CNT, bits 15-23 LDS_SIZE (units of
   128 dwords: Mesa's GFX7+ compute LDS granularity). The hardware loads the enabled
   system SGPRs after the user SGPRs in this order: workgroup id x, y, z, then thread-group size.
   That the counts in w3/w4 are the NUM_THREAD registers is inferred from the code: the shader
   311b9e5f computes tgid * 8 + local id with NUM_THREAD 8 x 8. */
#ifndef SHADER_RDNA_COMPUTE_REGS_HPP
#define SHADER_RDNA_COMPUTE_REGS_HPP

#include <stdint.h>

typedef struct xsh_rdna_compute_regs {
    uint32_t threads[3];    /* NUM_THREAD x, y, z */
    uint32_t user_sgprs;    /* RSRC2.USER_SGPR */
    int32_t tgid_sgpr[3];   /* SGPR of workgroup id x, y, z; -1 when not enabled */
    int32_t tg_size_sgpr;   /* SGPR of the thread-group size word; -1 when not enabled */
    uint32_t local_id_vgprs; /* TIDIG_COMP_CNT + 1: v0 = x, v1 = y, v2 = z */
    uint32_t scratch;       /* RSRC2.SCRATCH_EN */
    uint32_t z_flag;        /* w4 bit 20: wave32 */
    uint32_t rsrc1, rsrc2;
    uint32_t wave_size;     /* 32 when z_flag, else 64 (xsh_rdna_options.wave_size) */
    uint32_t lds_bytes;     /* RSRC2.LDS_SIZE * 512 (xsh_rdna_options.lds_bytes) */
} xsh_rdna_compute_regs;

/* 1 when `blob` is a compute register blob of the observed layout (decoded into *out), else 0. */
static inline int xsh_rdna_decode_compute_regs(const void* blob, uint64_t bytes,
                                               xsh_rdna_compute_regs* out) {
    const uint32_t* w = static_cast<const uint32_t*>(blob);
    if (blob == nullptr || out == nullptr || bytes != 28 || w[0] != 0x4005cf00u || w[1] != 0x6c090102u || w[2] != 0)
        return 0;
    const uint32_t r2 = w[6];
    out->threads[0] = w[3] & 0xffffu;
    out->threads[1] = w[3] >> 16;
    out->threads[2] = w[4] & 0xffffu;
    out->z_flag = (w[4] >> 20) & 1u;
    if ((w[4] & ~(0xffffu | (1u << 20))) != 0 || out->threads[0] == 0 || out->threads[1] == 0 ||
        out->threads[2] == 0)
        return 0;
    out->rsrc1 = w[5];
    out->rsrc2 = r2;
    out->scratch = r2 & 1u;
    out->user_sgprs = (r2 >> 1) & 0x1fu;
    int32_t next = static_cast<int32_t>(out->user_sgprs);
    for (int i = 0; i < 3; ++i)
        out->tgid_sgpr[i] = ((r2 >> (7 + i)) & 1u) ? next++ : -1;
    out->tg_size_sgpr = ((r2 >> 10) & 1u) ? next++ : -1;
    out->local_id_vgprs = ((r2 >> 11) & 3u) + 1u;
    out->wave_size = out->z_flag ? 32u : 64u;
    out->lds_bytes = ((r2 >> 15) & 0x1ffu) * 512u;
    return 1;
}

#endif
