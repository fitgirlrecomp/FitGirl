#pragma once

// E7a: static CPU topology from sysfs and /proc/cpuinfo. Inventory only, no timing.
// Protocol: docs/experiments/E7a-cpu-topology.md. Record schema: phase0.e7a.v1.

#include <harness/error.hpp>
#include <harness/json.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace topology {

inline constexpr std::string_view schema = "phase0.e7a.v1";

// File contents keyed by path relative to the root they were read from, e.g.
// "devices/system/cpu/cpu0/topology/core_id". Files that do not exist are absent.
using RawFiles = std::map<std::string, std::string>;

struct Cache {
    unsigned index = 0; // cache/index<N>
    std::optional<std::int64_t> level;
    std::string type; // "Data", "Instruction", "Unified" (raw)
    std::optional<std::uint64_t> size_bytes;
    std::optional<std::vector<unsigned>> shared_cpus;
    std::optional<std::int64_t> coherency_line_size;
    std::optional<std::int64_t> ways_of_associativity;
    std::optional<std::int64_t> number_of_sets;
    std::optional<std::int64_t> id; // cache/index<N>/id (not in every kernel)
};

struct Cpu {
    unsigned cpu = 0;
    bool online = false; // from the top-level `online` list
    std::optional<std::int64_t> package;
    std::optional<std::int64_t> die;
    std::optional<std::int64_t> core_id;
    std::optional<std::vector<unsigned>> thread_siblings;
    std::vector<Cache> caches;
    std::optional<std::int64_t> cpuinfo_min_khz;
    std::optional<std::int64_t> cpuinfo_max_khz;
};

struct Node {
    unsigned node = 0;
    std::optional<std::vector<unsigned>> cpus;
};

// One reading of every file the tool uses. Parsed values never replace the raw text: the
// raw maps are what the start/end control compares.
struct Snapshot {
    RawFiles sys;  // relative to the sysfs root
    RawFiles proc; // "cpuinfo/processor<K>/<field>" for the identity fields of /proc/cpuinfo
    std::vector<unsigned> online;
    std::vector<unsigned> possible;
    std::vector<unsigned> present;
    std::vector<Cpu> cpus; // one per cpu<N> directory, ascending
    std::vector<Node> nodes;
    std::size_t cpuinfo_processors = 0;
    std::vector<std::string> errors; // read or parse problems; never silently dropped
};

// Fails only if the cpu directory cannot be listed or `online` cannot be read; every other
// problem is recorded in Snapshot::errors.
[[nodiscard]] harness::Result<Snapshot> read_snapshot(const std::filesystem::path& sysfs_root,
                                                      const std::filesystem::path& proc_root);

// "4096K" -> 4194304. Plain digits are bytes; K, M, G are powers of 1024 (sysfs cache size).
[[nodiscard]] harness::Result<std::uint64_t> parse_cache_size(std::string_view s);

// "L1d", "L1i", "L2", "L3" (type Data/Instruction/Unified).
[[nodiscard]] std::string cache_name(std::int64_t level, std::string_view type);

// Differences between the raw maps of two snapshots: "changed <path>: \"a\" -> \"b\"",
// "added <path>", "removed <path>". Empty if identical.
[[nodiscard]] std::vector<std::string> diff(const Snapshot& a, const Snapshot& b);

struct Domain {
    std::vector<unsigned> cpus;
    std::size_t cores = 0;        // distinct physical cores among `cpus`
    std::uint64_t size_bytes = 0; // lowest-numbered member reporting a size; 0 if none
};

struct CacheDomains {
    std::int64_t level = 0;
    std::string type;
    std::string name;
    std::vector<Domain> domains; // ordered by lowest CPU
    // Every reporting CPU lists itself and the domains are disjoint, i.e. the
    // shared_cpu_lists form a partition of the reporting CPUs.
    bool partition = true;
    bool size_mismatch = false; // domain members report different sizes (first kept)
};

struct CpuMapEntry {
    unsigned cpu = 0;
    std::size_t core_index = 0; // cores numbered by their lowest CPU, from 0
    std::int64_t package = 0;
    std::int64_t core_id = 0; // raw sysfs core_id (not necessarily contiguous)
    std::optional<std::size_t> l3_domain;
};

struct Derived {
    std::size_t packages = 0;
    std::size_t nodes = 0;           // node<N> directories
    std::size_t nodes_with_cpus = 0; // nodes whose cpulist is non-empty
    std::size_t cores = 0;
    std::size_t logical = 0;                       // online CPUs
    std::vector<std::vector<unsigned>> smt_groups; // distinct thread_siblings_list sets
    std::vector<CacheDomains> caches;              // ordered by level, then name
    std::vector<CpuMapEntry> cpu_map;              // online CPUs with complete topology
    std::vector<std::string> missing;              // per-CPU topology data absent
    std::vector<std::string> missing_nodes;        // NUMA node data absent (H1 only)
};

[[nodiscard]] Derived derive(const Snapshot& s);

struct Hypothesis {
    std::string id;
    std::string statement;
    std::string verdict; // "consistent", "contradicted" or "undetermined"
    harness::json::Value hypothesised;
    harness::json::Value observed;
    std::vector<std::string> contradicted_by;
    // Data the hypothesis needs but is absent or inconsistent. Non-empty means
    // "undetermined" even if contradicted_by is non-empty: counts from partial data can be
    // wrong in either direction. Both lists are always recorded.
    std::vector<std::string> missing;
};

// H1: 1 package, 1 NUMA node, 6 cores, 12 logical CPUs.
// H2: L3 split into 2 domains of 3 cores (6 logical CPUs) each.
// H3: SMT siblings are numbered n and n+6.
[[nodiscard]] std::vector<Hypothesis> evaluate(const Derived& d);

// Output of `lscpu -e=CPU,CORE,SOCKET,NODE,CACHE`.
struct LscpuRow {
    unsigned cpu = 0;
    std::optional<std::int64_t> core;
    std::optional<std::int64_t> socket;
    std::optional<std::int64_t> node;
    std::vector<std::optional<std::int64_t>> caches; // in the order of LscpuTable::cache_names
};

struct LscpuTable {
    std::vector<std::string> cache_names; // from the header, e.g. {"L1d","L1i","L2","L3"}
    std::vector<LscpuRow> rows;
};

[[nodiscard]] harness::Result<LscpuTable> parse_lscpu(std::string_view text);

struct ColumnCheck {
    std::string column;        // "CORE", "SOCKET", "NODE", "L3", ...
    bool agree = false;        // same grouping of CPUs as sysfs
    bool same_numbers = false; // and the same numeric labels
    std::vector<std::string> differences;
};

// Compares groupings (which CPUs share a label), not labels: lscpu renumbers cores, so a
// numeric mismatch alone is not a disagreement. Recorded separately as same_numbers.
[[nodiscard]] std::vector<ColumnCheck> compare_lscpu(const LscpuTable& t, const Snapshot& s,
                                                     const Derived& d);

[[nodiscard]] harness::json::Value to_json(const Snapshot& s);
[[nodiscard]] harness::json::Value to_json(const Derived& d);
[[nodiscard]] harness::json::Value to_json(const std::vector<Hypothesis>& hs);
[[nodiscard]] harness::json::Value to_json(const std::vector<ColumnCheck>& cs);

} // namespace topology
