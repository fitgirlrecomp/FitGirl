#include <harness/pcie_link.hpp>

#include <doctest/doctest.h>

using harness::pcie::parse_speed_gts;

TEST_CASE("PCIe link speed parsing") {
    CHECK(parse_speed_gts("8.0 GT/s PCIe").value() == 8.0);
    CHECK(parse_speed_gts("2.5 GT/s PCIe\n").value() == 2.5);
    CHECK(parse_speed_gts("16.0 GT/s PCIe").value() == 16.0);
    CHECK_FALSE(parse_speed_gts("Unknown").has_value());
    CHECK_FALSE(parse_speed_gts("").has_value());
}
