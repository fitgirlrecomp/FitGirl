#!/bin/sh
# T4 null-descriptor check under the validation layer, both host mechanisms, with controls:
#   clean runs (sets, dbuf)      must print `result PASS` and `validation_messages 0`;
#                               known GPU-AV setup notices are reported separately.
#   --fault-nonnull (each mode)  must fail (the comparison detects a non-null binding);
#   --fault-validation (each)    must pass: the layer reports null descriptors written without
#                                nullDescriptor, which shows it is loaded for the clean runs.
# The verdict comes from the `result` line and the exit code together. Exit 77 without a GPU.
set -u
# FitGirl GPU serialization: re-run this script under the shared exclusive GPU lock (no-op when held).
[ -z "${FITGIRL_GPU_LOCK_HELD:-}" ] && [ -x "${FITGIRL_GPU_RUN:=/home/raineri/fitgirl-work/bin/gpu-run}" ] && exec "$FITGIRL_GPU_RUN" --label "$(basename "$0")" -- "$0" "$@"
bin=$1
export VK_LOADER_LAYERS_ENABLE='*validation*'
fail=0
"$bin" --check-diagnostic-filter || exit 1
for mode in sets dbuf; do
    out=$("$bin" --mode "$mode"); rc=$?
    printf '%s\n' "$out" | sed -n '/^validation_setup_messages /p; /^gpu_assisted_coverage /p'
    [ "$rc" -eq 77 ] && { echo "SKIP: $out"; exit 77; }
    if [ "$rc" -eq 0 ] && printf '%s\n' "$out" | grep -qx 'result PASS' &&
       printf '%s\n' "$out" | grep -qx 'validation_messages 0'; then
        echo "ok   $mode: null descriptors read zero, real ones their contents, 0 validation messages"
    else
        echo "FAIL $mode (exit $rc):"; printf '%s\n' "$out"; fail=1
    fi
    out=$("$bin" --mode "$mode" --fault-nonnull); rc=$?
    if [ "$rc" -ne 0 ] && printf '%s\n' "$out" | grep -qx 'result FAIL'; then
        echo "ok   $mode control: a non-null binding is detected"
    else
        echo "FAIL $mode control --fault-nonnull passed (exit $rc)"; fail=1
    fi
    out=$("$bin" --mode "$mode" --fault-validation); rc=$?
    if [ "$rc" -eq 0 ] && printf '%s\n' "$out" | grep -q '^result PASS'; then
        echo "ok   $mode control: validation layer active ($(printf '%s\n' "$out" | grep '^validation_messages'))"
    else
        echo "FAIL $mode control --fault-validation: layer not reporting (exit $rc)"; fail=1
    fi
done
exit $fail
