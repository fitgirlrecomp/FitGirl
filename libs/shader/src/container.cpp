#include <shader/translate.hpp>

#include <cstring>

namespace shader {
namespace {

uint32_t u32_at(std::span<const std::byte> b, size_t at) {
    uint32_t v = 0;
    std::memcpy(&v, b.data() + at, 4);
    return v;
}

} // namespace

const char* name(SourceFormat format) {
    switch (format) {
    case SourceFormat::dxil: return "dxil";
    case SourceFormat::dxbc: return "dxbc";
    case SourceFormat::unknown: break;
    }
    return "unknown";
}

ContainerInfo inspect(std::span<const std::byte> blob) {
    ContainerInfo info;
    if (blob.size() < 32 || std::memcmp(blob.data(), "DXBC", 4) != 0)
        return info;
    const uint32_t total = u32_at(blob, 24), count = u32_at(blob, 28);
    if (total > blob.size() || count > 256 || 32ull + 4ull * count > total)
        return info;
    bool dxil = false, dxbc = false;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t at = u32_at(blob, 32 + 4 * i);
        if (at + 8ull > total || at + 8ull + u32_at(blob, at + 4) > total)
            return ContainerInfo{};
        std::string tag(reinterpret_cast<const char*>(blob.data()) + at, 4);
        dxil = dxil || tag == "DXIL";
        dxbc = dxbc || tag == "SHDR" || tag == "SHEX";
        info.parts.push_back(std::move(tag));
    }
    info.format = dxil ? SourceFormat::dxil : dxbc ? SourceFormat::dxbc : SourceFormat::unknown;
    return info;
}

} // namespace shader
