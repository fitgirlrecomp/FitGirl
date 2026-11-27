#include <harness/build_info.hpp>
#include <harness/clock.hpp>
#include <harness/env.hpp>
#include <harness/git_info.hpp>
#include <harness/pcie_link.hpp>
#include <harness/process.hpp>
#include <harness/sysfs.hpp>

#include <sched.h>
#include <sys/resource.h>
#include <sys/utsname.h>

#include <array>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <string>
#include <system_error>
#include <vector>

namespace harness::env {

namespace {

constexpr std::array<std::string_view, 32> env_var_names{
    // Vulkan loader
    "VK_ICD_FILENAMES", "VK_DRIVER_FILES", "VK_ADD_DRIVER_FILES", "VK_LAYER_PATH",
    "VK_ADD_LAYER_PATH", "VK_IMPLICIT_LAYER_PATH", "VK_ADD_IMPLICIT_LAYER_PATH",
    "VK_INSTANCE_LAYERS", "VK_LOADER_LAYERS_ENABLE", "VK_LOADER_LAYERS_DISABLE",
    "VK_LOADER_DRIVERS_SELECT", "VK_LOADER_DRIVERS_DISABLE", "VK_LOADER_DEBUG",
    // Implicit layers installed on this machine (enable/disable switches)
    "MANGOHUD", "DISABLE_MANGOHUD", "ENABLE_VKBASALT", "DISABLE_VKBASALT", "NODEVICE_SELECT",
    "MESA_VK_DEVICE_SELECT", "__NV_PRIME_RENDER_OFFLOAD", "DISABLE_LAYER_NV_OPTIMUS_1",
    "ENABLE_VULKAN_RENDERDOC_CAPTURE", "ENABLE_VK_LAYER_VALVE_steam_overlay_1",
    "DISABLE_VK_LAYER_VALVE_steam_overlay_1", "ENABLE_VK_LAYER_VALVE_steam_fossilize_1",
    "DISABLE_VK_LAYER_VALVE_steam_fossilize_1",
    // NVIDIA driver / session
    "__GL_THREADED_OPTIMIZATIONS", "__GL_SYNC_TO_VBLANK", "CUDA_VISIBLE_DEVICES",
    "XDG_SESSION_TYPE", "DISPLAY", "WAYLAND_DISPLAY"};

json::Value text_or_error(const std::filesystem::path& p) {
    auto t = sysfs::read_text(p);
    if (t) {
        return {std::move(*t)};
    }
    return json::Value::object().set("error", t.error().message);
}

std::string first_field(const std::string& text, std::string_view key) {
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto eol = text.find('\n', pos);
        const std::string_view line(text.data() + pos,
                                    (eol == std::string::npos ? text.size() : eol) - pos);
        if (line.starts_with(key)) {
            const auto sep = line.find_first_of(":=", key.size());
            if (sep != std::string_view::npos) {
                auto v = sysfs::trim(line.substr(sep + 1));
                if (v.size() >= 2 && v.front() == '"' && v.back() == '"') {
                    v = v.substr(1, v.size() - 2);
                }
                return std::string(v);
            }
        }
        if (eol == std::string::npos) {
            break;
        }
        pos = eol + 1;
    }
    return {};
}

json::Value kernel_info() {
    utsname u{};
    if (::uname(&u) != 0) {
        return json::Value::object().set("error", "uname failed");
    }
    return json::Value::object()
        .set("sysname", static_cast<const char*>(u.sysname))
        .set("release", static_cast<const char*>(u.release))
        .set("version", static_cast<const char*>(u.version))
        .set("machine", static_cast<const char*>(u.machine));
}

json::Value build_info() {
    auto git = json::Value::object()
                   .set("commit", build::git_commit)
                   .set("describe", build::git_describe)
                   .set("dirty", build::git_dirty);
    return json::Value::object()
        .set("compiler", __VERSION__)
        .set("cxx_compiler_path", build::cxx_compiler)
        .set("cxx_compiler_version", build::cxx_compiler_version)
        .set("cplusplus", static_cast<std::int64_t>(__cplusplus))
        .set("libstdcxx_release", static_cast<std::int64_t>(_GLIBCXX_RELEASE))
        .set("libstdcxx_date", static_cast<std::int64_t>(__GLIBCXX__))
        .set("build_type", build::build_type)
        .set("preset", build::preset)
        .set("cxx_flags", build::cxx_flags)
        .set("warning_flags", build::warning_flags)
        .set("git", std::move(git));
}

const char* sched_policy_name(int policy) {
    switch (policy) {
    case SCHED_OTHER:
        return "SCHED_OTHER";
    case SCHED_FIFO:
        return "SCHED_FIFO";
    case SCHED_RR:
        return "SCHED_RR";
    case SCHED_BATCH:
        return "SCHED_BATCH";
    case SCHED_IDLE:
        return "SCHED_IDLE";
    default:
        return "other";
    }
}

json::Value process_info(std::span<char* const> argv) {
    auto args = json::Value::array();
    for (const char* a : argv) {
        if (a != nullptr) {
            args.push(a);
        }
    }
    auto v = json::Value::object().set("argv", std::move(args));

    std::error_code ec;
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    v.set("exe", ec ? json::Value(nullptr) : json::Value(exe.string()));

    cpu_set_t set;
    CPU_ZERO(&set);
    if (::sched_getaffinity(0, sizeof(set), &set) == 0) {
        std::vector<unsigned> cpus;
        for (unsigned c = 0; c < CPU_SETSIZE; ++c) {
            if (CPU_ISSET(c, &set)) {
                cpus.push_back(c);
            }
        }
        v.set("affinity", sysfs::format_cpu_list(cpus));
    }
    errno = 0;
    const int nice = ::getpriority(PRIO_PROCESS, 0);
    v.set("nice", errno == 0 ? json::Value(nice) : json::Value(nullptr));
    const int raw_policy = ::sched_getscheduler(0);
    if (raw_policy < 0) {
        const int err = errno;
        v.set("sched_policy",
              json::Value::object().set("error", std::generic_category().message(err)));
        return v;
    }
    // Linux ORs SCHED_RESET_ON_FORK into the returned policy.
    v.set("sched_reset_on_fork", (raw_policy & SCHED_RESET_ON_FORK) != 0);
    v.set("sched_policy", sched_policy_name(raw_policy & ~SCHED_RESET_ON_FORK));
    return v;
}

json::Value env_vars() {
    auto v = json::Value::object();
    for (const auto name : env_var_names) {
        // See process.cpp: the harness never modifies its environment.
        // NOLINTNEXTLINE(concurrency-mt-unsafe)
        if (const char* value = std::getenv(std::string(name).c_str()); value != nullptr) {
            v.set(name, value);
        }
    }
    return v;
}

// Per-field cpufreq values across CPUs: {"uniform": v} if all CPUs agree, else
// {"per_cpu": [...]}; missing files appear as null.
json::Value cpufreq_info(const std::filesystem::path& sysfs_root) {
    const auto cpu_root = sysfs_root / "devices" / "system" / "cpu";
    auto cpus = sysfs::list_cpu_dirs(sysfs_root);
    if (!cpus) {
        return json::Value::object().set("error", cpus.error().message);
    }
    constexpr std::array<std::string_view, 7> fields{
        "scaling_governor", "scaling_driver",   "energy_performance_preference",
        "scaling_min_freq", "scaling_max_freq", "cpuinfo_max_freq",
        "scaling_cur_freq"};
    auto out = json::Value::object();
    out.set("cpus", sysfs::format_cpu_list(*cpus));
    for (const auto field : fields) {
        std::vector<std::optional<std::string>> values;
        for (const unsigned c : *cpus) {
            auto t = sysfs::read_text(cpu_root / std::format("cpu{}", c) / "cpufreq" /
                                      std::string(field));
            values.push_back(t ? std::optional(std::move(*t)) : std::nullopt);
        }
        bool uniform = field != "scaling_cur_freq" && !values.empty();
        for (const auto& val : values) {
            uniform = uniform && val == values.front();
        }
        if (uniform) {
            const auto& first = values.front();
            out.set(field, json::Value::object().set("uniform", first ? json::Value(*first)
                                                                      : json::Value(nullptr)));
        } else {
            auto arr = json::Value::array();
            for (auto& val : values) {
                arr.push(val ? json::Value(std::move(*val)) : json::Value(nullptr));
            }
            out.set(field, json::Value::object().set("per_cpu", std::move(arr)));
        }
    }
    out.set("boost", text_or_error(cpu_root / "cpufreq" / "boost"));
    return out;
}

json::Value pcie_info(const std::filesystem::path& sysfs_root) {
    auto devs = pcie::display_devices(sysfs_root);
    if (!devs) {
        return json::Value::object().set("error", devs.error().message);
    }
    auto arr = json::Value::array();
    for (const auto& bdf : *devs) {
        auto d = pcie::read_device_link(sysfs_root, bdf);
        arr.push(d ? pcie::to_json(*d)
                   : json::Value::object().set("bdf", bdf).set("error", d.error().message));
    }
    return arr;
}

constexpr std::array<std::string_view, 14> smi_fields{"pci.bus_id",
                                                      "driver_version",
                                                      "pstate",
                                                      "clocks.gr",
                                                      "clocks.sm",
                                                      "clocks.mem",
                                                      "pcie.link.gen.current",
                                                      "pcie.link.gen.max",
                                                      "pcie.link.width.current",
                                                      "pcie.link.width.max",
                                                      "temperature.gpu",
                                                      "power.draw",
                                                      "persistence_mode",
                                                      "clocks_event_reasons.active"};

json::Value nvidia_smi_info() {
    std::string query;
    for (const auto f : smi_fields) {
        query += query.empty() ? "" : ",";
        query += f;
    }
    const std::array<std::string, 3> argv{"nvidia-smi", "--query-gpu=" + query,
                                          "--format=csv,noheader,nounits"};
    auto r = process::run_capture(argv);
    if (!r) {
        return json::Value::object().set("error", r.error().message);
    }
    if (r->exit_code != 0) {
        return json::Value::object()
            .set("error", std::format("nvidia-smi exit code {}", r->exit_code))
            .set("raw", r->out);
    }
    auto gpus = json::Value::array();
    std::size_t pos = 0;
    const std::string& out = r->out;
    while (pos < out.size()) {
        const auto eol = out.find('\n', pos);
        const std::string_view line(out.data() + pos,
                                    (eol == std::string::npos ? out.size() : eol) - pos);
        pos = eol == std::string::npos ? out.size() : eol + 1;
        if (sysfs::trim(line).empty()) {
            continue;
        }
        std::vector<std::string_view> cols;
        std::size_t c = 0;
        while (c <= line.size()) {
            const auto comma = line.find(',', c);
            cols.push_back(sysfs::trim(line.substr(
                c, comma == std::string_view::npos ? std::string_view::npos : comma - c)));
            if (comma == std::string_view::npos) {
                break;
            }
            c = comma + 1;
        }
        if (cols.size() != smi_fields.size()) {
            gpus.push(
                json::Value::object().set("error", "unexpected column count").set("raw", line));
            continue;
        }
        auto g = json::Value::object();
        for (std::size_t i = 0; i < cols.size(); ++i) {
            g.set(smi_fields.at(i), cols[i]);
        }
        gpus.push(std::move(g));
    }
    return gpus;
}

} // namespace

