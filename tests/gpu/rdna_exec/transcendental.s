; Approximate VALU ops (rdna-exec --float-inputs --nan-any with a declared tolerance): rcp, sqrt,
; exp2, log2, rsq of a = data[lane]; special inputs (0, -0, inf, -inf, NaN, negatives) must give the
; exact AMD results.
  s_load_dwordx2 s[2:3], s[0:1], 0x0
  s_waitcnt lgkmcnt(0)
  v_lshlrev_b32 v1, 2, v0
  global_load_dword v2, v1, s[2:3]
  s_waitcnt vmcnt(0)
  v_rcp_f32 v4, v2
  v_sqrt_f32 v5, v2
  v_exp_f32 v6, v2
  v_log_f32 v7, v2
  v_rsq_f32 v8, v2
  global_store_dword v1, v4, s[2:3] offset:256
  global_store_dword v1, v5, s[2:3] offset:384
  global_store_dword v1, v6, s[2:3] offset:512
  global_store_dword v1, v7, s[2:3] offset:640
  global_store_dword v1, v8, s[2:3] offset:768
  s_endpgm
