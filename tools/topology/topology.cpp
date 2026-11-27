#include "topology.hpp"

#include <harness/sysfs.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <limits>
#include <set>
#include <span>
#include <system_error>
#include <tuple>
#include <utility>

namespace topology {

namespace fs = std::filesystem;
namespace json = harness::json;
namespace sysfs = harness::sysfs;
using harness::Result;

namespace {

constexpr std::string_view cpu_dir = "devices/system/cpu";
constexpr std::string_view node_dir = "devices/system/node";

// ---------------------------------------------------------------------------------------
// Reading

// Reads <root>/<rel> into files[rel]. Returns nullptr if the file does not exist (not an
// error: offline CPUs and older kernels lack some files) or cannot be read (recorded).
const std::string* read_into(const fs::path& root, const std::string& rel, RawFiles& files,
                             std::vector<std::string>& errors) {
    auto text = sysfs::read_text(root / rel);
    if (!text) {
        std::error_code ec;
        if (fs::exists(root / rel, ec) || ec) {
            errors.push_back(text.error().message);
        }
        return nullptr;
    }
    const auto it = files.insert_or_assign(rel, std::move(*text)).first;
    return &it->second;
}

class Reader {
public:
    Reader(fs::path root, Snapshot& s) : root_(std::move(root)), s_(&s) {}

    const std::string* raw(const std::string& rel) {
        return read_into(root_, rel, s_->sys, s_->errors);
    }

    std::optional<std::int64_t> integer(const std::string& rel) {
        const std::string* t = raw(rel);
        if (t == nullptr) {
            return std::nullopt;
        }
        auto v = sysfs::parse_int(*t);
        if (!v) {
            s_->errors.push_back(std::format("{}: {}", rel, v.error().message));
            return std::nullopt;
        }
        return *v;
    }

    std::optional<std::vector<unsigned>> cpu_list(const std::string& rel) {
        const std::string* t = raw(rel);
        if (t == nullptr) {
            return std::nullopt;
        }
        auto v = sysfs::parse_cpu_list(*t);
        if (!v) {
            s_->errors.push_back(std::format("{}: {}", rel, v.error().message));
            return std::nullopt;
        }
        return std::move(*v);
    }

    // N of every <dir>/<prefix>N entry, ascending. A missing directory yields no entries.
    // Local generalisation of harness::sysfs::list_cpu_dirs (candidate for promotion).
    std::vector<unsigned> numbered_entries(const std::string& rel_dir, std::string_view prefix) {
        const fs::path dir = root_ / rel_dir;
        std::vector<unsigned> out;
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) {
            if (ec && ec != std::errc::no_such_file_or_directory) {
                s_->errors.push_back(std::format("stat {}: {}", dir.string(), ec.message()));
            }
            return out;
        }
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = it->path().filename().string();
            if (!name.starts_with(prefix) || name.size() == prefix.size()) {
                continue;
            }
            auto n = sysfs::parse_u64(std::string_view(name).substr(prefix.size()));
            if (n && *n <= std::numeric_limits<unsigned>::max()) {
                out.push_back(static_cast<unsigned>(*n));
            }
        }
        if (ec) {
            s_->errors.push_back(std::format("list {}: {}", dir.string(), ec.message()));
        }
        std::ranges::sort(out);
        return out;
    }

private:
    fs::path root_;
    Snapshot* s_; // not owned; outlives the Reader
};

Cache read_cache(Reader& r, Snapshot& s, const std::string& base, unsigned index) {
    const std::string p = std::format("{}/cache/index{}/", base, index);
    Cache k;
    k.index = index;
    k.level = r.integer(p + "level");
    if (const std::string* t = r.raw(p + "type"); t != nullptr) {
        k.type = *t;
    }
    if (const std::string* t = r.raw(p + "size"); t != nullptr) {
        auto bytes = parse_cache_size(*t);
        if (bytes) {
            k.size_bytes = *bytes;
        } else {
            s.errors.push_back(std::format("{}size: {}", p, bytes.error().message));
        }
    }
    k.shared_cpus = r.cpu_list(p + "shared_cpu_list");
    k.coherency_line_size = r.integer(p + "coherency_line_size");
    k.ways_of_associativity = r.integer(p + "ways_of_associativity");
    k.number_of_sets = r.integer(p + "number_of_sets");
    k.id = r.integer(p + "id");
    return k;
}

