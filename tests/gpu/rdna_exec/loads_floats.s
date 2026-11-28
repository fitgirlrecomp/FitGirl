; Scalar and global loads, floats with VOP3 modifiers, cndmask (tests/gpu/rdna_exec, test_rdna_interp).
; s[0:1] = buffer address; dword 0-1 of the buffer: address of the data (buffer + 256).
  s_load_dwordx2 s[2:3], s[0:1], 0x0
  s_waitcnt lgkmcnt(0)
  v_lshlrev_b32 v1, 2, v0
  global_load_dword v2, v1, s[2:3]
  s_waitcnt vmcnt(0)
  v_cvt_f32_u32 v3, v2
  v_mul_f32 v3, 0.5, v3
  v_add_f32_e64 v4, -v3, |v3| clamp
  v_cmp_lt_f32 vcc_lo, 4.0, v3
  v_cndmask_b32 v5, 0, v3, vcc_lo
  v_cvt_u32_f32 v5, v5
  v_add_nc_u32 v1, 0x80, v1
  global_store_dword v1, v5, s[2:3]
  global_store_dword v1, v4, s[2:3] offset:128
  s_endpgm
