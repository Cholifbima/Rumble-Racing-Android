#pragma once

#include "ps2x/iop/iop_types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace ps2x::iop
{
    enum class HostPathKind : uint32_t
    {
        ElfDirectory = 0,
        CdRoot = 1,
        CdImage = 2,
        HostRoot = 3,
        MemoryCardRoot = 4,
    };

    enum class LogLevel : uint32_t
    {
        Debug = 0,
        Info = 1,
        Warning = 2,
        Error = 3,
    };

    enum class MemoryCardOperation : uint32_t
    {
        Init,
        GetInfo,
        Open,
        Close,
        Seek,
        Read,
        Write,
        Flush,
        Chdir,
        GetDir,
        SetFileInfo,
        Delete,
        Format,
        Unformat,
        Mkdir,
    };

    struct MemoryCardRequest
    {
        MemoryCardOperation operation = MemoryCardOperation::Init;
        // The fifth argument is carried in $t0 by the EE n32 ABI
        std::array<uint32_t, 5> arguments{};
    };

    class IopHost
    {
    public:
        virtual ~IopHost() = default;

        virtual bool readGuest(uint32_t address, void *destination, size_t size) const = 0;
        virtual bool writeGuest(uint32_t address, const void *source, size_t size) = 0;
        virtual bool zeroGuest(uint32_t address, size_t size) = 0;
        virtual bool normalizeGuestAddress(uint32_t address, uint32_t &normalized) const = 0;
        virtual uint32_t allocateIopHandle(IopHandleKind kind) = 0;
        virtual uint32_t allocateGuest(uint32_t size, uint32_t alignment) = 0;
        virtual void freeGuest(uint32_t address) = 0;
        // Optional owned IOP heap storage; addresses must not alias EE RDRAM.
        virtual uint32_t allocateIopMemory(uint32_t size) { (void)size; return 0; }
        virtual void freeIopMemory(uint32_t address) { (void)address; }

        virtual void audioCommand(uint32_t sid, uint32_t function, GuestBuffer send, GuestBuffer receive) = 0;

        // Optional bounded PCM sink. Accepted samples are copied and owned by
        // the host; false means unavailable/full, never silently discarded.
        virtual bool beginStereoStream(uint32_t sampleRate) { (void)sampleRate; return false; }
        virtual bool queueStereoStream(const int16_t *samples, uint32_t frames)
        { (void)samples; (void)frames; return false; }
        virtual void mixStereoStream(uint8_t volume, bool mono) { (void)volume; (void)mono; }
        virtual void stopStereoStream() {}

        // Owned 48-kHz stereo PCM for independently keyed voices (bits 0..47).
        // The entire mask is accepted or rejected; retrigger replaces that voice.
        virtual bool queuePcmVoices(const int16_t *samples, uint32_t frames, uint64_t mask)
        { (void)samples; (void)frames; (void)mask; return false; }
        virtual void stopPcmVoices() {}
        virtual uint64_t pcmVoiceFramesSubmitted() const { return 0; }
        // Atomically copy several distinct finite stereo voices. Empty entries
        // preserve the corresponding voice; frames are bounded by the host.
        virtual bool queuePcmVoiceBatch(const std::array<std::vector<int16_t>, 64> &voices,
            const std::array<PcmLoopVoiceUpdate, 64> &loops = {},
        const std::array<PcmReverbUpdate, 2> &effects = {})
        { (void)voices; (void)loops; (void)effects; return false; }
        virtual uint64_t activePcmVoiceMask() const { return 0; }

        virtual std::string hostPath(HostPathKind kind) const = 0;
        virtual std::string translateGuestPath(std::string_view path) const = 0;
        virtual uint64_t openHostFile(std::string_view path) = 0;
        virtual bool hostFileSize(uint64_t handle, uint64_t &size) const = 0;
        virtual bool readHostFile(uint64_t handle,
                                  uint64_t offset,
                                  void *destination,
                                  size_t size,
                                  size_t &bytesRead) = 0;
        virtual void closeHostFile(uint64_t handle) = 0;

        virtual int32_t memoryCard(const MemoryCardRequest &request) = 0;

        virtual bool hasGuestFunction(uint32_t address) const = 0;
        virtual bool invokeGuestFunction(uint64_t callToken,
                                         uint32_t address,
                                         uint32_t a0,
                                         uint32_t a1,
                                         uint32_t a2,
                                         uint32_t a3,
                                         uint32_t *resultAddress) = 0;

        virtual void log(LogLevel level, std::string_view message) = 0;
    };
}
