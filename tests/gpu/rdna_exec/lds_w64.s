; wave64 workgroup kernel: LDS, s_barrier, partial waves, thread-group word (tests/gpu/rdna_exec).
; Run with --compute 8,5,2 (80 threads: 2 waves of 64, the second with 16 lanes; assembled with +wavefrontsize64) --groups 2,1,1
; --lds 1024 --tg-size. s[0:1] = buffer, s2 = workgroup x, s5 = thread-group word, v0/v1/v2 = local id.
; LDS: dwords 0..79 values, 96/97 sum/max, bytes 400..479, halves 512..671.
; out[(s2 * 80 + t) * 8 + k], k = 0..7: LDS[j], sum, max, byte j, half j, v1, s5, t
; with t = v0 + 8 v1 + 40 v2 and j = (t + 37) % 80.
  v_mad_u32_u24 v3, v1, 8, v0
  v_mad_u32_u24 v3, v2, 40, v3          ; t
  v_lshlrev_b32 v4, 2, v3
  v_mul_u32_u24 v5, v3, 3
  v_add_nc_u32 v5, 1, v5
  ds_write_b32 v4, v5                   ; LDS[t] = 3t + 1
  v_xor_b32 v7, 0x5a, v3
  v_add_nc_u32 v8, 0x190, v3
  ds_write_b8 v8, v7                    ; byte 400 + t = t ^ 0x5a (four lanes per dword)
  v_lshlrev_b32 v9, 1, v3
  v_add_nc_u32 v9, 0x200, v9
  v_mul_u32_u24 v10, v3, 0x101
  ds_write_b16 v9, v10                  ; half 512 + 2t = t * 257
  v_mov_b32 v12, 0x180
  v_cmp_eq_u32 vcc, 0, v3
  s_and_saveexec_b64 s[6:7], vcc
  v_mov_b32 v11, 0
  ds_write2_b32 v12, v11, v11 offset1:1 ; thread 0: sum = max = 0
  s_mov_b64 exec, s[6:7]
  s_waitcnt lgkmcnt(0)
  s_barrier
  ds_add_u32 v12, v3                    ; sum of t
  v_xor_b32 v13, 0x35, v3
  ds_max_u32 v12, v13 offset:4          ; max of t ^ 0x35
  s_waitcnt lgkmcnt(0)
  s_barrier
  v_add_nc_u32 v14, 37, v3
  v_subrev_nc_u32 v15, 80, v14
  v_cmp_gt_u32 vcc, 80, v14
  v_cndmask_b32 v14, v15, v14, vcc   ; j
  v_lshlrev_b32 v16, 2, v14
  ds_read_b32 v24, v16
  ds_read2_b32 v[25:26], v12 offset1:1
  v_add_nc_u32 v21, 0x190, v14
  ds_read_u8 v27, v21
  v_lshlrev_b32 v22, 1, v14
  v_add_nc_u32 v22, 0x200, v22
  ds_read_u16 v28, v22
  v_mov_b32 v29, v1
  v_mov_b32 v30, s5
  v_mov_b32 v31, v3
  s_waitcnt lgkmcnt(0)
  s_mul_i32 s8, s2, 80
  v_add_nc_u32 v32, s8, v3
  v_lshlrev_b32 v32, 5, v32
  global_store_dwordx4 v32, v[24:27], s[0:1]
  global_store_dwordx4 v32, v[28:31], s[0:1] offset:16
  s_endpgm
