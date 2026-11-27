#pragma once

#include <harness/error.hpp>

#include <chrono>
#include <cstddef>
#include <span>
#include <string>

namespace harness::process {

struct Output {
    int exit_code = -1; // 128 + signal number if killed by a signal
    std::string out;    // captured stdout
};

// Runs argv[0] (PATH lookup) directly, no shell. stdin and stderr are /dev/null.
// The child gets a minimal environment (PATH, LC_ALL=C), never the parent's: no tokens or
// credentials are passed on, and output is locale-independent.
// Fails if the program cannot be started, stdout exceeds max_bytes, reading fails, or it
// runs longer than `timeout` (the child is then killed and reaped).
[[nodiscard]] Result<Output>
run_capture(std::span<const std::string> argv,
            std::chrono::milliseconds timeout = std::chrono::seconds(10),
            std::size_t max_bytes = std::size_t{1} << 20U);

} // namespace harness::process
