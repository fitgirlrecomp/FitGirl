; image_sample_l / image_sample_lz on a 3D texture in a compute program (tests/gpu/rdna_exec
; --texture3d point|linear). Run with --compute 8,6,1 --groups 1,1,5: one thread per texel (x, y)
; of slice z = workgroup z. s[0:1] = buffer; T# at 0x100 (3D 8x6x5 RGBA8 UNORM, linear), S# at
; 0x160 (point or linear, clamp to edge), float c at 0x180 (0.5: texel centres; 0.3: between
; texels). Coordinates ((x + c) / 8, (y + c) / 6, (z + c) / 5); explicit LOD 0.
; Record 0x1000 + ((z * 6 + y) * 8 + x) * 32: the sample_l RGBA, then the sample_lz RGBA.
  s_load_dwordx8 s[8:15], s[0:1], 0x100
  s_load_dwordx4 s[16:19], s[0:1], 0x160
  s_load_dword s20, s[0:1], 0x180
  s_waitcnt lgkmcnt(0)
  v_cvt_f32_u32 v3, v0
  v_add_f32 v3, s20, v3
  v_mul_f32 v3, 0x3e000000, v3
  v_cvt_f32_u32 v4, v1
  v_add_f32 v4, s20, v4
  v_mul_f32 v4, 0x3e2aaaab, v4
  v_cvt_f32_u32 v5, s4
  v_add_f32 v5, s20, v5
  v_mul_f32 v5, 0x3e4ccccd, v5
  v_mov_b32 v6, 0
  image_sample_l v[10:13], v[3:6], s[8:15], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_3D
  image_sample_lz v[14:17], v[3:5], s[8:15], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_3D
  v_mad_u32_u24 v20, s4, 6, v1
  v_mad_u32_u24 v20, v20, 8, v0
  v_lshlrev_b32 v20, 5, v20
  v_add_nc_u32 v20, 0x1000, v20
  s_waitcnt vmcnt(0)
  global_store_dwordx4 v20, v[10:13], s[0:1]
  global_store_dwordx4 v20, v[14:17], s[0:1] offset:16
  s_endpgm
