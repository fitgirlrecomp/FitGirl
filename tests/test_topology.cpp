#include <harness/sysfs.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "topology.hpp"

namespace fs = std::filesystem;
using Cpus = std::vector<unsigned>;
using harness::sysfs::parse_cpu_list;

namespace {

const fs::path fixtures = fs::path(HARNESS_TEST_FIXTURES) / "sysfs";
const fs::path ryzen = fixtures / "ryzen5-4500";
const fs::path synthetic = fixtures / "synthetic-2pkg-adjacent-smt";

topology::Snapshot read(const fs::path& root) {
    auto s = topology::read_snapshot(root / "sys", root / "proc");
    REQUIRE_MESSAGE(s.has_value(), (s ? "" : s.error().message));
    return std::move(*s);
}

const topology::Hypothesis& find_h(const std::vector<topology::Hypothesis>& hs,
                                   const std::string& id) {
    const auto it = std::ranges::find(hs, id, &topology::Hypothesis::id);
    REQUIRE(it != hs.end());
    return *it;
}

const topology::CacheDomains& find_cache(const topology::Derived& d, const std::string& name) {
    const auto it = std::ranges::find(d.caches, name, &topology::CacheDomains::name);
    REQUIRE(it != d.caches.end());
    return *it;
}

// Writable copy of a fixture, for mutation tests.
fs::path copy_fixture(const fs::path& from, const char* name) {
    const fs::path to = fs::path(HARNESS_TEST_TMP) / "topology" / name;
    fs::remove_all(to);
    fs::create_directories(to.parent_path());
    fs::copy(from, to, fs::copy_options::recursive);
    for (const auto& e : fs::recursive_directory_iterator(to)) {
        fs::permissions(e.path(), fs::perms::owner_write, fs::perm_options::add);
    }
    return to;
}

void overwrite(const fs::path& p, const std::string& text) {
    std::ofstream f(p, std::ios::trunc);
    f << text << '\n';
}

// `lscpu -e=CPU,CORE,SOCKET,NODE,CACHE` on the fixture machine (util-linux 2.41.5).
constexpr const char* ryzen_lscpu = "CPU CORE SOCKET NODE L1d:L1i:L2:L3\n"
                                    "  0    0      0    0 0:0:0:0\n"
                                    "  1    1      0    0 1:1:1:0\n"
                                    "  2    2      0    0 2:2:2:0\n"
                                    "  3    3      0    0 4:4:4:1\n"
                                    "  4    4      0    0 5:5:5:1\n"
                                    "  5    5      0    0 6:6:6:1\n"
                                    "  6    0      0    0 0:0:0:0\n"
                                    "  7    1      0    0 1:1:1:0\n"
                                    "  8    2      0    0 2:2:2:0\n"
                                    "  9    3      0    0 4:4:4:1\n"
                                    " 10    4      0    0 5:5:5:1\n"
                                    " 11    5      0    0 6:6:6:1\n";

} // namespace

TEST_CASE("topology: cpu list parser (as used for every *_list file)") {
    CHECK(parse_cpu_list("0-2,6-8").value() == Cpus{0, 1, 2, 6, 7, 8});
    CHECK(parse_cpu_list("3-5,9-11\n").value() == Cpus{3, 4, 5, 9, 10, 11});
    CHECK(parse_cpu_list("7").value() == Cpus{7});
    CHECK(parse_cpu_list("0,6").value() == Cpus{0, 6});
    CHECK(parse_cpu_list("").value().empty()); // e.g. the `offline` file with nothing offline
    CHECK_FALSE(parse_cpu_list("2-0").has_value());
    CHECK_FALSE(parse_cpu_list("0-2,2").has_value());
    CHECK_FALSE(parse_cpu_list("0-").has_value());
    CHECK_FALSE(parse_cpu_list("-1").has_value());
    CHECK_FALSE(parse_cpu_list("0,,1").has_value());
    CHECK_FALSE(parse_cpu_list("x").has_value());
    CHECK_FALSE(parse_cpu_list("0-2 6-8").has_value());
    CHECK_FALSE(parse_cpu_list("fff").has_value()); // a hex mask file is not a list
}

