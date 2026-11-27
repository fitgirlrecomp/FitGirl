#include <harness/stats.hpp>

#include <doctest/doctest.h>

#include <limits>
#include <vector>

using harness::stats::summarize;

// Reference values from numpy 2.2.4: np.percentile(a, [25, 50, 75, 99]) (method="linear").
// Compared with ==: the C++ implementation must agree bit for bit.

TEST_CASE("stats match numpy percentile exactly: 1..10") {
    const std::vector<double> a{1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    auto s = summarize(a);
    REQUIRE(s.has_value());
    CHECK(s->n == 10);
    CHECK(s->q1 == 3.25);
    CHECK(s->median == 5.5);
    CHECK(s->q3 == 7.75);
    CHECK(s->p99 == 9.91);
    CHECK(s->iqr == 4.5);
    CHECK(s->min == 1);
    CHECK(s->max == 10);
}

TEST_CASE("stats match numpy percentile exactly: unsorted input") {
    const std::vector<double> a{3.5, 1.0, 2.0};
    auto s = summarize(a);
    REQUIRE(s.has_value());
    CHECK(s->q1 == 1.5);
    CHECK(s->median == 2.0);
    CHECK(s->q3 == 2.75);
    CHECK(s->p99 == 3.4699999999999998);
}

TEST_CASE("stats match numpy percentile exactly: fractional data") {
    const std::vector<double> a{0.1, 0.7, 0.2, 0.9, 0.4};
    auto s = summarize(a);
    REQUIRE(s.has_value());
    CHECK(s->q1 == 0.2);
    CHECK(s->median == 0.4);
    CHECK(s->q3 == 0.7);
    CHECK(s->p99 == 0.892);
}

TEST_CASE("stats single sample") {
    const std::vector<double> a{42.0};
    auto s = summarize(a);
    REQUIRE(s.has_value());
    CHECK(s->n == 1);
    CHECK(s->median == 42.0);
    CHECK(s->p99 == 42.0);
    CHECK(s->iqr == 0.0);
}

TEST_CASE("stats reject empty and non-finite input") {
    CHECK_FALSE(summarize(std::vector<double>{}).has_value());
    CHECK_FALSE(
        summarize(std::vector<double>{1.0, std::numeric_limits<double>::quiet_NaN()}).has_value());
}
