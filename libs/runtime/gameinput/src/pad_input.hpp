// Gamepad state of GameInput.dll's one virtual pad, and the host sources that feed it. Pure logic
// (no Windows calls), so the Linux unit tests (tests/test_gameinput_pad.cpp) cover it.
//
// GameInputGamepadState (GameInput.h v0): buttons (GameInputGamepadButtons) then six floats:
// left trigger, right trigger, left stick x, y, right stick x, y. Button bits: Menu 0x1, View 0x2,
// A 0x4, B 0x8, X 0x10, Y 0x20, DPadUp 0x40, DPadDown 0x80, DPadLeft 0x100, DPadRight 0x200,
// LeftShoulder 0x400, RightShoulder 0x800, LeftThumbstick 0x1000, RightThumbstick 0x2000.
//
// Sources, merged (OR of buttons; per axis the value farthest from rest):
//   - XInput pads (XINPUT_GAMEPAD, public XInput.h), through xinput_to_pad.
//   - The host keyboard (Windows virtual-key codes), through keyboard_to_pad.
//   - A control script (GAMEINPUT_CONTROL, see Script): scripted presses for unattended runs. A
//     scripted press is an input event like a key press; it is logged as scripted.
#pragma once

#include <stdint.h>

namespace gi {

struct PadState {
    uint32_t buttons;
    float left_trigger, right_trigger;
    float left_x, left_y, right_x, right_y;
};
static_assert(sizeof(PadState) == 28);

inline bool operator==(const PadState& a, const PadState& b) {
    return a.buttons == b.buttons && a.left_trigger == b.left_trigger &&
           a.right_trigger == b.right_trigger && a.left_x == b.left_x && a.left_y == b.left_y &&
           a.right_x == b.right_x && a.right_y == b.right_y;
}

namespace button {
constexpr uint32_t kMenu = 0x1, kView = 0x2, kA = 0x4, kB = 0x8, kX = 0x10, kY = 0x20;
constexpr uint32_t kUp = 0x40, kDown = 0x80, kLeft = 0x100, kRight = 0x200;
constexpr uint32_t kLeftShoulder = 0x400, kRightShoulder = 0x800;
constexpr uint32_t kLeftStick = 0x1000, kRightStick = 0x2000;
} // namespace button

inline float farthest(float a, float b) {
    const float aa = a < 0 ? -a : a;
    const float bb = b < 0 ? -b : b;
    return bb > aa ? b : a;
}
inline PadState merge(const PadState& a, const PadState& b) {
    return {a.buttons | b.buttons,
            farthest(a.left_trigger, b.left_trigger),
            farthest(a.right_trigger, b.right_trigger),
            farthest(a.left_x, b.left_x),
            farthest(a.left_y, b.left_y),
            farthest(a.right_x, b.right_x),
            farthest(a.right_y, b.right_y)};
}

// XINPUT_GAMEPAD: wButtons, bLeftTrigger, bRightTrigger, sThumbLX, sThumbLY, sThumbRX, sThumbRY.
struct XInputGamepad {
    uint16_t buttons;
    uint8_t left_trigger, right_trigger;
    int16_t lx, ly, rx, ry;
};
static_assert(sizeof(XInputGamepad) == 12);

inline float stick(int16_t v) {
    // XInput's documented left-stick dead zone (XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, 7849) for all.
    constexpr int kDead = 7849;
    if (v > -kDead && v < kDead)
        return 0.0f;
    return v < 0 ? static_cast<float>(v) / 32768.0f : static_cast<float>(v) / 32767.0f;
}

inline PadState xinput_to_pad(const XInputGamepad& x) {
    struct Map {
        uint16_t xinput;
        uint32_t pad;
    };
    static constexpr Map kMap[] = {
        {0x0001, button::kUp},          {0x0002, button::kDown},
        {0x0004, button::kLeft},        {0x0008, button::kRight},
        {0x0010, button::kMenu},        {0x0020, button::kView},
        {0x0040, button::kLeftStick},   {0x0080, button::kRightStick},
        {0x0100, button::kLeftShoulder}, {0x0200, button::kRightShoulder},
        {0x1000, button::kA},           {0x2000, button::kB},
        {0x4000, button::kX},           {0x8000, button::kY},
    };
    PadState p{};
    for (const Map& m : kMap)
        if (x.buttons & m.xinput)
            p.buttons |= m.pad;
    p.left_trigger = static_cast<float>(x.left_trigger) / 255.0f;
    p.right_trigger = static_cast<float>(x.right_trigger) / 255.0f;
    p.left_x = stick(x.lx);
    p.left_y = stick(x.ly);
    p.right_x = stick(x.rx);
    p.right_y = stick(x.ry);
    return p;
}

// Keyboard layout of the virtual pad (Windows virtual-key codes):
//   Enter / Space A, Backspace B, X X, Y Y, Esc Menu, Tab View, arrows D-pad, Q / E shoulders,
//   Z / C triggers, W A S D left stick, I J K L right stick, F / H stick clicks.
struct KeyMap {
    uint8_t vk;
    uint32_t pad;
};
inline constexpr KeyMap kKeyButtons[] = {
    {0x0d, button::kA},    {0x20, button::kA},    {0x08, button::kB},
    {'X', button::kX},     {'Y', button::kY},     {0x1b, button::kMenu},
    {0x09, button::kView}, {0x26, button::kUp},   {0x28, button::kDown},
    {0x25, button::kLeft}, {0x27, button::kRight}, {'Q', button::kLeftShoulder},
    {'E', button::kRightShoulder}, {'F', button::kLeftStick}, {'H', button::kRightStick},
};

// `down(vk)` tells whether a virtual key is held.
template <class Down>
PadState keyboard_to_pad(Down down) {
    PadState p{};
    for (const KeyMap& k : kKeyButtons)
        if (down(k.vk))
            p.buttons |= k.pad;
    p.left_trigger = down('Z') ? 1.0f : 0.0f;
    p.right_trigger = down('C') ? 1.0f : 0.0f;
    p.left_x = (down('D') ? 1.0f : 0.0f) - (down('A') ? 1.0f : 0.0f);
    p.left_y = (down('W') ? 1.0f : 0.0f) - (down('S') ? 1.0f : 0.0f);
    p.right_x = (down('L') ? 1.0f : 0.0f) - (down('J') ? 1.0f : 0.0f);
    p.right_y = (down('I') ? 1.0f : 0.0f) - (down('K') ? 1.0f : 0.0f);
    return p;
}

// Control script: one command per line, read as the file grows (so presses can be appended
// while the title runs). A command is
//     <buttons> [hold_ms]        buttons joined by '+': A B X Y MENU VIEW UP DOWN LEFT RIGHT
//                                LB RB LS RS (case-insensitive); hold_ms defaults to 200
//     wait <ms>                  nothing held
//     # ...                      comment (also empty lines)
// A press is held until hold_ms has passed AND the title has taken kMinSamples readings of it,
// then released for kGapMs and kMinSamples readings before the next command: the title polls
// once per frame and a boot frame can last seconds, so a time-only press could fall between two
// polls and never be seen.
struct Command {
    uint32_t buttons;
    uint32_t ms;
    bool wait;
};

// Parses one line; false for a malformed one (unknown name, bad number). Empty / comment lines
// give ok == true and *empty == true.
inline bool parse_command(const char* s, unsigned n, Command* out, bool* empty) {
    *empty = false;
    unsigned i = 0;
    auto space = [&](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    while (i < n && space(s[i]))
        ++i;
    if (i == n || s[i] == '#') {
        *empty = true;
        return true;
    }
    auto upper = [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; };
    auto word_is = [&](unsigned b, unsigned e, const char* w) {
        unsigned k = 0;
        for (; b + k < e && w[k]; ++k)
            if (upper(s[b + k]) != w[k])
                return false;
        return b + k == e && w[k] == 0;
    };
    struct Name {
        const char* name;
        uint32_t bit;
    };
    static constexpr Name kNames[] = {
        {"A", button::kA},       {"B", button::kB},
        {"X", button::kX},       {"Y", button::kY},
        {"MENU", button::kMenu}, {"VIEW", button::kView},
        {"UP", button::kUp},     {"DOWN", button::kDown},
        {"LEFT", button::kLeft}, {"RIGHT", button::kRight},
        {"LB", button::kLeftShoulder}, {"RB", button::kRightShoulder},
        {"LS", button::kLeftStick},    {"RS", button::kRightStick},
    };
    Command c{0, 200, false};
    unsigned e = i;
    while (e < n && !space(s[e]))
        ++e;
    if (word_is(i, e, "WAIT")) {
        c.wait = true;
    } else {
        unsigned b = i;
        for (;;) {
            unsigned t = b;
            while (t < e && s[t] != '+')
                ++t;
            if (t == b)
                return false; // empty name ("A+", "+A", "A++B")
            bool found = false;
            for (const Name& nm : kNames)
                if (word_is(b, t, nm.name)) {
                    c.buttons |= nm.bit;
                    found = true;
                }
            if (!found)
                return false;
            if (t == e)
                break;
            b = t + 1;
        }
    }
    i = e;
    while (i < n && space(s[i]))
        ++i;
    if (i < n) {
        uint32_t v = 0;
        unsigned digits = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9' && digits < 9) {
            v = v * 10 + static_cast<uint32_t>(s[i] - '0');
            ++i;
            ++digits;
        }
        while (i < n && space(s[i]))
            ++i;
        if (digits == 0 || i != n)
            return false;
        c.ms = v;
    } else if (c.wait) {
        return false; // wait needs a duration
    }
    *out = c;
    return true;
}

class Script {
public:
    static constexpr unsigned kQueue = 64;
    static constexpr uint32_t kMinSamples = 2;
    static constexpr uint64_t kGapUs = 150000;