Cpu read_cpu(Reader& r, Snapshot& s, unsigned n) {
    Cpu c;
    c.cpu = n;
    c.online = std::ranges::binary_search(s.online, n);
    const std::string base = std::format("{}/cpu{}", cpu_dir, n);
    static_cast<void>(r.raw(base + "/online")); // absent for CPUs that cannot be offlined

    const std::string topo = base + "/topology/";
    c.package = r.integer(topo + "physical_package_id");
    c.die = r.integer(topo + "die_id");
    c.core_id = r.integer(topo + "core_id");
    c.thread_siblings = r.cpu_list(topo + "thread_siblings_list");
    constexpr std::array<std::string_view, 6> raw_only{"cluster_id",         "core_cpus_list",
                                                       "core_siblings_list", "cluster_cpus_list",
                                                       "die_cpus_list",      "package_cpus_list"};
    for (const auto f : raw_only) {
        static_cast<void>(r.raw(topo + std::string(f)));
    }

    for (const unsigned i : r.numbered_entries(base + "/cache", "index")) {
        c.caches.push_back(read_cache(r, s, base, i));
    }

    const std::string freq = base + "/cpufreq/";
    static_cast<void>(r.raw(freq + "scaling_driver"));
    static_cast<void>(r.raw(freq + "scaling_governor"));
    c.cpuinfo_min_khz = r.integer(freq + "cpuinfo_min_freq");
    c.cpuinfo_max_khz = r.integer(freq + "cpuinfo_max_freq");
    return c;
}

constexpr std::array<std::string_view, 6> cpuinfo_fields{"vendor_id",  "cpu family", "model",
                                                         "model name", "stepping",   "microcode"};

// Identity fields per processor block. Local parser; env.cpp has a private first-field
// lookup that could be promoted to harness_common together with this one.
void read_cpuinfo(Snapshot& s, const fs::path& proc_root) {
    auto text = sysfs::read_text(proc_root / "cpuinfo", std::size_t{4} << 20U);
    if (!text) {
        s.errors.push_back(text.error().message);
        return;
    }
    std::optional<std::string> processor;
    std::string_view rest = *text;
    while (!rest.empty()) {
        const auto eol = rest.find('\n');
        const std::string_view line = rest.substr(0, eol);
        rest = eol == std::string_view::npos ? std::string_view{} : rest.substr(eol + 1);
        const auto colon = line.find(':');
        if (colon == std::string_view::npos) {
            continue;
        }
        const auto key = sysfs::trim(line.substr(0, colon));
        const auto value = sysfs::trim(line.substr(colon + 1));
        if (key == "processor") {
            processor = std::string(value);
            ++s.cpuinfo_processors;
        } else if (processor && std::ranges::find(cpuinfo_fields, key) != cpuinfo_fields.end()) {
            s.proc.insert_or_assign(std::format("cpuinfo/processor{}/{}", *processor, key),
                                    std::string(value));
        }
    }
}

// ---------------------------------------------------------------------------------------
// Derivation

using CoreKey = std::tuple<std::int64_t, std::int64_t, std::int64_t>; // package, die, core

bool has_topology(const Cpu& c) {
    return c.online && c.package.has_value() && c.core_id.has_value() &&
           c.thread_siblings.has_value();
}

CoreKey core_key(const Cpu& c) {
    return {c.package.value_or(-1), c.die.value_or(-1), c.core_id.value_or(-1)};
}

struct DomainAcc {
    std::map<std::vector<unsigned>, std::uint64_t> lists; // list -> size from first reporter
    std::set<unsigned> reporters;
    bool self_listed = true;
    bool size_mismatch = false; // members of one domain report different sizes
};

std::vector<CacheDomains> cache_domains(const Snapshot& s,
                                        const std::map<unsigned, CoreKey>& core_of) {
    std::map<std::pair<std::int64_t, std::string>, DomainAcc> by_cache;
    for (const Cpu& c : s.cpus) {
        if (!c.online) {
            continue;
        }
        for (const Cache& k : c.caches) {
            if (!k.level || !k.shared_cpus) {
                continue;
            }
            auto& acc = by_cache[{*k.level, k.type}];
            acc.reporters.insert(c.cpu);
            acc.self_listed = acc.self_listed && std::ranges::binary_search(*k.shared_cpus, c.cpu);
            const auto [it, inserted] =
                acc.lists.try_emplace(*k.shared_cpus, k.size_bytes.value_or(0));
            if (!inserted && k.size_bytes && it->second != *k.size_bytes) {
                if (it->second != 0) {
                    acc.size_mismatch = true;
                }
                it->second = it->second == 0 ? *k.size_bytes : it->second;
            }
        }
    }
    std::vector<CacheDomains> out;
    for (const auto& [key, acc] : by_cache) {
        CacheDomains cd;
        cd.level = key.first;
        cd.type = key.second;
        cd.name = cache_name(cd.level, cd.type);
        std::set<unsigned> covered;
        std::size_t total = 0;
        for (const auto& [cpus, size] : acc.lists) {
            Domain dom;
            dom.cpus = cpus;
            dom.size_bytes = size;
            std::set<CoreKey> cores;
            for (const unsigned cpu : cpus) {
                if (const auto it = core_of.find(cpu); it != core_of.end()) {
                    cores.insert(it->second);
                }
            }
            dom.cores = cores.size();
            covered.insert(cpus.begin(), cpus.end());
            total += cpus.size();
            cd.domains.push_back(std::move(dom));
        }
        cd.partition = acc.self_listed && total == covered.size() && covered == acc.reporters;
        cd.size_mismatch = acc.size_mismatch;
        out.push_back(std::move(cd));
    }
    std::ranges::sort(out, [](const CacheDomains& a, const CacheDomains& b) {
        return std::tie(a.level, a.name) < std::tie(b.level, b.name);
    });
    return out;
}

