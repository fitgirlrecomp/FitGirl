#include <harness/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <string>
#include <system_error>

namespace harness::json {

namespace {

[[noreturn]] void misuse(const char* what) {
    // About to abort: a failed diagnostic write cannot be reported anywhere.
    static_cast<void>(std::fputs(what, stderr));
    static_cast<void>(std::fputc('\n', stderr));
    std::abort();
}

// Returns the length of the valid UTF-8 sequence starting at s[i], or 0 if invalid.
// Rejects overlong encodings, surrogates and code points above U+10FFFF.
std::size_t utf8_sequence_length(std::string_view s, std::size_t i) {
    const auto byte = [&](std::size_t k) {
        return static_cast<unsigned char>(s[k]);
    };
    const unsigned char b0 = byte(i);
    if (b0 < 0x80U) {
        return 1;
    }
    std::size_t len = 0;
    unsigned cp = 0;
    if ((b0 & 0xE0U) == 0xC0U) {
        len = 2;
        cp = b0 & 0x1FU;
    } else if ((b0 & 0xF0U) == 0xE0U) {
        len = 3;
        cp = b0 & 0x0FU;
    } else if ((b0 & 0xF8U) == 0xF0U) {
        len = 4;
        cp = b0 & 0x07U;
    } else {
        return 0;
    }
    if (i + len > s.size()) {
        return 0;
    }
    for (std::size_t k = 1; k < len; ++k) {
        const unsigned char b = byte(i + k);
        if ((b & 0xC0U) != 0x80U) {
            return 0;
        }
        cp = (cp << 6U) | (b & 0x3FU);
    }
    static constexpr std::array<unsigned, 5> min_cp{0, 0, 0x80, 0x800, 0x10000};
    if (cp < min_cp.at(len) || cp > 0x10FFFFU || (cp >= 0xD800U && cp <= 0xDFFFU)) {
        return 0;
    }
    return len;
}

class Serializer {
public:
    explicit Serializer(Format fmt) : fmt_(fmt) {}

    Result<void> write(const Value& v, int depth) {
        return std::visit([this, depth](const auto& x) { return write_alt(x, depth); },
                          v.storage());
    }

    std::string take() && { return std::move(out_); }

private:
    Result<void> write_alt(std::nullptr_t /*unused*/, int /*depth*/) {
        out_ += "null";
        return {};
    }
    Result<void> write_alt(bool b, int /*depth*/) {
        out_ += b ? "true" : "false";
        return {};
    }
    Result<void> write_alt(std::int64_t i, int /*depth*/) {
        append_integer(i);
        return {};
    }
    Result<void> write_alt(std::uint64_t u, int /*depth*/) {
        append_integer(u);
        return {};
    }
    Result<void> write_alt(double d, int /*depth*/) {
        if (!std::isfinite(d)) {
            return fail(std::format("json: non-finite number {}", d));
        }
        std::array<char, 32> buf{};
        const auto r = std::to_chars(buf.data(), buf.data() + buf.size(), d);
        if (r.ec != std::errc{}) {
            return fail("json: to_chars failed for double");
        }
        out_.append(buf.data(), r.ptr);
        return {};
    }
    Result<void> write_alt(const std::string& s, int /*depth*/) { return append_string(s); }

    Result<void> write_alt(const Array& a, int depth) {
        if (a.empty()) {
            out_ += "[]";
            return {};
        }
        const bool one_line = fmt_.indent < 0 || (fmt_.inline_scalar_arrays && all_scalar(a));
        out_ += '[';
        bool first = true;
        for (const Value& e : a) {
            if (!first) {
                out_ += ',';
                if (one_line && fmt_.indent >= 0) {
                    out_ += ' ';
                }
            }
            first = false;
            if (!one_line) {
                newline(depth + 1);
            }
            if (auto r = write(e, depth + 1); !r) {
                return r;
            }
        }
        if (!one_line) {
            newline(depth);
        }
        out_ += ']';
        return {};
    }

