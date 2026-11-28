#!/bin/sh
# Fake Wine transport controls only the runner's verdict logic, never GPU validation coverage.
set -eu
root=$1
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT HUP INT TERM
printf 'synthetic placeholder\n' > "$scratch/probe.exe"
cat > "$scratch/wine" <<'WINE'
#!/bin/sh
[ "${1:-}" = --version ] && { echo 'synthetic runner control'; exit 0; }
case "$CONTROL_VERDICT" in
    error) echo 'result ERROR (API failure or timeout)' ;;
    abort) echo 'result PASS'; echo 'Resource deadlock avoided' >&2 ;;
    vuid) echo 'result PASS'; echo 'Validation Error: synthetic VUID control' >&2 ;;
    pass) echo 'result PASS' ;;
esac
exit 0
WINE
chmod +x "$scratch/wine"
for mode in error abort vuid pass; do
    rc=0
    CONTROL_VERDICT=$mode HARNESS_PE_WINE="$scratch/wine" "$root/tests/runtime/run_wine_vk_validation.sh" \
        "$scratch/prefix" clean "$scratch/probe.exe" > "$scratch/log" 2>&1 || rc=$?
    [ "$rc" -eq 77 ] && exit 77
    if [ "$mode" = pass ]; then
        [ "$rc" -eq 0 ] || { cat "$scratch/log"; exit 1; }
    else
        [ "$rc" -ne 0 ] || { echo "runner incorrectly accepted $mode"; cat "$scratch/log"; exit 1; }
    fi
done
echo 'runner verdict controls PASS'
