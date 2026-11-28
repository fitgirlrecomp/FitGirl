; Vertex shader in the title's vertex ABI (the shape of its VS 66479e9f045dd1aa): s[0:1] = the address of
; a table whose first four dwords are the V# of vertex buffer 0; s2 = base vertex. Position: three
; floats at offset 0 (buffer_load_dwordx3); color: 8_8_8_8_UNORM at offset 12 (typed fetch).
  s_mov_b64 s[8:9], s[0:1]
  s_bfe_u32 s9, s9, 0x80000
  s_load_dwordx4 s[8:11], s[8:9], null
  v_add_nc_u32 v0, s2, v0
  s_waitcnt lgkmcnt(0)
  buffer_load_dwordx3 v[1:3], v0, s[8:11], 0 idxen
  tbuffer_load_format_xyzw v[4:7], v0, s[8:11], 0 format:[BUF_FMT_8_8_8_8_UNORM] idxen offset:12
  v_mov_b32 v8, 1.0
  s_waitcnt vmcnt(0)
  exp pos0 v1, v2, v3, v8 done
  exp param0 v4, v5, v6, v7
  s_endpgm