std::span<const std::string_view> recorded_env_var_names() noexcept {
    return env_var_names;
}

json::Value collect_static(std::span<char* const> argv) {
    auto meminfo = sysfs::read_text("/proc/meminfo");
    auto cpuinfo = sysfs::read_text("/proc/cpuinfo", std::size_t{4} << 20U);
    auto os_release = sysfs::read_text("/etc/os-release");
    return json::Value::object()
        .set("kernel", kernel_info())
        .set("os", os_release ? json::Value(first_field(*os_release, "PRETTY_NAME"))
                              : json::Value(nullptr))
        .set("cpu_model",
             cpuinfo ? json::Value(first_field(*cpuinfo, "model name")) : json::Value(nullptr))
        .set("mem_total",
             meminfo ? json::Value(first_field(*meminfo, "MemTotal")) : json::Value(nullptr))
        .set("thp_enabled", text_or_error("/sys/kernel/mm/transparent_hugepage/enabled"))
        .set("nvidia_driver", text_or_error("/proc/driver/nvidia/version"))
        .set("clock", json::Value::object().set("monotonic_raw_resolution_ns",
                                                clock::monotonic_raw_resolution_ns()))
        .set("build", build_info())
        .set("process", process_info(argv))
        .set("env_vars", env_vars());
}

json::Value snapshot(std::string_view label, const Options& opt) {
    auto v = json::Value::object()
                 .set("label", label)
                 .set("utc", clock::utc_iso8601_now())
                 .set("monotonic_raw_ns", clock::monotonic_raw_ns())
                 .set("cpufreq", cpufreq_info(opt.sysfs_root))
                 .set("pcie", pcie_info(opt.sysfs_root));
    if (opt.query_nvidia_smi) {
        v.set("nvidia_smi", nvidia_smi_info());
    }
    return v;
}

Recorder::Recorder(std::span<char* const> argv, Options opt)
    : opt_(std::move(opt)), static_(collect_static(argv)), start_(snapshot("start", opt_)) {}

json::Value Recorder::finish() {
    return json::Value::object()
        .set("schema", "phase0.env.v1")
        .set("static", static_)
        .set("start", start_)
        .set("end", snapshot("end", opt_));
}

} // namespace harness::env
