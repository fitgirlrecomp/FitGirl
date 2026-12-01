; wave32 kernel in the title's compute ABI for the d3d12_xs ISA Dispatch test (RAI-14,
; tests/gpu/rdna_exec/dispatch_test.c): run through console slot 67 + Dispatch, compared with the
; CPU interpreter (dispatch_oracle.cpp) and a closed form.
; Registers (blob a: 6 user SGPRs, TGID_X_EN, TG_SIZE_EN, TIDIG_COMP_CNT 2): s5 = 32-bit table
; pointer (the descriptor-table root argument), s6 = workgroup x, s7 = thread-group word,
; v0/v1/v2 = local id. Workgroups of 8x5x2 = 80 threads (3 waves, the last with 16 lanes),
; LDS 1024 bytes.
; Table (metadata records): +0x00 UAV V# out, +0x20 SRV V# in, +0x40 UAV T# (linear 2D R32_UINT,
; 80 x groups texels).
; With t = v0 + 8 v1 + 40 v2, g = 80 s6 + t, j = (t + 37) % 80:
;   LDS[t] = 3t + 1 + in[g]; sum = sum of t; max = max of t ^ 0x35; byte 400 + t = t ^ 0x5a;
;   half 512 + 2t = 257 t
;   out[8g + k], k = 0..7: LDS[j], sum, max, byte j, half j, in[g], s7, t
;   image(t, s6) = in[g] ^ (t << 8)
  s_mov_b32 s10, s5
  s_mov_b32 s11, 0
  s_load_dwordx4 s[12:15], s[10:11], 0x0
  s_load_dwordx4 s[16:19], s[10:11], 0x20
  s_load_dwordx8 s[20:27], s[10:11], 0x40
  v_mad_u32_u24 v3, v1, 8, v0
  v_mad_u32_u24 v3, v2, 40, v3          ; t
  s_waitcnt lgkmcnt(0)
  s_mul_i32 s8, s6, 80
  v_add_nc_u32 v32, s8, v3              ; g
  v_lshlrev_b32 v33, 2, v32
  buffer_load_dword v34, v33, s[16:19], 0 offen ; in[g]
  s_waitcnt vmcnt(0)
  v_lshlrev_b32 v4, 2, v3
  v_mul_u32_u24 v5, v3, 3
  v_add_nc_u32 v5, 1, v5
  v_add_nc_u32 v5, v5, v34
  ds_write_b32 v4, v5                   ; LDS[t] = 3t + 1 + in[g]
  v_xor_b32 v7, 0x5a, v3
  v_add_nc_u32 v8, 0x190, v3
  ds_write_b8 v8, v7                    ; byte 400 + t = t ^ 0x5a (four lanes per dword)
  v_lshlrev_b32 v9, 1, v3
  v_add_nc_u32 v9, 0x200, v9
  v_mul_u32_u24 v10, v3, 0x101
  ds_write_b16 v9, v10                  ; half 512 + 2t = t * 257
  v_mov_b32 v12, 0x180
  v_cmp_eq_u32 vcc_lo, 0, v3
  s_and_saveexec_b32 s9, vcc_lo
  v_mov_b32 v11, 0
  ds_write2_b32 v12, v11, v11 offset1:1 ; thread 0: sum = max = 0
  s_mov_b32 exec_lo, s9
  s_waitcnt lgkmcnt(0)
  s_barrier
  ds_add_u32 v12, v3                    ; sum of t
  v_xor_b32 v13, 0x35, v3
  ds_max_u32 v12, v13 offset:4          ; max of t ^ 0x35
  s_waitcnt lgkmcnt(0)
  s_barrier
  v_add_nc_u32 v14, 37, v3
  v_subrev_nc_u32 v15, 80, v14
  v_cmp_gt_u32 vcc_lo, 80, v14
  v_cndmask_b32 v14, v15, v14, vcc_lo   ; j
  v_lshlrev_b32 v16, 2, v14
  ds_read_b32 v24, v16
  ds_read2_b32 v[25:26], v12 offset1:1
  v_add_nc_u32 v21, 0x190, v14
  ds_read_u8 v27, v21
  v_lshlrev_b32 v22, 1, v14
  v_add_nc_u32 v22, 0x200, v22
  ds_read_u16 v28, v22
  v_mov_b32 v29, v34
  v_mov_b32 v30, s7
  v_mov_b32 v31, v3
  s_waitcnt lgkmcnt(0)
  v_lshlrev_b32 v35, 5, v32
  buffer_store_dwordx4 v[24:27], v35, s[12:15], 0 offen
  buffer_store_dwordx4 v[28:31], v35, s[12:15], 0 offen offset:16
  v_lshlrev_b32 v36, 8, v3
  v_xor_b32 v36, v36, v34
  v_mov_b32 v37, v3
  v_mov_b32 v38, s6
  image_store v36, v[37:38], s[20:27] dmask:0x1 dim:SQ_RSRC_IMG_2D
  s_endpgm
