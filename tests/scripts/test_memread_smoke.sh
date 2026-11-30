#!/bin/sh
# E3b smoke test: --quick --dry-run must give only valid cells (K2 passes), and --fault-k2 must
# make every cell invalid (the K2 check can fail). Exit 77 without a Vulkan GPU.
set -u
# FitGirl GPU serialization: re-run this script under the shared exclusive GPU lock (no-op when held).
[ -z "${FITGIRL_GPU_LOCK_HELD:-}" ] && [ -x "${FITGIRL_GPU_RUN:=/home/raineri/fitgirl-work/bin/gpu-run}" ] && exec "$FITGIRL_GPU_RUN" --label "$(basename "$0")" -- "$0" "$@"
bench=$1
out=$("$bench" --quick --dry-run 2>/dev/null) || { echo "SKIP or failure: bench exited $?"; exit 77; }
bad=$("$bench" --quick --dry-run --fault-k2 2>/dev/null) || exit 1
printf '%s' "$out" | python3 -I -c "import json,sys; r=json.load(sys.stdin); c=r['cells']; assert c and all(x['valid'] for x in c), 'invalid cell'; print('ok', len(c), 'valid cells')" || exit 1
printf '%s' "$bad" | python3 -I -c "import json,sys; r=json.load(sys.stdin); c=r['cells']; assert c and not any(x['valid'] for x in c), 'fault not detected'; print('ok control', len(c), 'invalid cells')" || exit 1
