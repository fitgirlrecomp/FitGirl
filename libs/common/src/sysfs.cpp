#include <harness/fd.hpp>
#include <harness/sysfs.hpp>

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <format>

namespace harness::sysfs {

std::string_view trim(std::string_view s) noexcept {
    constexpr std::string_view ws = " \t\n\r";
    const auto b = s.find_first_not_of(ws);
    if (b == std::string_view::npos) {
        return {};
    }
    const auto e = s.find_last_not_of(ws);
    return s.substr(b, e - b + 1);
}

Result<std::string> read_text(const std::filesystem::path& p, std::size_t max_bytes) {
    const UniqueFd fd(::open(p.c_str(), O_RDONLY | O_CLOEXEC));
    if (!fd) {
        const int err = errno; // capture before std::format allocates
        return fail_errno(std::format("open {}", p.string()), err);
    }
    std::string out;
    std::array<char, 4096> buf{};
    for (;;) {
        const ssize_t n = ::read(fd.get(), buf.data(), buf.size());
        if (n < 0) {
            const int err = errno;
            if (err == EINTR) {
                continue;
            }
            return fail_errno(std::format("read {}", p.string()), err);
        }
        if (n == 0) {
            break;
        }
        out.append(buf.data(), static_cast<std::size_t>(n));
        if (out.size() > max_bytes) {
            return fail(std::format("read {}: larger than {} bytes", p.string(), max_bytes));
        }
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) {
        out.pop_back();
    }
    return out;
}

Result<std::int64_t> parse_int(std::string_view s) {
    s = trim(s);
    std::int64_t v = 0;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size() || s.empty()) {
        return fail(std::format("not an integer: \"{}\"", s));
    }
    return v;
}

Result<std::uint64_t> parse_u64(std::string_view s, int base) {
    s = trim(s);
    if (base == 16 && (s.starts_with("0x") || s.starts_with("0X"))) {
        s.remove_prefix(2);
    }
    std::uint64_t v = 0;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), v, base);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size() || s.empty()) {
        return fail(std::format("not an unsigned base-{} integer: \"{}\"", base, s));
    }
    return v;
}

Result<std::int64_t> read_int(const std::filesystem::path& p) {
    auto text = read_text(p);
    if (!text) {
        return std::unexpected(text.error());
    }
    auto v = parse_int(*text);
    if (!v) {
        return wrap(p.string(), v.error());
    }
    return v;
}

Result<std::vector<unsigned>> parse_cpu_list(std::string_view s) {
    s = trim(s);
    std::vector<unsigned> out;
    if (s.empty()) {
        return out;
    }
    const auto parse_one = [](std::string_view t) -> Result<unsigned> {
        unsigned v = 0;
        const auto r = std::from_chars(t.data(), t.data() + t.size(), v);
        if (t.empty() || r.ec != std::errc{} || r.ptr != t.data() + t.size()) {
            return fail(std::format("bad cpu number \"{}\"", t));
        }
        return v;
    };
    std::size_t pos = 0;
    while (pos <= s.size()) {
        const auto comma = s.find(',', pos);
        const auto item =
            s.substr(pos, comma == std::string_view::npos ? std::string_view::npos : comma - pos);
        const auto dash = item.find('-');
        unsigned lo = 0;
        unsigned hi = 0;
        if (dash == std::string_view::npos) {
            auto v = parse_one(item);
            if (!v) {
                return wrap(std::format("cpu list \"{}\"", s), v.error());
            }
            lo = hi = *v;
        } else {
            auto a = parse_one(item.substr(0, dash));
            auto b = parse_one(item.substr(dash + 1));
            if (!a || !b) {
                return fail(std::format(R"(cpu list "{}": bad range "{}")", s, item));
            }
            lo = *a;
            hi = *b;
            if (hi < lo) {
                return fail(std::format(R"(cpu list "{}": reversed range "{}")", s, item));
            }
        }
        if (hi >= max_cpus) {
            return fail(std::format("cpu list \"{}\": cpu {} exceeds limit {}", s, hi, max_cpus));
        }
        if (!out.empty() && lo <= out.back()) {
            return fail(std::format(R"(cpu list "{}": unsorted or overlapping at "{}")", s, item));
        }
        for (unsigned c = lo; c < hi; ++c) { // c < hi, then hi: cannot wrap
            out.push_back(c);
        }
        out.push_back(hi);
        if (comma == std::string_view::npos) {
            break;
        }
        pos = comma + 1;
    }
    return out;
}

Result<std::vector<unsigned>> list_cpu_dirs(const std::filesystem::path& sysfs_root) {
    const auto dir = sysfs_root / "devices" / "system" / "cpu";
    std::error_code ec;
    std::vector<unsigned> out;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (!name.starts_with("cpu") || name.size() == 3) {
            continue;
        }
        unsigned n = 0;
        const char* first = name.data() + 3;
        const char* last = name.data() + name.size();
        const auto r = std::from_chars(first, last, n);
        if (r.ec == std::errc{} && r.ptr == last) {
            out.push_back(n);
        }
    }
    if (ec) {
        return fail(std::format("list {}: {}", dir.string(), ec.message()));
    }
    std::ranges::sort(out);
    return out;
}

std::string format_cpu_list(std::span<const unsigned> cpus) {
    std::string out;
    std::size_t i = 0;
    while (i < cpus.size()) {
        std::size_t j = i;
        while (j + 1 < cpus.size() && cpus[j + 1] == cpus[j] + 1) {
            ++j;
        }
        if (!out.empty()) {
            out += ',';
        }
        out += j == i ? std::format("{}", cpus[i]) : std::format("{}-{}", cpus[i], cpus[j]);
        i = j + 1;
    }
    return out;
}

} // namespace harness::sysfs
