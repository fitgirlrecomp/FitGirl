; 3D and 2D array image_load / image_store on linear images (tests/gpu/rdna_exec --images3d).
; Run with --compute 8,6,1 --groups 1,1,5: one thread per texel (x, y) of slice z = workgroup z.
; s[0:1] = buffer; T# at 0x100: A, 3D 8x6x5 RGBA8 UNORM (input); 0x120: B, 3D 8x6x5 (output);
; 0x140: C, 2D array 8x6, 5 layers (output). Expected (closed form in the harness):
;   B(x, y, 4 - z) = A(x, y, z)
;   C(x, y, z)     = A(x, y, z + 3), all channels 0 when z + 3 >= 5 (load past the depth)
;   a store to layer z + 5 of C (past its layers) is dropped
;   record 0x1000 + ((z * 6 + y) * 8 + x) * 8: A(x, y, z).r, .b as floats (dmask 0x5)
  s_load_dwordx8 s[8:15], s[0:1], 0x100
  s_load_dwordx8 s[16:23], s[0:1], 0x120
  s_load_dwordx8 s[24:31], s[0:1], 0x140
  s_waitcnt lgkmcnt(0)
  v_mov_b32 v2, s4
  image_load v[3:6], v[0:2], s[8:15] dmask:0xf dim:SQ_RSRC_IMG_3D unorm
  v_mov_b32 v8, v0
  v_mov_b32 v9, v1
  v_sub_nc_u32 v10, 4, v2
  s_waitcnt vmcnt(0)
  image_store v[3:6], v[8:10], s[16:23] dmask:0xf dim:SQ_RSRC_IMG_3D unorm
  v_mov_b32 v12, v0
  v_mov_b32 v13, v1
  v_add_nc_u32 v14, 3, v2
  image_load v[15:18], v[12:14], s[8:15] dmask:0xf dim:SQ_RSRC_IMG_3D unorm
  v_mov_b32 v19, v0
  v_mov_b32 v20, v1
  v_mov_b32 v21, v2
  s_waitcnt vmcnt(0)
  image_store v[15:18], v[19:21], s[24:31] dmask:0xf dim:SQ_RSRC_IMG_2D_ARRAY unorm
  v_mov_b32 v22, v0
  v_mov_b32 v23, v1
  v_add_nc_u32 v24, 5, v2
  image_store v[3:6], v[22:24], s[24:31] dmask:0xf dim:SQ_RSRC_IMG_2D_ARRAY unorm
  image_load v[25:26], v[0:2], s[8:15] dmask:0x5 dim:SQ_RSRC_IMG_3D unorm
  v_mad_u32_u24 v27, s4, 6, v1
  v_mad_u32_u24 v27, v27, 8, v0
  v_lshlrev_b32 v27, 3, v27
  v_add_nc_u32 v27, 0x1000, v27
  s_waitcnt vmcnt(0)
  global_store_dwordx2 v27, v[25:26], s[0:1]
  s_endpgm
