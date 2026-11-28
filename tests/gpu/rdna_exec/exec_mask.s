; EXEC masking, lane compare, scalar loop, global stores (tests/gpu/rdna_exec, test_rdna_interp).
; s[0:1] = buffer address, v0 = lane. out[lane] = lane < 16 ? lane * 3 + 7 : 100; out[32] = 1 + ... + 10.
  v_mov_b32 v1, 100
  v_cmp_gt_u32 vcc_lo, 16, v0
  s_and_saveexec_b32 s4, vcc_lo
  v_mul_u32_u24 v1, v0, 3
  v_add_nc_u32 v1, 7, v1
  s_mov_b32 exec_lo, s4
  v_lshlrev_b32 v2, 2, v0
  global_store_dword v2, v1, s[0:1]
  s_mov_b32 s5, 0
  s_mov_b32 s6, 1
loop:
  s_add_u32 s5, s5, s6
  s_add_u32 s6, s6, 1
  s_cmp_le_u32 s6, 10
  s_cbranch_scc1 loop
  v_mov_b32 v3, s5
  v_mov_b32 v4, 0
  s_mov_b32 exec_lo, 1
  global_store_dword v4, v3, s[0:1] offset:128
  s_endpgm
