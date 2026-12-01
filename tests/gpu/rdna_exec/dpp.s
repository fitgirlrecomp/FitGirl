; DPP16 as the title's graphics programs use it (rdna-exec --float-inputs --nan-any --bytes 16384):
; quad_perm broadcasts / swaps / mixed patterns (manual derivatives), row_mirror and
; row_half_mirror (reductions), FI set, neg / abs on f32 sources, VOPC with DPP (encoded as words:
; llvm-mc-19 has no gfx10 VOPC DPP syntax; the words are the title's v_cmp(x)_gt_f32 form), a DPP
; whose destination is its source, and FI reading lanes outside EXEC.
; a = data[lane], b = data[32 + lane]; result row k at data + 256 + 256 k + 4 lane.
  s_load_dwordx2 s[2:3], s[0:1], 0x0
  s_waitcnt lgkmcnt(0)
  v_lshlrev_b32 v1, 2, v0
  v_and_b32 v1, 0x7c, v1
  global_load_dword v2, v1, s[2:3]
  global_load_dword v3, v1, s[2:3] offset:128
  v_lshlrev_b32 v60, 2, v0
  v_add_nc_u32 v60, 0x100, v60
  s_waitcnt vmcnt(0)
  v_mov_b32_dpp v4, v2 quad_perm:[0,0,0,0] row_mask:0xf bank_mask:0xf fi:1
  v_mov_b32_dpp v5, v2 quad_perm:[1,1,1,1] row_mask:0xf bank_mask:0xf fi:1
  v_mov_b32_dpp v6, v2 quad_perm:[2,2,2,2] row_mask:0xf bank_mask:0xf fi:1
  v_mov_b32_dpp v7, v2 quad_perm:[3,3,3,3] row_mask:0xf bank_mask:0xf fi:1
  v_mov_b32_dpp v8, v2 quad_perm:[1,0,3,2] row_mask:0xf bank_mask:0xf fi:1
  v_mov_b32_dpp v9, v2 quad_perm:[2,3,0,1] row_mask:0xf bank_mask:0xf fi:1
  v_mov_b32_dpp v10, v2 quad_perm:[3,2,1,0] row_mask:0xf bank_mask:0xf fi:1
  v_mov_b32_dpp v11, v2 quad_perm:[0,0,2,2] row_mask:0xf bank_mask:0xf fi:1
  v_mov_b32_dpp v12, v2 quad_perm:[1,2,3,0] row_mask:0xf bank_mask:0xf fi:1
  v_subrev_f32_dpp v13, v3, v3 quad_perm:[0,0,0,0] row_mask:0xf bank_mask:0xf bound_ctrl:1 fi:1
  v_add_f32_dpp v14, |v3|, |v2| quad_perm:[2,3,0,1] row_mask:0xf bank_mask:0xf bound_ctrl:1 fi:1
  v_max_f32_dpp v15, |v3|, |v14| quad_perm:[1,1,1,1] row_mask:0xf bank_mask:0xf bound_ctrl:1 fi:1
  v_or_b32_dpp v16, v2, v2 row_mirror row_mask:0xf bank_mask:0xf fi:1
  v_min_u32_dpp v17, v2, v2 row_half_mirror row_mask:0xf bank_mask:0xf fi:1
  ; v_cmp_gt_f32_dpp vcc_lo, v3, -v14 quad_perm:[2,3,0,1] fi bound_ctrl
  .long 0x7c081cfa, 0xff4c4e03
  v_cndmask_b32_e64 v18, 0, 1, vcc_lo
  v_cndmask_b32_dpp v19, v2, v3, vcc_lo quad_perm:[1,1,1,1] row_mask:0xf bank_mask:0xf fi:1
  ; destination = source = src1: every lane reads its source's value before any write
  v_mov_b32 v20, v2
  v_add_nc_u32_dpp v20, v20, v20 quad_perm:[3,2,1,0] row_mask:0xf bank_mask:0xf fi:1
  ; FI: lanes outside EXEC are read; lanes outside EXEC keep their value
  s_mov_b32 s4, exec_lo
  v_mov_b32 v21, 7
  s_mov_b32 exec_lo, 0x5aa5c33c
  v_mov_b32_dpp v21, v2 quad_perm:[1,0,3,2] row_mask:0xf bank_mask:0xf fi:1
  v_mov_b32_dpp v22, v2 row_mirror row_mask:0xf bank_mask:0xf fi:1
  ; v_cmpx_gt_f32_dpp v3, -v14 quad_perm:[2,3,0,1] (EXEC within the partial EXEC)
  .long 0x7c281cfa, 0xff4c4e03
  v_mov_b32 v23, 11
  s_mov_b32 s5, exec_lo
  s_mov_b32 exec_lo, s4
  v_cndmask_b32_e64 v24, 0, 1, s5
  global_store_dword v60, v4, s[2:3] offset:256
  global_store_dword v60, v5, s[2:3] offset:512
  global_store_dword v60, v6, s[2:3] offset:768
  global_store_dword v60, v7, s[2:3] offset:1024
  global_store_dword v60, v8, s[2:3] offset:1280
  global_store_dword v60, v9, s[2:3] offset:1536
  global_store_dword v60, v10, s[2:3] offset:1792
  v_add_nc_u32 v60, 0x800, v60
  global_store_dword v60, v11, s[2:3]
  global_store_dword v60, v12, s[2:3] offset:256
  global_store_dword v60, v13, s[2:3] offset:512
  global_store_dword v60, v14, s[2:3] offset:768
  global_store_dword v60, v15, s[2:3] offset:1024
  global_store_dword v60, v16, s[2:3] offset:1280
  global_store_dword v60, v17, s[2:3] offset:1536
  global_store_dword v60, v18, s[2:3] offset:1792
  v_add_nc_u32 v60, 0x800, v60
  global_store_dword v60, v19, s[2:3]
  global_store_dword v60, v20, s[2:3] offset:256
  global_store_dword v60, v21, s[2:3] offset:512
  global_store_dword v60, v22, s[2:3] offset:768
  global_store_dword v60, v23, s[2:3] offset:1024
  global_store_dword v60, v24, s[2:3] offset:1280
  s_endpgm
