#!/bin/sh
# Run a command with directories made read-only for it (and for every process it starts),
# without root: an unprivileged user namespace bind-mounts each directory onto itself
# read-only, then a nested namespace maps the caller back to its own uid, so programs such as
# Wine run as the normal user.
#
#   ro-exec.sh --ro DIR [--ro DIR ...] -- COMMAND [ARGS...]
#
# Writes under DIR fail with EROFS, also through symlinks that point into DIR. Before running
# COMMAND the script checks, as the final uid, that every DIR reports not writable; if one
# does not, it exits with 70 and runs nothing. Needs util-linux unshare and unprivileged user
# namespaces (Debian default).
set -eu
dirs=""
while [ $# -gt 0 ]; do
    case $1 in
        --ro) [ $# -ge 2 ] || { echo "ro-exec: --ro needs a directory" >&2; exit 64; }
              [ -d "$2" ] || { echo "ro-exec: not a directory: $2" >&2; exit 64; }
              dirs="$dirs$(cd "$2" && pwd -P)
"; shift 2 ;;
        --) shift; break ;;
        *) echo "usage: ro-exec.sh --ro DIR [--ro DIR ...] -- COMMAND [ARGS...]" >&2; exit 64 ;;
    esac
done
[ -n "$dirs" ] && [ $# -gt 0 ] || { echo "ro-exec: need at least one --ro DIR and a command" >&2; exit 64; }
uid=$(id -u) gid=$(id -g)
export RO_EXEC_DIRS="$dirs" RO_EXEC_UID="$uid" RO_EXEC_GID="$gid"
# shellcheck disable=SC2016 # expanded by the inner shells
exec unshare --user --map-root-user --mount -- sh -c '
    set -eu
    printf "%s" "$RO_EXEC_DIRS" | while IFS= read -r d; do
        [ -n "$d" ] || continue
        mount --bind "$d" "$d"
        mount -o remount,bind,ro "$d"
    done
    exec unshare --user --map-user="$RO_EXEC_UID" --map-group="$RO_EXEC_GID" -- sh -c '\''
        set -eu
        printf "%s" "$RO_EXEC_DIRS" | while IFS= read -r d; do
            [ -n "$d" ] || continue
            if [ -w "$d" ]; then echo "ro-exec: $d is still writable, refusing to run" >&2; exit 70; fi
            echo "ro-exec: read-only: $d" >&2
        done
        unset RO_EXEC_DIRS RO_EXEC_UID RO_EXEC_GID
        exec "$@"
    '\'' sh "$@"
' sh "$@"
