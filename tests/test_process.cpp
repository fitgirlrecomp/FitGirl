#include <harness/process.hpp>

#include <doctest/doctest.h>

#include <array>
#include <chrono>
#include <string>

using harness::process::run_capture;

TEST_CASE("run_capture captures stdout and exit code") {
    const std::array<std::string, 3> argv{"sh", "-c", "printf 'a b'; exit 3"};
    auto r = run_capture(argv);
    REQUIRE(r.has_value());
    CHECK(r->out == "a b");
    CHECK(r->exit_code == 3);
}

TEST_CASE("run_capture kills a child that exceeds the timeout") {
    const std::array<std::string, 2> argv{"sleep", "5"};
    const auto t0 = std::chrono::steady_clock::now();
    auto r = run_capture(argv, std::chrono::milliseconds(200));
    const auto elapsed = std::chrono::steady_clock::now() - t0;
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().message.find("timed out") != std::string::npos);
    CHECK(elapsed < std::chrono::seconds(2));
}

TEST_CASE("run_capture passes only PATH and LC_ALL to the child") {
    const std::array<std::string, 1> argv{"env"};
    auto r = run_capture(argv);
    REQUIRE(r.has_value());
    CHECK(r->out.find("LC_ALL=C\n") != std::string::npos);
    CHECK(r->out.find("PATH=") != std::string::npos);
    CHECK(r->out.find("HOME=") == std::string::npos);
    // Exactly two lines.
    std::size_t lines = 0;
    for (const char c : r->out) {
        lines += c == '\n' ? 1U : 0U;
    }
    CHECK(lines == 2);
}

TEST_CASE("run_capture reports a missing program") {
    const std::array<std::string, 1> argv{"definitely-not-a-program-phase0"};
    CHECK_FALSE(run_capture(argv).has_value());
}
