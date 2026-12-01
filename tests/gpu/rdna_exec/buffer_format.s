; buffer_load_format_* / buffer_store_format_* with the element format from the V# (dword 3 bits
; 18:12) (rdna-exec --bytes 16384 --nan-any). s[0:1] = buffer; input elements at buffer + 0x400
; (stride 16, 24 records: lanes 24..31 are out of range, OOB_SELECT 1 = index only), index =
; lane. Load results: row k (4 dwords per lane) at buffer + 0x1000 + 512 k + 16 lane:
;   k 0 8_8_8_8_UNORM, 1 16_16_SNORM, 2 16_16_16_16_FLOAT, 3 32_32_UINT (xyz: the Z default),
;   4 8_SINT, 5 32_32_32_FLOAT, 6 format id 0 (unknown: zeros), 7 8_8_8_8_UNORM with dst_sel WZYX,
;   8 16_UNORM through load_format_x.
; Stores (stride 16 at buffer + 0x2400, 32 records): 32_32_32_32_FLOAT xyzw of row 2, then
; 8_8_8_8_UNORM xyzw of row 0 at + 0x2800, 16_16_FLOAT xy at + 0x2c00, and store_format_x of a
; 4-channel UNORM format at + 0x3000 (only X is written).
  s_add_u32 s4, s0, 0x400
  s_addc_u32 s5, s1, 0
  s_or_b32 s5, s5, 0x100000          ; stride 16
  s_mov_b32 s6, 24                    ; records
  v_lshlrev_b32 v40, 4, v0            ; 16 * lane
  v_mov_b32 v41, v0                   ; index = lane
  ; V# dword 3: dst_sel XYZW (4 5 6 7) | FORMAT << 12 | OOB_SELECT 1 << 28
  s_mov_b32 s7, 0x10038fac            ; 56 8_8_8_8_UNORM
  buffer_load_format_xyzw v[0:3], v41, s[4:7], 0 idxen
  s_mov_b32 s7, 0x10018fac            ; 24 16_16_SNORM
  buffer_load_format_xyzw v[4:7], v41, s[4:7], 0 idxen
  s_mov_b32 s7, 0x10047fac            ; 71 16_16_16_16_FLOAT
  buffer_load_format_xyzw v[8:11], v41, s[4:7], 0 idxen
  s_mov_b32 s7, 0x1003efac            ; 62 32_32_UINT
  buffer_load_format_xyz v[12:14], v41, s[4:7], 0 idxen
  v_mov_b32 v15, 0x77
  s_mov_b32 s7, 0x10006fac            ; 6 8_SINT
  buffer_load_format_xyzw v[16:19], v41, s[4:7], 0 idxen
  s_mov_b32 s7, 0x1004afac            ; 74 32_32_32_FLOAT
  buffer_load_format_xyzw v[20:23], v41, s[4:7], 0 idxen
  s_mov_b32 s7, 0x10000fac            ; 0: unknown format
  buffer_load_format_xyzw v[24:27], v41, s[4:7], 0 idxen
  s_mov_b32 s7, 0x10038977            ; 56, dst_sel W Z Y X (7 6 5 4)
  buffer_load_format_xyzw v[28:31], v41, s[4:7], 0 idxen
  s_mov_b32 s7, 0x10007fac            ; 7 16_UNORM
  buffer_load_format_x v32, v41, s[4:7], 0 idxen
  s_waitcnt vmcnt(0)
  v_add_nc_u32 v42, 0x1000, v40
  global_store_dwordx4 v42, v[0:3], s[0:1]
  global_store_dwordx4 v42, v[4:7], s[0:1] offset:512
  global_store_dwordx4 v42, v[8:11], s[0:1] offset:1024
  global_store_dwordx4 v42, v[12:15], s[0:1] offset:1536
  v_add_nc_u32 v42, 0x800, v42
  global_store_dwordx4 v42, v[16:19], s[0:1]
  global_store_dwordx4 v42, v[20:23], s[0:1] offset:512
  global_store_dwordx4 v42, v[24:27], s[0:1] offset:1024
  global_store_dwordx4 v42, v[28:31], s[0:1] offset:1536
  v_add_nc_u32 v42, 0x800, v42
  global_store_dword v42, v32, s[0:1]
  ; stores
  s_add_u32 s8, s0, 0x2400
  s_addc_u32 s9, s1, 0
  s_or_b32 s9, s9, 0x100000
  s_mov_b32 s10, 32
  s_mov_b32 s11, 0x1004dfac           ; 77 32_32_32_32_FLOAT
  buffer_store_format_xyzw v[8:11], v41, s[8:11], 0 idxen
  s_add_u32 s8, s0, 0x2800
  s_addc_u32 s9, s1, 0
  s_or_b32 s9, s9, 0x100000
  s_mov_b32 s11, 0x10038fac           ; 56 8_8_8_8_UNORM
  buffer_store_format_xyzw v[0:3], v41, s[8:11], 0 idxen
  s_add_u32 s8, s0, 0x2c00
  s_addc_u32 s9, s1, 0
  s_or_b32 s9, s9, 0x100000
  s_mov_b32 s11, 0x1001dfac           ; 29 16_16_FLOAT
  buffer_store_format_xy v[20:21], v41, s[8:11], 0 idxen
  s_add_u32 s8, s0, 0x3000
  s_addc_u32 s9, s1, 0
  s_or_b32 s9, s9, 0x100000
  s_mov_b32 s11, 0x10038fac           ; 56: store_format_x writes X only
  buffer_store_format_x v4, v41, s[8:11], 0 idxen
  s_endpgm
