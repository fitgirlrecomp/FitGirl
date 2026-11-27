"""Prints a SPIR-V module's disassembly with ids renumbered in order of first appearance.

Two modules that differ only in id numbering print the same text; any difference in
instructions, their order, types or constants still shows. Usage: spirv_canonical.py FILE.spv
(needs spirv-dis)."""
import re
import subprocess
import sys

text = subprocess.run(["spirv-dis", "--raw-id", "--no-header", sys.argv[1]],
                      capture_output=True, text=True, check=True).stdout
ids = {}
def rename(m):
    return "%" + str(ids.setdefault(m.group(0), len(ids) + 1))
sys.stdout.write(re.sub(r"%[0-9]+", rename, text))