    Result<void> write_alt(const Object& o, int depth) {
        if (o.empty()) {
            out_ += "{}";
            return {};
        }
        out_ += '{';
        bool first = true;
        for (const auto& [key, value] : o) {
            if (!first) {
                out_ += ',';
            }
            first = false;
            newline(depth + 1);
            if (auto r = append_string(key); !r) {
                return r;
            }
            out_ += fmt_.indent < 0 ? ":" : ": ";
            if (auto r = write(value, depth + 1); !r) {
                return wrap(std::format("key \"{}\"", key), r.error());
            }
        }
        newline(depth);
        out_ += '}';
        return {};
    }

    static bool all_scalar(const Array& a) {
        return std::ranges::all_of(a,
                                   [](const Value& e) { return !e.is_array() && !e.is_object(); });
    }

    void newline(int depth) {
        if (fmt_.indent < 0) {
            return;
        }
        out_ += '\n';
        out_.append(static_cast<std::size_t>(depth) * static_cast<std::size_t>(fmt_.indent), ' ');
    }

    template <class I>
    void append_integer(I value) {
        std::array<char, 24> buf{};
        const auto r = std::to_chars(buf.data(), buf.data() + buf.size(), value);
        out_.append(buf.data(), r.ptr);
    }

    Result<void> append_string(std::string_view s) {
        out_ += '"';
        std::size_t i = 0;
        while (i < s.size()) {
            const char c = s[i];
            const auto uc = static_cast<unsigned char>(c);
            switch (c) {
            case '"':
                out_ += "\\\"";
                break;
            case '\\':
                out_ += "\\\\";
                break;
            case '\b':
                out_ += "\\b";
                break;
            case '\f':
                out_ += "\\f";
                break;
            case '\n':
                out_ += "\\n";
                break;
            case '\r':
                out_ += "\\r";
                break;
            case '\t':
                out_ += "\\t";
                break;
            default:
                if (uc < 0x20U) {
                    out_ += std::format("\\u{:04x}", static_cast<unsigned>(uc));
                } else if (uc < 0x80U) {
                    out_ += c;
                } else {
                    const std::size_t len = utf8_sequence_length(s, i);
                    if (len == 0) {
                        return fail(std::format("json: invalid UTF-8 at byte {} of string", i));
                    }
                    out_.append(s.substr(i, len));
                    i += len;
                    continue;
                }
            }
            ++i;
        }
        out_ += '"';
        return {};
    }

    Format fmt_;
    std::string out_;
};

} // namespace

Value& Value::set(std::string_view key, Value v) & {
    if (is_null()) {
        v_ = Object{};
    }
    auto* obj = std::get_if<Object>(&v_);
    if (obj == nullptr) {
        misuse("json::Value::set called on a non-object");
    }
    for (auto& [k, existing] : *obj) {
        if (k == key) {
            existing = std::move(v);
            return *this;
        }
    }
    obj->emplace_back(std::string(key), std::move(v));
    return *this;
}

Value& Value::push(Value v) & {
    if (is_null()) {
        v_ = Array{};
    }
    auto* arr = std::get_if<Array>(&v_);
    if (arr == nullptr) {
        misuse("json::Value::push called on a non-array");
    }
    arr->push_back(std::move(v));
    return *this;
}

std::size_t Value::size() const noexcept {
    if (const auto* a = std::get_if<Array>(&v_)) {
        return a->size();
    }
    if (const auto* o = std::get_if<Object>(&v_)) {
        return o->size();
    }
    return 0;
}

const Value* Value::find(std::string_view key) const noexcept {
    const auto* obj = std::get_if<Object>(&v_);
    if (obj == nullptr) {
        return nullptr;
    }
    for (const auto& [k, v] : *obj) {
        if (k == key) {
            return &v;
        }
    }
    return nullptr;
}

Result<std::string> serialize(const Value& v, Format fmt) {
    Serializer s(fmt);
    if (auto r = s.write(v, 0); !r) {
        return std::unexpected(r.error());
    }
    return std::move(s).take();
}

} // namespace harness::json
