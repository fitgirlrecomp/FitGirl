; wave64 variant (assembled with +wavefrontsize64) of alu_batch1.s: 64-bit EXEC / VCC, a writelane
; into the upper half, s_andn2_wrexec_b64.
; Batch-1 instructions of the title compute census (rdna-exec --float-inputs --nan-any --bytes 16384):
; a = data[lane], b = data[32 + lane]; result row k at data + 256 + 256 k + 4 lane (wave64: 64
; lanes per row). VALU: mul_hi, mad_u32_u16 (op_sel), add_lshl, or3 / xor3, med3 / max3 / min3
; (i32, u32), trunc / ceil / floor / rndne, ffbl / ffbh, cvt_f32_f16 (abs / neg),
; mul_legacy, mbcnt, cmp_class (f32, f16, cmpx), writelane, swap, lshlrev_b64. Scalar (one
; value per lane of rows 36 and 37, placed with v_writelane): mul_hi, lshlN_add (SCC), nor /
; nand / xnor (32, 64), 64-bit shifts, bfm_b64, pack, ff1, absdiff, bitcmp, bitset, SOPK
; mulk / addk / cmpk, andn2_wrexec.
  s_load_dwordx2 s[2:3], s[0:1], 0x0
  s_waitcnt lgkmcnt(0)
  s_load_dwordx8 s[8:15], s[2:3], 0x0
  s_load_dwordx8 s[24:31], s[2:3], 0x80
  v_lshlrev_b32 v1, 2, v0
  v_and_b32 v1, 0x7c, v1
  global_load_dword v2, v1, s[2:3]
  global_load_dword v3, v1, s[2:3] offset:128
  v_lshlrev_b32 v60, 2, v0
  v_add_nc_u32 v60, 0x100, v60
  s_waitcnt vmcnt(0) lgkmcnt(0)
  v_mul_hi_u32 v4, v2, v3
  v_mul_hi_i32 v5, v2, v3
  v_mad_u32_u16 v6, v2, v3, v2
  v_mad_u32_u16 v7, v2, v3, v0 op_sel:[1,1,0,0]
  v_add_lshl_u32 v8, v2, v3, v0
  v_or3_b32 v9, v2, v3, 0xf0f
  v_xor3_b32 v10, v2, v3, 0x12345678
  v_mul_u32_u24 v11, v0, 0x9e3779
  v_med3_i32 v12, v2, v3, v11
  v_med3_u32 v13, v2, v3, v11
  v_max3_i32 v14, v2, v3, v11
  v_max3_u32 v15, v2, v3, v11
  v_min3_i32 v16, v2, v3, v11
  v_min3_u32 v17, v2, v3, v11
  v_trunc_f32 v18, v2
  v_ceil_f32 v19, v2
  v_floor_f32 v20, v2
  v_rndne_f32 v21, v2
  v_subrev_nc_u32 v22, 16, v0
  v_ffbl_b32 v23, v3
  v_ffbh_u32 v24, v22
  v_ffbh_i32 v25, v22
  v_cvt_f32_f16 v26, v2
  v_cvt_f32_f16_e64 v27, -|v3|
  v_mul_legacy_f32 v28, v2, v3
  s_mov_b32 s4, 0xa5a5f0f1
  v_mbcnt_lo_u32_b32 v29, s4, 0
  v_mbcnt_hi_u32_b32 v29, -1, v29
  v_and_b32 v30, 0x3ff, v3
  v_cmp_class_f32 vcc, v2, v30
  v_cndmask_b32_e64 v31, 0, 1, vcc
  v_cmp_class_f16 vcc, v3, v30
  v_cndmask_b32_e64 v32, 0, 1, vcc
  s_mov_b64 s[6:7], exec
  v_mov_b32 v33, 7
  v_cmpx_class_f32 v2, 0x3c
  v_mov_b32 v33, 9
  s_mov_b64 exec, s[6:7]
  v_mov_b32 v34, v0
  v_writelane_b32 v34, s13, 5
  v_writelane_b32 v34, s26, 31
  v_writelane_b32 v34, s14, 45
  v_mov_b32 v35, v2
  v_mov_b32 v36, v3
  v_swap_b32 v35, v36
  v_mov_b32 v38, v2
  v_mov_b32 v39, v3
  v_lshlrev_b64 v[38:39], v0, v[38:39]
  global_store_dword v60, v4, s[2:3] offset:256
  global_store_dword v60, v5, s[2:3] offset:512
  global_store_dword v60, v6, s[2:3] offset:768
  global_store_dword v60, v7, s[2:3] offset:1024
  global_store_dword v60, v8, s[2:3] offset:1280
  global_store_dword v60, v9, s[2:3] offset:1536
  global_store_dword v60, v10, s[2:3] offset:1792
  v_add_nc_u32 v60, 0x800, v60
  global_store_dword v60, v12, s[2:3]
  global_store_dword v60, v13, s[2:3] offset:256
  global_store_dword v60, v14, s[2:3] offset:512
  global_store_dword v60, v15, s[2:3] offset:768
  global_store_dword v60, v16, s[2:3] offset:1024
  global_store_dword v60, v17, s[2:3] offset:1280
  global_store_dword v60, v18, s[2:3] offset:1536
  global_store_dword v60, v19, s[2:3] offset:1792
  v_add_nc_u32 v60, 0x800, v60
  global_store_dword v60, v20, s[2:3]
  global_store_dword v60, v21, s[2:3] offset:256
  global_store_dword v60, v23, s[2:3] offset:512
  global_store_dword v60, v24, s[2:3] offset:768
  global_store_dword v60, v25, s[2:3] offset:1024
  global_store_dword v60, v26, s[2:3] offset:1280
  global_store_dword v60, v27, s[2:3] offset:1536
  global_store_dword v60, v28, s[2:3] offset:1792
  v_add_nc_u32 v60, 0x800, v60
  global_store_dword v60, v29, s[2:3]
  global_store_dword v60, v31, s[2:3] offset:256
  global_store_dword v60, v32, s[2:3] offset:512
  global_store_dword v60, v33, s[2:3] offset:768
  global_store_dword v60, v34, s[2:3] offset:1024
  global_store_dword v60, v35, s[2:3] offset:1280
  global_store_dword v60, v36, s[2:3] offset:1536
  global_store_dword v60, v38, s[2:3] offset:1792
  v_add_nc_u32 v60, 0x800, v60
  global_store_dword v60, v39, s[2:3]
  ; scalar
  s_mul_hi_u32 s40, s14, s26
  s_mul_hi_i32 s41, s14, s26
  s_lshl2_add_u32 s42, s14, s26
  s_cselect_b32 s43, 1, 0
  s_lshl4_add_u32 s44, s13, 1
  s_cselect_b32 s45, 1, 0
  s_nor_b32 s46, s13, s26
  s_cselect_b32 s47, 1, 0
  s_nand_b32 s48, s13, s14
  s_xnor_b32 s49, s13, s26
  s_nor_b64 s[50:51], s[12:13], s[26:27]
  s_lshl_b64 s[52:53], s[12:13], 7
  s_lshr_b64 s[54:55], s[26:27], 33
  s_ashr_i64 s[56:57], s[26:27], 40
  s_bfm_b64 s[58:59], 40, 12
  s_pack_ll_b32_b16 s60, s13, s26
  s_pack_lh_b32_b16 s61, s13, s26
  s_pack_hh_b32_b16 s62, s13, s26
  s_ff1_i32_b32 s63, s26
  s_ff1_i32_b64 s64, s[58:59]
  s_ff1_i32_b32 s65, 0
  s_absdiff_i32 s66, s14, s26
  s_absdiff_i32 s67, 5, 9
  s_bitcmp1_b32 s13, 23
  s_cselect_b32 s68, 1, 0
  s_bitcmp0_b32 s13, 23
  s_cselect_b32 s69, 1, 0
  s_mov_b32 s70, s26
  s_bitset1_b32 s70, 3
  s_bitset0_b32 s70, 30
  s_movk_i32 s71, 0x1234
  s_mulk_i32 s71, 0xfff0
  s_addk_i32 s71, 0x7fff
  s_cselect_b32 s72, 1, 0
  s_cmpk_lg_i32 s71, 0x7fff
  s_cselect_b32 s73, 1, 0
  s_cmpk_gt_u32 s71, 0xfff0
  s_cselect_b32 s74, 1, 0
  s_cmpk_lt_i32 s71, 0x10
  s_cselect_b32 s75, 1, 0
  s_mov_b64 s[82:83], exec
  s_mov_b32 exec_lo, 0xffff
  s_mov_b32 exec_hi, 0xf0
  s_mov_b32 s84, 0xffff0f0f
  s_mov_b32 s85, 0x0ff00ff0
  s_andn2_wrexec_b64 s[76:77], s[84:85]
  s_cselect_b32 s79, 1, 0
  s_mov_b64 s[80:81], exec
  s_mov_b64 exec, s[82:83]
  v_mov_b32 v40, 0
  v_mov_b32 v41, 0
  v_writelane_b32 v40, s40, 0
  v_writelane_b32 v40, s41, 1
  v_writelane_b32 v40, s42, 2
  v_writelane_b32 v40, s43, 3
  v_writelane_b32 v40, s44, 4
  v_writelane_b32 v40, s45, 5
  v_writelane_b32 v40, s46, 6
  v_writelane_b32 v40, s47, 7
  v_writelane_b32 v40, s48, 8
  v_writelane_b32 v40, s49, 9
  v_writelane_b32 v40, s50, 10
  v_writelane_b32 v40, s51, 11
  v_writelane_b32 v40, s52, 12
  v_writelane_b32 v40, s53, 13
  v_writelane_b32 v40, s54, 14
  v_writelane_b32 v40, s55, 15
  v_writelane_b32 v40, s56, 16
  v_writelane_b32 v40, s57, 17
  v_writelane_b32 v40, s58, 18
  v_writelane_b32 v40, s59, 19
  v_writelane_b32 v40, s60, 20
  v_writelane_b32 v40, s61, 21
  v_writelane_b32 v40, s62, 22
  v_writelane_b32 v40, s63, 23
  v_writelane_b32 v40, s64, 24
  v_writelane_b32 v40, s65, 25
  v_writelane_b32 v40, s66, 26
  v_writelane_b32 v40, s67, 27
  v_writelane_b32 v40, s68, 28
  v_writelane_b32 v40, s69, 29
  v_writelane_b32 v40, s70, 30
  v_writelane_b32 v40, s71, 31
  v_writelane_b32 v41, s72, 0
  v_writelane_b32 v41, s73, 1
  v_writelane_b32 v41, s74, 2
  v_writelane_b32 v41, s75, 3
  v_writelane_b32 v41, s76, 4
  v_writelane_b32 v41, s79, 5
  v_writelane_b32 v41, s80, 6
  v_writelane_b32 v41, s77, 7
  v_writelane_b32 v41, s81, 40
  global_store_dword v60, v40, s[2:3] offset:256
  global_store_dword v60, v41, s[2:3] offset:512
  s_endpgm
