#!/usr/bin/env bash
# Copies the sysfs/procfs text files that tools/topology reads into a fixture directory.
# Read-only on the live system; unprivileged. /proc/cpuinfo is trimmed to the identity
# fields the tool parses (no flags, no "cpu MHz", which changes between reads).
# Usage: tests/fixtures/sysfs/capture.sh <fixture-dir>     e.g. .../ryzen5-4500
set -euo pipefail

out="${1:?usage: capture.sh <fixture-dir>}"
if [[ -e "${out}" ]]; then
    echo "error: ${out} exists; fixtures are not overwritten" >&2
    exit 1
fi

copy() { # <path under /> ; missing files are skipped, as the tool treats them as absent
    local src="/$1"
    if [[ -f "${src}" && -r "${src}" ]]; then
        mkdir -p "${out}/$(dirname "$1")"
        cat "${src}" >"${out}/$1"
    fi
}

cpu=sys/devices/system/cpu
for f in online possible present offline smt/active smt/control; do
    copy "${cpu}/${f}"
done
for d in /"${cpu}"/cpu[0-9]*; do
    n="${d##*/}"
    copy "${cpu}/${n}/online"
    for f in physical_package_id die_id cluster_id core_id core_cpus_list thread_siblings_list \
             core_siblings_list die_cpus_list cluster_cpus_list package_cpus_list; do
        copy "${cpu}/${n}/topology/${f}"
    done
    for idx in "${d}"/cache/index[0-9]*; do
        i="${idx##*/}"
        for f in level type size shared_cpu_list coherency_line_size ways_of_associativity \
                 number_of_sets id; do
            copy "${cpu}/${n}/cache/${i}/${f}"
        done
    done
    for f in scaling_driver scaling_governor cpuinfo_min_freq cpuinfo_max_freq; do
        copy "${cpu}/${n}/cpufreq/${f}"
    done
done
for d in /sys/devices/system/node/node[0-9]*; do
    copy "sys/devices/system/node/${d##*/}/cpulist"
done

mkdir -p "${out}/proc"
grep -E '^(processor|vendor_id|cpu family|model|model name|stepping|microcode)[[:space:]]*:|^$' \
    /proc/cpuinfo >"${out}/proc/cpuinfo"

{
    echo "captured_utc: $(date -u +%FT%TZ)"
    echo "kernel: $(uname -r)"
    echo "cpu: $(grep -m1 '^model name' /proc/cpuinfo | cut -d: -f2- | sed 's/^ //')"
} >"${out}/CAPTURE.txt"
echo "captured into ${out}"