TEST_CASE("topology: cache size parsing") {
    CHECK(topology::parse_cache_size("32K").value() == 32U * 1024U);
    CHECK(topology::parse_cache_size("4096K\n").value() == 4096U * 1024U);
    CHECK(topology::parse_cache_size("1M").value() == 1024U * 1024U);
    CHECK(topology::parse_cache_size("2G").value() == 2ULL << 30U);
    CHECK(topology::parse_cache_size("512").value() == 512U);
    CHECK_FALSE(topology::parse_cache_size("").has_value());
    CHECK_FALSE(topology::parse_cache_size("K").has_value());
    CHECK_FALSE(topology::parse_cache_size("12X").has_value());
    CHECK_FALSE(topology::parse_cache_size("-1K").has_value());
    CHECK_FALSE(topology::parse_cache_size("17179869184G").has_value()); // 2^34 GiB overflows
    CHECK(topology::cache_name(1, "Data") == "L1d");
    CHECK(topology::cache_name(1, "Instruction") == "L1i");
    CHECK(topology::cache_name(3, "Unified") == "L3");
}

TEST_CASE("topology: Ryzen 5 4500 fixture") {
    const auto s = read(ryzen);
    CHECK(s.errors.empty());
    CHECK(s.online == Cpus{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11});
    CHECK(s.possible == s.online);
    CHECK(s.cpus.size() == 12);
    CHECK(s.cpuinfo_processors == 12);
    CHECK(s.proc.at("cpuinfo/processor0/model name") == "AMD Ryzen 5 4500 6-Core Processor");
    CHECK(s.sys.at("devices/system/cpu/smt/active") == "1");

    const auto d = topology::derive(s);
    CHECK(d.missing.empty());
    CHECK(d.packages == 1);
    CHECK(d.nodes == 1);
    CHECK(d.cores == 6);
    CHECK(d.logical == 12);
    CHECK(d.smt_groups == std::vector<Cpus>{{0, 6}, {1, 7}, {2, 8}, {3, 9}, {4, 10}, {5, 11}});

    const auto& l3 = find_cache(d, "L3");
    CHECK(l3.partition);
    REQUIRE(l3.domains.size() == 2);
    CHECK(l3.domains[0].cpus == Cpus{0, 1, 2, 6, 7, 8});
    CHECK(l3.domains[1].cpus == Cpus{3, 4, 5, 9, 10, 11});
    CHECK(l3.domains[0].cores == 3);
    CHECK(l3.domains[0].size_bytes == 4096U * 1024U);
    CHECK(find_cache(d, "L2").domains.size() == 6);
    CHECK(find_cache(d, "L1d").domains.size() == 6);

    // core_id is not contiguous on this part (0,1,2,4,5,6); core_index is.
    REQUIRE(d.cpu_map.size() == 12);
    CHECK(d.cpu_map[3].core_id == 4);
    CHECK(d.cpu_map[3].core_index == 3);
    CHECK(d.cpu_map[11].core_id == 6);
    CHECK(d.cpu_map[11].core_index == 5);
    CHECK(d.cpu_map[11].l3_domain == 1U);
    CHECK(d.cpu_map[6].l3_domain == 0U);

    const auto hs = topology::evaluate(d);
    for (const char* id : {"H1", "H2", "H3"}) {
        INFO(id);
        CHECK(find_h(hs, id).verdict == "consistent");
        CHECK(find_h(hs, id).contradicted_by.empty());
    }
}

