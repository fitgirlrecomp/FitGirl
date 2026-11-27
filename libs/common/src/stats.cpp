#include <harness/stats.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <vector>

namespace harness::stats {

double quantile_sorted(std::span<const double> sorted, double q) noexcept {
    const std::size_t n = sorted.size();
    const double h = static_cast<double>(n - 1) * q;
    const double lo_f = std::floor(h);
    auto lo = static_cast<std::size_t>(lo_f);
    lo = std::min(lo, n - 1);
    const std::size_t hi = std::min(lo + 1, n - 1);
    const double gamma = h - lo_f;
    const double a = sorted[lo];
    const double b = sorted[hi];
    const double diff = b - a;
    // numpy _lerp: a + diff*t, but b - diff*(1-t) where t >= 0.5.
    return gamma >= 0.5 ? b - (diff * (1.0 - gamma)) : a + (diff * gamma);
}

Result<Summary> summarize(std::span<const double> samples) {
    if (samples.empty()) {
        return fail("summarize: no samples");
    }
    std::vector<double> v(samples.begin(), samples.end());
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (!std::isfinite(v[i])) {
            return fail(std::format("summarize: sample {} is not finite", i));
        }
    }
    std::ranges::sort(v);
    Summary s;
    s.n = v.size();
    s.min = v.front();
    s.max = v.back();
    s.q1 = quantile_sorted(v, 0.25);
    s.median = quantile_sorted(v, 0.5);
    s.q3 = quantile_sorted(v, 0.75);
    s.iqr = s.q3 - s.q1;
    s.p99 = quantile_sorted(v, 0.99);
    return s;
}

json::Value to_json(const Summary& s) {
    return json::Value::object()
        .set("n", s.n)
        .set("min", s.min)
        .set("q1", s.q1)
        .set("median", s.median)
        .set("q3", s.q3)
        .set("iqr", s.iqr)
        .set("p99", s.p99)
        .set("max", s.max);
}

} // namespace harness::stats
