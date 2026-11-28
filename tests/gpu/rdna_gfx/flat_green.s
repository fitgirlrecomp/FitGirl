; Pixel shader: constant RGBA (0, 1, 0, 1) as two packed f16 pairs (the shape of the title's
; 91ac688cba7bff8c): v_bfrev(60) = 0x3c000000 = f16 pair (0.0, 1.0).
  v_bfrev_b32 v0, 60
  exp mrt0 v0, v0, v0, v0 done compr vm
  s_endpgm
