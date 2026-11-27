// libs/shader container inspection on synthetic DXBC containers (no title data).
#include <doctest/doctest.h>
#include <shader/translate.hpp>

#include <cstring>
#include <string>
#include <vector>

namespace {

void put32(std::vector<std::byte>& b, size_t at, uint32_t v) {
    std::memcpy(b.data() + at, &v, 4);
}

// A DXBC container with the given parts (each 4 payload bytes).
std::vector<std::byte> container(const std::vector<std::string>& tags) {
    const size_t header = 32 + 4 * tags.size();
    std::vector<std::byte> b(header + 12 * tags.size());
    std::memcpy(b.data(), "DXBC", 4);
    put32(b, 24, static_cast<uint32_t>(b.size()));
    put32(b, 28, static_cast<uint32_t>(tags.size()));
    for (size_t i = 0; i < tags.size(); ++i) {
        const size_t at = header + 12 * i;
        put32(b, 32 + 4 * i, static_cast<uint32_t>(at));
        std::memcpy(b.data() + at, tags[i].data(), 4);
        put32(b, at + 4, 4);
    }
    return b;
}

} // namespace

TEST_CASE("shader container: DXIL, DXBC and unknown formats") {
    auto dxil = container({"SFI0", "RTS0", "DXIL"});
    auto info = shader::inspect(dxil);
    CHECK(info.format == shader::SourceFormat::dxil);
    CHECK(info.parts == std::vector<std::string>{"SFI0", "RTS0", "DXIL"});
    CHECK(shader::inspect(container({"ISGN", "SHEX"})).format == shader::SourceFormat::dxbc);
    CHECK(shader::inspect(container({"RTS0"})).format == shader::SourceFormat::unknown);
}

TEST_CASE("shader container: malformed input is rejected without reading out of bounds") {
    auto b = container({"DXIL"});
    auto truncated = b;
    truncated.resize(20);
    CHECK(shader::inspect(truncated).format == shader::SourceFormat::unknown);
    auto bad_total = b;
    put32(bad_total, 24, static_cast<uint32_t>(b.size() + 1));
    CHECK(shader::inspect(bad_total).format == shader::SourceFormat::unknown);
    auto bad_offset = b;
    put32(bad_offset, 32, static_cast<uint32_t>(b.size() - 4));
    CHECK(shader::inspect(bad_offset).format == shader::SourceFormat::unknown);
    auto bad_size = b;
    put32(bad_size, 36 + 4, 1000);
    CHECK(shader::inspect(bad_size).format == shader::SourceFormat::unknown);
    auto not_dxbc = b;
    std::memcpy(not_dxbc.data(), "DXBD", 4);
    CHECK(shader::inspect(not_dxbc).parts.empty());
}
