#pragma once

// Environment block written into every record.
//   static : facts fixed for the process (kernel, OS, CPU model, NVIDIA driver, build, git,
//            process affinity, allow-listed environment variables)
//   start/end : time-varying facts (UTC, CLOCK_MONOTONIC_RAW, cpufreq incl. governor,
//            PCIe link of display devices, nvidia-smi query)
// Tools add Vulkan facts themselves (libs/vk).

#include <harness/json.hpp>

#include <filesystem>
#include <span>
#include <string_view>

namespace harness::env {

struct Options {
    std::filesystem::path sysfs_root = "/sys";
    bool query_nvidia_smi = true;
};

[[nodiscard]] json::Value collect_static(std::span<char* const> argv);
[[nodiscard]] json::Value snapshot(std::string_view label, const Options& opt);

// Captures static + start snapshot on construction; finish() adds the end snapshot.
class Recorder {
public:
    explicit Recorder(std::span<char* const> argv, Options opt = {});
    [[nodiscard]] json::Value finish();

private:
    Options opt_;
    json::Value static_;
    json::Value start_;
};

// Names of environment variables that are recorded if set. Only loader/layer/driver
// selection variables: never credentials, never the full environment.
[[nodiscard]] std::span<const std::string_view> recorded_env_var_names() noexcept;

} // namespace harness::env