// ---------------------------------------------------------------------------------------
// Hypotheses

void settle(Hypothesis& h, const std::vector<std::string>& missing) {
    h.missing = missing;
    if (!missing.empty()) {
        h.verdict = "undetermined";
    } else {
        h.verdict = h.contradicted_by.empty() ? "consistent" : "contradicted";
    }
}

template <class T>
void expect_eq(Hypothesis& h, std::string_view what, T observed, T hypothesised) {
    if (observed != hypothesised) {
        h.contradicted_by.push_back(
            std::format("{}: observed {}, hypothesised {}", what, observed, hypothesised));
    }
}

Hypothesis h1(const Derived& d) {
    Hypothesis h;
    h.id = "H1";
    h.statement = "1 package, 1 NUMA node, 6 cores and 12 logical CPUs";
    h.hypothesised = json::Value::object()
                         .set("packages", 1)
                         .set("numa_nodes", 1)
                         .set("cores", 6)
                         .set("logical_cpus", 12);
    h.observed = json::Value::object()
                     .set("packages", d.packages)
                     .set("numa_nodes", d.nodes)
                     .set("cores", d.cores)
                     .set("logical_cpus", d.logical);
    expect_eq<std::size_t>(h, "packages", d.packages, 1);
    expect_eq<std::size_t>(h, "numa_nodes", d.nodes, 1);
    expect_eq<std::size_t>(h, "cores", d.cores, 6);
    expect_eq<std::size_t>(h, "logical_cpus", d.logical, 12);
    std::vector<std::string> missing = d.missing;
    missing.insert(missing.end(), d.missing_nodes.begin(), d.missing_nodes.end());
    settle(h, missing);
    return h;
}

Hypothesis h2(const Derived& d) {
    Hypothesis h;
    h.id = "H2";
    h.statement = "L3 is split into 2 domains of 3 cores (6 logical CPUs) each";
    h.hypothesised = json::Value::object()
                         .set("l3_domains", 2)
                         .set("cores_per_domain", 3)
                         .set("logical_cpus_per_domain", 6);
    std::vector<std::string> missing = d.missing;
    const auto l3 = std::ranges::find_if(
        d.caches, [](const CacheDomains& c) { return c.level == 3 && c.type == "Unified"; });
    if (l3 == d.caches.end()) {
        missing.emplace_back("no unified level-3 cache reported");
        h.observed = json::Value::object().set("l3_domains", 0);
        settle(h, missing);
        return h;
    }
    if (!l3->partition) {
        missing.emplace_back("L3 shared_cpu_lists do not partition the online CPUs");
    }
    auto cpus = json::Value::array();
    auto cores = json::Value::array();
    auto logical = json::Value::array();
    for (const Domain& dom : l3->domains) {
        cpus.push(sysfs::format_cpu_list(dom.cpus));
        cores.push(dom.cores);
        logical.push(dom.cpus.size());
        if (dom.cores != 3 || dom.cpus.size() != 6) {
            h.contradicted_by.push_back(std::format("L3 domain {} has {} cores and {} logical CPUs",
                                                    sysfs::format_cpu_list(dom.cpus), dom.cores,
                                                    dom.cpus.size()));
        }
        if (dom.cpus.size() == d.logical && d.logical > 0) {
            h.contradicted_by.push_back(
                std::format("one L3 domain covers all {} logical CPUs", d.logical));
        }
    }
    expect_eq<std::size_t>(h, "l3_domains", l3->domains.size(), 2);
    h.observed = json::Value::object()
                     .set("l3_domains", l3->domains.size())
                     .set("domain_cpus", std::move(cpus))
                     .set("cores_per_domain", std::move(cores))
                     .set("logical_cpus_per_domain", std::move(logical));
    settle(h, missing);
    return h;
}

