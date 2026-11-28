; Pixel shader in the title's sampling PS ABI (the shape of its PS 2019f2ef2d6da607): EXEC saved,
; WQM for the interpolation, T# loaded from the table at s8, S# from the table at s11 indexed by
; s9 * 16, image_sample with the exact EXEC, result exported as f16 pairs.
  s_mov_b64 s[14:15], exec
  s_wqm_b64 exec, exec
  s_mov_b32 s10, s11
  s_mov_b32 s11, 0
  s_lshl_b32 s9, s9, 4
  s_load_dwordx4 s[16:19], s[10:11], s9
  s_mov_b32 s9, 0
  s_load_dwordx8 s[24:31], s[8:9], 0x0
  s_mov_b32 m0, s12
  v_interp_p1_f32 v3, v0, attr0.y
  v_interp_p1_f32 v2, v0, attr0.x
  v_interp_p2_f32 v3, v1, attr0.y
  v_interp_p2_f32 v2, v1, attr0.x
  s_mov_b64 exec, s[14:15]
  s_waitcnt lgkmcnt(0)
  image_sample v[0:3], v[2:3], s[24:31], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_2D
  s_waitcnt vmcnt(0)
  v_cvt_pkrtz_f16_f32 v2, v2, v3
  v_cvt_pkrtz_f16_f32 v0, v0, v1
  exp mrt0 v0, v0, v2, v2 done compr vm
  s_endpgm
