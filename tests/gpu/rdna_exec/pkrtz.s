; v_cvt_pkrtz_f16_f32 (f32 -> f16 toward zero, two per dword) on the GPU against the interpreter,
; which converts by a different method (search over exact f16 values). s[0:1] = buffer address
; (filled with hashed words), v0 = lane.
; - offset 2048: f32 with the hashed mantissa and sign and exponent 96..159 (f16 zero, denormal,
;   normal and overflow results), paired with a raw hashed word (any class, NaN / Inf included);
; - offset 2304: two raw hashed words;
; - offsets 2560..3328: fixed edge values: (+Inf, NaN), (-0, 65519 = largest below the f16
;   rounding point), (65504 = largest f16, 2^-24 = smallest f16 denormal), (2^-25, -65535.99).
  v_lshlrev_b32 v1, 2, v0
  global_load_dword v2, v1, s[0:1] offset:1024
  global_load_dword v3, v1, s[0:1] offset:1280
  s_waitcnt vmcnt(0)
  v_and_b32 v4, 0x807fffff, v2
  v_lshrrev_b32 v5, 23, v2
  v_and_b32 v5, 63, v5
  v_add_nc_u32 v5, 96, v5
  v_lshlrev_b32 v5, 23, v5
  v_or_b32 v4, v4, v5
  v_add_nc_u32 v11, 0x800, v1
  v_cvt_pkrtz_f16_f32 v6, v4, v3
  v_cvt_pkrtz_f16_f32 v7, v2, v3
  global_store_dword v11, v6, s[0:1] offset:0
  global_store_dword v11, v7, s[0:1] offset:256
  v_mov_b32 v8, 0x7f800000
  v_mov_b32 v9, 0x7fc00000
  v_cvt_pkrtz_f16_f32 v10, v8, v9
  global_store_dword v11, v10, s[0:1] offset:512
  v_mov_b32 v8, 0x80000000
  v_mov_b32 v9, 0x477fef00
  v_cvt_pkrtz_f16_f32 v10, v8, v9
  global_store_dword v11, v10, s[0:1] offset:768
  v_mov_b32 v8, 0x477fe000
  v_mov_b32 v9, 0x33800000
  v_cvt_pkrtz_f16_f32 v10, v8, v9
  global_store_dword v11, v10, s[0:1] offset:1024
  v_mov_b32 v8, 0x33000000
  v_mov_b32 v9, 0xc77fffff
  v_cvt_pkrtz_f16_f32 v10, v8, v9
  global_store_dword v11, v10, s[0:1] offset:1280
  s_endpgm
