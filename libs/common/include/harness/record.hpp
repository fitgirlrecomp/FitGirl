#pragma once

// Write-once result records.
//   <results_dir>/raw/<run_id>.json   created with O_EXCL, then made read-only (0444)
//   <results_dir>/manifest.jsonl      one compact JSON line appended per record

#include <harness/error.hpp>
#include <harness/json.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace harness::record {

// <utc compact>-<tool>-<8 hex>, e.g. 20261126T171821Z-topology-1a2b3c4d
[[nodiscard]] std::string make_run_id(std::string_view tool);

// Default results directory baked in at configure time (repo/results).
[[nodiscard]] std::filesystem::path default_results_dir();

struct Written {
    std::filesystem::path file;
    std::string sha256;
    std::uintmax_t bytes = 0;
};

// Serializes `record`, writes it, hashes it, appends the manifest line. Never overwrites:
// an existing file with the same run id is an error.
[[nodiscard]] Result<Written> write(const std::filesystem::path& results_dir,
                                    std::string_view run_id, std::string_view tool,
                                    std::string_view experiment, const json::Value& record);

// SHA-256 hex digest via coreutils sha256sum.
[[nodiscard]] Result<std::string> sha256_file(const std::filesystem::path& p);

} // namespace harness::record
