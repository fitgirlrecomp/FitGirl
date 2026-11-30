#!/bin/sh
# Runs xbox-shader-exec under the validation layer: PrefixSum64 must match the exclusive scan and
# its --fault control must fail. PrefixSum128 (64-thread groups, which the console runs as one
# 64-lane wave and the host as two 32-lane subgroups) must match too (wave64 evidence, ADR-0004).
set -u
# FitGirl GPU serialization: re-run this script under the shared exclusive GPU lock (no-op when held).
[ -z "${FITGIRL_GPU_LOCK_HELD:-}" ] && [ -x "${FITGIRL_GPU_RUN:=/home/raineri/fitgirl-work/bin/gpu-run}" ] && exec "$FITGIRL_GPU_RUN" --label "$(basename "$0")" -- "$0" "$@"
bin=$1 dir=$2
export VK_LOADER_LAYERS_ENABLE='*validation*'
p64="$dir/cs-e7dfe3c0cd5384dd.bin"
[ -f "$p64" ] || { echo "SKIP: $p64 missing"; exit 77; }
fail=0
out=$("$bin" --threads 32 "$p64"); rc=$?
printf '%s\n' "$out"
[ "$rc" -eq 0 ] && printf '%s\n' "$out" | grep -qx 'result PASS' || { echo "FAIL PrefixSum64"; fail=1; }
"$bin" --threads 32 --fault "$p64" > /dev/null && { echo "FAIL control: --fault passed"; fail=1; } || echo "ok   control: --fault fails"
p128="$dir/cs-d08f2df50d8e93bb.bin"
if [ -f "$p128" ]; then
    out=$("$bin" --threads 64 "$p128"); rc=$?
    printf '%s\n' "$out" | grep -E "differ|first difference|validation_messages|result"
    [ "$rc" -eq 0 ] && printf '%s\n' "$out" | grep -qx 'result PASS' || { echo "FAIL PrefixSum128"; fail=1; }
fi
exit $fail
