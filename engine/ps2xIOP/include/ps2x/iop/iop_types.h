#pragma once

#include <cstddef>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace ps2x::iop
{
    // One owned effect bus at the 48-kHz mixer clock. Callers supply decoded
    // register values and explicit voice sends; no game presets are implicit.
    // Configure preserves the effect tail/filter phase. Reset clears both.
    // Write disable preserves tail reads, as on SPU2. Signed depth is Q15.
    struct PcmReverbUpdate
    {
        enum class Action : uint8_t { Keep, Configure, Reset };
        Action action = Action::Keep;
        std::array<uint16_t, 32> registers{};
        uint32_t startWord = 0, wordCount = 0;
        uint64_t sendLeft = 0, sendRight = 0; // Voice bits 0..47.
        // Optional external input group: sum/clamp before Q15 input gain.
        uint64_t externalLeft = 0, externalRight = 0;
        int16_t externalGain = 0x7fff;
        int16_t depthLeft = 0, depthRight = 0;
        bool writeEnabled = false, clear = false;
    };

    // An owned, decoded mono waveform at the 48-kHz SPU2 clock. A caller that
    // decodes ADPCM must preserve its history across the repeat boundary before
    // supplying a repeatable PCM cycle. Start copies samples; Update changes
    // pitch/gain while preserving waveform position and envelope progression.
    // With repeats=false, stop at the sample end instead of wrapping. A late
    // finite Update on an already completed/empty slot is harmless; callers
    // must still own the slot and must not update a different voice's slot.
    struct PcmLoopVoiceUpdate
    {
        enum class Action : uint8_t { Keep, Start, Update, Stop };
        Action action = Action::Keep;
        std::vector<int16_t> samples;
        uint32_t loopStart = 0;
        bool repeats = true;
        uint16_t pitch = 0x1000;
        int16_t left = 0x3fff, right = 0x3fff;
        uint16_t adsr1 = 0, adsr2 = 0;
    };

    struct GuestBuffer
    {
        uint32_t address = 0;
        uint32_t size = 0;
    };

    struct GameIdentity
    {
        std::string elfName;
        uint32_t entryPoint = 0;
        uint32_t crc32 = 0;
    };

    struct GameMatcher
    {
        std::string elfName;
        uint32_t entryPoint = 0;
        uint32_t crc32 = 0;
    };

    enum class RpcAbi : uint32_t
    {
        RuntimeDefault = 0,
        Registers = 1,
        Stack = 2,
    };

    struct RpcCallCandidate
    {
        uint32_t sendSize = 0;
        uint32_t receiveAddress = 0;
        uint32_t receiveSize = 0;
        uint32_t endFunction = 0;
        uint32_t endParameter = 0;
        bool plausible = false;
    };

    struct RpcAbiRequest
    {
        uint32_t boundSid = 0;
        uint32_t function = 0;
        RpcCallCandidate registers;
        RpcCallCandidate stack;
    };

    struct RpcRequest
    {
        uint64_t callToken = 0;
        uint32_t clientAddress = 0;
        uint32_t serverAddress = 0;
        uint32_t serverFunction = 0;
        uint32_t serverBuffer = 0;
        uint32_t sid = 0;
        uint32_t function = 0;
        uint32_t mode = 0;
        GuestBuffer send;
        GuestBuffer receive;
        uint32_t endFunction = 0;
        uint32_t endParameter = 0;
    };

    enum class IopHandleKind : uint32_t
    {
        RpcServer = 0,
        RpcPacket = 1,
    };

    enum class CallbackPolicy : uint32_t
    {
        RuntimeDefault = 0,
        Suppress = 1,
    };

    enum class ServerDispatchPolicy : uint32_t
    {
        RuntimeDefault = 0,
        Suppress = 1,
    };

    struct RpcResult
    {
        bool handled = false;
        uint32_t resultAddress = 0;
        bool signalNowaitCompletion = false;
        bool signalCompletion = false;
        CallbackPolicy callbackPolicy = CallbackPolicy::RuntimeDefault;
        ServerDispatchPolicy serverDispatchPolicy = ServerDispatchPolicy::RuntimeDefault;
        uint32_t guestFunction = 0;
        uint32_t guestArguments[4]{};
        uint32_t guestDefaultResultAddress = 0;
    };

    enum class SifTransferKind : uint32_t
    {
        SetDma = 0,
        GetOtherData = 1,
    };

    struct SifCommand
    {
        uint32_t id = 0;
        GuestBuffer packet;
        GuestBuffer extra;
        uint32_t extraDestination = 0;
    };

    struct SifRegisterWrite
    {
        uint32_t index = 0;
        uint32_t value = 0;
    };

    struct SifCommandReply
    {
        uint32_t id = 0;
        std::vector<uint8_t> packet;
    };

    struct SifCommandResult
    {
        bool handled = false;
        bool success = false;
        std::vector<SifRegisterWrite> eeRegisters;
        std::vector<SifCommandReply> eeReplies;
    };

    enum class SifTransferPhase : uint32_t
    {
        BeforeCopy = 0,
        AfterCopy = 1,
    };

    struct SifTransfer
    {
        SifTransferKind kind = SifTransferKind::SetDma;
        SifTransferPhase phase = SifTransferPhase::AfterCopy;
        uint32_t sourceAddress = 0;
        uint32_t destinationAddress = 0;
        uint32_t size = 0;
    };

    struct DebugMetric
    {
        std::string name;
        uint64_t value = 0;
        bool hexadecimal = false;
    };

    struct DebugService
    {
        std::string name;
        std::vector<uint32_t> sids;
        bool profileSpecific = false;
        std::vector<DebugMetric> metrics;
    };

    struct DebugSnapshot
    {
        std::string activeProfile;
        std::string activeProvider;
        std::vector<DebugService> services;
        std::vector<std::string> diagnostics;
    };
}
