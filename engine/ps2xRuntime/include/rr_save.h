#pragma once
// local: the player's progress, handed between the game (guest thread) and the save files (window thread).
// A save is the PS2's own 9540 byte BASLUS-20174RUMRAC file, so saves from a real memory card work both ways.
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
namespace rr_save
{
    constexpr uint32_t kSize = 0x2544, kGame = 0x228640;
    inline std::mutex mutex;
    inline std::vector<uint8_t> state, load; // as last seen; to be put into the game
    inline std::vector<uint8_t> blank;       // the game's own new data, taken before any save was put in: a new slot from the start
    inline std::string cheat;                // to be tried
    inline std::atomic<uint32_t> version{0}; // counts changes of state
    inline std::atomic<bool> boot{false};    // the window has looked for an earlier save
    inline std::atomic<int> cheatResult{0};  // 1 wrong, 2 all cars and tracks, 100 + n championship, 200 + n car
    // 18BB10 / 18C360: {place in the save, place in the game's data, bytes}
    struct Part { uint16_t file, game, size; };
    inline constexpr Part kParts[] = {{0x2, 0xc4, 22}, {0x18, 0xe3, 1}, {0x1a, 0x102, 306}, {0x14c, 0x235, 2}, {0x14e, 0x23d, 3}, {0x151, 0x23a, 3}, {0x154, 0x237, 3}, {0x157, 0x240, 1},
        {0x158, 0x241, 4}, {0x15c, 0x251, 3}, {0x15f, 0x255, 4}, {0x163, 0x25a, 8}, {0x16b, 0x262, 14}, {0x179, 0x270, 3}, {0x17c, 0x275, 4}, {0x180, 0x27c, 0xb00}, {0xc80, 0xd7c, 0xc80},
        {0x1900, 0x19fc, 14}, {0x1910, 0x1a0c, 0x514}, {0x1e24, 0x1f20, 0x71c}};
    inline uint32_t sum(const uint8_t *d)
    {
        uint16_t plain = 0, placed = 0;
        for (uint32_t i = 0; i < 0x2540; ++i) { plain = uint16_t(plain + d[i]); placed = uint16_t(placed + i * d[i]); }
        return placed | uint32_t(plain) << 16;
    }
    inline bool good(const std::vector<uint8_t> &d)
    {
        uint32_t s; if (d.size() != kSize || d[0] != 8 || d[1]) return false;
        std::memcpy(&s, d.data() + 0x2540, 4); return s == sum(d.data());
    }
    inline std::vector<uint8_t> pack(const uint8_t *ram)
    {
        std::vector<uint8_t> d(kSize); d[0] = 8;
        for (const auto &p : kParts) std::memcpy(d.data() + p.file, ram + kGame + p.game, p.size);
        const uint32_t s = sum(d.data()); std::memcpy(d.data() + 0x2540, &s, 4);
        return d;
    }
    inline void unpack(uint8_t *ram, const std::vector<uint8_t> &d) { for (const auto &p : kParts) std::memcpy(ram + kGame + p.game, d.data() + p.file, p.size); }
    // Easter eggs: one per hidden spot, each gives one car. 186AB0 (0x186D74) and 1877D0 (0x188B4C) walk cars 22-35 through the
    // table at 0x1EBCD8 (bytes 22..35, so egg i gives car 22 + i) with the bitmask at race+0x20; at the start of a race that mask
    // is filled from the cars already open, so a found egg is a car of 22-35 that is open (a password opens them the same way).
    inline constexpr int kFirstEggCar = 22, kEggs = 14;
    struct Summary { int cups = 0, gold = 0, cars = 0, tracks = 0, percent = 0, eggs = 0; uint16_t eggMask = 0; std::string name; };
    inline Summary look(const std::vector<uint8_t> &d)
    {
        Summary s; int points = 0;
        for (int c = 0; c < 13; ++c)
        {
            uint32_t time; std::memcpy(&time, &d[0x1914 + c * 100], 4); const int place = int8_t(d[0x1910 + c * 100]);
            if (time && place >= 0 && place <= 2) { ++s.cups; s.gold += place == 0; points += 3 - place; }
        }
        for (int i = 0; i < 36; ++i) s.cars += d[0x1a + i * 3] == 1;
        for (int i = 0; i < kEggs; ++i) if (d[0x1a + (kFirstEggCar + i) * 3] == 1) { ++s.eggs; s.eggMask |= uint16_t(1u << i); }
        for (int i = 0; i < 16; ++i) s.tracks += d[0x1a + 108 + i] == 1;
        s.percent = points * 100 / 39;
        for (int i = 2; i < 13 && d[i]; ++i) s.name += char(d[i] >= 32 && d[i] < 127 ? d[i] : '?');
        while (!s.name.empty() && s.name.back() == ' ') s.name.pop_back();
        return s;
    }
}