Hypothesis h3(const Derived& d) {
    constexpr unsigned offset = 6;
    Hypothesis h;
    h.id = "H3";
    h.statement = "SMT siblings are numbered n and n+6";
    h.hypothesised = json::Value::object().set("sibling_offset", offset).set("threads_per_core", 2);
    std::vector<std::string> missing = d.missing;
    auto groups = json::Value::array();
    for (const auto& g : d.smt_groups) {
        groups.push(sysfs::format_cpu_list(g));
        if (g.size() != 2) {
            h.contradicted_by.push_back(std::format("SMT group {} has {} logical CPUs",
                                                    sysfs::format_cpu_list(g), g.size()));
        } else if (g[1] != g[0] + offset) {
            h.contradicted_by.push_back(std::format("SMT group {}: sibling of {} is {}, not {}",
                                                    sysfs::format_cpu_list(g), g[0], g[1],
                                                    g[0] + offset));
        }
    }
    if (d.smt_groups.empty()) {
        missing.emplace_back("no SMT sibling lists");
    }
    h.observed = json::Value::object().set("smt_groups", std::move(groups));
    settle(h, missing);
    return h;
}

// ---------------------------------------------------------------------------------------
// lscpu

std::vector<std::string_view> split_ws(std::string_view line) {
    std::vector<std::string_view> out;
    while (true) {
        const auto b = line.find_first_not_of(" \t");
        if (b == std::string_view::npos) {
            break;
        }
        line.remove_prefix(b);
        const auto e = line.find_first_of(" \t");
        out.push_back(line.substr(0, e));
        if (e == std::string_view::npos) {
            break;
        }
        line.remove_prefix(e);
    }
    return out;
}

std::vector<std::string_view> split_on(std::string_view s, char sep) {
    std::vector<std::string_view> out;
    std::size_t pos = 0;
    while (true) {
        const auto next = s.find(sep, pos);
        out.push_back(
            s.substr(pos, next == std::string_view::npos ? std::string_view::npos : next - pos));
        if (next == std::string_view::npos) {
            return out;
        }
        pos = next + 1;
    }
}

Result<std::optional<std::int64_t>> lscpu_value(std::string_view v) {
    if (v == "-") {
        return std::nullopt;
    }
    auto n = sysfs::parse_int(v);
    if (!n) {
        return std::unexpected(n.error());
    }
    return std::optional(*n);
}

using Labels = std::map<unsigned, std::int64_t>;

// CPUs sharing cpu's label, as a cpu list string.
std::string group_of(const Labels& labels, unsigned cpu) {
    std::vector<unsigned> g;
    const auto label = labels.at(cpu);
    for (const auto& [c, l] : labels) {
        if (l == label) {
            g.push_back(c);
        }
    }
    return sysfs::format_cpu_list(g);
}

ColumnCheck compare_column(std::string column, const Labels& lscpu, const Labels& group,
                           const Labels& number) {
    ColumnCheck c;
    c.column = std::move(column);
    c.same_numbers = !lscpu.empty();
    std::set<std::string> reported;
    for (const auto& [cpu, label] : lscpu) {
        if (!group.contains(cpu)) {
            c.differences.push_back(std::format("cpu{}: in lscpu only", cpu));
            continue;
        }
        const auto it = number.find(cpu);
        c.same_numbers = c.same_numbers && it != number.end() && it->second == label;
        const std::string a = group_of(lscpu, cpu);
        const std::string b = group_of(group, cpu);
        if (a != b && reported.insert(a).second) {
            c.differences.push_back(std::format("lscpu groups {} where sysfs groups {}", a, b));
        }
    }
    for (const auto& [cpu, label] : group) {
        if (!lscpu.contains(cpu)) {
            c.differences.push_back(std::format("cpu{}: in sysfs only", cpu));
        }
    }
    c.same_numbers = c.same_numbers && c.differences.empty();
    c.agree = c.differences.empty();
    return c;
}

template <class T>
json::Value opt_json(const std::optional<T>& v) {
    return v ? json::Value(*v) : json::Value(nullptr);
}

json::Value cpus_json(std::span<const unsigned> cpus) {
    auto a = json::Value::array();
    for (const unsigned c : cpus) {
        a.push(c);
    }
    return a;
}

json::Value opt_cpus_json(const std::optional<std::vector<unsigned>>& v) {
    return v ? cpus_json(*v) : json::Value(nullptr);
}

json::Value raw_text(const RawFiles& files, const std::string& key) {
    const auto it = files.find(key);
    return it == files.end() ? json::Value(nullptr) : json::Value(it->second);
}

// Files directly under `dir` (no deeper paths), keyed by file name.
json::Value raw_under(const RawFiles& files, const std::string& dir) {
    auto out = json::Value::object();
    for (auto it = files.lower_bound(dir); it != files.end() && it->first.starts_with(dir); ++it) {
        const std::string_view name = std::string_view(it->first).substr(dir.size());
        if (name.find('/') == std::string_view::npos) {
            out.set(name, it->second);
        }
    }
    return out;
}

