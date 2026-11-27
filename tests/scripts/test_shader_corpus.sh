#!/bin/sh
# Translates every .bin in a corpus directory with --validate and compares the summary line with
# the expected one, so both regressions and unexpected improvements are noticed.
set -u
tool=$1 dir=$2 expect=$3 out=$4
got=$("$tool" --validate --quiet --out "$out" "$dir"/*.bin | tee /dev/stderr | tail -1)
[ "$got" = "summary $expect" ] && { echo "ok: $got"; exit 0; }
echo "FAIL: got '$got', expected 'summary $expect'"; exit 1
