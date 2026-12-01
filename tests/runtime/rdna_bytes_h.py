"""Writes C byte arrays rdna_vs / rdna_ps / rdna_tex_ps from <dir>/rdna_<name>.bin (assembled shaders)."""
import sys

out = open(sys.argv[1], "w")
for name in ("vs", "ps", "tex_ps", "multi_ps", "arr_ps", "sgpr_ps", "vol_ps"):
    data = open(f"{sys.argv[2]}/rdna_{name}.bin", "rb").read()
    out.write("static const unsigned char rdna_%s[] = {%s};\n" % (name, ",".join(str(b) for b in data)))
