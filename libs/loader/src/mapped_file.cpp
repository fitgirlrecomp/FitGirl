#include <harness/fd.hpp>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <filesystem>
#include <format>
#include <loader/mapped_file.hpp>
#include <utility>

namespace loader {

MappedFile::MappedFile(MappedFile&& o) noexcept
    : map_(std::exchange(o.map_, nullptr)), size_(std::exchange(o.size_, 0)) {}

MappedFile& MappedFile::operator=(MappedFile&& o) noexcept {
    if (this != &o) {
        reset();
        map_ = std::exchange(o.map_, nullptr);
        size_ = std::exchange(o.size_, 0);
    }
    return *this;
}

MappedFile::~MappedFile() {
    reset();
}

void MappedFile::reset() noexcept {
    if (map_ != nullptr) {
        static_cast<void>(::munmap(map_, size_));
    }
    map_ = nullptr;
    size_ = 0;
}

harness::Result<MappedFile> MappedFile::open(const std::filesystem::path& path) {
    const harness::UniqueFd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
    if (!fd) {
        return harness::fail_errno(std::format("open {}", path.string()), errno);
    }
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0) {
        return harness::fail_errno(std::format("fstat {}", path.string()), errno);
    }
    if (!S_ISREG(st.st_mode)) {
        return harness::fail(std::format("{}: not a regular file", path.string()));
    }
    const auto size = static_cast<std::size_t>(st.st_size);
    if (size == 0) {
        return MappedFile(nullptr, 0);
    }
    void* map = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd.get(), 0);
    if (map == MAP_FAILED) {
        return harness::fail_errno(std::format("mmap {}", path.string()), errno);
    }
    return MappedFile(map, size);
}

} // namespace loader
