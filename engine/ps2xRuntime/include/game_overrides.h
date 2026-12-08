#ifndef PS2_GAME_OVERRIDES_H
#define PS2_GAME_OVERRIDES_H

#include <cstdint>
#include <array>
#include <string>
#include <string_view>
#include <vector>

class PS2Runtime;

namespace ps2_game_overrides
{
    using ApplyFn = void (*)(PS2Runtime &runtime);

    struct Descriptor
    {
        const char *name = "";
        const char *elfName = "";
        uint32_t entry = 0;
        uint32_t crc32 = 0;
        ApplyFn apply = nullptr;
    };

    class AutoRegister
    {
    public:
        explicit AutoRegister(const Descriptor &descriptor);
    };

    void registerDescriptor(const Descriptor &descriptor);
    void applyMatching(PS2Runtime &runtime, const std::string &elfPath, uint32_t entry, uint32_t crc32, bool crc32Valid);

    // Runtime helper for game-specific modules:
    // bind an address to an existing syscall/stub handler by name.
    bool bindAddressHandler(PS2Runtime &runtime, uint32_t address, std::string_view handlerName);

    // Optional presentation-only development effect. Never receives guest/VRAM memory.
    // Read-only signature count for the retail development queue observer.
    // UINT32_MAX rejects malformed/oversized buffers; not a visibility count.
    uint32_t countDevelopmentPickupGroups(const uint8_t *records, uint32_t bytes);
    struct DevelopmentObjectTiming
    {
        uint64_t calls = 0, completed = 0, interrupted = 0;
        uint64_t completedNanoseconds = 0, maximumNanoseconds = 0;
        uint64_t submittedTags = 0, submittedBytes = 0;
        // Original VU callback wall time launched by commands in owned tags.
        // Includes synchronous submission/waits; not GPU or full object time.
        uint64_t vuCompleted = 0, vuInterrupted = 0, vuNanoseconds = 0, vuMaximumNanoseconds = 0;
    };
    // Opt-in CPU display-list construction timing, not deferred GPU/VU time.
    // object==0 aggregates all observed instances of the requested model.
    DevelopmentObjectTiming developmentObjectTiming(uint32_t model, uint32_t object = 0);
    struct DevelopmentProducerTiming
    {
        uint64_t submittedTags = 0, submittedBytes = 0, completed = 0, interrupted = 0;
        uint64_t nanoseconds = 0, maximumNanoseconds = 0;
        uint32_t exampleSource = 0;
    };
    // Command producer call site, explicitly separate from object identity.
    // node==0 aggregates the call site; nonzero selects a verified mesh node.
    DevelopmentProducerTiming developmentProducerTiming(uint32_t callSite, uint32_t node = 0);
    bool applyDevelopmentGlitchFrame(std::vector<uint8_t> &rgba, uint32_t width,
                                    uint32_t height, uint64_t tick, bool enabled);
    struct DevelopmentRaceSpot
    {
        uint32_t track = 0;
        std::array<float, 16> matrix{};
    };
    bool parseDevelopmentRaceSpot(std::string_view text, DevelopmentRaceSpot &spot);
    struct DevelopmentRaceSpotGate
    {
        uint32_t previousClock = 0;
        bool observedStart = false, fired = false;
        // Retail clock is 1200 Hz; GO ends its 3600-tick countdown.
        bool update(uint32_t clock, bool eligible);
    };
}

#define PS2_GAME_OVERRIDE_JOIN2(a, b) a##b
#define PS2_GAME_OVERRIDE_JOIN(a, b) PS2_GAME_OVERRIDE_JOIN2(a, b)

#define PS2_REGISTER_GAME_OVERRIDE(NAME_LITERAL, ELF_NAME_LITERAL, ENTRY_U32, CRC32_U32, APPLY_FN)      \
    namespace                                                                                             \
    {                                                                                                     \
        static const ps2_game_overrides::Descriptor PS2_GAME_OVERRIDE_JOIN(kPs2OverrideDesc_, __LINE__) \
        {                                                                                                 \
            NAME_LITERAL,                                                                                 \
            ELF_NAME_LITERAL,                                                                             \
            static_cast<uint32_t>(ENTRY_U32),                                                             \
            static_cast<uint32_t>(CRC32_U32),                                                             \
            APPLY_FN                                                                                      \
        };                                                                                                \
        static const ps2_game_overrides::AutoRegister PS2_GAME_OVERRIDE_JOIN(kPs2OverrideReg_, __LINE__)\
            (PS2_GAME_OVERRIDE_JOIN(kPs2OverrideDesc_, __LINE__));                                       \
    }

#endif // PS2_GAME_OVERRIDES_H
