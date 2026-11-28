; Guest virtual address translation (rdna-exec --va). s[0:1] = guest base G (3 pages, mapped to
; device pages P1, P0, P1: swapped neighbours and an alias), s[2:3] = an address >= 2^40,
; s[4:5] = an address no import maps. Per lane: the last dword of guest page 0, the first of
; guest page 1 (a page boundary), loads from the invalid and the unmapped address, a store through
; the alias page (guest page 2) read back through guest page 0, stores to the invalid and unmapped
; addresses (they must land in the dummy page and change no mapped memory); results go to guest
; page 1 at +0x400 + k * 128 + lane * 4.
  v_lshlrev_b32 v1, 2, v0
  v_mov_b32 v2, 0xfffc
  global_load_dword v3, v2, s[0:1]
  v_mov_b32 v2, 0x10000
  global_load_dword v4, v2, s[0:1]
  global_load_dword v5, v1, s[2:3]
  global_load_dword v6, v1, s[4:5]
  v_add_nc_u32 v7, 0x20000, v1
  v_or_b32 v8, 0xa5a50000, v0
  global_store_dword v7, v8, s[0:1]
  s_waitcnt_vscnt null, 0x0
  global_load_dword v9, v1, s[0:1]
  global_store_dword v1, v8, s[4:5]
  global_store_dword v1, v8, s[2:3]
  v_add_nc_u32 v11, 0x10400, v1
  s_waitcnt vmcnt(0)
  global_store_dword v11, v3, s[0:1]
  global_store_dword v11, v4, s[0:1] offset:128
  global_store_dword v11, v5, s[0:1] offset:256
  global_store_dword v11, v6, s[0:1] offset:384
  global_store_dword v11, v9, s[0:1] offset:512
  s_endpgm