json::Value list_json(const RawFiles& files, const std::string& key,
                      std::span<const unsigned> cpus) {
    return json::Value::object().set("raw", raw_text(files, key)).set("cpus", cpus_json(cpus));
}

json::Value cache_json(const RawFiles& files, const std::string& base, const Cache& k) {
    return json::Value::object()
        .set("index", k.index)
        .set("raw", raw_under(files, std::format("{}/cache/index{}/", base, k.index)))
        .set("level", opt_json(k.level))
        .set("type", k.type)
        .set("name", k.level ? json::Value(cache_name(*k.level, k.type)) : json::Value(nullptr))
        .set("size_bytes", opt_json(k.size_bytes))
        .set("shared_cpus", opt_cpus_json(k.shared_cpus))
        .set("coherency_line_size", opt_json(k.coherency_line_size))
        .set("ways_of_associativity", opt_json(k.ways_of_associativity))
        .set("number_of_sets", opt_json(k.number_of_sets))
        .set("id", opt_json(k.id));
}

json::Value cpu_json(const RawFiles& files, const Cpu& c) {
    const std::string base = std::format("{}/cpu{}", cpu_dir, c.cpu);
    auto caches = json::Value::array();
    for (const Cache& k : c.caches) {
        caches.push(cache_json(files, base, k));
    }
    return json::Value::object()
        .set("cpu", c.cpu)
        .set("online", c.online)
        .set("online_file", raw_text(files, base + "/online"))
        .set("topology", json::Value::object()
                             .set("raw", raw_under(files, base + "/topology/"))
                             .set("package", opt_json(c.package))
                             .set("die", opt_json(c.die))
                             .set("core_id", opt_json(c.core_id))
                             .set("thread_siblings", opt_cpus_json(c.thread_siblings)))
        .set("caches", std::move(caches))
        .set("cpufreq", json::Value::object()
                            .set("raw", raw_under(files, base + "/cpufreq/"))
                            .set("cpuinfo_min_khz", opt_json(c.cpuinfo_min_khz))
                            .set("cpuinfo_max_khz", opt_json(c.cpuinfo_max_khz)));
}

// Per identity field: {"uniform": v} if every processor agrees, else {"per_processor": {...}}.
json::Value cpuinfo_json(const Snapshot& s) {
    auto fields = json::Value::object();
    for (const auto field : cpuinfo_fields) {
        auto per = json::Value::object();
        std::set<std::string> distinct;
        for (const auto& [key, value] : s.proc) {
            const auto slash = key.rfind('/');
            if (std::string_view(key).substr(slash + 1) == field) {
                const auto first = key.find('/') + 1;
                per.set(std::string_view(key).substr(first, slash - first), value);
                distinct.insert(value);
            }
        }
        if (distinct.size() == 1 && per.size() == s.cpuinfo_processors) {
            fields.set(field, json::Value::object().set("uniform", *distinct.begin()));
        } else {
            fields.set(field, json::Value::object().set("per_processor", std::move(per)));
        }
    }
    return json::Value::object()
        .set("processors", s.cpuinfo_processors)
        .set("fields", std::move(fields));
}

json::Value strings_json(const std::vector<std::string>& v) {
    auto a = json::Value::array();
    for (const auto& s : v) {
        a.push(s);
    }
    return a;
}

} // namespace

// ---------------------------------------------------------------------------------------
// Public

Result<std::uint64_t> parse_cache_size(std::string_view s) {
    s = sysfs::trim(s);
    std::uint64_t mult = 1;
    if (!s.empty()) {
        switch (s.back()) {
        case 'K':
            mult = std::uint64_t{1} << 10U;
            break;
        case 'M':
            mult = std::uint64_t{1} << 20U;
            break;
        case 'G':
            mult = std::uint64_t{1} << 30U;
            break;
        default:
            break;
        }
    }
    const std::string_view digits = mult == 1 ? s : s.substr(0, s.size() - 1);
    auto v = sysfs::parse_u64(digits);
    if (!v) {
        return harness::fail(std::format("bad cache size \"{}\"", s));
    }
    if (*v > std::numeric_limits<std::uint64_t>::max() / mult) {
        return harness::fail(std::format("cache size \"{}\" overflows", s));
    }
    return *v * mult;
}

std::string cache_name(std::int64_t level, std::string_view type) {
    if (type == "Data") {
        return std::format("L{}d", level);
    }
    if (type == "Instruction") {
        return std::format("L{}i", level);
    }
    return std::format("L{}", level);
}

