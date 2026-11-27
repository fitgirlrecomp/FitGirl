#!/usr/bin/env python3
"""Verify results/manifest.jsonl against results/raw/.

Checks every manifest entry: file exists, size and SHA-256 match, file is read-only.
Also lists raw files that no manifest entry refers to. Read-only; exits 1 on any problem.

Usage: python3 analysis/verify_manifest.py [--results-dir DIR]
"""

from __future__ import annotations

import argparse
import hashlib
import stat
import sys
from pathlib import Path

from phase0.load import RESULTS_DIR, RecordError, read_manifest


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--results-dir", type=Path, default=RESULTS_DIR)
    args = ap.parse_args()

    try:
        entries = read_manifest(args.results_dir)
    except RecordError as e:
        print(f"ERROR {e}")
        return 1

    problems = 0
    seen: set[str] = set()
    run_ids: set[str] = set()
    for e in entries:
        p = e.path(args.results_dir)
        seen.add(e.file)
        if e.run_id in run_ids:
            print(f"ERROR line {e.line_no}: duplicate run_id {e.run_id}")
            problems += 1
        run_ids.add(e.run_id)
        if not p.exists():
            print(f"MISSING  {e.file}")
            problems += 1
            continue
        size = p.stat().st_size
        if size != e.bytes:
            print(f"SIZE     {e.file}: manifest {e.bytes}, file {size}")
            problems += 1
        digest = sha256(p)
        if digest != e.sha256:
            print(f"CHANGED  {e.file}: sha256 {digest} != manifest {e.sha256}")
            problems += 1
        if p.stat().st_mode & (stat.S_IWUSR | stat.S_IWGRP | stat.S_IWOTH):
            print(f"WRITABLE {e.file}: expected mode 0444")
            problems += 1

    raw = args.results_dir / "raw"
    unregistered = sorted(
        str(p.relative_to(args.results_dir)) for p in raw.glob("*.json") if
        str(p.relative_to(args.results_dir)) not in seen
    ) if raw.exists() else []
    for f in unregistered:
        print(f"UNREGISTERED {f}")
    problems += len(unregistered)

    dirty = sum(1 for e in entries if e.git_dirty)
    print(f"{len(entries)} entries, {problems} problem(s), {dirty} from dirty builds")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
