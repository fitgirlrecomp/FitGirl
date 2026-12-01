; Two textures, one chosen at run time. s8 = 32-bit address of a descriptor table:
;   0x000 constant buffer V#      0x040 T# of the second texture
;   0x100 table of T# (32 bytes)  0x200 table of S# (16 bytes)
; Constant buffer: color at 0x20, sampler index at 0x30, image index at 0x34. The second texture's
; sampler is built from constants. Color = image[i] * second * constant color.
  s_mov_b32 s10, s9
  s_mov_b32 s9, 0
  s_mov_b64 s[14:15], exec
  s_wqm_b64 exec, exec
  s_load_dwordx4 s[20:23], s[8:9], 0x0
  s_mov_b32 m0, s10
  s_waitcnt lgkmcnt(0)
  s_buffer_load_dword s32, s[20:23], 0x30
  s_buffer_load_dword s33, s[20:23], 0x34
  s_waitcnt lgkmcnt(0)
  s_lshl_b32 s32, s32, 4
  s_lshl_b32 s33, s33, 5
  s_add_u32 s32, s32, 0x200
  s_add_u32 s33, s33, 0x100
  s_load_dwordx4 s[16:19], s[8:9], s32
  s_load_dwordx8 s[24:31], s[8:9], s33
  s_load_dwordx8 s[40:47], s[8:9], 0x40
  s_mov_b32 s48, 0x92
  s_mov_b32 s49, 0xf00000
  s_mov_b32 s50, 0
  s_mov_b32 s51, 0
  v_interp_p1_f32 v3, v0, attr0.y
  v_interp_p1_f32 v2, v0, attr0.x
  v_interp_p2_f32 v3, v1, attr0.y
  v_interp_p2_f32 v2, v1, attr0.x
  s_mov_b64 exec, s[14:15]
  s_waitcnt lgkmcnt(0)
  image_sample v[4:7], v[2:3], s[24:31], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_2D
  image_sample v[8:11], v[2:3], s[40:47], s[48:51] dmask:0xf dim:SQ_RSRC_IMG_2D
  s_buffer_load_dwordx4 s[8:11], s[20:23], 0x20
  s_waitcnt vmcnt(0) lgkmcnt(0)
  v_mul_f32 v4, v4, v8
  v_mul_f32 v5, v5, v9
  v_mul_f32 v6, v6, v10
  v_mul_f32 v7, v7, v11
  v_mul_f32 v4, s8, v4
  v_mul_f32 v5, s9, v5
  v_mul_f32 v6, s10, v6
  v_mul_f32 v7, s11, v7
  v_cvt_pkrtz_f16_f32 v4, v4, v5
  v_cvt_pkrtz_f16_f32 v6, v6, v7
  exp mrt0 v4, v4, v6, v6 done compr vm
  s_endpgm
