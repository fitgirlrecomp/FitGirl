; Exact VALU ops (rdna-exec --float-inputs --nan-any): a = data[lane], b = data[32 + lane]; results
; at data + 256 + 128 k + 4 lane. fmamk / fmaak (literal K), max3 / min3 / med3, bfi, ubyte
; conversions, SDWA operand and destination selection, negated / ordered compares, fract, 64-bit
; shift, scalar bit reverse.
  s_load_dwordx2 s[2:3], s[0:1], 0x0
  s_waitcnt lgkmcnt(0)
  v_lshlrev_b32 v1, 2, v0
  global_load_dword v2, v1, s[2:3]
  global_load_dword v3, v1, s[2:3] offset:128
  s_waitcnt vmcnt(0)
  v_fmamk_f32 v4, v2, 0x3fc00000, v3
  v_fmaak_f32 v5, v2, v3, 0xc0200000
  v_max3_f32 v6, v2, v3, 0.5
  v_min3_f32 v7, v2, v3, -1.0
  v_med3_f32 v8, v2, v3, 1.0
  v_bfi_b32 v9, v2, v3, 0x5a5a5a5a
  v_cvt_f32_ubyte1 v10, v3
  v_cvt_f32_u32_sdwa v11, v3 dst_sel:DWORD dst_unused:UNUSED_PAD src0_sel:BYTE_2
  v_cvt_f32_i32_sdwa v12, sext(v3) dst_sel:DWORD dst_unused:UNUSED_PAD src0_sel:WORD_1
  v_mov_b32 v13, v2
  v_and_b32_sdwa v13, v2, v3 dst_sel:BYTE_1 dst_unused:UNUSED_PRESERVE src0_sel:BYTE_0 src1_sel:BYTE_3
  v_add_nc_u32_sdwa v14, v2, v3 dst_sel:WORD_1 dst_unused:UNUSED_SEXT src0_sel:BYTE_0 src1_sel:WORD_0
  v_cmp_nge_f32 vcc_lo, v2, v3
  v_cndmask_b32_e64 v15, 0, 1, vcc_lo
  v_cmp_nlg_f32 vcc_lo, v2, v3
  v_cndmask_b32_e64 v16, 0, 1, vcc_lo
  v_cmp_u_f32 vcc_lo, v2, v3
  v_cndmask_b32_e64 v17, 0, 1, vcc_lo
  v_cmp_o_f32 vcc_lo, v2, v3
  v_cndmask_b32_e64 v18, 0, 1, vcc_lo
  v_cmp_neq_f32_e64 s4, v2, v3
  v_cndmask_b32_e64 v19, 0, 1, s4
  v_fract_f32 v20, v2
  v_add_f32_sdwa v21, -v2, |v3| dst_sel:DWORD dst_unused:UNUSED_PAD src0_sel:DWORD src1_sel:DWORD
  v_lshrrev_b64 v[22:23], v3, v[2:3]
  v_lshrrev_b64 v[26:27], v3, -5
  v_lshrrev_b64 v[28:29], v3, 0xfedcba98
  v_cmpx_ngt_f32 v2, v3
  v_mov_b32 v24, 7
  s_mov_b32 exec_lo, -1
  v_add_nc_u32 v25, 0x800, v1
  v_readfirstlane_b32 s6, v3
  s_brev_b32 s7, s6
  s_brev_b32 s8, 0x12345678
  v_mov_b32 v30, s7
  v_mov_b32 v31, s8
  global_store_dword v1, v4, s[2:3] offset:256
  global_store_dword v1, v5, s[2:3] offset:384
  global_store_dword v1, v6, s[2:3] offset:512
  global_store_dword v1, v7, s[2:3] offset:640
  global_store_dword v1, v8, s[2:3] offset:768
  global_store_dword v1, v9, s[2:3] offset:896
  global_store_dword v1, v10, s[2:3] offset:1024
  global_store_dword v1, v11, s[2:3] offset:1152
  global_store_dword v1, v12, s[2:3] offset:1280
  global_store_dword v1, v13, s[2:3] offset:1408
  global_store_dword v1, v14, s[2:3] offset:1536
  global_store_dword v1, v15, s[2:3] offset:1664
  global_store_dword v1, v16, s[2:3] offset:1792
  global_store_dword v1, v17, s[2:3] offset:1920
  global_store_dword v25, v18, s[2:3] offset:0
  global_store_dword v25, v19, s[2:3] offset:128
  global_store_dword v25, v20, s[2:3] offset:256
  global_store_dword v25, v21, s[2:3] offset:384
  global_store_dword v25, v22, s[2:3] offset:512
  global_store_dword v25, v23, s[2:3] offset:640
  global_store_dword v25, v24, s[2:3] offset:768
  global_store_dword v25, v26, s[2:3] offset:896
  global_store_dword v25, v27, s[2:3] offset:1024
  global_store_dword v25, v28, s[2:3] offset:1152
  global_store_dword v25, v29, s[2:3] offset:1280
  global_store_dword v25, v30, s[2:3] offset:1408
  global_store_dword v25, v31, s[2:3] offset:1536
  s_endpgm
