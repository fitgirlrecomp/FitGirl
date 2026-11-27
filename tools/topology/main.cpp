// E7a: static CPU topology inventory. Protocol: docs/experiments/E7a-cpu-topology.md.
//
//   topology [--results-dir DIR] [--dry-run] [--sysfs-root DIR --proc-root DIR]
//
// Writes one record (experiment E7a, tool topology) through harness::record::write, or with
// --dry-run prints it to stdout and writes nothing. --sysfs-root/--proc-root read a fixture
// instead of the live system and are accepted only with --dry-run.
// Exit codes: 0 ok, 1 error, 2 usage, 3 record written (or printed) but a control did not
// behave or the run is otherwise unusable (topology changed during the run, lscpu failed or
// disagrees with sysfs, or sysfs read/parse errors were recorded).

#include <harness/env.hpp>
#include <harness/json.hpp>
#include <harness/process.hpp>
#include <harness/record.hpp>
#include <harness/sysfs.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

#include "topology.hpp"

namespace {

namespace fs = std::filesystem;
namespace json = harness::json;

constexpr std::string_view usage =
    "usage: topology [--results-dir DIR] [--dry-run] [--sysfs-root DIR --proc-root DIR]\n";

struct Options {
    fs::path results_dir = harness::record::default_results_dir();
    fs::path sysfs_root = "/sys";
    fs::path proc_root = "/proc";
    bool dry_run = false;
    bool help = false;
};

void print(std::FILE* f, std::string_view s) {
    static_cast<void>(std::fwrite(s.data(), 1, s.size(), f));
}

harness::Result<Options> parse_args(std::span<char* const> argv) {
    Options o;
    bool fixture = false;
    for (std::size_t i = 1; i < argv.size(); ++i) {
        const std::string_view a = argv[i];
        const bool takes_value = a == "--results-dir" || a == "--sysfs-root" || a == "--proc-root";
        if (takes_value && i + 1 >= argv.size()) {
            return harness::fail(std::format("{} needs a value", a));
        }
        if (a == "--results-dir") {
            o.results_dir = argv[++i];
        } else if (a == "--sysfs-root") {
            o.sysfs_root = argv[++i];
            fixture = true;
        } else if (a == "--proc-root") {
            o.proc_root = argv[++i];
            fixture = true;
        } else if (a == "--dry-run") {
            o.dry_run = true;
        } else if (a == "--help" || a == "-h") {
            o.help = true;
        } else {
            return harness::fail(std::format("unknown argument \"{}\"", a));
        }
    }
    if (fixture && !o.dry_run) {
        return harness::fail("--sysfs-root/--proc-root need --dry-run (no records from fixtures)");
    }
    return o;
}

// Control (b): lscpu cross-check. `ok` is false only if lscpu ran and disagrees.
struct LscpuControl {
    json::Value record;
    bool ok = true;
};

LscpuControl lscpu_control(const topology::Snapshot& s, const topology::Derived& d, bool live) {
    LscpuControl c;
    if (!live) {
        c.record = json::Value::object()
                       .set("status", "skipped")
                       .set("reason", "sysfs/proc roots are a fixture, not this machine");
        return c;
    }
    const std::array<std::string, 2> version_argv{"lscpu", "--version"};
    const auto version = harness::process::run_capture(version_argv);
    const std::array<std::string, 2> argv{"lscpu", "-e=CPU,CORE,SOCKET,NODE,CACHE"};
    auto r = harness::process::run_capture(argv);
    if (!r) {
        // Only "not installed" is benign; a timeout or oversized output is a failed control.
        const bool absent =
            r.error().message ==
            std::format("spawn lscpu: {}",
                        std::make_error_code(std::errc::no_such_file_or_directory).message());
        c.ok = absent;
        c.record = json::Value::object()
                       .set("status", absent ? "unavailable" : "error")
                       .set("error", r.error().message);
        return c;
    }
    c.record = json::Value::object()
                   .set("command", "lscpu -e=CPU,CORE,SOCKET,NODE,CACHE")
                   .set("version", version && version->exit_code == 0
                                       ? json::Value(harness::sysfs::trim(version->out))
                                       : json::Value(nullptr))
                   .set("exit_code", r->exit_code)
                   .set("raw", r->out);
    if (r->exit_code != 0) {
        c.record.set("status", "failed");
        c.ok = false;
        return c;
    }
    auto table = topology::parse_lscpu(r->out);
    if (!table) {
        c.record.set("status", "unparsable").set("error", table.error().message);
        c.ok = false;
        return c;
    }
    const auto checks = topology::compare_lscpu(*table, s, d);
    c.ok = std::ranges::all_of(checks, [](const topology::ColumnCheck& k) { return k.agree; });
    c.record.set("status", "compared").set("agree", c.ok).set("columns", topology::to_json(checks));
    return c;
}

int run(std::span<char* const> argv) {
    auto opt = parse_args(argv);
    if (!opt) {
        print(stderr, std::format("topology: {}\n{}", opt.error().message, usage));
        return 2;
    }
    if (opt->help) {
        print(stdout, usage);
        return 0;
    }
    const bool live = opt->sysfs_root == "/sys" && opt->proc_root == "/proc";

    harness::env::Recorder env(argv); // always the live system, also for fixtures

    auto start = topology::read_snapshot(opt->sysfs_root, opt->proc_root);
    if (!start) {
        print(stderr, std::format("topology: {}\n", start.error().message));
        return 1;
    }
    const auto derived = topology::derive(*start);
    const auto hypotheses = topology::evaluate(derived);
    auto lscpu = lscpu_control(*start, derived, live);

    // Control (a): read everything again and require identical raw text.
    auto start_end = json::Value::object();
    bool identical = false;
    auto end = topology::read_snapshot(opt->sysfs_root, opt->proc_root);
    if (end) {
        const auto differences = topology::diff(*start, *end);
        identical = differences.empty();
        auto list = json::Value::array();
        for (const auto& d : differences) {
            list.push(d);
        }
        start_end.set("identical", identical).set("differences", std::move(list));
        if (!identical) {
            start_end.set("end_topology", topology::to_json(*end));
        }
    } else {
        start_end.set("identical", nullptr).set("error", end.error().message);
    }

    const std::string run_id =
        opt->dry_run ? std::string("dry-run") : harness::record::make_run_id("topology");
    const auto record = json::Value::object()
                            .set("schema", topology::schema)
                            .set("experiment", "E7a")
                            .set("tool", "topology")
                            .set("run_id", run_id)
                            .set("dry_run", opt->dry_run)
                            .set("source", json::Value::object()
                                               .set("sysfs_root", opt->sysfs_root.string())
                                               .set("proc_root", opt->proc_root.string())
                                               .set("live", live))
                            .set("topology", topology::to_json(*start))
                            .set("derived", topology::to_json(derived))
                            .set("hypotheses", topology::to_json(hypotheses))
                            .set("controls", json::Value::object()
                                                 .set("start_end", std::move(start_end))
                                                 .set("lscpu", std::move(lscpu.record)))
                            .set("env", env.finish());

    for (const auto& h : hypotheses) {
        print(stderr, std::format("topology: {} {}: {}\n", h.id, h.verdict, h.statement));
    }
    const bool read_ok = start->errors.empty();
    const bool controls_ok = identical && lscpu.ok && read_ok;
    if (!controls_ok) {
        print(stderr, std::format("topology: RUN NOT USABLE (start/end identical: {}, "
                                  "lscpu ok: {}, read errors: {}); see the record\n",
                                  identical, lscpu.ok, start->errors.size()));
    }

    if (opt->dry_run) {
        auto text = json::serialize(record);
        if (!text) {
            print(stderr, std::format("topology: {}\n", text.error().message));
            return 1;
        }
        text->push_back('\n');
        if (std::fwrite(text->data(), 1, text->size(), stdout) != text->size() ||
            std::fflush(stdout) != 0) {
            print(stderr, "topology: writing to stdout failed\n");
            return 1;
        }
        return controls_ok ? 0 : 3;
    }
    auto written = harness::record::write(opt->results_dir, run_id, "topology", "E7a", record);
    if (!written) {
        print(stderr, std::format("topology: {}\n", written.error().message));
        return 1;
    }
    print(stdout, std::format("{} {} bytes sha256 {}\n", written->file.string(), written->bytes,
                              written->sha256));
    return controls_ok ? 0 : 3;
}

} // namespace

int main(int argc, char** argv) {
    return run(std::span<char* const>(argv, static_cast<std::size_t>(argc)));
}
