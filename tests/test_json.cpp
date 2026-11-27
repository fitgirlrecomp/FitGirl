#include <harness/json.hpp>

#include <doctest/doctest.h>

#include <cstdint>
#include <limits>
#include <string>

using harness::json::serialize;
using harness::json::serialize_compact;
using harness::json::Value;

namespace {

std::string compact(const Value& v) {
    auto r = serialize_compact(v);
    REQUIRE(r.has_value());
    return *r;
}

} // namespace

TEST_CASE("json scalars") {
    CHECK(compact(Value()) == "null");
    CHECK(compact(Value(true)) == "true");
    CHECK(compact(Value(false)) == "false");
    CHECK(compact(Value(-42)) == "-42");
    CHECK(compact(Value(std::numeric_limits<std::uint64_t>::max())) == "18446744073709551615");
    CHECK(compact(Value(std::numeric_limits<std::int64_t>::min())) == "-9223372036854775808");
    CHECK(compact(Value(0.1)) == "0.1"); // shortest round-trip
    CHECK(compact(Value(1e21)) == "1e+21");
    CHECK(compact(Value(-0.0)) == "-0");
}

TEST_CASE("json non-finite doubles are errors, not altered") {
    CHECK_FALSE(serialize_compact(Value(std::numeric_limits<double>::quiet_NaN())).has_value());
    CHECK_FALSE(serialize_compact(Value(std::numeric_limits<double>::infinity())).has_value());
    auto nested = Value::object().set(
        "a", Value::array().push(1).push(std::numeric_limits<double>::infinity()));
    auto r = serialize_compact(nested);
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().message.find("key \"a\"") != std::string::npos);
}

TEST_CASE("json string escaping") {
    CHECK(compact(Value("a\"b\\c")) == R"("a\"b\\c")");
    CHECK(compact(Value("\n\t\r\b\f")) == R"("\n\t\r\b\f")");
    CHECK(compact(Value(std::string("\x01\x1f", 2))) == R"("\u0001\u001f")");
    CHECK(compact(Value("/")) == R"("/")");
    CHECK(compact(Value("µs — ✓ 😀")) == "\"µs — ✓ 😀\""); // valid UTF-8 passes through
}

TEST_CASE("json invalid UTF-8 is an error") {
    CHECK_FALSE(serialize_compact(Value(std::string("\xff"))).has_value());
    CHECK_FALSE(serialize_compact(Value(std::string("\xc0\xaf"))).has_value());     // overlong
    CHECK_FALSE(serialize_compact(Value(std::string("\xed\xa0\x80"))).has_value()); // surrogate
    CHECK_FALSE(serialize_compact(Value(std::string("\xe2\x82"))).has_value());     // truncated
    CHECK_FALSE(
        serialize_compact(Value(std::string("\xf4\x90\x80\x80"))).has_value()); // > U+10FFFF
}

TEST_CASE("json objects keep insertion order and unique keys") {
    auto v = Value::object().set("z", 1).set("a", 2).set("z", 3);
    CHECK(compact(v) == R"({"z":3,"a":2})");
    REQUIRE(v.find("a") != nullptr);
    CHECK(v.find("missing") == nullptr);
    CHECK(v.size() == 2);
}

TEST_CASE("json pretty format: scalar arrays inline, nested indented") {
    auto v = Value::object()
                 .set("xs", Value::array().push(1).push(2).push(3))
                 .set("o", Value::object().set("k", "v"))
                 .set("e", Value::array())
                 .set("eo", Value::object())
                 .set("nested", Value::array().push(Value::array().push(1)));
    auto r = serialize(v);
    REQUIRE(r.has_value());
    CHECK(*r == "{\n"
                "  \"xs\": [1, 2, 3],\n"
                "  \"o\": {\n"
                "    \"k\": \"v\"\n"
                "  },\n"
                "  \"e\": [],\n"
                "  \"eo\": {},\n"
                "  \"nested\": [\n"
                "    [1]\n"
                "  ]\n"
                "}");
}
