; 2D array pixel shader of the fixture (table as rdna_draw_tex_ps.s: V# at 0, T# at 0x20, S# at
; 0x40). The color is the texel of the array T# at attribute 0 (x, y) and the slice in the float
; at constant buffer offset 0x30, sampled with LOD 0. The three addresses are not consecutive
; VGPRs: the instruction uses the NSA encoding.
  s_mov_b32 s10, s9
  s_mov_b32 s9, 0
  s_mov_b64 s[14:15], exec
  s_wqm_b64 exec, exec
  s_load_dwordx4 s[20:23], s[8:9], 0x0
  s_load_dwordx8 s[24:31], s[8:9], 0x20
  s_load_dwordx4 s[16:19], s[8:9], 0x40
  s_mov_b32 m0, s10
  v_interp_p1_f32 v3, v0, attr0.y
  v_interp_p1_f32 v2, v0, attr0.x
  v_interp_p2_f32 v3, v1, attr0.y
  v_interp_p2_f32 v2, v1, attr0.x
  s_mov_b64 exec, s[14:15]
  s_waitcnt lgkmcnt(0)
  s_buffer_load_dword s12, s[20:23], 0x30
  s_waitcnt lgkmcnt(0)
  v_mov_b32 v7, s12
  image_sample_lz v[8:11], [v2, v3, v7], s[24:31], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_2D_ARRAY
  s_waitcnt vmcnt(0)
  v_cvt_pkrtz_f16_f32 v8, v8, v9
  v_cvt_pkrtz_f16_f32 v10, v10, v11
  exp mrt0 v8, v8, v10, v10 done compr vm
  s_endpgm
