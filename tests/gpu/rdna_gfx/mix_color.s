; Pixel shader using v_fma_mix (VOP3P) for the color packing, the shape of the title's PS
; c4ec50ad3da88a5a: interpolated inputs combined with f32 operands, results written as f16 halves
; (mixlo / mixhi keep the other half), exported compressed.
  s_mov_b64 s[14:15], exec
  s_wqm_b64 exec, exec
  s_mov_b32 m0, s12
  v_interp_p1_f32 v3, v0, attr0.y
  v_interp_p1_f32 v2, v0, attr0.x
  v_interp_p2_f32 v3, v1, attr0.y
  v_interp_p2_f32 v2, v1, attr0.x
  s_mov_b64 exec, s[14:15]
  v_mov_b32 v4, 0.5
  v_fma_mixlo_f16 v5, v2, v4, v4
  v_fma_mixhi_f16 v5, v3, v4, v4
  v_fma_mixlo_f16 v6, -v2, v4, 1.0
  v_fma_mixhi_f16 v6, v3, v3, 0
  exp mrt0 v5, v5, v6, v6 done compr vm
  s_endpgm
