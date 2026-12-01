#!/bin/sh
# End-to-end compute test (tests/fixtures/runtime/d3d12_xs/compute_test.c) under Wine with the
# Khronos validation layer: the SCENARIO run must print `result PASS` with no validation
# messages; the SCENARIO-control run must fail its comparison (and still finish: no device loss).
#
#   run_compute_test.sh PREFIX COMPUTE_TEST.EXE SHADER.bin SCENARIO     (SCENARIO: prefix | va)
# Exit: 0 both as expected, 1 otherwise, 77 no Wine / no device / blob missing.
set -u
# FitGirl GPU serialization: re-run this script under the shared exclusive GPU lock (no-op when held).
[ -z "${FITGIRL_GPU_LOCK_HELD:-}" ] && [ -x "${FITGIRL_GPU_RUN:=/home/raineri/fitgirl-work/bin/gpu-run}" ] && exec "$FITGIRL_GPU_RUN" --label "$(basename "$0")" -- "$0" "$@"
prefix=$1 exe=$2 blob=$3 scenario=$4
[ -f "$blob" ] || { echo "SKIP: $blob missing"; exit 77; }
if [ -n "${HARNESS_PE_WINE:-}" ]; then wine=$HARNESS_PE_WINE
elif ! wine=$(command -v wine64 || command -v wine); then echo "SKIP: no wine"; exit 77; fi
export WINEPREFIX="$prefix" WINEDEBUG="${WINEDEBUG:--all}" WINEDLLOVERRIDES="mscoree,mshtml=;winemenubuilder.exe=d"
mkdir -p "$prefix"
win=$(printf 'Z:%s' "$blob" | tr / '\\')
dir=$(dirname "$exe")
run() { # run SCENARIO -> $dir/compute-SCENARIO.{out,err}
    (cd "$dir" && VK_LOADER_LAYERS_ENABLE='*validation*' timeout 300 "$wine" "./$(basename "$exe")" "$win" "$1") \
        > "$dir/compute-$1.out" 2> "$dir/compute-$1.err"
}
messages() { cat "$dir/compute-$1.err" "$dir/compute-$1.out" | grep -c "VUID-\|Validation Error"; }

run "$scenario"; rc=$?
cat "$dir/compute-$scenario.out"
[ "$rc" -eq 77 ] && exit 77
grep -qx "result PASS" "$dir/compute-$scenario.out" ||
    { echo "FAIL: $scenario run"; grep -E "REFUSED|FAILED|NOT" "$dir/compute-$scenario.err" | head -5; exit 1; }
n=$(messages "$scenario")
echo "validation messages: $n"
[ "$n" -eq 0 ] || { grep -m3 "VUID-" "$dir/compute-$scenario.err" | cut -c1-300; exit 1; }
if [ "$scenario" = prefix ]; then
    grep -q "Dispatch #1 .* REFUSED: root parameter not set" "$dir/compute-prefix.err" ||
        { echo "FAIL: first dispatch not refused"; exit 1; }
fi
run "$scenario-control"
grep -q "GPU signals the fence observed=1" "$dir/compute-$scenario-control.out" ||
    { echo "FAIL: control did not complete on the GPU"; cat "$dir/compute-$scenario-control.out"; exit 1; }
grep "^observed" "$dir/compute-$scenario-control.out"
grep -qx "result FAIL" "$dir/compute-$scenario-control.out" && echo "ok   $scenario-control fails its comparison" ||
    { echo "FAIL: $scenario-control passed"; exit 1; }
exit 0
