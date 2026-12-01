// rt/rdna_draw_rules.hpp: shape- and format-only decisions of d3d12_xs's RDNA2 draw path.
#include <doctest/doctest.h>
#include <rt/rdna_draw_rules.hpp>

TEST_CASE("RDNA draws: flat pixel inputs are refused only for rect lists or when the VS does not write them") {
    // The title's post-sign-in text draws (boot vulkan-rai12 combined3): indexed triangle lists,
    // flat locations 1, 2 and the copy of attribute 0 at 16; the VS writes 0..2 and 16.
    CHECK(rt::flat_input_refusal(4, 0x10006, 0x10007) == nullptr);
    CHECK(rt::flat_input_refusal(4, 0x2000c, 0x2000f) == nullptr);
    CHECK(rt::flat_input_refusal(5, 0x2000c, 0x2000f) == nullptr); // strip: same provoking rule
    CHECK(rt::flat_input_refusal(4, 0, 0x3) == nullptr);           // nothing flat
    // Negative controls: rect lists (the geometry shader passes smooth vec4s only) and a flat
    // location the vertex stage does not write (the copy at 17 missing).
    CHECK(rt::flat_input_refusal(0x11, 0x10006, 0x10007) != nullptr);
    CHECK(rt::flat_input_refusal(4, 0x2000c, 0x0000f) != nullptr);
    CHECK(rt::flat_input_refusal(0x11, 0, 0x3) == nullptr); // rect list without flat inputs
}

TEST_CASE("RDNA draws: RGBA8 render targets are drawn in the view's format, UNORM or sRGB") {
    // The title's grading pass (PS a2f907d8): a R8G8B8A8_UNORM_SRGB resource written through a
    // R8G8B8A8_UNORM view (boot rel-srgb-rt srgb-on: resource 0x1d, view 0x1c).
    CHECK(rt::rgba8_target_format(29, 28) == 37);
    CHECK(rt::rgba8_target_format(29, 29) == 43);
    CHECK(rt::rgba8_target_format(29, 0) == 43); // no desc: the resource's format
    CHECK(rt::rgba8_target_format(28, 28) == 37); // what the path drew before
    CHECK(rt::rgba8_target_format(28, 0) == 37);
    CHECK(rt::rgba8_target_format(28, 29) == 43);
    CHECK(rt::rgba8_target_format(27, 28) == 37);
    CHECK(rt::rgba8_target_format(27, 29) == 43);
    // Negative controls: a TYPELESS view, views of other formats (B8G8R8A8_UNORM 87,
    // R10G10B10A2_UNORM 24) and resources that are not RGBA8 (RGBA16F 10, BGRA8 87, RGB10A2 24).
    CHECK(rt::rgba8_target_format(27, 0) == 0);
    CHECK(rt::rgba8_target_format(27, 27) == 0);
    CHECK(rt::rgba8_target_format(29, 87) == 0);
    CHECK(rt::rgba8_target_format(28, 24) == 0);
    CHECK(rt::rgba8_target_format(10, 10) == 0);
    CHECK(rt::rgba8_target_format(87, 28) == 0);
    CHECK(rt::rgba8_target_format(24, 0) == 0);
}