TEST_CASE("topology: synthetic fixture with a different layout contradicts H1-H3") {
    const auto s = read(synthetic);
    CHECK(s.errors.empty());
    CHECK(s.possible.size() == 16);
    CHECK(s.online.size() == 15);
    REQUIRE(s.cpus.size() == 16);
    CHECK_FALSE(s.cpus[15].online);
    CHECK_FALSE(s.cpus[15].core_id.has_value()); // offline: no topology directory

    const auto d = topology::derive(s);
    CHECK(d.missing.empty()); // the offline CPU is not missing data
    CHECK(d.packages == 2);
    CHECK(d.nodes == 2);
    CHECK(d.cores == 8);
    CHECK(d.logical == 15);
    CHECK(d.smt_groups.front() == Cpus{0, 1});
    CHECK(d.smt_groups.back() == Cpus{14});

    const auto& l3 = find_cache(d, "L3");
    CHECK(l3.partition);
    REQUIRE(l3.domains.size() == 2);
    CHECK(l3.domains[0].cpus == Cpus{0, 1, 2, 3, 4, 5, 6, 7});
    CHECK(l3.domains[0].cores == 4);
    CHECK(l3.domains[1].cpus.size() == 7);

    const auto hs = topology::evaluate(d);
    const auto& h1 = find_h(hs, "H1");
    CHECK(h1.verdict == "contradicted");
    CHECK(h1.contradicted_by.size() == 4); // packages, nodes, cores, logical CPUs
    CHECK(find_h(hs, "H2").verdict == "contradicted");
    const auto& h3 = find_h(hs, "H3");
    CHECK(h3.verdict == "contradicted");
    CHECK(std::ranges::any_of(h3.contradicted_by, [](const std::string& m) {
        return m == "SMT group 0-1: sibling of 0 is 1, not 6";
    }));
    CHECK(std::ranges::any_of(h3.contradicted_by, [](const std::string& m) {
        return m == "SMT group 14 has 1 logical CPUs";
    }));
}

TEST_CASE("topology: H2 is contradicted by one L3 covering every CPU") {
    const auto root = copy_fixture(ryzen, "single-l3");
    for (unsigned c = 0; c < 12; ++c) {
        overwrite(root / "sys/devices/system/cpu" / ("cpu" + std::to_string(c)) /
                      "cache/index3/shared_cpu_list",
                  "0-11");
    }
    const auto d = topology::derive(read(root));
    const auto hs = topology::evaluate(d);
    const auto& h2 = find_h(hs, "H2");
    CHECK(h2.verdict == "contradicted");
    CHECK(std::ranges::any_of(h2.contradicted_by, [](const std::string& m) {
        return m == "one L3 domain covers all 12 logical CPUs";
    }));
}

TEST_CASE("topology: inconsistent shared_cpu_lists leave H2 undetermined") {
    const auto root = copy_fixture(ryzen, "overlap-l3");
    overwrite(root / "sys/devices/system/cpu/cpu3/cache/index3/shared_cpu_list", "0-3,6-8");
    const auto d = topology::derive(read(root));
    CHECK_FALSE(find_cache(d, "L3").partition);
    CHECK(find_h(topology::evaluate(d), "H2").verdict == "undetermined");
}

TEST_CASE("topology: missing topology files make hypotheses undetermined, not consistent") {
    const auto root = copy_fixture(ryzen, "missing-core-id");
    fs::remove(root / "sys/devices/system/cpu/cpu4/topology/core_id");
    const auto s = read(root);
    CHECK(s.errors.empty()); // absent is not a read error
    const auto d = topology::derive(s);
    REQUIRE(d.missing.size() == 1);
    CHECK(d.missing[0].starts_with("cpu4:"));
    for (const auto& h : topology::evaluate(d)) {
        INFO(h.id);
        CHECK(h.verdict == "undetermined");
    }
}

TEST_CASE("topology: malformed sysfs values are recorded as errors") {
    const auto root = copy_fixture(ryzen, "malformed");
    overwrite(root / "sys/devices/system/cpu/cpu2/topology/core_id", "two");
    overwrite(root / "sys/devices/system/cpu/cpu2/cache/index3/size", "4096Q");
    const auto s = read(root);
    CHECK(s.errors.size() == 2);
    CHECK(s.sys.at("devices/system/cpu/cpu2/topology/core_id") == "two"); // raw text kept
    CHECK_FALSE(topology::derive(s).missing.empty());
}

