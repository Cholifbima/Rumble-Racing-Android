#include <cmath>
#include "runtime/ps2_pad.h"
#include "ps2_host_backend.h"
#include "rr_touch.h"
#include "rr_lag.h"
#include <cstring>
#include <chrono>
#include <string>
#include <charconv>
#include <cstdlib>
#include <stdexcept>

namespace
{
    constexpr uint8_t kPadAnalogMarker = 0x73;
    constexpr uint8_t kPadStickCenter = 0x80;

    constexpr uint16_t PAD_LEFT = 0x0080u;
    constexpr uint16_t PAD_DOWN = 0x0040u;
    constexpr uint16_t PAD_RIGHT = 0x0020u;
    constexpr uint16_t PAD_UP = 0x0010u;
    constexpr uint16_t PAD_START = 0x0008u;
    constexpr uint16_t PAD_R3 = 0x0004u;
    constexpr uint16_t PAD_L3 = 0x0002u;
    constexpr uint16_t PAD_SELECT = 0x0001u;
    constexpr uint16_t PAD_SQUARE = 0x8000u;
    constexpr uint16_t PAD_CROSS = 0x4000u;
    constexpr uint16_t PAD_CIRCLE = 0x2000u;
    constexpr uint16_t PAD_TRIANGLE = 0x1000u;
    constexpr uint16_t PAD_R1 = 0x0800u;
    constexpr uint16_t PAD_L1 = 0x0400u;
    constexpr uint16_t PAD_R2 = 0x0200u;
    constexpr uint16_t PAD_L2 = 0x0100u;
}

PSPadBackend::PSPadBackend()
{
    const char *bindings = std::getenv("PS2_PAD_KEYS");
    if (bindings && !setKeyboardBindings(bindings))
        throw std::runtime_error("Invalid PS2_PAD_KEYS keyboard mapping");
}

bool PSPadBackend::setKeyboardBindings(std::string_view text)
{
    static constexpr std::array<std::string_view, 24> names = {
        "Select", "L3", "R3", "Start", "Up", "Right", "Down", "Left",
        "L2", "R2", "L1", "R1", "Triangle", "Circle", "Cross", "Square",
        "LLeft", "LRight", "LUp", "LDown", "RLeft", "RRight", "RUp", "RDown"};
    decltype(m_keyboard) keys{};
    std::array<bool, 24> seen{};
    const bool custom = !text.empty();
    while (!text.empty())
    {
        const auto separator = text.find(';');
        const auto entry = text.substr(0, separator);
        const auto equals = entry.find('=');
        if (equals == std::string_view::npos) return false;
        size_t control = 0;
        while (control < names.size() && names[control] != entry.substr(0, equals)) ++control;
        if (control == names.size() || seen[control]) return false;
        seen[control] = true;
        auto values = entry.substr(equals + 1);
        for (size_t index = 0;; ++index)
        {
            if (index >= 2 || values.empty()) return false;
            const auto comma = values.find(',');
            const auto value = values.substr(0, comma);
            int key = 0;
            const auto result = std::from_chars(value.data(), value.data() + value.size(), key);
            if (result.ec != std::errc{} || result.ptr != value.data() + value.size() || key < 1 || key > 348)
                return false;
            keys[control][index] = key;
            if (comma == std::string_view::npos) break;
            values.remove_prefix(comma + 1);
        }
        if (separator == std::string_view::npos) break;
        text.remove_prefix(separator + 1);
    }
    m_keyboard = keys;
    m_customKeyboard = custom;
    return true;
}

void PSPadBackend::applyKeyboardState(uint8_t *data, bool (*keyDown)(int)) const
{
    if (!m_customKeyboard || !data || !keyDown) return;
    auto pressed = [&](size_t control) {
        for (int key : m_keyboard[control]) if (key && keyDown(key)) return true;
        return false;
    };
    uint16_t buttons = static_cast<uint16_t>(data[2] | (uint16_t(data[3]) << 8u));
    for (size_t control = 0; control < 16; ++control)
        if (pressed(control)) buttons &= ~(uint16_t(1) << control);
    data[2] = static_cast<uint8_t>(buttons);
    data[3] = static_cast<uint8_t>(buttons >> 8u);
    for (size_t axis = 0; axis < 4; ++axis)
    {
        const bool negative = pressed(16 + axis * 2), positive = pressed(17 + axis * 2);
        // Retain physical-stick input when no keyboard direction is held;
        // opposing keyboard directions cancel to the neutral center.
        if (negative || positive)
            data[axis < 2 ? 6 + axis : 2 + axis] = negative == positive ? 128 : negative ? 0 : 255;
    }
}

