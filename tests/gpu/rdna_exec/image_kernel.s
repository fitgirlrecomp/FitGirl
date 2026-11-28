; Image kernel in the title's compute ABI (decoded from its pipeline metadata, see main.cpp):
; s4 = 32-bit address of a table of two T# (input image, output image), s5/s6 = workgroup id,
; v0/v1 = local id in an 8x8 group, wave64. Each thread stores the input texel's red channel to
; all four channels of the output texel: out(x, y) = (R, R, R, R) of in(x, y).
  s_mov_b32 s8, s4
  s_mov_b32 s9, 0
  s_load_dwordx16 s[8:23], s[8:9], 0x0
  v_lshl_add_u32 v2, s5, 3, v0
  v_lshl_add_u32 v3, s6, 3, v1
  s_waitcnt lgkmcnt(0)
  image_load v4, v[2:3], s[8:15] dmask:0x1 dim:SQ_RSRC_IMG_2D unorm
  s_waitcnt vmcnt(0)
  v_mov_b32 v5, v4
  v_mov_b32 v6, v4
  v_mov_b32 v7, v4
  image_store v[4:7], v[2:3], s[16:23] dmask:0xf dim:SQ_RSRC_IMG_2D unorm
  s_endpgm
