; 16_16_16_16_FLOAT image_load / image_store on linear 2D images (tests/gpu/rdna_exec --image-f16
; --float-inputs): the format of the title's 33^3 color-grading LUT (R16G16B16A16_FLOAT, written by
; compute 311b9e5f). One wave of 32 lanes, lane l at texel (l % 8, l / 8) of 8x4 images.
; s[0:1] = buffer; T# at 0x100: A (input), 0x120: B (output). Expected (closed form in the harness):
;   record 0x1000 + 16 l: A(l) as four floats (f16 -> f32, exact)
;   B(l) = f16(A(l) * x[l]) per channel, x[l] = float input dword 64 + l (round to nearest even)
  s_load_dwordx8 s[8:15], s[0:1], 0x100
  s_load_dwordx8 s[16:23], s[0:1], 0x120
  v_and_b32 v1, 7, v0
  v_lshrrev_b32 v2, 3, v0
  v_lshlrev_b32 v3, 2, v0
  s_waitcnt lgkmcnt(0)
  image_load v[4:7], v[1:2], s[8:15] dmask:0xf dim:SQ_RSRC_IMG_2D
  v_lshlrev_b32 v12, 4, v0
  v_add_nc_u32 v12, 0x1000, v12
  global_load_dword v13, v3, s[0:1] offset:256
  s_waitcnt vmcnt(0)
  global_store_dwordx4 v12, v[4:7], s[0:1]
  v_mul_f32 v8, v4, v13
  v_mul_f32 v9, v5, v13
  v_mul_f32 v10, v6, v13
  v_mul_f32 v11, v7, v13
  image_store v[8:11], v[1:2], s[16:23] dmask:0xf dim:SQ_RSRC_IMG_2D
  s_endpgm
