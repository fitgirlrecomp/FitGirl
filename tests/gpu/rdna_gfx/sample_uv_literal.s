; Pixel shader like sample_uv.s, but the sampler descriptor is built from literals in the code (the
; shape of the title's PS 07f5b2af54903c40): S# = {ClampLastTexel x3, LOD 0..15, point filters}.
  s_mov_b64 s[14:15], exec
  s_wqm_b64 exec, exec
  s_mov_b32 s16, 0x92
  s_mov_b32 s17, 0xf00000
  s_mov_b32 s18, 0
  s_mov_b32 s19, 0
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
