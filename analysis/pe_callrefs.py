#!/usr/bin/env python3
"""Find direct call/jmp rel32 references (E8/E9) to target addresses in a PE32+ image.

Read-only. Byte-pattern search, not a disassembler: an E8/E9 byte inside another
instruction can produce a false positive, so confirm every hit with a disassembler at the
reported address (llvm-objdump --start-address).

    pe_callrefs.py IMAGE TARGET_VA [TARGET_VA ...]

Prints one line per hit: target, kind (call/jmp), site VA (address of the E8/E9 byte).
"""
import struct
import sys

import numpy as np


def sections(data):
    pe = struct.unpack_from('<I', data, 0x3c)[0]
    if data[pe:pe + 4] != b'PE\0\0':
        raise SystemExit('not a PE image')
    nsec = struct.unpack_from('<H', data, pe + 6)[0]
    optsz = struct.unpack_from('<H', data, pe + 20)[0]
    if struct.unpack_from('<H', data, pe + 24)[0] != 0x20b:
        raise SystemExit('not PE32+')
    base = struct.unpack_from('<Q', data, pe + 24 + 24)[0]
    out = []
    for i in range(nsec):
        o = pe + 24 + optsz + 40 * i
        name = data[o:o + 8].rstrip(b'\0').decode('latin-1')
        vsz, va, rsz, rptr = struct.unpack_from('<IIII', data, o + 8)
        chars = struct.unpack_from('<I', data, o + 36)[0]
        out.append((name, va, vsz, rptr, rsz, chars))
    return base, out


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    data = open(sys.argv[1], 'rb').read()
    targets = sorted({int(a, 16) for a in sys.argv[2:]})
    base, secs = sections(data)
    want = np.array(targets, dtype=np.int64)
    for name, va, vsz, rptr, rsz, chars in secs:
        if not chars & 0x20000000:  # IMAGE_SCN_MEM_EXECUTE
            continue
        n = min(vsz, rsz)
        code = np.frombuffer(data, dtype=np.uint8, count=n, offset=rptr)
        for opcode, kind in ((0xE8, 'call'), (0xE9, 'jmp')):
            idx = np.nonzero(code[:n - 4] == opcode)[0].astype(np.int64)
            rel = (code[idx + 1].astype(np.int64) | code[idx + 2].astype(np.int64) << 8
                   | code[idx + 3].astype(np.int64) << 16 | code[idx + 4].astype(np.int64) << 24)
            rel = np.where(rel >= 1 << 31, rel - (1 << 32), rel)
            site = base + va + idx
            dest = site + 5 + rel
            hit = np.isin(dest, want)
            for s, d in zip(site[hit], dest[hit]):
                print(f'{int(d):#x} {kind} {int(s):#x} {name}')


if __name__ == '__main__':
    main()
