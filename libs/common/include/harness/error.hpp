#pragma once

#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace harness {

// Error carried through std::expected. A plain message: every caller either reports it
// or wraps it with more context.
struct Error {
    std::string message;
};

template <class T>
using Result = std::expected<T, Error>;

[[nodiscard]] inline std::unexpected<Error> fail(std::string message) {
    return std::unexpected(Error{std::move(message)});
}

// "what: <strerror(err)>"
[[nodiscard]] inline std::unexpected<Error> fail_errno(std::string_view what, int err) {
    return fail(std::format("{}: {}", what, std::generic_category().message(err)));
}

// Prefix an existing error with context.
[[nodiscard]] inline std::unexpected<Error> wrap(std::string_view context, const Error& e) {
    return fail(std::format("{}: {}", context, e.message));
}

} // namespace harness