bool PSPadBackend::readState(int port, int slot, uint8_t *data, size_t size)
{
    if (!data || size < 32 || port < 0 || port >= 2 || slot != 0)
        return false;

    std::memset(data, 0, 32);
    data[0] = 0x01;
    data[1] = kPadAnalogMarker;
    data[2] = 0xFF;
    data[3] = 0xFF;
    data[4] = data[5] = data[6] = data[7] = kPadStickCenter;

    uint16_t btns = 0xFFFFu;
    // A physical host gamepad belongs to one PS2 port. Keyboard input belongs
    // to port zero; broadcasting it makes games detect player two's controller.
    const int kGamepad = port;
    const bool useGamepad = IsGamepadAvailable(kGamepad);
    auto clearBit = [&btns](uint16_t mask)
    { btns &= ~mask; };

    if (useGamepad)
    {
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_LEFT_FACE_UP))
            clearBit(PAD_UP);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_LEFT_FACE_DOWN))
            clearBit(PAD_DOWN);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_LEFT_FACE_LEFT))
            clearBit(PAD_LEFT);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_LEFT_FACE_RIGHT))
            clearBit(PAD_RIGHT);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_RIGHT_FACE_DOWN))
            clearBit(PAD_CROSS);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT))
            clearBit(PAD_CIRCLE);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_RIGHT_FACE_LEFT))
            clearBit(PAD_SQUARE);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_RIGHT_FACE_UP))
            clearBit(PAD_TRIANGLE);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_LEFT_TRIGGER_1))
            clearBit(PAD_L1);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_RIGHT_TRIGGER_1))
            clearBit(PAD_R1);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_LEFT_TRIGGER_2))
            clearBit(PAD_L2);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_RIGHT_TRIGGER_2))
            clearBit(PAD_R2);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_MIDDLE_RIGHT))
            clearBit(PAD_START);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_MIDDLE_LEFT))
            clearBit(PAD_SELECT);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_LEFT_THUMB))
            clearBit(PAD_L3);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_RIGHT_THUMB))
            clearBit(PAD_R3);

        float lx = GetGamepadAxisMovement(kGamepad, GAMEPAD_AXIS_LEFT_X);
        float ly = GetGamepadAxisMovement(kGamepad, GAMEPAD_AXIS_LEFT_Y);
        float rx = GetGamepadAxisMovement(kGamepad, GAMEPAD_AXIS_RIGHT_X);
        float ry = GetGamepadAxisMovement(kGamepad, GAMEPAD_AXIS_RIGHT_Y);
        data[6] = static_cast<uint8_t>(128 + lx * 127);
        data[7] = static_cast<uint8_t>(128 + ly * 127);
        data[4] = static_cast<uint8_t>(128 + rx * 127);
        data[5] = static_cast<uint8_t>(128 + ry * 127);
    }
    else if (port == 0 && !m_customKeyboard)
    {
        if (IsKeyDown(KEY_UP) || IsKeyDown(KEY_W))
            clearBit(PAD_UP);
        if (IsKeyDown(KEY_DOWN) || IsKeyDown(KEY_S))
            clearBit(PAD_DOWN);
        if (IsKeyDown(KEY_LEFT) || IsKeyDown(KEY_A))
            clearBit(PAD_LEFT);
        if (IsKeyDown(KEY_RIGHT) || IsKeyDown(KEY_D))
            clearBit(PAD_RIGHT);
        if (IsKeyDown(KEY_X) || IsKeyDown(KEY_SPACE))
            clearBit(PAD_CROSS);
        if (IsKeyDown(KEY_C) || IsKeyDown(KEY_ESCAPE))
            clearBit(PAD_CIRCLE);
        if (IsKeyDown(KEY_Z) || IsKeyDown(KEY_KP_0))
            clearBit(PAD_SQUARE);
        if (IsKeyDown(KEY_V) || IsKeyDown(KEY_KP_1))
            clearBit(PAD_TRIANGLE);
        if (IsKeyDown(KEY_Q))
            clearBit(PAD_L1);
        if (IsKeyDown(KEY_E))
            clearBit(PAD_R1);
        if (IsKeyDown(KEY_LEFT_SHIFT))
            clearBit(PAD_L2);
        if (IsKeyDown(KEY_RIGHT_SHIFT))
            clearBit(PAD_R2);
        if (IsKeyDown(KEY_ENTER))
            clearBit(PAD_START);
        if (IsKeyDown(KEY_TAB))
            clearBit(PAD_SELECT);
    }

    data[2] = static_cast<uint8_t>(btns & 0xFF);
    data[3] = static_cast<uint8_t>(btns >> 8);
    if (port == 0 || port == 1)
    {
        if (port == 0) applyKeyboardState(data, IsKeyDown);
        if (port == 0) rr_lag::read();
        const uint64_t touch = (port ? rr_touch::second.load(std::memory_order_relaxed) : rr_touch::state.load(std::memory_order_relaxed) | rr_lag::unread.exchange(0, std::memory_order_relaxed)); // local
        if (touch != rr_touch::kIdle)
        {
            data[2] &= uint8_t(~(touch >> 8)); data[3] &= uint8_t(~touch);
            const int slots[4] = {6, 7, 4, 5};
            for (int i = 0; i < 4; ++i)
                if (const uint8_t v = uint8_t(touch >> (16 + i * 8)); v != 0x80) data[slots[i]] = v;
        }
    }
    // PS2_TEST_KEYS="SEC=NAME,SEC=NAME..." (a test): at each time (seconds from the first read) press one button for 0.15 s.
    // Names: X O T(riangle) S(quare) U D L R ST(art) L1 R1.
    if (static const char *keys = std::getenv("PS2_TEST_KEYS"); keys && port == 0)
    {
        static const auto t0 = std::chrono::steady_clock::now(); const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        for (const char *c = keys; *c;)
        {
            char *e; const double at = std::strtod(c, &e); if (*e != '=') break; const char *n = e + 1; size_t len = std::strcspn(n, ",");
            const std::string name(n, len); c = n + len + (n[len] ? 1 : 0);
            if (t < at || t > at + 0.15) continue;
            static const struct { const char *n; int byte; uint8_t bit; } map[] = {{"X", 3, 0x40}, {"O", 3, 0x20}, {"T", 3, 0x10}, {"S", 3, 0x80}, {"U", 2, 0x10},
                {"D", 2, 0x40}, {"L", 2, 0x80}, {"R", 2, 0x20}, {"ST", 2, 0x08}, {"L1", 3, 0x04}, {"R1", 3, 0x08}};
            for (const auto &m : map) if (name == m.n) data[m.byte] &= uint8_t(~m.bit);
        }
    }
    if (const uint16_t b = rr_touch::testButtons.load(); b && port == 0) { data[2] &= uint8_t(~(b >> 8)); data[3] &= uint8_t(~b); }
    // PS2_TEST_PAD=index=hex[,index=hex]: hold pad bytes (port 0), to see what the game does with them (5=00: right stick up).
    if (static const char *test = std::getenv("PS2_TEST_PAD"); test && port == 0)
        for (const char *c = test; *c;) { char *e; const long at = std::strtol(c, &e, 10); if (*e != '=') break; const long v = std::strtol(e + 1, &e, 16); if (at >= 2 && at < 8) data[at] = uint8_t(v); c = *e == ',' ? e + 1 : e; if (e == c && !*c) break; }
    // PS2_TEST_WIGGLE=1: gas and a wandering left stick, every read another value (a race for the replay test).
    if (static const bool wiggle = std::getenv("PS2_TEST_WIGGLE") != nullptr; wiggle && port == 0 && !rr_touch::testRaceOver)
    {
        static double t = 0; t += 1.0 / 60;
        data[5] = 0; data[6] = uint8_t(128 + 70 * std::sin(t * 0.9) + 45 * std::sin(t * 2.3 + 1)); data[7] = uint8_t(128 + 30 * std::sin(t * 1.7));
        // =2 and more (the seed): the buttons too, as a player has them, with swiped throws and the Nitro button.
        static const uint32_t seed = [] { const char *v = std::getenv("PS2_TEST_WIGGLE"); return v ? uint32_t(std::atoi(v)) : 0u; }();
        if (seed >= 2)
        {
            static uint32_t r = seed * 2654435761u; static int left = 0; static uint8_t low = 0xff, high = 0xff; static bool neutral = false;
            const auto roll = [](uint32_t n) { r ^= r << 13; r ^= r >> 17; r ^= r << 5; return (r >> 8) % n; };
            rr_touch::nitroSlot = true;
            if (--left <= 0)
            {
                low = high = 0xff; neutral = false; left = 6 + int(roll(50));
                switch (roll(9))
                {
                case 0: low = uint8_t(~2u); high = uint8_t(~(0x10u << roll(4))); neutral = true; break; // R2 and a way: a stunt
                case 1: low = uint8_t(~0x80u); break;                 // the brake
                case 2: low = uint8_t(~8u); break;                    // look back
                case 3: high = uint8_t(roll(2) ? ~0x80u : ~0x20u); neutral = true; break; // the arrows
                case 4: case 5: low = uint8_t(~(roll(2) ? 4u : 1u)); left = 6; if (roll(3)) { const bool back = roll(2); rr_touch::throwBack = back ? rr_touch::now() + 400 : 0; rr_touch::throwFront = back ? 0 : rr_touch::now() + 400; } break;
                case 6: rr_touch::nitroTaps++; break;
                default: break;
                }
            }
            data[2] &= high; data[3] &= low; if (neutral) data[6] = data[7] = 128;
        }
    }
    if (port == 0)
        if (const uint16_t block = rr_touch::padBlock.load(), inject = rr_touch::padInject.load(); block || inject)
        {
            const uint16_t down = uint16_t(~(data[2] << 8 | data[3])) & block;
            if (down) rr_touch::padBlocked.fetch_or(down);
            data[2] |= uint8_t(block >> 8); data[3] |= uint8_t(block); data[2] &= uint8_t(~(inject >> 8)); data[3] &= uint8_t(~inject);
        }
    // PS2_TEST_PAUSE=n: every n reads Start, two seconds (PS2_TEST_PAUSEFOR=120 reads) later Cross on Continue. PS2_TEST_RESTART=n: n reads into the replay, the pause and Restart Replay, once.
    static const auto number = [](const char *name) { const char *v = std::getenv(name); return v ? std::atoi(v) : 0; };
    if (static const int pause = number("PS2_TEST_PAUSE"), again = number("PS2_TEST_RESTART"); (pause > 0 || again > 0) && port == 0)
    {
        static int n = 0, over = 0; static bool done = false; ++n; over = rr_touch::testRaceOver ? over + 1 : 0;
        static const int hold = number("PS2_TEST_PAUSEFOR") > 0 ? number("PS2_TEST_PAUSEFOR") : 120;
        const bool restart = again > 0 && !done && over > again; const int at = restart ? over - again : pause > 0 && n > pause ? n % pause : -1;
        if (at >= 0 && at < hold + 20)
        {
            data[2] = data[3] = 0xff; data[4] = data[5] = data[6] = data[7] = 128;
            if (at < 5) data[2] &= uint8_t(~8u); // Start
            if (at == hold && restart) rr_touch::menu.request = 3u << 24 | (4u | 2u << 4) << 16 | 0x40;
            if (at >= hold && at < hold + 5 && !restart) data[3] &= uint8_t(~0x40u);
            if (at == hold + 19 && restart) done = true;
        }
    }
    // PS2_TEST_REAR=n: look back (R1) held and let go at random, n reads at the most (#747, #748: no picture for 6 and 15 s after it).
    if (static const int rear = [] { const char *v = std::getenv("PS2_TEST_REAR"); return v ? std::atoi(v) : 0; }(); rear > 0 && port == 0)
    {
        static int left = 0; static bool held = false; static uint32_t r = 1;
        if (--left <= 0) { r = r * 1103515245u + 12345u; left = 1 + int((r >> 16) % uint32_t(rear)); held = !held; }
        if (held) data[3] &= uint8_t(~8u);
    }
    return true;
}
