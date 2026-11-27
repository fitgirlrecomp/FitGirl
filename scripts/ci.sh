#!/usr/bin/env bash
# Check that no game files are in the tree, configure, build and test every ci-* preset
# (-Werror; ci-sanitize adds ASan + UBSan), then check formatting and lint.
# Usage: scripts/ci.sh [--no-lint]
set -euo pipefail
cd "$(dirname "$0")/.."

lint=1
[[ "${1:-}" == "--no-lint" ]] && lint=0

bash scripts/check_no_game_files.sh

for preset in ci-debug ci-release ci-release-with-asserts ci-sanitize; do
    echo "== ${preset}"
    cmake --preset "${preset}" >/dev/null
    cmake --build --preset "${preset}"
    ctest --preset "${preset}"
done

if [[ ${lint} -eq 0 ]]; then
    echo "== lint skipped"
    exit 0
fi

for tool in clang-format clang-tidy; do
    if ! command -v "${tool}" >/dev/null; then
        echo "error: ${tool} not found (sudo apt install clang-format clang-tidy)" >&2
        exit 1
    fi
done

mapfile -t sources < <(git ls-files --cached --others --exclude-standard -- '*.cpp' '*.hpp')
echo "== clang-format (${#sources[@]} files)"
clang-format --dry-run -Werror "${sources[@]}"

mapfile -t tidy_sources < <(printf '%s\n' "${sources[@]}" | grep -E '^(libs|tools|bench)/.*\.cpp$')
echo "== clang-tidy (${#tidy_sources[@]} files)"
clang-tidy -p build/ci-debug --quiet --warnings-as-errors='*' "${tidy_sources[@]}"

echo "== ci OK"
