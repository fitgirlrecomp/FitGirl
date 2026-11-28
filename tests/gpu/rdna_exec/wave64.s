; wave64 (assembled with -mattr=+wavefrontsize64): 64-bit EXEC/VCC, cross-half lanes.
; s[0:1] = buffer address, v0 = lane (0..63).
; out[lane]      = lane < 40 ? lane * 5 : 1000        (v_cmp mask across both halves, saveexec_b64)
; out[64]        = v1 of lane 36 = 180                 (v_readlane_b32 from the upper half)
; out[65]        = v1 of lane 4  = 20
; out[66]        = popcount(EXEC after compare) = 40   (s_bcnt1_i32_b64)
; out[67], [68]  = s_wqm_b64 of 0x0000_0012_0000_0101: low 0x00000f0f, high 0x000000ff
  v_mov_b32 v1, 1000
  v_cmp_gt_u32 vcc, 40, v0
  s_and_saveexec_b64 s[4:5], vcc
  s_bcnt1_i32_b64 s8, exec
  v_mul_u32_u24 v1, v0, 5
  s_mov_b64 exec, s[4:5]
  v_lshlrev_b32 v2, 2, v0
  global_store_dword v2, v1, s[0:1]
  v_readlane_b32 s9, v1, 36
  v_readlane_b32 s10, v1, 4
  s_mov_b32 s12, 0x101
  s_mov_b32 s13, 0x12
  s_wqm_b64 s[12:13], s[12:13]
  v_mov_b32 v3, s9
  v_mov_b32 v4, s10
  v_mov_b32 v5, s8
  v_mov_b32 v6, s12
  v_mov_b32 v7, s13
  v_mov_b32 v8, 0
  s_mov_b64 exec, 1
  global_store_dword v8, v3, s[0:1] offset:256
  global_store_dword v8, v4, s[0:1] offset:260
  global_store_dword v8, v5, s[0:1] offset:264
  global_store_dword v8, v6, s[0:1] offset:268
  global_store_dword v8, v7, s[0:1] offset:272
  s_endpgm