    // Queues a command; false when the queue is full.
    bool push(const Command& c) {
        if (count_ == kQueue)
            return false;
        queue_[(head_ + count_) % kQueue] = c;
        ++count_;
        return true;
    }
    bool idle() const { return phase_ == Phase::kIdle && count_ == 0; }

    // The scripted buttons for a reading taken at `now_us`; `started` is set to the command that
    // begins with this sample (for the log), when one does.
    uint32_t sample(uint64_t now_us, const Command** started = nullptr) {
        if (started)
            *started = nullptr;
        for (;;) {
            switch (phase_) {
            case Phase::kIdle:
                if (count_ == 0)
                    return 0;
                current_ = queue_[head_];
                head_ = (head_ + 1) % kQueue;
                --count_;
                phase_ = Phase::kHold;
                since_ = now_us;
                samples_ = 0;
                if (started)
                    *started = &current_;
                continue;
            case Phase::kHold:
                if (now_us - since_ >= uint64_t{current_.ms} * 1000 &&
                    (current_.wait || samples_ >= kMinSamples)) {
                    phase_ = current_.wait ? Phase::kIdle : Phase::kGap;
                    since_ = now_us;
                    samples_ = 0;
                    continue;
                }
                ++samples_;
                return current_.buttons;
            case Phase::kGap:
                if (now_us - since_ >= kGapUs && samples_ >= kMinSamples) {
                    phase_ = Phase::kIdle;
                    continue;
                }
                ++samples_;
                return 0;
            }
        }
    }

private:
    enum class Phase { kIdle, kHold, kGap };
    Command queue_[kQueue] = {};
    unsigned head_ = 0, count_ = 0;
    Phase phase_ = Phase::kIdle;
    Command current_{};
    uint64_t since_ = 0;
    uint32_t samples_ = 0;
};

} // namespace gi
