#!/usr/bin/env python3
"""Disassemble a raw RDNA2 (gfx1030) code blob with llvm-mc-19 (llvm-objdump has no raw-binary
input). Prints llvm-mc's text, one instruction per line, up to the first s_code_end.

    disasm.py BLOB [--wave64]
"""
import subprocess
import sys


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__, file=sys.stderr)
        return 2
    data = open(sys.argv[1], "rb").read()
    attr = ["-mattr=+wavefrontsize64"] if "--wave64" in sys.argv else []
    text = " ".join(f"0x{b:02x}" for b in data)
    r = subprocess.run(["llvm-mc-19", "-arch=amdgcn", "-mcpu=gfx1030", "-disassemble", *attr],
                       input=text, capture_output=True, text=True)
    for line in r.stdout.splitlines():
        line = line.strip()
        if not line or line.startswith("."):
            continue
        print(line.split("//")[0].rstrip())
        if line.startswith("s_code_end"):
            break
    return 0


if __name__ == "__main__":
    sys.exit(main())
