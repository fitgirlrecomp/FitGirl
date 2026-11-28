; Multi-dword global accesses (regression: the x2..x4 forms read their dword count from the wrong
; character of the mnemonic and aborted translation). s[0:1] = buffer address, v0 = lane.
; out[64 + 2 * lane + k] = in[4 * lane + k] + in[4 * lane + k + 2] for k = 0, 1.
  v_lshlrev_b32 v1, 4, v0
  global_load_dwordx4 v[2:5], v1, s[0:1]
  s_waitcnt vmcnt(0)
  v_add_nc_u32 v6, v2, v4
  v_add_nc_u32 v7, v3, v5
  v_lshlrev_b32 v8, 3, v0
  global_store_dwordx2 v8, v[6:7], s[0:1] offset:256
  s_endpgm
