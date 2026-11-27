#!/usr/bin/env bash
# Fetches dxil-spirv at the pinned commit, applies this repository's patches and builds its
# static libraries natively (ADR-0006). The source stays outside version control.
#
#   scripts/fetch-dxil-spirv.sh [dest]      (default: third_party/dxil-spirv, gitignored)
#
# Pins: dxil-spirv itself below; its submodules spirv-headers and dxbc-spirv are pinned by the
# dxil-spirv commit. SPIRV-Tools and SPIRV-Cross (CLI only) are not fetched.
# Licenses (verified 2026-11-27, see third_party/NOTICES.txt): dxil-spirv MIT, glslang SpvBuilder
# BSD-3-Clause, SPIRV-Headers Khronos MIT-style, dxbc-spirv MIT.
set -euo pipefail
REPO=$(cd "$(dirname "$0")/.." && pwd)
DEST=${1:-$REPO/third_party/dxil-spirv}
URL=https://github.com/HansKristian-Work/dxil-spirv.git
COMMIT=4096eb8d2872922951ec7bf6ceca7a8e74032e19

if [ ! -d "$DEST/.git" ]; then
    git clone --quiet "$URL" "$DEST"
fi
git -C "$DEST" fetch --quiet origin "$COMMIT" 2>/dev/null || true
git -C "$DEST" checkout --quiet --force "$COMMIT"
git -C "$DEST" clean -fdq -e build
git -C "$DEST" submodule update --init --quiet third_party/spirv-headers subprojects/dxbc-spirv
for p in "$REPO"/third_party/patches/dxil-spirv/*.patch; do
    git -C "$DEST" apply --whitespace=nowarn "$p"
    echo "applied $(basename "$p")"
done
cmake -S "$DEST" -B "$DEST/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER=clang-19 -DCMAKE_CXX_COMPILER=clang++-19 \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DDXIL_SPIRV_CLI=OFF > "$DEST/build-configure.log"
cmake --build "$DEST/build" --target dxil-spirv-c-static
echo "dxil-spirv $COMMIT (patched) built in $DEST/build"
# Windows x64 build for the PE translator DLL (libs/shader/pe), when MinGW-w64 is installed.
if command -v x86_64-w64-mingw32-g++-posix > /dev/null; then
    cmake -S "$DEST" -B "$DEST/build-mingw" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$REPO/cmake/toolchain-mingw-w64.cmake" \
        -DDXIL_SPIRV_CLI=OFF > "$DEST/build-mingw-configure.log"
    cmake --build "$DEST/build-mingw" --target dxil-spirv-c-static
    echo "dxil-spirv (patched) built for Windows x64 in $DEST/build-mingw"
else
    echo "x86_64-w64-mingw32-g++-posix not found: Windows build skipped (package g++-mingw-w64-x86-64)"
fi
