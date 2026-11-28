; Vertex shader in the title's VS ABI (the shape of 8a1482bab36fec1a): s[0:1] = table address
; (40 bits), s2 = base vertex, s9 = the same table (32 bits); table dword 0: V# of the vertices
; (x, y, z floats, stride 12), dword 8: V# of a 4x4 matrix M (16 floats). pos = M * (x, y, z, 1)
; with x' = m0 x + m4 y + m8 z + m12, ..., w' = m3 x + m7 y + m11 z + m15.
  s_mov_b32 s8, s9
  s_mov_b32 s9, 0
  s_mov_b64 s[12:13], s[0:1]
  s_bfe_u32 s13, s13, 0x80000
  s_load_dwordx4 s[8:11], s[8:9], 0x20
  s_load_dwordx4 s[12:15], s[12:13], 0x0
  v_add_nc_u32 v0, s2, v0
  s_waitcnt lgkmcnt(0)
  buffer_load_dwordx3 v[0:2], v0, s[12:15], 0 idxen
  s_buffer_load_dwordx16 s[8:23], s[8:11], 0x0
  s_waitcnt vmcnt(0) lgkmcnt(0)
  v_mul_f32 v5, s10, v0
  v_mul_f32 v3, s8, v0
  v_mul_f32 v4, s9, v0
  v_mul_f32 v0, s11, v0
  v_fmac_f32 v5, s14, v1
  v_fmac_f32 v3, s12, v1
  v_fmac_f32 v4, s13, v1
  v_fmac_f32 v0, s15, v1
  v_fmac_f32 v5, s18, v2
  v_fmac_f32 v3, s16, v2
  v_fmac_f32 v4, s17, v2
  v_fmac_f32 v0, s19, v2
  v_add_f32 v5, s22, v5
  v_add_f32 v3, s20, v3
  v_add_f32 v4, s21, v4
  v_add_f32 v0, s23, v0
  exp pos0 v3, v4, v5, v0 done
  s_endpgm
