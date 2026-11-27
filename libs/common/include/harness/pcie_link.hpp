#pragma once

// PCIe link state from sysfs (/sys/bus/pci/devices/<bdf>/current_link_*). Unprivileged;
// the kernel reads the device's Link Status register on each read.

#include <harness/error.hpp>
#include <harness/json.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace harness::pcie {

struct LinkSample {
    std::int64_t t_ns = 0; // CLOCK_MONOTONIC_RAW when read
    std::string speed;     // raw sysfs text, e.g. "8.0 GT/s PCIe"
    std::string width;     // raw sysfs text, e.g. "8"
    std::string error;     // non-empty if the read failed
};

struct DeviceLink {
    std::string bdf;        // "0000:01:00.0"
    std::string vendor;     // "0x10de"
    std::string device;     // "0x2882"
    std::string class_code; // "0x030000"
    std::string max_speed;
    std::string max_width;
    LinkSample current;
    // Port on the other end of the link (parent directory in the sysfs device tree).
    std::string upstream_bdf;
    std::string upstream_max_speed;
    std::string upstream_max_width;
};

[[nodiscard]] std::filesystem::path device_dir(const std::filesystem::path& sysfs_root,
                                               std::string_view bdf);

// PCI functions whose class is display controller (0x03xxxx), sorted by BDF.
[[nodiscard]] Result<std::vector<std::string>>
display_devices(const std::filesystem::path& sysfs_root = "/sys");

[[nodiscard]] LinkSample read_link(const std::filesystem::path& dev_dir);
[[nodiscard]] Result<DeviceLink> read_device_link(const std::filesystem::path& sysfs_root,
                                                  std::string_view bdf);

// "8.0 GT/s PCIe" -> 8.0; nullopt for "Unknown" or unparsable text.
[[nodiscard]] std::optional<double> parse_speed_gts(std::string_view s);

[[nodiscard]] json::Value to_json(const LinkSample& s);
[[nodiscard]] json::Value to_json(const DeviceLink& d);

} // namespace harness::pcie
