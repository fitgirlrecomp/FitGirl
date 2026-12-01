#!/bin/sh
# T2 check: run a PE test under Wine with the Khronos validation layer forced on, then count
# validation messages in its stdout and stderr (the layer logs to stdout by default).
#
#   run_wine_vk_validation.sh PREFIX EXPECT(clean|errors) PROGRAM.exe
#
# clean: the program must pass (exit 0) with zero messages. errors: at least one message must
# appear (negative control). Exit 77 when the layer is not installed.
set -u
# FitGirl GPU serialization: re-run this script under the shared exclusive GPU lock (no-op when held).
[ -z "${FITGIRL_GPU_LOCK_HELD:-}" ] && [ -x "${FITGIRL_GPU_RUN:=/home/raineri/fitgirl-work/bin/gpu-run}" ] && exec "$FITGIRL_GPU_RUN" --label "$(basename "$0")" -- "$0" "$@"
prefix=$1 expect=$2 program=$3
here=$(dirname "$0")
[ -f /usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json ] || { echo "SKIP: no validation layer"; exit 77; }
VK_LOADER_LAYERS_ENABLE='*validation*' "$here/run_wine.sh" "$prefix" 0 - "$program"
rc=$?
[ "$rc" -eq 77 ] && exit 77 # no Wine: skipped, not failed
dir=$(dirname "$program"); stem=$(basename "$program" .exe)
n=$(cat "$dir/$stem-stdout.txt" "$dir/$stem-stderr.txt" | grep -c "VUID-\|Validation Error")
echo "validation messages: $n"
grep -m3 "VUID-" "$dir/$stem-stdout.txt" "$dir/$stem-stderr.txt" | cut -c1-300
case $expect in
    clean)
        # Wine can lose ExitProcess status after a Vulkan device exists. Require the program's
        # explicit success verdict, as well as exit status and absence of validation errors.
        verdict=$(tail -n 1 "$dir/$stem-stdout.txt" | tr -d '\r')
        [ "$rc" -eq 0 ] && [ "$n" -eq 0 ] && [ "$verdict" = 'result PASS' ] &&
            ! grep -Eq 'terminate called|Resource deadlock avoided|Aborted|Segmentation fault' "$dir/$stem-stderr.txt" ;;

    errors) [ "$n" -gt 0 ] ;;
    *) echo "bad EXPECT $expect"; exit 2 ;;
esac