Result<Snapshot> read_snapshot(const fs::path& sysfs_root, const fs::path& proc_root) {
    Snapshot s;
    Reader r(sysfs_root, s);
    const std::string base(cpu_dir);
    const std::string* online = r.raw(base + "/online");
    if (online == nullptr) {
        return harness::fail(
            std::format("cannot read {}", (sysfs_root / base / "online").string()));
    }
    auto on = sysfs::parse_cpu_list(*online);
    if (!on) {
        return harness::wrap(base + "/online", on.error());
    }
    s.online = std::move(*on);
    s.possible = r.cpu_list(base + "/possible").value_or(std::vector<unsigned>{});
    s.present = r.cpu_list(base + "/present").value_or(std::vector<unsigned>{});
    static_cast<void>(r.raw(base + "/offline"));
    static_cast<void>(r.raw(base + "/smt/active"));
    static_cast<void>(r.raw(base + "/smt/control"));

    auto dirs = sysfs::list_cpu_dirs(sysfs_root);
    if (!dirs) {
        return std::unexpected(dirs.error());
    }
    for (const unsigned n : *dirs) {
        s.cpus.push_back(read_cpu(r, s, n));
    }
    for (const unsigned n : r.numbered_entries(std::string(node_dir), "node")) {
        Node node;
        node.node = n;
        node.cpus = r.cpu_list(std::format("{}/node{}/cpulist", node_dir, n));
        s.nodes.push_back(std::move(node));
    }
    read_cpuinfo(s, proc_root);
    return s;
}

std::vector<std::string> diff(const Snapshot& a, const Snapshot& b) {
    std::vector<std::string> out;
    for (const auto* maps : {&a.sys, &a.proc}) {
        const RawFiles& other = maps == &a.sys ? b.sys : b.proc;
        for (const auto& [key, value] : *maps) {
            const auto it = other.find(key);
            if (it == other.end()) {
                out.push_back(std::format("removed {}", key));
            } else if (it->second != value) {
                out.push_back(std::format(R"(changed {}: "{}" -> "{}")", key, value, it->second));
            }
        }
        for (const auto& [key, value] : other) {
            if (!maps->contains(key)) {
                out.push_back(std::format("added {}", key));
            }
        }
    }
    return out;
}

Derived derive(const Snapshot& s) {
    Derived d;
    d.logical = s.online.size();
    std::set<std::int64_t> packages;
    std::map<CoreKey, unsigned> first_cpu_of_core; // cpus ascending: first insert is lowest
    std::map<unsigned, CoreKey> core_of;
    std::set<std::vector<unsigned>> smt;
    for (const Cpu& c : s.cpus) {
        if (!c.online) {
            continue;
        }
        if (!has_topology(c)) {
            d.missing.push_back(std::format("cpu{}: physical_package_id, core_id or "
                                            "thread_siblings_list missing",
                                            c.cpu));
            continue;
        }
        packages.insert(c.package.value_or(-1));
        first_cpu_of_core.try_emplace(core_key(c), c.cpu);
        core_of.emplace(c.cpu, core_key(c));
        if (c.thread_siblings) {
            smt.insert(*c.thread_siblings);
        }
    }
    for (const unsigned cpu : s.online) {
        if (std::ranges::none_of(s.cpus, [cpu](const Cpu& c) { return c.cpu == cpu; })) {
            d.missing.push_back(std::format("cpu{} listed online but has no directory", cpu));
        }
    }
    d.packages = packages.size();
    d.cores = first_cpu_of_core.size();
    d.smt_groups.assign(smt.begin(), smt.end());

    d.nodes = s.nodes.size();
    d.nodes_with_cpus = static_cast<std::size_t>(std::ranges::count_if(
        s.nodes, [](const Node& n) { return n.cpus.has_value() && !n.cpus->empty(); }));
    if (s.nodes.empty()) {
        d.missing_nodes.emplace_back("no NUMA node directories");
    }

    d.caches = cache_domains(s, core_of);

    std::vector<std::pair<unsigned, CoreKey>> cores_by_cpu;
    cores_by_cpu.reserve(first_cpu_of_core.size());
    for (const auto& [key, cpu] : first_cpu_of_core) {
        cores_by_cpu.emplace_back(cpu, key);
    }
    std::ranges::sort(cores_by_cpu);
    std::map<CoreKey, std::size_t> core_index;
    for (std::size_t i = 0; i < cores_by_cpu.size(); ++i) {
        core_index.emplace(cores_by_cpu[i].second, i);
    }
    const auto l3 = std::ranges::find_if(
        d.caches, [](const CacheDomains& c) { return c.level == 3 && c.type == "Unified"; });
    for (const auto& [cpu, key] : core_of) {
        CpuMapEntry e;
        e.cpu = cpu;
        e.core_index = core_index.at(key);
        e.package = std::get<0>(key);
        e.core_id = std::get<2>(key);
        if (l3 != d.caches.end()) {
            for (std::size_t i = 0; i < l3->domains.size(); ++i) {
                if (std::ranges::binary_search(l3->domains[i].cpus, cpu)) {
                    e.l3_domain = i;
                }
            }
        }
        d.cpu_map.push_back(e);
    }
    return d;
}

