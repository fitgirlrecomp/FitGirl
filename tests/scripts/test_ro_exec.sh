#!/bin/sh
# Tests for scripts/ro-exec.sh and scripts/wine-xbox-drives.sh on a scratch directory.
#   test_ro_exec.sh REPO_DIR SCRATCH_DIR
# Exit 0 pass, 1 fail, 77 skip (unprivileged user namespaces unavailable).
set -u
repo=$1 tmp=$2
rm -rf "$tmp" && mkdir -p "$tmp/ro/sub" "$tmp/rw" "$tmp/prefix/dosdevices" || exit 1
echo original > "$tmp/ro/file"
ln -s "$tmp/ro/file" "$tmp/rw/link"
if ! unshare --user --map-root-user true 2>/dev/null; then echo "SKIP: no user namespaces"; exit 77; fi
fail=0
check() { if [ "$2" = "$3" ]; then echo "ok $1"; else echo "FAIL $1: got '$2' expected '$3'"; fail=1; fi; }

out=$("$repo/scripts/ro-exec.sh" --ro "$tmp/ro" -- sh -c '
    id -u
    echo changed > "$1/ro/file" 2>/dev/null && echo wrote || echo refused
    echo changed > "$1/rw/link" 2>/dev/null && echo wrote-link || echo refused-link
    touch "$1/ro/sub/new" 2>/dev/null && echo created || echo refused-create
    echo ok > "$1/rw/out" && echo wrote-rw
    printf "%s|" "$2"' sh "$tmp" "two words" 2>/dev/null)
check "runs as the caller's uid" "$(echo "$out" | sed -n 1p)" "$(id -u)"
check "write refused" "$(echo "$out" | sed -n 2p)" refused
check "write through a symlink refused" "$(echo "$out" | sed -n 3p)" refused-link
check "create refused" "$(echo "$out" | sed -n 4p)" refused-create
check "writable dir still writable" "$(echo "$out" | sed -n 5p)" wrote-rw
check "arguments preserved" "$(echo "$out" | sed -n 6p)" "two words|"
check "original untouched" "$(cat "$tmp/ro/file")" original
check "no file created" "$(ls "$tmp/ro/sub" | wc -l)" 0

"$repo/scripts/ro-exec.sh" -- true 2>/dev/null; check "usage error without --ro" "$?" 64
# No network by default (the title's crash reporter uploads minidumps): only loopback exists and
# a connection to an outside address fails; --allow-network is the explicit opt-out.
net=$("$repo/scripts/ro-exec.sh" --ro "$tmp/ro" -- sh -c 'ls /sys/class/net | tr "\n" " "' 2>/dev/null)
check "only loopback inside" "$net" "lo "
"$repo/scripts/ro-exec.sh" --ro "$tmp/ro" -- bash -c 'exec 3<>/dev/tcp/1.1.1.1/443' 2>/dev/null
check "outside connection fails" "$([ $? -ne 0 ] && echo failed)" failed
# Every descendant inherits the namespace: a grandchild, and a detached child (setsid) that
# outlives the command, are in the same isolated network namespace, not the host's.
host_ns=$(readlink /proc/self/ns/net)
inner=$("$repo/scripts/ro-exec.sh" --ro "$tmp/ro" -- sh -c 'readlink /proc/self/ns/net; sh -c "readlink /proc/self/ns/net; bash -c \"exec 3<>/dev/tcp/1.1.1.1/443\" 2>/dev/null && echo grandchild-connected || echo grandchild-blocked"' 2>/dev/null)
check "command's netns differs from the host's" "$([ "$(echo "$inner" | sed -n 1p)" != "$host_ns" ] && echo isolated)" isolated
check "grandchild in the same netns" "$([ "$(echo "$inner" | sed -n 2p)" = "$(echo "$inner" | sed -n 1p)" ] && echo same)" same
check "grandchild cannot connect" "$(echo "$inner" | sed -n 3p)" grandchild-blocked
"$repo/scripts/ro-exec.sh" --ro "$tmp/ro" -- sh -c "setsid sh -c 'sleep 1; readlink /proc/self/ns/net > \"$tmp/rw/late-ns\"; bash -c \"exec 3<>/dev/tcp/1.1.1.1/443\" 2>/dev/null && echo connected >> \"$tmp/rw/late-ns\" || echo blocked >> \"$tmp/rw/late-ns\"' &" 2>/dev/null
for _ in 1 2 3 4 5 6; do [ -s "$tmp/rw/late-ns" ] && [ "$(wc -l < "$tmp/rw/late-ns")" -ge 2 ] && break; sleep 1; done
check "detached child outliving the command is isolated" "$([ "$(sed -n 1p "$tmp/rw/late-ns" 2>/dev/null)" != "$host_ns" ] && sed -n 2p "$tmp/rw/late-ns")" blocked
net=$("$repo/scripts/ro-exec.sh" --allow-network --ro "$tmp/ro" -- sh -c 'ls /sys/class/net | wc -l' 2>/dev/null)
check "--allow-network keeps the host network" "$([ "$net" -ge 1 ] && echo kept)" kept
"$repo/scripts/wine-xbox-drives.sh" "$tmp/prefix" "g=$tmp/ro" "t=$tmp/rw" >/dev/null
check "g: mapped" "$(readlink "$tmp/prefix/dosdevices/g:")" "$(cd "$tmp/ro" && pwd -P)"
check "t: mapped" "$(readlink "$tmp/prefix/dosdevices/t:")" "$(cd "$tmp/rw" && pwd -P)"
"$repo/scripts/wine-xbox-drives.sh" "$tmp/prefix" "c=$tmp/rw" 2>/dev/null; check "c: refused" "$?" 64
exit $fail
