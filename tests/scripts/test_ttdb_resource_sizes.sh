#!/bin/bash
# ttdb_resource_sizes (contract test, docs/decisions/contract-tests.md): this layer's texture sizes
# against every .ttpf pack under HARNESS_TTDB_DIR (game data outside the repository): the package
# root covers data/ttdb and the pack/*/data/ttdb packs (57; boot t12's int3 was in pack/story000).
#   test_ttdb_resource_sizes.sh <ttdb-resource-sizes> [<configured HARNESS_TTDB_DIR>]
# HARNESS_TTDB_DIR in the environment wins over the configured directory, so a producer can run
# `HARNESS_TTDB_DIR=... ctest -L contract` without reconfiguring. Exit 77 (skip) when neither is set.
set -u
tool=$1
dir=${HARNESS_TTDB_DIR:-${2:-}}
if [ -z "$dir" ]; then
    echo "SKIP: HARNESS_TTDB_DIR not set (the title's data/ttdb directory, outside the repository)"
    exit 77
fi
if [ ! -d "$dir" ]; then
    echo "FAIL: HARNESS_TTDB_DIR=$dir is not a directory"
    exit 1
fi
mapfile -d '' packs < <(find "$dir" -name '*.ttpf' -print0 | sort -z)
if [ "${#packs[@]}" -eq 0 ]; then
    echo "FAIL: no .ttpf packs under $dir"
    exit 1
fi
echo "ttdb_resource_sizes: ${#packs[@]} packs under $dir"
exec "$tool" "${packs[@]}"
