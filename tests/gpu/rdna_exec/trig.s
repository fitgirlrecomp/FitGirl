; sin / cos with the argument in revolutions (rdna-exec --float-inputs --nan-any
; --tolerance-abs: Vulkan's absolute error bound for sin / cos).
  s_load_dwordx2 s[2:3], s[0:1], 0x0
  s_waitcnt lgkmcnt(0)
  v_lshlrev_b32 v1, 2, v0
  global_load_dword v2, v1, s[2:3]
  s_waitcnt vmcnt(0)
  v_sin_f32 v4, v2
  v_cos_f32 v5, v2
  global_store_dword v1, v4, s[2:3] offset:256
  global_store_dword v1, v5, s[2:3] offset:384
  s_endpgm
