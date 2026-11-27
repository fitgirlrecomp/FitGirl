#!/bin/sh
# Differential test of xshader.dll: every .bin of a corpus directory is translated by the PE
# DLL under Wine (xsh_test.exe, MinGW GCC build) and by the native build (shader-translate,
# Clang); the set of shaders that fail must be the same and every SPIR-V module must be equal
# after renumbering ids in order of first appearance (tests/scripts/spirv_canonical.py).
# Byte-identical output is not required: upstream dxil-spirv creates some ids in an order that
# depends on the compiler's argument evaluation order. The count of byte-identical modules is
# reported.
#
#   run_xshader_diff.sh PREFIX XSH_TEST.EXE SHADER_TRANSLATE CORPUS_DIR WORK_DIR
# Exit: 0 identical, 1 different, 77 no Wine.
set -u
prefix=$1 exe=$2 native=$3 corpus=$4 work=$5
if [ -n "${HARNESS_PE_WINE:-}" ]; then wine=$HARNESS_PE_WINE
elif ! wine=$(command -v wine64 || command -v wine); then echo "SKIP: no wine"; exit 77; fi
rm -rf "$work" && mkdir -p "$work/native" "$work/pe"
"$native" --quiet --out "$work/native" "$corpus"/*.bin > "$work/native.txt"
args=""
for f in "$corpus"/*.bin; do
    stem=$(basename "$f" .bin)
    args="$args Z:$(printf '%s' "$f" | tr / '\\\\') Z:$(printf '%s' "$work/pe/$stem.spv" | tr / '\\\\')"
done
export WINEPREFIX="$prefix" WINEDEBUG="${WINEDEBUG:--all}" WINEDLLOVERRIDES="mscoree,mshtml=;winemenubuilder.exe=d"
mkdir -p "$prefix"
# shellcheck disable=SC2086
(cd "$(dirname "$exe")" && timeout 600 "$wine" "./$(basename "$exe")" $args) > "$work/pe.txt" 2>&1
grep -E "^pairs|^pair |MISMATCH|^result" "$work/pe.txt"
fail=0
grep -qx "result PASS" "$work/pe.txt" || { echo "FAIL: PE test did not pass"; fail=1; }
same=0 bytes=0 canon=$(dirname "$0")/../scripts/spirv_canonical.py
for n in "$work/native"/*.spv; do
    p="$work/pe/$(basename "$n")"
    if cmp -s "$n" "$p"; then bytes=$((bytes + 1)); same=$((same + 1))
    elif [ -e "$p" ] && [ "$(python3 -I "$canon" "$n")" = "$(python3 -I "$canon" "$p")" ]; then same=$((same + 1))
    else echo "DIFFERENT: $(basename "$n")"; fail=1; fi
done
for p in "$work/pe"/*.spv; do
    [ -e "$work/native/$(basename "$p")" ] || { echo "PE only: $(basename "$p")"; fail=1; }
done
echo "equal SPIR-V: $same, of which byte-identical: $bytes ($(tail -1 "$work/native.txt"))"
exit $fail
