; Textured pixel shader of the fixture. s8 = the 32-bit address of a descriptor table: a constant
; buffer V# at byte 0, an image T# at byte 0x20, a sampler S# at byte 0x40. The color is the
; texture sampled at attribute 0 (x, y) times the four floats at constant buffer offset 0x20.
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
  image_sample v[4:7], v[2:3], s[24:31], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_2D
  s_buffer_load_dwordx4 s[8:11], s[20:23], 0x20
  s_waitcnt vmcnt(0) lgkmcnt(0)
  v_mul_f32 v4, s8, v4
  v_mul_f32 v5, s9, v5
  v_mul_f32 v6, s10, v6
  v_mul_f32 v7, s11, v7
  v_cvt_pkrtz_f16_f32 v4, v4, v5
  v_cvt_pkrtz_f16_f32 v6, v6, v7
  exp mrt0 v4, v4, v6, v6 done compr vm
  s_endpgm
