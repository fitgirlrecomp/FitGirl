// rt/rdna_draw_rules.hpp: shape-only decisions of d3d12_xs's RDNA2 draw path.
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
