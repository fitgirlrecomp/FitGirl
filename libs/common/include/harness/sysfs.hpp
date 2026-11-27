#pragma once

// Reading small text files from sysfs/procfs and parsing kernel list formats.

#include <harness/error.hpp>

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace harness::sysfs {

// Whole file as text, trailing newlines removed. Fails above max_bytes.
[[nodiscard]] Result<std::string> read_text(const std::filesystem::path& p,
                                            std::size_t max_bytes = std::size_t{1} << 20U);

// Decimal integer file (surrounding whitespace allowed).
[[nodiscard]] Result<std::int64_t> read_int(const std::filesystem::path& p);

[[nodiscard]] Result<std::int64_t> parse_int(std::string_view s);
[[nodiscard]] Result<std::uint64_t> parse_u64(std::string_view s, int base = 10);

// Upper bound on CPU numbers accepted by parse_cpu_list (kernel NR_CPUS max is 8192).
inline constexpr unsigned max_cpus = 1U << 16U;

// Kernel cpu-list syntax as printed by sysfs: "0-2,6-8", "5", "" (empty set).
// Result is sorted and unique. Overlapping or reversed ranges, and CPU numbers >= max_cpus,
// are errors.
[[nodiscard]] Result<std::vector<unsigned>> parse_cpu_list(std::string_view s);

// Inverse of parse_cpu_list for sorted, unique input: {0,1,2,6,7,8} -> "0-2,6-8".
[[nodiscard]] std::string format_cpu_list(std::span<const unsigned> cpus);

[[nodiscard]] std::string_view trim(std::string_view s) noexcept;

// Numbers N of <sysfs_root>/devices/system/cpu/cpuN directories, ascending. Includes offline
// CPUs; callers check the `online` lists themselves.
[[nodiscard]] Result<std::vector<unsigned>> list_cpu_dirs(const std::filesystem::path& sysfs_root);

} // namespace harness::sysfs
