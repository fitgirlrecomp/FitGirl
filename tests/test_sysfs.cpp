#include <harness/sysfs.hpp>

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <vector>

using harness::sysfs::format_cpu_list;
using harness::sysfs::parse_cpu_list;
using harness::sysfs::parse_u64;
using harness::sysfs::read_int;
using harness::sysfs::read_text;

using Cpus = std::vector<unsigned>;

TEST_CASE("cpu list parsing") {
    CHECK(parse_cpu_list("0-2,6-8").value() == Cpus{0, 1, 2, 6, 7, 8});
    CHECK(parse_cpu_list("5").value() == Cpus{5});
    CHECK(parse_cpu_list("0,6").value() == Cpus{0, 6});
    CHECK(parse_cpu_list("0-11\n").value().size() == 12);
    CHECK(parse_cpu_list("").value().empty());
    CHECK(parse_cpu_list("\n").value().empty());
}

TEST_CASE("cpu list rejects malformed input") {
    CHECK_FALSE(parse_cpu_list("3-1").has_value());   // reversed
    CHECK_FALSE(parse_cpu_list("0-2,1").has_value()); // overlapping
    CHECK_FALSE(parse_cpu_list("a").has_value());
    CHECK_FALSE(parse_cpu_list("1,").has_value());
    CHECK_FALSE(parse_cpu_list("0-7:2").has_value()); // stride syntax is input-only in the kernel
    CHECK_FALSE(parse_cpu_list("0-4294967295").has_value()); // would wrap / never terminate
    CHECK_FALSE(parse_cpu_list("0-4000000000").has_value()); // would allocate ~16 GB
    CHECK(parse_cpu_list("65535").has_value());
    CHECK_FALSE(parse_cpu_list("65536").has_value());
}

TEST_CASE("cpu list round trip") {
    for (const char* s : {"0-2,6-8", "0", "0,2,4", "3-5,9-11", "0-11"}) {
        auto v = parse_cpu_list(s);
        REQUIRE(v.has_value());
        CHECK(format_cpu_list(*v) == s);
    }
}

TEST_CASE("integer parsing") {
    CHECK(parse_u64("0x030000", 16).value() == 0x030000U);
    CHECK(parse_u64("3fc0", 16).value() == 0x3fc0U);
    CHECK(parse_u64(" 42\n").value() == 42U);
    CHECK_FALSE(parse_u64("42x").has_value());
    CHECK_FALSE(parse_u64("").has_value());
}

TEST_CASE("read_text strips trailing newline; missing file is an error") {
    const std::filesystem::path dir = HARNESS_TEST_TMP;
    std::filesystem::create_directories(dir);
    const auto p = dir / "sysfs_value.txt";
    {
        std::ofstream f(p, std::ios::trunc);
        f << "  17\n";
    }
    CHECK(read_text(p).value() == "  17");
    CHECK(read_int(p).value() == 17);
    CHECK_FALSE(read_text(dir / "does-not-exist").has_value());
}