TEST_CASE("topology: unreadable online list is a hard error") {
    const auto root = copy_fixture(ryzen, "no-online");
    fs::remove(root / "sys/devices/system/cpu/online");
    CHECK_FALSE(topology::read_snapshot(root / "sys", root / "proc").has_value());
    overwrite(root / "sys/devices/system/cpu/online", "0-11,3");
    CHECK_FALSE(topology::read_snapshot(root / "sys", root / "proc").has_value());
}

TEST_CASE("topology: start/end control detects hotplug-like changes") {
    CHECK(topology::diff(read(ryzen), read(ryzen)).empty());
    CHECK_FALSE(topology::diff(read(ryzen), read(synthetic)).empty());

    const auto root = copy_fixture(ryzen, "hotplug");
    const auto before = read(root);
    overwrite(root / "sys/devices/system/cpu/online", "0-10");
    overwrite(root / "sys/devices/system/cpu/cpu11/online", "0");
    fs::remove_all(root / "sys/devices/system/cpu/cpu11/topology");
    const auto after = read(root);
    const auto d = topology::diff(before, after);
    CHECK(std::ranges::find(d, R"(changed devices/system/cpu/online: "0-11" -> "0-10")") !=
          d.end());
    CHECK(std::ranges::find(d, "removed devices/system/cpu/cpu11/topology/core_id") != d.end());
}

TEST_CASE("topology: lscpu cross-check agrees on the fixture and detects a change") {
    const auto s = read(ryzen);
    const auto d = topology::derive(s);
    const auto t = topology::parse_lscpu(ryzen_lscpu);
    REQUIRE_MESSAGE(t.has_value(), (t ? "" : t.error().message));
    CHECK(t->cache_names == std::vector<std::string>{"L1d", "L1i", "L2", "L3"});
    REQUIRE(t->rows.size() == 12);

    const auto checks = topology::compare_lscpu(*t, s, d);
    REQUIRE(checks.size() == 7);
    for (const auto& c : checks) {
        INFO(c.column);
        CHECK(c.agree);
        CHECK(c.differences.empty());
        // lscpu renumbers cores 0-5; sysfs core_id is 0,1,2,4,5,6.
        CHECK(c.same_numbers == (c.column != "CORE"));
    }

    std::string moved = ryzen_lscpu;
    const std::string row3 = "  3    3      0    0 4:4:4:1\n";
    moved.replace(moved.find(row3), row3.size(), "  3    3      0    0 4:4:4:0\n");
    const auto t2 = topology::parse_lscpu(moved);
    REQUIRE(t2.has_value());
    const auto c2 = topology::compare_lscpu(*t2, s, d);
    const auto l3 = std::ranges::find(c2, "L3", &topology::ColumnCheck::column);
    REQUIRE(l3 != c2.end());
    CHECK_FALSE(l3->agree);
    CHECK_FALSE(l3->differences.empty());
}

TEST_CASE("topology: lscpu parser edge cases") {
    const auto offline = topology::parse_lscpu("CPU CORE SOCKET NODE L1d:L2\n"
                                               "  0    0      0    0 0:0\n"
                                               "  1    -      -    - -\n");
    REQUIRE(offline.has_value());
    REQUIRE(offline->rows.size() == 2);
    CHECK_FALSE(offline->rows[1].core.has_value());
    CHECK(offline->rows[1].caches.size() == 2);
    CHECK_FALSE(offline->rows[1].caches[0].has_value());

    CHECK(topology::parse_lscpu("CPU CORE SOCKET NODE\n0 0 0 0\n").has_value());
    CHECK_FALSE(topology::parse_lscpu("").has_value());
    CHECK_FALSE(topology::parse_lscpu("CPU SOCKET CORE NODE\n0 0 0 0\n").has_value());
    CHECK_FALSE(topology::parse_lscpu("CPU CORE SOCKET NODE\n0 0 0\n").has_value());
    CHECK_FALSE(topology::parse_lscpu("CPU CORE SOCKET NODE L1d:L2\n0 0 0 0 0\n").has_value());
    CHECK_FALSE(topology::parse_lscpu("CPU CORE SOCKET NODE\nx 0 0 0\n").has_value());
}

