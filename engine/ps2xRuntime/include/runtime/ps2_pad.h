#ifndef PS2_PAD_H
#define PS2_PAD_H

#include <cstddef>
#include <cstdint>
#include <array>
#include <string_view>

class PSPadBackend
{
public:
    PSPadBackend();
    ~PSPadBackend() = default;

    bool readState(int port, int slot, uint8_t *data, size_t size);
    // Optional portable host-key mapping: PS2 control=raylib key[,alternate].
    // Validated atomically; empty text restores the standard keyboard layout.
    bool setKeyboardBindings(std::string_view bindings);
    void applyKeyboardState(uint8_t *data, bool (*keyDown)(int)) const;

private:
    std::array<std::array<int, 2>, 24> m_keyboard{};
    bool m_customKeyboard = false;
};

#endif
