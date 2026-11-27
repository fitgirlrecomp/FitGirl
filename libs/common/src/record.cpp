#include <harness/build_info.hpp>
#include <harness/clock.hpp>
#include <harness/fd.hpp>
#include <harness/git_info.hpp>
#include <harness/process.hpp>
#include <harness/record.hpp>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <format>
#include <random>
#include <system_error>

namespace harness::record {

namespace {

Result<void> write_all(int fd, std::string_view data, const std::filesystem::path& p) {
    while (!data.empty()) {
        const ssize_t n = ::write(fd, data.data(), data.size());
        if (n < 0) {
            const int err = errno; // capture before std::format allocates
            if (err == EINTR) {
                continue;
            }
            return fail_errno(std::format("write {}", p.string()), err);
        }
        data.remove_prefix(static_cast<std::size_t>(n));
    }
    return {};
}

bool is_hex_digest(std::string_view s) {
    if (s.size() != 64) {
        return false;
    }
    return std::ranges::all_of(
        s, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

} // namespace

std::string make_run_id(std::string_view tool) {
    std::random_device rd;
    const auto r = static_cast<std::uint32_t>(rd());
    return std::format("{}-{}-{:08x}", clock::utc_compact_now(), tool, r);
}

std::filesystem::path default_results_dir() {
    return build::default_results_dir;
}

Result<std::string> sha256_file(const std::filesystem::path& p) {
    const std::array<std::string, 3> argv{"sha256sum", "--", p.string()};
    auto r = process::run_capture(argv);
    if (!r) {
        return std::unexpected(r.error());
    }
    if (r->exit_code != 0) {
        return fail(std::format("sha256sum {} exited with {}", p.string(), r->exit_code));
    }
    std::string_view out = r->out;
    // sha256sum prefixes the line with '\\' when it escapes special characters in the name.
    if (out.starts_with('\\')) {
        out.remove_prefix(1);
    }
    const auto digest = out.substr(0, out.find(' '));
    if (!is_hex_digest(digest)) {
        return fail(std::format("sha256sum {}: unexpected output", p.string()));
    }
    return std::string(digest);
}

Result<Written> write(const std::filesystem::path& results_dir, std::string_view run_id,
                      std::string_view tool, std::string_view experiment,
                      const json::Value& record) {
    auto text = json::serialize(record);
    if (!text) {
        return wrap("serialize record", text.error());
    }
    text->push_back('\n');

    const auto raw_dir = results_dir / "raw";
    std::error_code ec;
    std::filesystem::create_directories(raw_dir, ec);
    if (ec) {
        return fail(std::format("create {}: {}", raw_dir.string(), ec.message()));
    }

    Written w;
    w.file = raw_dir / std::format("{}.json", run_id);
    {
        UniqueFd fd(::open(w.file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644));
        if (!fd) {
            const int err = errno;
            return fail_errno(
                std::format("create {} (records are never overwritten)", w.file.string()), err);
        }
        if (auto r = write_all(fd.get(), *text, w.file); !r) {
            return std::unexpected(r.error());
        }
        if (::fsync(fd.get()) != 0) {
            const int err = errno;
            return fail_errno(std::format("fsync {}", w.file.string()), err);
        }
        if (::fchmod(fd.get(), 0444) != 0) {
            const int err = errno;
            return fail_errno(std::format("chmod 0444 {}", w.file.string()), err);
        }
        if (fd.close() != 0) {
            const int err = errno;
            return fail_errno(std::format("close {}", w.file.string()), err);
        }
    }
    w.bytes = text->size();

    auto digest = sha256_file(w.file);
    if (!digest) {
        return wrap(
            std::format("record {} written but not registered in manifest", w.file.string()),
            digest.error());
    }
    w.sha256 = *digest;

    const auto entry = json::Value::object()
                           .set("run_id", run_id)
                           .set("tool", tool)
                           .set("experiment", experiment)
                           .set("file", std::format("raw/{}.json", run_id))
                           .set("bytes", static_cast<std::uint64_t>(w.bytes))
                           .set("sha256", w.sha256)
                           .set("git_commit", build::git_commit)
                           .set("git_dirty", build::git_dirty)
                           .set("utc_written", clock::utc_iso8601_now());
    auto line = json::serialize_compact(entry);
    if (!line) {
        return wrap("serialize manifest entry", line.error());
    }
    line->push_back('\n');

    const auto manifest = results_dir / "manifest.jsonl";
    UniqueFd mfd(::open(manifest.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644));
    if (!mfd) {
        const int err = errno;
        return fail_errno(std::format("open {}", manifest.string()), err);
    }
    // Remember the size so a short write can be rolled back: a partial line would make every
    // later line unparsable.
    struct stat st{};
    if (::fstat(mfd.get(), &st) != 0) {
        const int err = errno;
        return fail_errno(std::format("fstat {}", manifest.string()), err);
    }
    // One write() so concurrent appenders cannot interleave within a line.
    const ssize_t n = ::write(mfd.get(), line->data(), line->size());
    if (n < 0 || static_cast<std::size_t>(n) != line->size()) {
        const int err = n < 0 ? errno : EIO;
        const bool rolled_back = n <= 0 || ::ftruncate(mfd.get(), st.st_size) == 0;
        return fail_errno(
            std::format("append {} (partial line {})", manifest.string(),
                        rolled_back ? "rolled back" : "NOT rolled back: repair by hand"),
            err);
    }
    if (::fsync(mfd.get()) != 0) {
        const int err = errno;
        return fail_errno(std::format("fsync {}", manifest.string()), err);
    }
    if (mfd.close() != 0) {
        const int err = errno;
        return fail_errno(std::format("close {}", manifest.string()), err);
    }
    return w;
}

} // namespace harness::record
