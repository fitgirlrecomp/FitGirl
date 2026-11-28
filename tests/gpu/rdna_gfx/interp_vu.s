; Negative control for interp_uv.s: the two interpolated components swapped (v, u, 0, 1).
  s_mov_b32 m0, 0
  v_interp_p1_f32 v2, v0, attr0.x
  v_interp_p1_f32 v3, v0, attr0.y
  v_interp_p2_f32 v2, v1, attr0.x
  v_interp_p2_f32 v3, v1, attr0.y
  v_mov_b32 v4, 0
  v_mov_b32 v5, 1.0
  exp mrt0 v3, v2, v4, v5 done vm
  s_endpgm
