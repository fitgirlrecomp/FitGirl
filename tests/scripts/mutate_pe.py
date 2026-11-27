#!/usr/bin/env python3
"""Mutation test for executable-inspector: corrupted PE images must be rejected cleanly.

Each mutant (random header bytes, random body bytes, a random data-directory field, a
truncation, or many random bytes) is run through the inspector. Allowed exit codes are 0
(parsed), 1 (headers rejected) and 3 (a table rejected). Anything else, a signal, or a
sanitizer report on stderr fails the test and the mutant is kept for reproduction.
"""

import argparse
import random
import struct
import subprocess
import sys
import tempfile
from collections import Counter
from pathlib import Path


def mutate(rng, data):
    b = bytearray(data)
    pe = struct.unpack_from("<I", b, 0x3C)[0]
    kind = rng.choice(["hdr", "body", "dir", "trunc", "multi"])
    if kind == "hdr":
        for _ in range(rng.randint(1, 4)):
            b[rng.randrange(0, min(0x400, len(b)))] = rng.randrange(256)
    elif kind == "body":
        for _ in range(rng.randint(1, 16)):
            b[rng.randrange(0x400, len(b))] = rng.randrange(256)
    elif kind == "dir":
        off = pe + 24 + 112 + 8 * rng.randrange(16) + rng.choice([0, 4])
        value = rng.choice([0, 0xFFFFFFFF, rng.randrange(1 << 32), rng.randrange(0x10000)])
        struct.pack_into("<I", b, off, value)
    elif kind == "trunc":
        b = b[:rng.randrange(0, len(b))]
    else:
        for _ in range(rng.randint(8, 64)):
            b[rng.randrange(0, len(b))] = rng.randrange(256)
    return kind, bytes(b)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--inspector", required=True)
    ap.add_argument("--seed", type=int, default=20261126)
    ap.add_argument("--count", type=int, default=500)
    ap.add_argument("--keep-dir", type=Path, help="where failing mutants are kept")
    ap.add_argument("images", nargs="+", type=Path)
    args = ap.parse_args()

    rng = random.Random(args.seed)
    bases = [(p.name, p.read_bytes()) for p in args.images]
    codes, bad = Counter(), []
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "mutant"
        for i in range(args.count):
            name, data = rng.choice(bases)
            kind, mutant = mutate(rng, data)
            path.write_bytes(mutant)
            r = subprocess.run([args.inspector, str(path)], capture_output=True, text=True,
                               check=False)
            codes[r.returncode] += 1
            if (r.returncode not in (0, 1, 3) or "Sanitizer" in r.stderr
                    or "runtime error" in r.stderr):
                bad.append((i, name, kind, r.returncode, r.stderr[:300]))
                if args.keep_dir:
                    args.keep_dir.mkdir(parents=True, exist_ok=True)
                    (args.keep_dir / f"mutant-{args.seed}-{i}-{name}").write_bytes(mutant)
    print(f"seed {args.seed}, {args.count} mutants, exit codes {dict(sorted(codes.items()))}, "
          f"abnormal {len(bad)}")
    for i, name, kind, rc, err in bad[:5]:
        print(f"  mutant {i} of {name} ({kind}): exit {rc}: {err}")
    # The mutants must exercise every outcome, or the test proves less than it claims.
    missing = {0, 1, 3} - set(codes)
    if missing:
        print(f"  outcomes never produced: {sorted(missing)}")
    return 1 if bad or missing else 0


if __name__ == "__main__":
    sys.exit(main())
