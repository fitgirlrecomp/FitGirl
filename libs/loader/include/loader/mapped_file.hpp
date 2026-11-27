#pragma once

// Read-only, private memory mapping of a whole file. The file is opened O_RDONLY and
// mapped PROT_READ; nothing is ever written back.

#include <harness/error.hpp>

#include <cstddef>
#include <filesystem>
#include <span>

namespace loader {

class MappedFile {
public:
    MappedFile() noexcept = default;
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    MappedFile(MappedFile&& o) noexcept;
    MappedFile& operator=(MappedFile&& o) noexcept;
    ~MappedFile();

    [[nodiscard]] static harness::Result<MappedFile> open(const std::filesystem::path& path);

    [[nodiscard]] std::span<const std::byte> bytes() const noexcept {
        return {static_cast<const std::byte*>(map_), size_};
    }

private:
    MappedFile(void* map, std::size_t size) noexcept : map_(map), size_(size) {}
    void reset() noexcept;

    void* map_ = nullptr; // nullptr for an empty file (nothing mapped)
    std::size_t size_ = 0;
};

} // namespace loader
