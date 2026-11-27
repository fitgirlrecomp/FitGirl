#!/bin/sh
# Map console drive letters in a Wine prefix (dosdevices symlinks).
#
#   wine-xbox-drives.sh PREFIX LETTER=DIR [LETTER=DIR ...]
#
# Example: g=<package dir> (the title's package drive, "packroot:/"), t=<writable scratch dir>
# (the title's temporary drive, where its crash handler writes). The prefix must already be
# initialized (dosdevices/ exists). An existing mapping of the same letter is replaced; a
# letter that Wine itself uses for the system (c, z) is refused.
set -eu
[ $# -ge 2 ] || { echo "usage: wine-xbox-drives.sh PREFIX LETTER=DIR [LETTER=DIR ...]" >&2; exit 64; }
prefix=$1; shift
[ -d "$prefix/dosdevices" ] || { echo "wine-xbox-drives: $prefix/dosdevices missing (initialize the prefix first)" >&2; exit 66; }
for map in "$@"; do
    letter=${map%%=*} dir=${map#*=}
    case $letter in
        [a-y]) ;;
        *) echo "wine-xbox-drives: bad drive letter '$letter' (a-y, lowercase)" >&2; exit 64 ;;
    esac
    [ "$letter" != c ] || { echo "wine-xbox-drives: refusing to remap c:" >&2; exit 64; }
    [ -d "$dir" ] || { echo "wine-xbox-drives: not a directory: $dir" >&2; exit 66; }
    ln -sfn "$(cd "$dir" && pwd -P)" "$prefix/dosdevices/$letter:"
    echo "wine-xbox-drives: $letter: -> $(readlink "$prefix/dosdevices/$letter:")"
done
