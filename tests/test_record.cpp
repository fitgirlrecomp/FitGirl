#include <harness/record.hpp>
#include <harness/sysfs.hpp>

#include <doctest/doctest.h>

#include <sys/stat.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using harness::json::Value;

namespace {

fs::path fresh_dir(const char* name) {
    const fs::path dir = fs::path(HARNESS_TEST_TMP) / name;
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

} // namespace

TEST_CASE("sha256_file matches the FIPS 180-2 'abc' vector") {
    const auto dir = fresh_dir("sha");
    const auto p = dir / "abc.txt";
    {
        std::ofstream f(p, std::ios::binary);
        f << "abc";
    }
    CHECK(harness::record::sha256_file(p).value() ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST_CASE("record write is write-once, read-only, and registered in the manifest") {
    const auto dir = fresh_dir("records");
    const std::string run_id = harness::record::make_run_id("unittest");
    const auto rec = Value::object().set("schema", "phase0.test.v1").set("run_id", run_id);

    auto w = harness::record::write(dir, run_id, "unittest", "T0", rec);
    REQUIRE_MESSAGE(w.has_value(), (w ? "" : w.error().message));
    CHECK(w->file == dir / "raw" / (run_id + ".json"));
    CHECK(w->sha256 == harness::record::sha256_file(w->file).value());

    struct stat st{};
    REQUIRE(::stat(w->file.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777U) == 0444U);

    const auto manifest = harness::sysfs::read_text(dir / "manifest.jsonl");
    REQUIRE(manifest.has_value());
    CHECK(manifest->find(run_id) != std::string::npos);
    CHECK(manifest->find(w->sha256) != std::string::npos);
    CHECK(manifest->find('\n') == std::string::npos); // exactly one line (trailing \n stripped)

    // Same run id again: refused, original untouched.
    const auto other = Value::object().set("schema", "phase0.test.v1").set("tampered", true);
    auto again = harness::record::write(dir, run_id, "unittest", "T0", other);
    CHECK_FALSE(again.has_value());
    CHECK(harness::record::sha256_file(w->file).value() == w->sha256);
    CHECK(harness::sysfs::read_text(dir / "manifest.jsonl").value() == *manifest);
}

TEST_CASE("record with unserializable content writes nothing") {
    const auto dir = fresh_dir("records_bad");
    const std::string run_id = harness::record::make_run_id("unittest");
    const auto rec = Value::object().set("bad", std::string("\xff"));
    CHECK_FALSE(harness::record::write(dir, run_id, "unittest", "T0", rec).has_value());
    CHECK_FALSE(fs::exists(dir / "raw" / (run_id + ".json")));
    CHECK_FALSE(fs::exists(dir / "manifest.jsonl"));
}

TEST_CASE("run ids are distinct") {
    CHECK(harness::record::make_run_id("x") != harness::record::make_run_id("x"));
}
