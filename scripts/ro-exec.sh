#!/bin/sh
# Run a command with directories made read-only for it (and for every process it starts),
# without root: an unprivileged user namespace bind-mounts each directory onto itself
# read-only, then a nested namespace maps the caller back to its own uid, so programs such as
# Wine run as the normal user.
#
#   ro-exec.sh [--allow-network] --ro DIR [--ro DIR ...] -- COMMAND [ARGS...]
#
# No network by default: COMMAND runs in a new network namespace that has only a loopback
# interface, so nothing it starts can reach other machines. (The title's crash reporter uploads
# minidumps to submit.backtrace.io; boots before 2026-11-28 ran with the network and sent
# them.) Before running COMMAND the script checks that /sys/class/net holds nothing but `lo`
# and exits with 71 otherwise. --allow-network keeps the caller's network (never needed for
# boots). Local X11 still works through its filesystem socket in /tmp/.X11-unix.
#
# Writes under DIR fail with EROFS, also through symlinks that point into DIR. Before running
# COMMAND the script checks, as the final uid, that every DIR reports not writable; if one
# does not, it exits with 70 and runs nothing. Needs util-linux unshare and unprivileged user
# namespaces (Debian default).
set -eu
dirs="" net=--net
while [ $# -gt 0 ]; do
    case $1 in
        --allow-network) net=""; shift ;;
        --ro) [ $# -ge 2 ] || { echo "ro-exec: --ro needs a directory" >&2; exit 64; }
              [ -d "$2" ] || { echo "ro-exec: not a directory: $2" >&2; exit 64; }
              dirs="$dirs$(cd "$2" && pwd -P)
"; shift 2 ;;
        --) shift; break ;;
        *) echo "usage: ro-exec.sh [--allow-network] --ro DIR [--ro DIR ...] -- COMMAND [ARGS...]" >&2; exit 64 ;;
    esac
done
[ -n "$dirs" ] && [ $# -gt 0 ] || { echo "ro-exec: need at least one --ro DIR and a command" >&2; exit 64; }
uid=$(id -u) gid=$(id -g)
export RO_EXEC_DIRS="$dirs" RO_EXEC_UID="$uid" RO_EXEC_GID="$gid" RO_EXEC_NET="$net"
# shellcheck disable=SC2016,SC2086 # expanded by the inner shells; $net is empty or one word
exec unshare --user --map-root-user --mount $net -- sh -c '
    set -eu
    if [ -n "$RO_EXEC_NET" ]; then
        # /sys shows the network of whoever mounted it: mount a sysfs of the new namespace
        # (refuse if that is not possible), then check it lists nothing but loopback.
        mount -t sysfs sysfs /sys || { echo "ro-exec: cannot mount a sysfs for the network check" >&2; exit 71; }
        for i in /sys/class/net/*; do
            [ "$(basename "$i")" = lo ] && continue
            echo "ro-exec: network interface $(basename "$i") present, refusing to run" >&2; exit 71
        done
        echo "ro-exec: no network (only loopback)" >&2
    fi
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
        unset RO_EXEC_DIRS RO_EXEC_UID RO_EXEC_GID RO_EXEC_NET
        exec "$@"
    '\'' sh "$@"
' sh "$@"
