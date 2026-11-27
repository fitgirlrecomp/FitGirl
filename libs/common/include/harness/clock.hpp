#pragma once

#include <time.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <string>

namespace harness::clock {

inline constexpr std::int64_t ns_per_s = 1'000'000'000;

[[nodiscard]] inline std::int64_t to_ns(const timespec& ts) noexcept {
    return (static_cast<std::int64_t>(ts.tv_sec) * ns_per_s) +
           static_cast<std::int64_t>(ts.tv_nsec);
}

// CLOCK_MONOTONIC_RAW in nanoseconds: not slewed by NTP, same domain as
// VK_TIME_DOMAIN_CLOCK_MONOTONIC_RAW_KHR. Aborts if the clock cannot be read (Linux >= 2.6.28
// always provides it): a zero timestamp in a record would be silently wrong.
[[nodiscard]] inline std::int64_t monotonic_raw_ns() noexcept {
    timespec ts{};
    if (::clock_gettime(CLOCK_MONOTONIC_RAW, &ts) != 0) {
        std::abort();
    }
    return to_ns(ts);
}

[[nodiscard]] inline std::int64_t monotonic_raw_resolution_ns() noexcept {
    timespec ts{};
    if (::clock_getres(CLOCK_MONOTONIC_RAW, &ts) != 0) {
        std::abort();
    }
    return to_ns(ts);
}

// 2026-11-26T17:18:21.665935551Z
[[nodiscard]] inline std::string utc_iso8601_now() {
    const auto now = std::chrono::floor<std::chrono::nanoseconds>(std::chrono::system_clock::now());
    return std::format("{:%FT%TZ}", now);
}

// 20261126T171821Z (for file names)
[[nodiscard]] inline std::string utc_compact_now() {
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    return std::format("{:%Y%m%dT%H%M%SZ}", now);
}

} // namespace harness::clock
