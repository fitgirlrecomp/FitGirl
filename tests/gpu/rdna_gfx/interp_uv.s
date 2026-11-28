; Pixel shader: interpolates PARAM0.xy (v_interp_p1/p2 on the center barycentrics v0 = I,
; v1 = J, M0 = primitive mask from s9 in the title's PS ABI) and exports (u, v, 0, 1) to MRT0.
  s_mov_b32 m0, 0
  v_interp_p1_f32 v2, v0, attr0.x
  v_interp_p1_f32 v3, v0, attr0.y
  v_interp_p2_f32 v2, v1, attr0.x
  v_interp_p2_f32 v3, v1, attr0.y
  v_mov_b32 v4, 0
  v_mov_b32 v5, 1.0
  exp mrt0 v2, v3, v4, v5 done vm
  s_endpgm
