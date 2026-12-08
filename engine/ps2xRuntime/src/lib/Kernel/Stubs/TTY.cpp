#include "Common.h"
#include "TTY.h"
#include "ps2_log.h"

namespace ps2_stubs
{
    void scePrintf(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        uint32_t format_addr = getRegU32(ctx, 4);
        const std::string formatOwned = readPs2CStringBounded(rdram, runtime, format_addr, 1024);
        if (format_addr == 0)
            return;
        std::string rendered = formatPs2StringWithArgs(rdram, ctx, runtime, formatOwned.c_str(), 1);
        if (rendered.size() > 2048)
            rendered.resize(2048);
        PS2_IF_AGRESSIVE_LOGS({
            const std::string logLine = sanitizeForLog(rendered);
            uint32_t count = 0;
            {
                std::lock_guard<std::mutex> lock(g_printfLogMutex);
                count = ++g_printfLogCount;
            }
            if (count <= kMaxPrintfLogs)
            {
                RUNTIME_LOG("PS2 scePrintf: " << logLine);
                RUNTIME_LOG(std::flush);
            }
            else if (count == kMaxPrintfLogs + 1)
            {
                std::cerr << "PS2 printf logging suppressed after " << kMaxPrintfLogs << " lines" << std::endl;
            }
        });
    }

    void sceResetttyinit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceResetttyinit", rdram, ctx, runtime);
    }

    void sceTtyHandler(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceTtyHandler", rdram, ctx, runtime);
    }

    void sceTtyInit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceTtyInit", rdram, ctx, runtime);
    }

    void sceTtyRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceTtyRead", rdram, ctx, runtime);
    }

    void sceTtyWrite(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // Verified EE ABI: a0 is a byte buffer, a1 its input length. The
        // SDK builds at most 256 transport bytes, expanding LF to CRLF,
        // and returns the number of input bytes consumed, not output bytes.
        const uint32_t address = getRegU32(ctx, 4);
        const int32_t length = static_cast<int32_t>(getRegU32(ctx, 5));
        if (length < 0 || (length && !address)) { setReturnS32(ctx, -1); return; }
        std::string output;
        output.reserve(256);
        int32_t consumed = 0;
        while (consumed < length && output.size() < 256)
        {
            const uint64_t next = uint64_t(address) + consumed;
            uint8_t byte = 0;
            if (next > 0xffffffffull || !tryReadByteFromGuest(rdram, runtime, static_cast<uint32_t>(next), byte))
            { setReturnS32(ctx, -1); return; }
            if (byte == '\n')
            {
                output.push_back('\r');
                if (output.size() == 256) break; // SDK leaves this LF unconsumed.
            }
            output.push_back(static_cast<char>(byte));
            ++consumed;
        }
        if (!output.empty())
            ps2_log::append_runtime_log_text("PS2 TTY: " + sanitizeForLog(output));
        setReturnS32(ctx, consumed);
    }
}
