#pragma once

// Deterministic JSON inventory of a parsed PE image (schema below). The same input file and
// options always produce byte-identical output: no clocks, no environment.

#include <harness/json.hpp>

#include <cstdint>
#include <loader/pe.hpp>
#include <string>
#include <string_view>

namespace inspector {

inline constexpr std::string_view schema = "phase1.pe-inventory.v1";

struct Input {
    std::string path;
    std::uint64_t size = 0;
    std::string sha256;
};

struct Options {
    bool relocation_entries = false; // list every base relocation, not only counts
};

[[nodiscard]] harness::json::Value inventory(const Input& input, const loader::pe::Image& image,
                                             const Options& options);

// Inventory for a file whose headers could not be parsed.
[[nodiscard]] harness::json::Value failure(const Input& input, std::string_view error);

// True when every parsed table is ok or absent.
[[nodiscard]] bool tables_ok(const loader::pe::Image& image) noexcept;

} // namespace inspector