TEST_CASE("topology: record JSON keeps raw text beside parsed values") {
    const auto s = read(ryzen);
    const auto j = topology::to_json(s);
    const auto* cpus = j.find("cpus");
    REQUIRE(cpus != nullptr);
    const auto& cpu5 = std::get<harness::json::Array>(cpus->storage()).at(5);
    const auto* topo = cpu5.find("topology");
    REQUIRE(topo != nullptr);
    REQUIRE(topo->find("raw") != nullptr);
    const auto* raw_core_id = topo->find("raw")->find("core_id");
    REQUIRE(raw_core_id != nullptr);
    CHECK(std::get<std::string>(raw_core_id->storage()) == "6");
    CHECK(std::get<std::int64_t>(topo->find("core_id")->storage()) == 6);
    CHECK(harness::json::serialize(j).has_value());
    CHECK(harness::json::serialize(topology::to_json(topology::derive(s))).has_value());
}

TEST_CASE("topology: missing data keeps contradictions already found (review WS-D #1)") {
    const auto root = copy_fixture(synthetic, "synthetic-missing-core-id");
    fs::remove(root / "sys/devices/system/cpu/cpu4/topology/core_id");
    const auto hs = topology::evaluate(topology::derive(read(root)));
    const auto& h1 = find_h(hs, "H1");
    CHECK(h1.verdict == "undetermined"); // counts from partial data are not trusted
    CHECK_FALSE(h1.missing.empty());
    CHECK(std::ranges::any_of(h1.contradicted_by, [](const std::string& m) {
        return m == "packages: observed 2, hypothesised 1";
    }));
    const auto j = topology::to_json(hs);
    const auto& first = std::get<harness::json::Array>(j.storage()).at(0);
    CHECK(first.find("contradicted_by") != nullptr);
    CHECK(first.find("missing") != nullptr);
}

TEST_CASE("topology: missing NUMA nodes leave H2 and H3 determined (review WS-D #2)") {
    const auto root = copy_fixture(ryzen, "no-nodes");
    fs::remove_all(root / "sys/devices/system/node");
    const auto d = topology::derive(read(root));
    CHECK(d.missing.empty());
    CHECK(d.missing_nodes.size() == 1);
    const auto hs = topology::evaluate(d);
    CHECK(find_h(hs, "H1").verdict == "undetermined");
    CHECK(find_h(hs, "H2").verdict == "consistent");
    CHECK(find_h(hs, "H3").verdict == "consistent");
}

TEST_CASE("topology: cache size disagreement within a domain is flagged (review WS-D #5)") {
    const auto root = copy_fixture(ryzen, "l3-size-mismatch");
    overwrite(root / "sys/devices/system/cpu/cpu6/cache/index3/size", "8192K");
    const auto d = topology::derive(read(root));
    const auto& l3 = find_cache(d, "L3");
    CHECK(l3.size_mismatch);
    CHECK(l3.domains[0].size_bytes == 4096U * 1024U); // lowest-numbered member kept
    CHECK_FALSE(find_cache(topology::derive(read(ryzen)), "L3").size_mismatch);
}

TEST_CASE("topology: lscpu listing a CPU unknown to sysfs disagrees") {
    const auto s = read(ryzen);
    const auto d = topology::derive(s);
    const auto t =
        topology::parse_lscpu(std::string(ryzen_lscpu) + " 12    6      0    0 7:7:7:1\n");
    REQUIRE(t.has_value());
    const auto checks = topology::compare_lscpu(*t, s, d);
    for (const auto& c : checks) {
        INFO(c.column);
        CHECK_FALSE(c.agree);
        CHECK(std::ranges::find(c.differences, "cpu12: in lscpu only") != c.differences.end());
    }
}
