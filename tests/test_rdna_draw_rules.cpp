// rt/rdna_draw_rules.hpp: shape- and format-only decisions of d3d12_xs's RDNA2 draw path.
#include <doctest/doctest.h>
#include <rt/rdna_draw_rules.hpp>

TEST_CASE("RDNA draws: flat pixel inputs are refused only when nothing writes them") {
    // The title's post-sign-in text draws (boot vulkan-rai12 combined3): indexed triangle lists,
    // flat locations 1, 2 and the copy of attribute 0 at 16; the VS writes 0..2 and 16.
    CHECK(rt::flat_input_refusal(4, 0x10006, 0x10007) == nullptr);
    CHECK(rt::flat_input_refusal(4, 0x2000c, 0x2000f) == nullptr);
    CHECK(rt::flat_input_refusal(5, 0x2000c, 0x2000f) == nullptr); // strip: same provoking rule
    CHECK(rt::flat_input_refusal(4, 0, 0x3) == nullptr);           // nothing flat
    // Rect lists: rect_list.geom writes the copy 16 + n of every vertex output n it passes.
    CHECK(rt::flat_input_refusal(0x11, 0x10006, 0x00007) == nullptr);
    CHECK(rt::flat_input_refusal(0x11, 0x00006, 0x00007) == nullptr);
    CHECK(rt::flat_input_refusal(0x11, 0, 0x3) == nullptr); // rect list without flat inputs
    // Negative controls: a flat location the vertex stage does not write (the copy at 17 missing on
    // a list; on a rect list, the copy of an output the vertex stage does not have).
    CHECK(rt::flat_input_refusal(4, 0x2000c, 0x0000f) != nullptr);
    CHECK(rt::flat_input_refusal(0x11, 0x80006, 0x00007) != nullptr);
    CHECK(rt::flat_input_refusal(0x11, 0x00008, 0x00007) != nullptr);
}

TEST_CASE("RDNA draws: color targets and UNORM / SRGB views of one image") {
    // The title's grading pass and blit work on an R8G8B8A8 intermediate written through an SRGB
    // view; its scene target is R16G16B16A16_FLOAT; its UI target R8G8B8A8_UNORM.
    CHECK(rt::color_target_format(37));
    CHECK(rt::color_target_format(43));
    CHECK(rt::color_target_format(97));
    CHECK(rt::color_target_format(122));
    CHECK(rt::view_format(37, 0) == 37);
    CHECK(rt::view_format(37, 43) == 43);
    CHECK(rt::view_format(43, 37) == 37);
    CHECK(rt::view_format(44, 50) == 50);
    CHECK(rt::view_format(97, 97) == 97);
    // Negative controls: depth and block formats are no color targets; no cast between unrelated
    // formats (RGBA8 <-> BGRA8 is a channel swap, not a view; RGBA16F as RGBA8 changes the size).
    CHECK_FALSE(rt::color_target_format(126)); // D32_SFLOAT
    CHECK_FALSE(rt::color_target_format(145)); // BC7_UNORM_BLOCK
    CHECK_FALSE(rt::color_target_format(0));
    CHECK(rt::view_format(37, 44) == 0);
    CHECK(rt::view_format(37, 50) == 0);
    CHECK(rt::view_format(97, 37) == 0);
    CHECK(rt::view_format(97, 43) == 0);
}

TEST_CASE("RDNA draws: RGBA8 render targets are drawn in the view's format, UNORM or sRGB") {
    // The title's grading pass (PS a2f907d8): a R8G8B8A8_UNORM_SRGB resource (image 43) written
    // through a R8G8B8A8_UNORM view (boot rel-srgb-rt srgb-on: resource 0x1d, view 0x1c -> 37).
    CHECK(rt::view_format(43, 37) == 37);
    CHECK(rt::view_format(43, 43) == 43);
    CHECK(rt::view_format(43, 0) == 43); // no desc: the resource's format
    CHECK(rt::view_format(37, 0) == 37); // R8G8B8A8_UNORM / _TYPELESS images
    CHECK(rt::view_format(37, 43) == 43);
    // Negative controls: casts to other formats (B8G8R8A8_UNORM 44 from RGBA8, A2B10G10R10 64,
    // RGBA16F 97) are not made.
    CHECK(rt::view_format(43, 44) == 0);
    CHECK(rt::view_format(37, 64) == 0);
    CHECK(rt::view_format(64, 37) == 0);
    CHECK(rt::view_format(97, 43) == 0);
}
