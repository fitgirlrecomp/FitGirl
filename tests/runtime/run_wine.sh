#!/bin/sh
# Run a PE test program under Wine and check its exit code (and optionally its stdout).
#
#   run_wine.sh PREFIX_DIR EXPECTED_EXIT EXPECTED_STDOUT|- PROGRAM.exe [STDERR_SUBSTRING]
#
# STDERR_SUBSTRING, when given, must appear in the program's stderr (e.g. a stub message).
#
# PREFIX_DIR is a private WINEPREFIX (created on first use; never ~/.wine). Exit status:
# 0 expectation met, 1 not met, 77 Wine not installed (CTest SKIP_RETURN_CODE).
set -u
prefix=$1 expected_exit=$2 expected_out=$3 program=$4 expected_err=${5:-}

# FitGirl GPU serialization: GPU-capable fixtures (d3d12_xs.dll beside the program, Vulkan fixtures,
# HARNESS_GPU=1) run under the shared exclusive GPU lock; CPU-only fixtures stay unlocked.
if [ -z "${FITGIRL_GPU_LOCK_HELD:-}" ] && [ -x "${FITGIRL_GPU_RUN:=/home/raineri/fitgirl-work/bin/gpu-run}" ]; then
    case "$program" in *vulkan*) _gpu=1 ;; *) _gpu=${HARNESS_GPU:-} ;; esac
    [ -e "$(dirname "$program")/d3d12_xs.dll" ] && _gpu=1
    [ -z "$_gpu" ] || exec "$FITGIRL_GPU_RUN" --label "$(basename "$program")" -- "$0" "$@"
fi

if [ -n "${HARNESS_PE_WINE:-}" ]; then
    wine=$HARNESS_PE_WINE
    [ -x "$wine" ] || { echo "Invalid HARNESS_PE_WINE: $wine" >&2; exit 1; }
elif ! wine=$(command -v wine64 || command -v wine); then
    echo "SKIP: wine is not installed (Debian packages: wine wine64)"
    exit 77
fi
export WINEPREFIX="$prefix"
export WINEDEBUG="${WINEDEBUG:--all}"
export WINEDLLOVERRIDES="mscoree,mshtml=;winemenubuilder.exe=d" # no Mono/Gecko prompts, no menu entries
mkdir -p "$WINEPREFIX"

echo "wine: $wine ($("$wine" --version 2>/dev/null))"
echo "program: $program"
echo "sha256: $(sha256sum "$program" | cut -d' ' -f1)"
# Variants can share the .exe and differ only in a DLL: hash every DLL beside the program.
for dll in "$(dirname "$program")"/*.dll; do
    [ -e "$dll" ] && echo "sha256 $(basename "$dll"): $(sha256sum "$dll" | cut -d' ' -f1)"
done

dir=$(dirname "$program")
stem=$(basename "$program" .exe)
out="$dir/$stem-stdout.txt" err="$dir/$stem-stderr.txt" # per program: probes share a directory
(cd "$dir" && timeout 300 "$wine" "./$(basename "$program")") >"$out" 2>"$err"
rc=$?
cat "$out"
echo "exit: $rc (expected $expected_exit)"

status=0
# EXPECTED_EXIT "fail-verdict": judge only by the program's last stdout line ("result FAIL").
# Used for Vulkan programs: under Wine their exit code is lost (a process that created a Vulkan
# device exits with 0 even after ExitProcess(1); observed 2026-11-27, cause not identified).
if [ "$expected_exit" = fail-verdict ]; then
    last_line=$(tail -n 1 "$out" | tr -d '\r')
    [ "$last_line" = 'result FAIL' ] || { echo "FAIL: missing control verdict"; status=1; }
    expected_exit=-1
elif [ "$rc" -ne "$expected_exit" ]; then
    echo "FAIL: exit code"; status=1
fi
if [ "$expected_out" != "-" ]; then
    if tr -d '\r' <"$out" | cmp -s - "$expected_out"; then
        echo "stdout matches $expected_out"
    else
        echo "FAIL: stdout differs from $expected_out"
        tr -d '\r' <"$out" | diff "$expected_out" - || true
        status=1
    fi
elif [ "$expected_exit" -eq 1 ]; then
    last_line=$(tail -n 1 "$out" | tr -d '\r')
    [ "$last_line" = 'result FAIL' ] || { echo "FAIL: missing control verdict"; status=1; }
fi
if [ -n "$expected_err" ]; then
    if tr -d '\r' <"$err" | grep -qF -- "$expected_err"; then
        echo "stderr contains: $expected_err"
    else
        echo "FAIL: stderr lacks: $expected_err"
        status=1
    fi
fi
[ "$status" -eq 0 ] || { echo "wine stderr ($err):"; tail -20 "$err"; }
exit $status
