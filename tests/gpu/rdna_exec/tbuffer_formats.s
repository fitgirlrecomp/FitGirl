; Typed buffer loads (MTBUF) of integer / normalized formats at unaligned offsets, V# built from
; literals (the title's vertex fetch shape: tbuffer_load_format_xyzw BUF_FMT_8_8_8_8_UNORM,
; 8_UINT, 8_8_UNORM). s[0:1] = buffer address; the data are the buffer's pseudo-random bytes at
; +1024 (64 records of 16 bytes); every lane loads record (lane) and stores its 21 results at
; +4096 + lane * 128. V#: base, stride 16, 64 records, dst_sel XYZW (0xfac), OOB_SELECT 0.
  s_add_u32 s4, s0, 0x400
  s_addc_u32 s5, s1, 0
  s_and_b32 s5, s5, 0xffff
  s_or_b32 s5, s5, 0x100000
  s_mov_b32 s6, 64
  s_mov_b32 s7, 0xfac
  s_add_u32 s2, s0, 0x1000
  s_addc_u32 s3, s1, 0
  v_mov_b32 v1, v0
  v_lshlrev_b32 v2, 7, v0
  tbuffer_load_format_xyzw v[4:7], v1, s[4:7], 0 format:[BUF_FMT_8_8_8_8_UNORM] idxen
  tbuffer_load_format_xyzw v[8:11], v1, s[4:7], 0 format:[BUF_FMT_8_8_8_8_SNORM] idxen offset:2
  tbuffer_load_format_xyz v[12:14], v1, s[4:7], 0 format:[BUF_FMT_8_8_8_8_UINT] idxen offset:3
  tbuffer_load_format_x v15, v1, s[4:7], 0 format:[BUF_FMT_8_SINT] idxen offset:5
  tbuffer_load_format_xy v[16:17], v1, s[4:7], 0 format:[BUF_FMT_8_8_UNORM] idxen offset:7
  tbuffer_load_format_xyzw v[18:21], v1, s[4:7], 0 format:[BUF_FMT_16_16_UINT] idxen offset:9
  tbuffer_load_format_xy v[22:23], v1, s[4:7], 0 format:[BUF_FMT_8_8_SINT] idxen offset:12
  s_waitcnt vmcnt(0)
  global_store_dword v2, v4, s[2:3] offset:0
  global_store_dword v2, v5, s[2:3] offset:4
  global_store_dword v2, v6, s[2:3] offset:8
  global_store_dword v2, v7, s[2:3] offset:12
  global_store_dword v2, v8, s[2:3] offset:16
  global_store_dword v2, v9, s[2:3] offset:20
  global_store_dword v2, v10, s[2:3] offset:24
  global_store_dword v2, v11, s[2:3] offset:28
  global_store_dword v2, v12, s[2:3] offset:32
  global_store_dword v2, v13, s[2:3] offset:36
  global_store_dword v2, v14, s[2:3] offset:40
  global_store_dword v2, v15, s[2:3] offset:44
  global_store_dword v2, v16, s[2:3] offset:48
  global_store_dword v2, v17, s[2:3] offset:52
  global_store_dword v2, v18, s[2:3] offset:56
  global_store_dword v2, v19, s[2:3] offset:60
  global_store_dword v2, v20, s[2:3] offset:64
  global_store_dword v2, v21, s[2:3] offset:68
  global_store_dword v2, v22, s[2:3] offset:72
  global_store_dword v2, v23, s[2:3] offset:76
  s_endpgm
