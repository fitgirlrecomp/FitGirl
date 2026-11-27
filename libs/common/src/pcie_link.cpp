#include <harness/clock.hpp>
#include <harness/pcie_link.hpp>
#include <harness/sysfs.hpp>

#include <algorithm>
#include <charconv>
#include <format>
#include <system_error>

namespace harness::pcie {

std::filesystem::path device_dir(const std::filesystem::path& sysfs_root, std::string_view bdf) {
    return sysfs_root / "bus" / "pci" / "devices" / std::string(bdf);
}

Result<std::vector<std::string>> display_devices(const std::filesystem::path& sysfs_root) {
    const auto dir = sysfs_root / "bus" / "pci" / "devices";
    std::error_code ec;
    std::vector<std::string> out;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        auto cls = sysfs::read_text(it->path() / "class");
        if (!cls) {
            continue;
        }
        auto code = sysfs::parse_u64(*cls, 16);
        if (code && (*code >> 16U) == 0x03U) {
            out.push_back(it->path().filename().string());
        }
    }
    if (ec) {
        return fail(std::format("list {}: {}", dir.string(), ec.message()));
    }
    std::ranges::sort(out);
    return out;
}

LinkSample read_link(const std::filesystem::path& dev_dir) {
    LinkSample s;
    s.t_ns = clock::monotonic_raw_ns();
    auto speed = sysfs::read_text(dev_dir / "current_link_speed");
    auto width = sysfs::read_text(dev_dir / "current_link_width");
    if (speed) {
        s.speed = *speed;
    } else {
        s.error = speed.error().message;
    }
    if (width) {
        s.width = *width;
    } else {
        s.error += (s.error.empty() ? "" : "; ") + width.error().message;
    }
    return s;
}

Result<DeviceLink> read_device_link(const std::filesystem::path& sysfs_root, std::string_view bdf) {
    const auto dir = device_dir(sysfs_root, bdf);
    DeviceLink d;
    d.bdf = std::string(bdf);
    auto vendor = sysfs::read_text(dir / "vendor");
    if (!vendor) {
        return std::unexpected(vendor.error());
    }
    d.vendor = *vendor;
    d.device = sysfs::read_text(dir / "device").value_or("");
    d.class_code = sysfs::read_text(dir / "class").value_or("");
    d.max_speed = sysfs::read_text(dir / "max_link_speed").value_or("");
    d.max_width = sysfs::read_text(dir / "max_link_width").value_or("");
    d.current = read_link(dir);
    std::error_code ec;
    const auto real = std::filesystem::canonical(dir, ec);
    if (!ec) {
        const auto parent = real.parent_path();
        if (std::filesystem::exists(parent / "max_link_speed", ec)) {
            d.upstream_bdf = parent.filename().string();
            d.upstream_max_speed = sysfs::read_text(parent / "max_link_speed").value_or("");
            d.upstream_max_width = sysfs::read_text(parent / "max_link_width").value_or("");
        }
    }
    return d;
}

std::optional<double> parse_speed_gts(std::string_view s) {
    s = sysfs::trim(s);
    const auto sp = s.find(" GT/s");
    if (sp == std::string_view::npos) {
        return std::nullopt;
    }
    double v = 0;
    const std::string_view num = s.substr(0, sp);
    const auto r = std::from_chars(num.data(), num.data() + num.size(), v);
    if (r.ec != std::errc{} || r.ptr != num.data() + num.size()) {
        return std::nullopt;
    }
    return v;
}

json::Value to_json(const LinkSample& s) {
    auto v = json::Value::object().set("t_ns", s.t_ns).set("speed", s.speed).set("width", s.width);
    if (!s.error.empty()) {
        v.set("error", s.error);
    }
    return v;
}

json::Value to_json(const DeviceLink& d) {
    return json::Value::object()
        .set("bdf", d.bdf)
        .set("vendor", d.vendor)
        .set("device", d.device)
        .set("class", d.class_code)
        .set("max_speed", d.max_speed)
        .set("max_width", d.max_width)
        .set("current", to_json(d.current))
        .set("upstream", json::Value::object()
                             .set("bdf", d.upstream_bdf)
                             .set("max_speed", d.upstream_max_speed)
                             .set("max_width", d.upstream_max_width));
}

} // namespace harness::pcie