std::vector<Hypothesis> evaluate(const Derived& d) {
    return {h1(d), h2(d), h3(d)};
}

Result<LscpuTable> parse_lscpu(std::string_view text) {
    LscpuTable t;
    std::vector<std::string_view> lines = split_on(text, '\n');
    std::erase_if(lines, [](std::string_view l) { return sysfs::trim(l).empty(); });
    if (lines.empty()) {
        return harness::fail("lscpu: empty output");
    }
    const auto header = split_ws(lines.front());
    constexpr std::array<std::string_view, 4> fixed{"CPU", "CORE", "SOCKET", "NODE"};
    if (header.size() < fixed.size() || !std::equal(fixed.begin(), fixed.end(), header.begin())) {
        return harness::fail(std::format("lscpu: unexpected header \"{}\"", lines.front()));
    }
    const bool has_cache = header.size() == fixed.size() + 1;
    if (has_cache) {
        for (const auto name : split_on(header.back(), ':')) {
            t.cache_names.emplace_back(name);
        }
    } else if (header.size() != fixed.size()) {
        return harness::fail(std::format("lscpu: unexpected header \"{}\"", lines.front()));
    }
    for (std::size_t i = 1; i < lines.size(); ++i) {
        const auto cols = split_ws(lines[i]);
        if (cols.size() != header.size()) {
            return harness::fail(std::format("lscpu: bad row \"{}\"", lines[i]));
        }
        LscpuRow row;
        auto cpu = sysfs::parse_u64(cols[0]);
        auto core = lscpu_value(cols[1]);
        auto socket = lscpu_value(cols[2]);
        auto node = lscpu_value(cols[3]);
        if (!cpu || *cpu > std::numeric_limits<unsigned>::max() || !core || !socket || !node) {
            return harness::fail(std::format("lscpu: bad row \"{}\"", lines[i]));
        }
        row.cpu = static_cast<unsigned>(*cpu);
        row.core = *core;
        row.socket = *socket;
        row.node = *node;
        if (has_cache) {
            const auto ids = split_on(cols.back(), ':');
            if (ids.size() != t.cache_names.size() && cols.back() != "-") {
                return harness::fail(std::format("lscpu: bad cache column \"{}\"", lines[i]));
            }
            for (std::size_t k = 0; k < t.cache_names.size(); ++k) {
                auto v = cols.back() == "-" ? Result<std::optional<std::int64_t>>(std::nullopt)
                                            : lscpu_value(ids[k]);
                if (!v) {
                    return harness::fail(std::format("lscpu: bad cache column \"{}\"", lines[i]));
                }
                row.caches.push_back(*v);
            }
        }
        t.rows.push_back(std::move(row));
    }
    return t;
}

std::vector<ColumnCheck> compare_lscpu(const LscpuTable& t, const Snapshot& s, const Derived& d) {
    Labels l_core;
    Labels l_socket;
    Labels l_node;
    for (const LscpuRow& r : t.rows) {
        if (r.core) {
            l_core.emplace(r.cpu, *r.core);
        }
        if (r.socket) {
            l_socket.emplace(r.cpu, *r.socket);
        }
        if (r.node) {
            l_node.emplace(r.cpu, *r.node);
        }
    }
    Labels core_group;
    Labels core_number;
    Labels package;
    for (const CpuMapEntry& e : d.cpu_map) {
        core_group.emplace(e.cpu, static_cast<std::int64_t>(e.core_index));
        core_number.emplace(e.cpu, e.core_id);
        package.emplace(e.cpu, e.package);
    }
    Labels node;
    for (const Node& n : s.nodes) {
        for (const unsigned cpu : n.cpus.value_or(std::vector<unsigned>{})) {
            node.emplace(cpu, n.node);
        }
    }
    std::vector<ColumnCheck> out;
    out.push_back(compare_column("CORE", l_core, core_group, core_number));
    out.push_back(compare_column("SOCKET", l_socket, package, package));
    out.push_back(compare_column("NODE", l_node, node, node));

    for (std::size_t k = 0; k < t.cache_names.size(); ++k) {
        const std::string& name = t.cache_names[k];
        Labels lscpu;
        for (const LscpuRow& r : t.rows) {
            if (k < r.caches.size()) {
                if (const auto& id = r.caches[k]; id) {
                    lscpu.emplace(r.cpu, *id);
                }
            }
        }
        Labels group;
        const auto cd = std::ranges::find(d.caches, name, &CacheDomains::name);
        if (cd != d.caches.end()) {
            for (std::size_t i = 0; i < cd->domains.size(); ++i) {
                for (const unsigned cpu : cd->domains[i].cpus) {
                    group.emplace(cpu, static_cast<std::int64_t>(i));
                }
            }
        }
        Labels number; // sysfs cache id, where the kernel provides it
        for (const Cpu& c : s.cpus) {
            for (const Cache& kc : c.caches) {
                if (c.online && kc.level && kc.id && cache_name(*kc.level, kc.type) == name) {
                    number.emplace(c.cpu, *kc.id);
                }
            }
        }
        out.push_back(compare_column(name, lscpu, group, number));
    }
    return out;
}

