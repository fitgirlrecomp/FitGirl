#!/usr/bin/env bash
# CLAUDE.md Hard Rule 4: game files and proprietary derived material stay out of version
# control. Fails if any file git would track (tracked, or untracked and not ignored) is a
# console/PC binary or package format, or larger than the size limit.
set -euo pipefail
cd "$(dirname "$0")/.."

limit=$((5 * 1024 * 1024))
status=0
while IFS= read -r -d '' f; do
    [[ -f "$f" ]] || continue
    case "${f,,}" in
        *.rpf | *.xvd | *.xvc | *.msixvc | *.appx | *.exe | *.dll | *.pdb | *.ttpf | *.bin)
            echo "error: binary/package file in the tree: $f" >&2
            status=1
            ;;
    esac
    size=$(stat -c %s "$f")
    if ((size > limit)); then
        echo "error: $f is $size bytes (limit $limit)" >&2
        status=1
    fi
done < <(git ls-files -z --cached --others --exclude-standard)
if ((status == 0)); then
    echo "== no game files in the tree"
fi
exit $status
