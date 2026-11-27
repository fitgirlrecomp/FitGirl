#pragma once

// Minimal write-only JSON: build a Value tree, then serialize it.
// Objects keep insertion order. Non-finite doubles and invalid UTF-8 are serialization
// errors (never silently altered).

#include <harness/error.hpp>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace harness::json {

class Value;
using Array = std::vector<Value>;
using Object = std::vector<std::pair<std::string, Value>>;

class Value {
public:
    using Storage = std::variant<std::nullptr_t, bool, std::int64_t, std::uint64_t, double,
                                 std::string, Array, Object>;

    Value() noexcept : v_(nullptr) {}
    Value(std::nullptr_t) noexcept : v_(nullptr) {}
    Value(bool b) noexcept : v_(b) {}

    template <std::signed_integral T>
        requires(!std::same_as<T, bool> && !std::same_as<T, char>)
    Value(T i) noexcept : v_(static_cast<std::int64_t>(i)) {}

    template <std::unsigned_integral T>
        requires(!std::same_as<T, bool> && !std::same_as<T, char>)
    Value(T u) noexcept : v_(static_cast<std::uint64_t>(u)) {}

    Value(double d) noexcept : v_(d) {}
    Value(std::string s) noexcept : v_(std::move(s)) {}
    Value(std::string_view s) : v_(std::string(s)) {}
    Value(const char* s) : v_(std::string(s)) {}
    Value(Array a) noexcept : v_(std::move(a)) {}
    Value(Object o) noexcept : v_(std::move(o)) {}

    [[nodiscard]] static Value object() { return {Object{}}; }
    [[nodiscard]] static Value array() { return {Array{}}; }

    // Object only (a null Value becomes an empty object first). Replaces an existing member
    // with the same key, so keys stay unique. Returns *this for chaining; on a temporary the
    // chain moves instead of copying.
    Value& set(std::string_view key, Value v) &;
    Value&& set(std::string_view key, Value v) && {
        set(key, std::move(v));
        return std::move(*this);
    }

    // Array only (a null Value becomes an empty array first). Returns *this.
    Value& push(Value v) &;
    Value&& push(Value v) && {
        push(std::move(v));
        return std::move(*this);
    }

    [[nodiscard]] const Storage& storage() const noexcept { return v_; }
    [[nodiscard]] bool is_null() const noexcept {
        return std::holds_alternative<std::nullptr_t>(v_);
    }
    [[nodiscard]] bool is_object() const noexcept { return std::holds_alternative<Object>(v_); }
    [[nodiscard]] bool is_array() const noexcept { return std::holds_alternative<Array>(v_); }
    [[nodiscard]] std::size_t size() const noexcept;

    // Object member lookup; nullptr if absent or not an object.
    [[nodiscard]] const Value* find(std::string_view key) const noexcept;

private:
    Storage v_;
};

struct Format {
    int indent = 2;                   // < 0: compact, single line
    bool inline_scalar_arrays = true; // arrays holding only scalars printed on one line
};

[[nodiscard]] Result<std::string> serialize(const Value& v, Format fmt = {});
[[nodiscard]] inline Result<std::string> serialize_compact(const Value& v) {
    return serialize(v, Format{.indent = -1, .inline_scalar_arrays = true});
}

} // namespace harness::json