json::Value to_json(const Snapshot& s) {
    const std::string base(cpu_dir);
    auto cpus = json::Value::array();
    for (const Cpu& c : s.cpus) {
        cpus.push(cpu_json(s.sys, c));
    }
    auto nodes = json::Value::array();
    for (const Node& n : s.nodes) {
        nodes.push(
            json::Value::object()
                .set("node", n.node)
                .set("raw", raw_text(s.sys, std::format("{}/node{}/cpulist", node_dir, n.node)))
                .set("cpus", opt_cpus_json(n.cpus)));
    }
    return json::Value::object()
        .set("online", list_json(s.sys, base + "/online", s.online))
        .set("possible", list_json(s.sys, base + "/possible", s.possible))
        .set("present", list_json(s.sys, base + "/present", s.present))
        .set("offline", json::Value::object().set("raw", raw_text(s.sys, base + "/offline")))
        .set("smt", json::Value::object()
                        .set("active", raw_text(s.sys, base + "/smt/active"))
                        .set("control", raw_text(s.sys, base + "/smt/control")))
        .set("nodes", std::move(nodes))
        .set("cpus", std::move(cpus))
        .set("cpuinfo", cpuinfo_json(s))
        .set("errors", strings_json(s.errors));
}

json::Value to_json(const Derived& d) {
    auto smt = json::Value::array();
    for (const auto& g : d.smt_groups) {
        smt.push(sysfs::format_cpu_list(g));
    }
    auto caches = json::Value::array();
    for (const CacheDomains& c : d.caches) {
        auto domains = json::Value::array();
        for (const Domain& dom : c.domains) {
            domains.push(json::Value::object()
                             .set("cpus", sysfs::format_cpu_list(dom.cpus))
                             .set("logical_cpus", dom.cpus.size())
                             .set("cores", dom.cores)
                             .set("size_bytes", dom.size_bytes));
        }
        caches.push(json::Value::object()
                        .set("name", c.name)
                        .set("level", c.level)
                        .set("type", c.type)
                        .set("partition", c.partition)
                        .set("size_mismatch", c.size_mismatch)
                        .set("domains", std::move(domains)));
    }
    auto map = json::Value::array();
    for (const CpuMapEntry& e : d.cpu_map) {
        map.push(json::Value::object()
                     .set("cpu", e.cpu)
                     .set("core_index", e.core_index)
                     .set("package", e.package)
                     .set("core_id", e.core_id)
                     .set("l3_domain", opt_json(e.l3_domain)));
    }
    return json::Value::object()
        .set("packages", d.packages)
        .set("numa_nodes", d.nodes)
        .set("numa_nodes_with_cpus", d.nodes_with_cpus)
        .set("cores", d.cores)
        .set("logical_cpus", d.logical)
        .set("smt_groups", std::move(smt))
        .set("cache_domains", std::move(caches))
        .set("cpu_map", std::move(map))
        .set("missing", strings_json(d.missing))
        .set("missing_nodes", strings_json(d.missing_nodes));
}

json::Value to_json(const std::vector<Hypothesis>& hs) {
    auto out = json::Value::array();
    for (const Hypothesis& h : hs) {
        out.push(json::Value::object()
                     .set("id", h.id)
                     .set("statement", h.statement)
                     .set("hypothesised", h.hypothesised)
                     .set("observed", h.observed)
                     .set("verdict", h.verdict)
                     .set("contradicted_by", strings_json(h.contradicted_by))
                     .set("missing", strings_json(h.missing)));
    }
    return out;
}

json::Value to_json(const std::vector<ColumnCheck>& cs) {
    auto out = json::Value::array();
    for (const ColumnCheck& c : cs) {
        out.push(json::Value::object()
                     .set("column", c.column)
                     .set("agree", c.agree)
                     .set("same_numbers", c.same_numbers)
                     .set("differences", strings_json(c.differences)));
    }
    return out;
}

} // namespace topology
