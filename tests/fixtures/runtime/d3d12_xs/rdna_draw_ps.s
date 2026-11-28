; Pixel shader in the title's pixel ABI (the shape of its PS c4ec50ad3da88a5a): s8 = the 32-bit address of
; a descriptor table whose first four dwords are the V# of a constant buffer; the color is the
; interpolated attribute 0 times the four floats at constant buffer offset 0x20, packed as f16.
  s_mov_b32 s10, s9
  s_mov_b32 s9, 0
  s_load_dwordx4 s[12:15], s[8:9], null
  s_mov_b32 m0, s10
  s_waitcnt lgkmcnt(0)
  s_buffer_load_dwordx4 s[8:11], s[12:15], 0x20
  v_interp_p1_f32 v2, v0, attr0.x
  v_interp_p1_f32 v3, v0, attr0.y
  v_interp_p1_f32 v4, v0, attr0.z
  v_interp_p1_f32 v0, v0, attr0.w
  v_interp_p2_f32 v2, v1, attr0.x
  v_interp_p2_f32 v3, v1, attr0.y
  v_interp_p2_f32 v4, v1, attr0.z
  v_interp_p2_f32 v0, v1, attr0.w
  s_waitcnt lgkmcnt(0)
  v_fma_mixlo_f16 v5, s8, v2, neg(0) op_sel_hi:[0,0,1]
  v_fma_mixhi_f16 v5, s9, v3, neg(0) op_sel_hi:[0,0,1]
  v_fma_mixlo_f16 v6, s10, v4, neg(0) op_sel_hi:[0,0,1]
  v_fma_mixhi_f16 v6, s11, v0, neg(0) op_sel_hi:[0,0,1]
  exp mrt0 v5, v5, v6, v6 done compr vm
  s_endpgm
