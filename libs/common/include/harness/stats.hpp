#pragma once

// Summary statistics. Quantiles: linear interpolation between order statistics, virtual
// index h = (n-1)q, written to match numpy.percentile(method="linear") bit for bit
// (including numpy's two-sided lerp). The median is the 0.5 quantile by the same rule.

#include <harness/error.hpp>
#include <harness/json.hpp>

#include <cstddef>
#include <span>

namespace harness::stats {

struct Summary {
    std::size_t n = 0;
    double min = 0;
    double q1 = 0;
    double median = 0;
    double q3 = 0;
    double iqr = 0; // q3 - q1
    double p99 = 0;
    double max = 0;
};

// `sorted` must be non-empty and ascending; 0 <= q <= 1.
[[nodiscard]] double quantile_sorted(std::span<const double> sorted, double q) noexcept;

// Fails on empty input or any non-finite sample.
[[nodiscard]] Result<Summary> summarize(std::span<const double> samples);

[[nodiscard]] json::Value to_json(const Summary& s);

} // namespace harness::stats
