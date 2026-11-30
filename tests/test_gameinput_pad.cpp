// GameInput.dll's virtual pad (libs/runtime/gameinput/src/pad_input.hpp): host source mapping and
// the control script's press timing.
#include <doctest/doctest.h>

#include "../libs/runtime/gameinput/src/pad_input.hpp"

using namespace gi;

namespace {
Command parse(const char* s, bool* ok, bool* empty) {
    Command c{};
    unsigned n = 0;
    while (s[n])
        ++n;
    *ok = parse_command(s, n, &c, empty);
    return c;
}
} // namespace

TEST_CASE("gameinput pad: XInput buttons and sticks map to GameInputGamepadState") {
    XInputGamepad x{0x1000 | 0x0010 | 0x0001, 255, 0, 32767, -32768, 100, 0};
    const PadState p = xinput_to_pad(x);
    CHECK(p.buttons == (button::kA | button::kMenu | button::kUp));
    CHECK(p.left_trigger == 1.0f);
    CHECK(p.right_trigger == 0.0f);
    CHECK(p.left_x == 1.0f);
    CHECK(p.left_y == -1.0f);
    CHECK(p.right_x == 0.0f); // inside the dead zone
    // Negative control: no XInput button gives no pad button.
    CHECK(xinput_to_pad(XInputGamepad{}).buttons == 0);
}

TEST_CASE("gameinput pad: keyboard keys drive buttons and sticks") {
    auto enter_and_d = [](int vk) { return vk == 0x0d || vk == 'D'; };
    const PadState p = keyboard_to_pad(enter_and_d);
    CHECK(p.buttons == button::kA);
    CHECK(p.left_x == 1.0f);
    CHECK(keyboard_to_pad([](int) { return false; }) == PadState{});
}

TEST_CASE("gameinput pad: merge ORs buttons and keeps the axis farthest from rest") {
    const PadState a{button::kA, 0.5f, 0, -0.9f, 0, 0, 0};
    const PadState b{button::kB, 0.2f, 0, 0.3f, 0, 0, 0};
    const PadState m = merge(a, b);
    CHECK(m.buttons == (button::kA | button::kB));
    CHECK(m.left_trigger == 0.5f);
    CHECK(m.left_x == -0.9f);
}

TEST_CASE("gameinput pad: control script commands parse") {
    bool ok = false, empty = false;
    Command c = parse("A", &ok, &empty);
    CHECK(ok);
    CHECK_FALSE(empty);
    CHECK(c.buttons == button::kA);
    CHECK(c.ms == 200);
    c = parse("  a+dOwN 350 \r", &ok, &empty);
    CHECK(ok);
    CHECK(c.buttons == (button::kA | button::kDown));
    CHECK(c.ms == 350);
    c = parse("wait 1000", &ok, &empty);
    CHECK(ok);
    CHECK(c.wait);
    CHECK(c.ms == 1000);
    parse("# comment", &ok, &empty);
    CHECK((ok && empty));
    parse("", &ok, &empty);
    CHECK((ok && empty));
    // Negative controls: unknown names, trailing junk, wait without a duration.
    parse("Z 100", &ok, &empty);
    CHECK_FALSE(ok);
    parse("A 10x", &ok, &empty);
    CHECK_FALSE(ok);
    parse("A+ 10", &ok, &empty);
    CHECK_FALSE(ok);
    parse("wait", &ok, &empty);
    CHECK_FALSE(ok);
}

TEST_CASE("gameinput pad: a scripted press lasts its time and two readings, then a gap") {
    Script s;
    REQUIRE(s.push(Command{button::kA, 100, false}));
    REQUIRE(s.push(Command{button::kB, 0, false}));
    const Command* started = nullptr;
    // Readings far apart (a slow frame): the press still spans two of them.
    CHECK(s.sample(0, &started) == button::kA);
    REQUIRE(started != nullptr);
    CHECK(started->buttons == button::kA);
    CHECK(s.sample(1000000, &started) == button::kA);
    CHECK(started == nullptr);
    // Time and two samples done: the gap (released) for 150 ms and two readings.
    CHECK(s.sample(2000000) == 0);
    CHECK(s.sample(2000001) == 0);
    CHECK(s.sample(2200000) == button::kB);
    CHECK(s.sample(2200001) == button::kB);
    CHECK(s.sample(2200002) == 0);
    CHECK(s.sample(2200003) == 0);
    CHECK(s.sample(2400000) == 0);
    CHECK(s.idle());
}

TEST_CASE("gameinput pad: readings close together hold the press for its time") {
    Script s;
    REQUIRE(s.push(Command{button::kY, 100, false}));
    for (uint64_t t = 0; t < 100000; t += 10000)
        CHECK(s.sample(t) == button::kY);
    CHECK(s.sample(100000) == 0);
}

TEST_CASE("gameinput pad: wait holds nothing for its time") {
    Script s;
    REQUIRE(s.push(Command{0, 500, true}));
    REQUIRE(s.push(Command{button::kA, 0, false}));
    CHECK(s.sample(0) == 0);
    CHECK(s.sample(499999) == 0);
    CHECK(s.sample(500000) == button::kA);
}
