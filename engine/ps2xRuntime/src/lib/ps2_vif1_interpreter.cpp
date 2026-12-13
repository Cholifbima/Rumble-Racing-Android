// Based on Blackline Interactive implementation
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#include "runtime/ps2_memory.h"
#include <cstring>
#include <chrono>
#define PS2_VIFSTAT
#include <atomic>
#include <cstdlib>
#include <map>
#include <vector>
#include <cstdio>

enum VIFCmd : uint8_t
{
    VIF_NOP = 0x00,
    VIF_STCYCL = 0x01,
    VIF_OFFSET = 0x02,
    VIF_BASE = 0x03,
    VIF_ITOP = 0x04,
    VIF_STMOD = 0x05,
    VIF_MSKPATH3 = 0x06,
    VIF_MARK = 0x07,
    VIF_FLUSHE = 0x10,
    VIF_FLUSH = 0x11,
    VIF_FLUSHA = 0x13,
    VIF_MSCAL = 0x14,
    VIF_MSCALF = 0x15,
    VIF_MSCNT = 0x17,
    VIF_STMASK = 0x20,
    VIF_STROW = 0x30,
    VIF_STCOL = 0x31,
    VIF_MPG = 0x4A,
    VIF_DIRECT = 0x50,
    VIF_DIRECTHL = 0x51,
};

namespace
{
    constexpr uint8_t kGifFmtImage = 2u;

    uint32_t gifImageQwcFromTag(const uint8_t *data, uint32_t sizeBytes)
    {
        if (!data || sizeBytes < 16u)
            return 0u;

        uint64_t tagLo = 0u;
        std::memcpy(&tagLo, data, sizeof(tagLo));
        const uint8_t flg = static_cast<uint8_t>((tagLo >> 58) & 0x3u);
        if (flg != kGifFmtImage)
            return 0u;

        return static_cast<uint32_t>(tagLo & 0x7FFFu);
    }
}

std::string rumbleVifSource(uint32_t bytes, uint32_t at); // ps2_memory.cpp
uint32_t rumbleVifRam(uint32_t bytes, uint32_t at);

void PS2Memory::processVIF0Data(uint32_t srcPhys, uint32_t sizeBytes)
{
    if (sizeBytes == 0u || srcPhys >= PS2_RAM_SIZE)
        return;

    const uint64_t requestedEnd = static_cast<uint64_t>(srcPhys) + static_cast<uint64_t>(sizeBytes);
    if (requestedEnd > static_cast<uint64_t>(PS2_RAM_SIZE))
        sizeBytes = PS2_RAM_SIZE - srcPhys;

    processVIF0Data(m_rdram + srcPhys, sizeBytes);
}

void PS2Memory::processVIF0Data(const uint8_t *data, uint32_t sizeBytes)
{
    if (sizeBytes == 0u)
        return;

    uint32_t pos = 0;
    while (pos + 4 <= sizeBytes)
    {
        uint32_t cmd = 0u;
        std::memcpy(&cmd, data + pos, sizeof(cmd));
        pos += 4u;

        const uint8_t opcode = static_cast<uint8_t>((cmd >> 24) & 0x7Fu);
        const uint16_t imm = static_cast<uint16_t>(cmd & 0xFFFFu);
        const uint8_t num = static_cast<uint8_t>((cmd >> 16) & 0xFFu);
        const bool irq = (cmd & 0x80000000u) != 0u;

        vif0_regs.code = cmd;
        vif0_regs.num = num;
        if (irq)
            vif0_regs.stat |= (1u << 11);

        if (opcode == VIF_NOP)
        {
            continue;
        }
        else if (opcode == VIF_STCYCL)
        {
            vif0_regs.cycle = imm;
            continue;
        }
        else if (opcode == VIF_ITOP)
        {
            vif0_regs.itops = imm & 0x3FFu;
            continue;
        }
        else if (opcode == VIF_STMOD)
        {
            vif0_regs.mode = imm & 3u;
            continue;
        }
        else if (opcode == VIF_MARK)
        {
            vif0_regs.mark = imm;
            vif0_regs.stat |= (1u << 6);
            continue;
        }
        else if (opcode == VIF_FLUSHE || opcode == VIF_FLUSH || opcode == VIF_FLUSHA)
        {
            continue;
        }
        else if (opcode == VIF_STMASK)
        {
            if (pos + 4u > sizeBytes)
                break;
            std::memcpy(&vif0_regs.mask, data + pos, sizeof(vif0_regs.mask));
            pos += 4u;
            continue;
        }
        else if (opcode == VIF_STROW)
        {
            if (pos + 16u > sizeBytes)
                break;
            std::memcpy(vif0_regs.row, data + pos, 16u);
            pos += 16u;
            continue;
        }
        else if (opcode == VIF_STCOL)
        {
            if (pos + 16u > sizeBytes)
                break;
            std::memcpy(vif0_regs.col, data + pos, 16u);
            pos += 16u;
            continue;
        }
        else if (opcode == VIF_MPG)
        {
            const uint32_t destAddr = static_cast<uint32_t>(imm & 0x1FFu) * 8u;
            const uint32_t instructionCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);
            const uint32_t mpgBytes = instructionCount * 8u;
            uint32_t copyBytes = 0u;
            if (m_vu0Code && destAddr < PS2_VU0_CODE_SIZE && mpgBytes > 0u)
            {
                copyBytes = mpgBytes;
                if (destAddr + copyBytes > PS2_VU0_CODE_SIZE)
                    copyBytes = PS2_VU0_CODE_SIZE - destAddr;
                if (pos + copyBytes <= sizeBytes)
                {
                    std::memcpy(m_vu0Code + destAddr, data + pos, copyBytes);
                    markVU0CodeModified();
                }
            }

            pos += mpgBytes;
            if (pos > sizeBytes)
                break;
            continue;
        }
        else if ((opcode & 0x60u) == 0x60u)
        {
            const uint8_t vn = static_cast<uint8_t>((opcode >> 2) & 0x3u);
            const uint8_t vl = static_cast<uint8_t>(opcode & 0x3u);
            const int components = static_cast<int>(vn) + 1;
            int bitsPerComponent = 32;
            switch (vl)
            {
            case 0:
                bitsPerComponent = 32;
                break;
            case 1:
                bitsPerComponent = 16;
                break;
            case 2:
                bitsPerComponent = 8;
                break;
            case 3:
                bitsPerComponent = (vn == 3u) ? 4 : 16;
                break;
            default:
                break;
            }
            const int bitsPerVector = (vl == 3u && vn == 3u) ? 16 : (components * bitsPerComponent);
            uint32_t bytesPerVector = static_cast<uint32_t>((bitsPerVector + 7) / 8);
            const uint32_t writeVectorCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);
            uint32_t cl = vif0_regs.cycle & 0xFFu;
            uint32_t wl = (vif0_regs.cycle >> 8) & 0xFFu;
            if (cl == 0u)
                cl = 1u;
            if (wl == 0u)
                wl = 1u;
            uint32_t sourceVectorCount = writeVectorCount;
            if (cl < wl)
            {
                const uint32_t fullBlocks = writeVectorCount / wl;
                uint32_t remainder = writeVectorCount % wl;
                if (remainder > cl)
                    remainder = cl;
                sourceVectorCount = fullBlocks * cl + remainder;
            }
            uint32_t totalBytes = sourceVectorCount * bytesPerVector;
            totalBytes = (totalBytes + 3u) & ~3u;

            if (m_vu0Data && pos + totalBytes <= sizeBytes && vl == 0u)
            {
                uint32_t vuAddr = static_cast<uint32_t>(imm & 0x3FFu);
                if ((imm & 0x8000u) != 0u)
                    vuAddr = (vuAddr + (vif0_regs.tops & 0x3FFu)) & 0x3FFu;
                const uint8_t *srcBase = data + pos;
                uint32_t srcIndex = 0u;
                for (uint32_t writeIndex = 0; writeIndex < writeVectorCount; ++writeIndex)
                {
                    const uint32_t cyclePos = writeIndex % wl;
                    const bool sourceAvailable = (cl >= wl) || (cyclePos < cl);
                    uint32_t destVec = (cl >= wl) ? ((vuAddr + (writeIndex / wl) * cl + cyclePos) & 0x3FFu)
                                                  : ((vuAddr + writeIndex) & 0x3FFu);
                    const uint32_t destOff = destVec * 16u;
                    if (destOff + 16u > PS2_VU0_DATA_SIZE)
                    {
                        if (sourceAvailable && srcIndex < sourceVectorCount)
                            ++srcIndex;
                        continue;
                    }
                    if (!sourceAvailable || srcIndex >= sourceVectorCount)
                        continue;
                    const uint8_t *srcVec = srcBase + srcIndex * bytesPerVector;
                    ++srcIndex;
                    uint32_t lanes[4] = {0u, 0u, 0u, 0u};
                    std::memcpy(lanes, m_vu0Data + destOff, sizeof(lanes));
                    const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                    for (uint32_t c = 0; c < limit; ++c)
                    {
                        uint32_t scalar = 0u;
                        std::memcpy(&scalar, srcVec + c * 4u, sizeof(scalar));
                        lanes[c] = scalar;
                    }
                    _mm_storeu_si128(reinterpret_cast<__m128i *>(m_vu0Data + destOff), _mm_loadu_si128(reinterpret_cast<const __m128i *>(lanes)));
                }
            }
            pos += totalBytes;
            if (pos > sizeBytes)
                break;
            continue;
        }
        else
        {
            break;
        }
    }
}

void PS2Memory::processVIF1Data(uint32_t srcPhys, uint32_t sizeBytes)
{
    if (sizeBytes == 0u || srcPhys >= PS2_RAM_SIZE)
        return;

    const uint64_t requestedEnd = static_cast<uint64_t>(srcPhys) + static_cast<uint64_t>(sizeBytes);
    if (requestedEnd > static_cast<uint64_t>(PS2_RAM_SIZE))
        sizeBytes = PS2_RAM_SIZE - srcPhys;

    processVIF1Data(m_rdram + srcPhys, sizeBytes);
}

void PS2Memory::processVIF1Data(const uint8_t *data, uint32_t sizeBytes)
{
    processVIF1DataObserved(data, sizeBytes, nullptr);
}

void PS2Memory::processVIF1DataObserved(const uint8_t *data, uint32_t sizeBytes,
                                      const std::vector<DmaSourceSpan> *sources)
{
    if (sizeBytes == 0u)
        return;

    // Rumble: one call is the whole 3D picture of a frame. A list with rubbish in it (#260: many power-ups by cheats, True Grits
    // 60 s) ran two STMOD codes, which the game never uses: every later UNPACK added the row register and the 3D stayed black
    // until the app was closed, the HUD went on. A code the game never sends or the VIF does not have means rubbish: the rest of
    // those triangles are skipped (to the next MSCNT + matrix row, or FLUSHA + DIRECT: how the game starts each batch and each of some
    // 200 parts of a picture) and the VIF and
    // the VU data go back to how they were before it. Dropping the rest of the frame, as before, left a picture without sky and HUD
    // for good where the rubbish came back with every frame (#317, the same picture on the PC). PS2_VIF_GUARD=0 turns it off;
    // PS2_TEST_VIFJUNK=n puts rubbish in list number n (a test), -n in every list from there on, at PS2_TEST_VIFJUNK_AT percent,
    // PS2_TEST_VIFJUNK_LEN bytes of it.
    static const bool guardOn = [] { const char *e = std::getenv("PS2_VIF_GUARD"); return !(e && *e == '0'); }();
    static const unsigned long junkAt = [] { const char *e = std::getenv("PS2_TEST_VIFJUNK"); return e ? std::strtoul(*e == '-' ? e + 1 : e, nullptr, 10) : 0ul; }();
    static const bool junkAll = [] { const char *e = std::getenv("PS2_TEST_VIFJUNK"); return e && *e == '-'; }();
    static const uint32_t junkWhere = [] { const char *e = std::getenv("PS2_TEST_VIFJUNK_AT"); return e ? uint32_t(std::atoi(e)) : 50u; }();
    const bool guard = guardOn && m_vu1Data && sizeBytes >= 1024u;
    static thread_local std::vector<uint8_t> vuBefore;
    auto regsBefore = vif1_regs; uint32_t safeAt = 0; // the last start of a part that was passed, and the state there
    static thread_local uint32_t careful = 0;         // frames left in which every part keeps its state (after rubbish), not only the frame
    const auto keepState = [&] { regsBefore = vif1_regs; vuBefore.assign(m_vu1Data, m_vu1Data + PS2_VU1_DATA_SIZE); };
    if (guard) { keepState(); if (careful) --careful; }
    std::vector<uint8_t> junked;
    if (junkAt && sizeBytes >= 1024u)
    {
        static std::atomic<unsigned long> lists{0};
        if (const unsigned long n = ++lists; n == junkAt || (junkAll && n > junkAt))
        {
            static const uint32_t junkLen = [] { const char *e = std::getenv("PS2_TEST_VIFJUNK_LEN"); return e ? uint32_t(std::atoi(e)) : 0u; }();
            const uint32_t junkEnd = junkLen ? uint32_t(uint64_t(sizeBytes) * junkWhere / 100u) + junkLen : sizeBytes;
            junked.assign(data, data + sizeBytes); uint32_t x = 0x12345678u;
            for (uint32_t i = uint32_t(uint64_t(sizeBytes) * junkWhere / 100u) & ~15u; i + 4u <= sizeBytes && i < junkEnd; i += 4u) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; const uint32_t v = (i & 63u) ? x : 0x05000001u; std::memcpy(junked.data() + i, &v, 4); }
            data = junked.data(); if (n == junkAt) std::fprintf(stderr, "[vif] test: rubbish in list %lu of %u bytes%c", junkAt, sizeBytes, 10);
        }
    }
    // PS2_TEST_VIFDUMP=n: list number n as a file (viflist.bin), a test.
    if (static const unsigned long dumpAt = [] { const char *e = std::getenv("PS2_TEST_VIFDUMP"); return e ? std::strtoul(e, nullptr, 10) : 0ul; }(); dumpAt && sizeBytes >= 1024u)
        if (static unsigned long lists = 0; ++lists == dumpAt)
            if (FILE *f = std::fopen("viflist.bin", "wb")) { std::fwrite(data, 1, sizeBytes, f); std::fclose(f); }
    const auto rubbish = [&](uint32_t code)
    {
        const uint32_t op = (code >> 24) & 0x7Fu;
        if (op == VIF_STMOD) return (code & 3u) != 0u;
        if (op == 0x4Au) return sizeBytes > 100000u; // the VU program comes in a small list of its own (11,576 bytes), never in a picture
        if ((op & 0x60u) == 0x60u) return (op & 3u) == 3u && (op & 0xCu) != 0xCu; // a three-word five-bit format there is none of
        return !(op <= 7u || op == 0x10u || op == 0x11u || op == 0x13u || op == 0x14u || op == 0x15u || op == 0x17u || op == 0x20u
                 || op == 0x30u || op == 0x31u || op == 0x4Au || op == 0x50u || op == 0x51u);
    };

    const auto wordAt = [&](uint32_t at) { uint32_t w = 0; if (at + 4u <= sizeBytes) std::memcpy(&w, data + at, 4); return w; };
    const auto partStart = [&](uint32_t at) // FLUSHA, up to three NOPs, DIRECT of a size that fits
    {
        if (wordAt(at) != 0x13000000u) return false;
        uint32_t next = at + 4u;
        for (int nops = 0; nops < 3 && next + 4u <= sizeBytes && wordAt(next) == 0u; ++nops) next += 4u;
        const uint32_t w = wordAt(next);
        return (w & 0xFFFF0000u) == 0x50000000u && (w & 0xFFFFu) && next + 4u + (w & 0xFFFFu) * 16u <= sizeBytes;
    };

    const auto batchStart = [&](uint32_t at) { return wordAt(at) == 0x17000000u && wordAt(at + 4u) == 0x6C01C000u; };

    uint32_t pos = 0;
    size_t sourceIndex = 0;
    const uint64_t sourceGeneration = m_dmaObserverGeneration;
    const auto executeObserved = [&](uint32_t command, auto &&execute)
    {
        const auto observer = m_vifExecutionObserver;
        if (!observer) { execute(); return; }
        const auto owner = m_dmaTagObserverOwner;
        uint64_t cookie = 0;
        // pos is just after the four-byte VIFcode. Do not inherit ownership
        // through unknown gaps, direct FIFO calls, or a nested parser call.
        if (sources && sourceGeneration == m_dmaObserverGeneration)
        {
            while (sourceIndex < sources->size() && (*sources)[sourceIndex].end <= pos - 4u) ++sourceIndex;
            if (sourceIndex < sources->size())
            {
                const auto &span = (*sources)[sourceIndex];
                if (span.begin <= pos - 4u && span.end >= pos) cookie = span.cookie;
            }
        }
        const auto begin = std::chrono::steady_clock::now();
        const auto publish = [&](bool completed)
        {
            observer(owner, cookie, command, static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - begin).count()), completed);
        };
        try { execute(); }
        catch (...) { publish(false); throw; }
        publish(true);
    };

    while (pos + 4 <= sizeBytes)
    {
        if (m_vif1PendingPath2ImageQwc != 0u)
        {
            const uint32_t availableQw = (sizeBytes - pos) / 16u;
            if (availableQw == 0u)
            {
                break;
            }

            const uint32_t chunkQw = std::min<uint32_t>(m_vif1PendingPath2ImageQwc, availableQw);
            std::vector<uint8_t> imagePacket(16u + static_cast<size_t>(chunkQw) * 16u, 0u);
            const uint64_t imageTag =
                static_cast<uint64_t>(chunkQw & 0x7FFFu) |
                ((m_vif1PendingPath2ImageQwc == chunkQw) ? (1ull << 15) : 0ull) |
                (static_cast<uint64_t>(kGifFmtImage) << 58);
            std::memcpy(imagePacket.data(), &imageTag, sizeof(imageTag));
            std::memcpy(imagePacket.data() + 16u, data + pos, static_cast<size_t>(chunkQw) * 16u);
            submitGifPacket(GifPathId::Path2,
                            imagePacket.data(),
                            static_cast<uint32_t>(imagePacket.size()),
                            true,
                            m_vif1PendingPath2DirectHl);

            pos += chunkQw * 16u;
            m_vif1PendingPath2ImageQwc -= chunkQw;
            if (m_vif1PendingPath2ImageQwc == 0u)
            {
                m_vif1PendingPath2DirectHl = false;
            }
            continue;
        }

        uint32_t cmd;
        memcpy(&cmd, data + pos, 4);
        pos += 4;
        if (guard && cmd == 0x13000000u && partStart(pos - 4u)) { safeAt = pos - 4u; if (careful) keepState(); }
        else if (guard && cmd == 0x17000000u && batchStart(pos - 4u)) safeAt = pos - 4u;
        if (guard && rubbish(cmd))
        {
            const uint32_t bad = pos - 4u; // from the last good start on: rubbish may have run past good parts before it was noticed
            uint32_t next = (safeAt & ~3u) + 4u; while (next + 4u <= sizeBytes && !partStart(next) && !batchStart(next)) next += 4u;
            careful = 120u;
            static std::atomic<uint32_t> told{0};
            if (told.fetch_add(1) < 12u)
            {
                std::fprintf(stderr, "[vif] rubbish %08x at %u of %u bytes, skipped to %u; around it:", cmd, bad, sizeBytes, next);
                for (uint32_t i = pos > 68u ? pos - 68u : 0u; i < pos + 28u && i + 4u <= sizeBytes; i += 4u) { uint32_t w; std::memcpy(&w, data + i, 4); std::fprintf(stderr, " %08x", w); }
                std::fprintf(stderr, "%c[vif] rubbish from:%s; list since part %u%c", 10, rumbleVifSource(sizeBytes, bad).c_str(), safeAt, 10);
            }
            vif1_regs = regsBefore; m_vif1PendingPath2ImageQwc = 0u; m_vif1PendingPath2DirectHl = false;
            std::memcpy(m_vu1Data, vuBefore.data(), vuBefore.size());
            if (next + 4u > sizeBytes) return;
            pos = next; safeAt = next; continue;
        }

        #ifdef PS2_VIFSTAT
        {
            static uint64_t bytes, calls, cmds[128], vecs[128]; static std::map<uint64_t, std::pair<uint64_t, uint64_t>> kinds;
            const uint8_t o = (cmd >> 24) & 0x7F; ++cmds[o];
            if ((o & 0x60) == 0x60) { const uint32_t n = ((cmd >> 16) & 255) ? ((cmd >> 16) & 255) : 256;
                auto &k = kinds[uint64_t(o) << 48 | uint64_t(vif1_regs.cycle & 0xffff) << 32 | ((o & 16) ? vif1_regs.mask : 0) ]; ++k.first; k.second += n; vecs[vif1_regs.mode & 3] += n; }
            if (pos == 4) { ++calls; bytes += sizeBytes; if (calls % 1000 == 0) {
                std::fprintf(stderr, "[vif] calls %llu bytes %llu mode %llu %llu %llu", (unsigned long long)calls, (unsigned long long)bytes, (unsigned long long)vecs[0], (unsigned long long)vecs[1], (unsigned long long)vecs[2]);
                for (int x = 0; x < 128; ++x) if (cmds[x]) std::fprintf(stderr, " %x:%llu", x, (unsigned long long)cmds[x]);
                std::fprintf(stderr, "%c", 10);
                for (auto &k : kinds) std::fprintf(stderr, "[vif] op %x cycle %x mask %x n %llu vec %llu%c", unsigned(k.first >> 48), unsigned(k.first >> 32) & 0xffff, unsigned(k.first), (unsigned long long)k.second.first, (unsigned long long)k.second.second, 10); } }
        }
        #endif
        uint8_t opcode = (cmd >> 24) & 0x7F;
        uint16_t imm = cmd & 0xFFFF;
        uint8_t num = (cmd >> 16) & 0xFF;
        const bool irq = (cmd & 0x80000000u) != 0u;

        // Track most-recent command for VIFn_CODE emulation.
        vif1_regs.code = cmd;
        vif1_regs.num = num;
        if (irq)
            vif1_regs.stat |= (1u << 11); // INT

        if (opcode == VIF_NOP)
        {
            continue;
        }
        else if (opcode == VIF_STCYCL)
        {
            vif1_regs.cycle = imm;
            continue;
        }
        else if (opcode == VIF_OFFSET)
        {
            // VIF double-buffer setup. OFFSET clears DBF and resets TOPS to BASE.
            // Do not rewrite BASE from the previous TOPS value.
            vif1_regs.ofst = imm & 0x3FFu;
            vif1_regs.tops = vif1_regs.base & 0x3FFu;
            vif1_regs.stat &= ~(1u << 7); // clear DBF
            continue;
        }
        else if (opcode == VIF_BASE)
        {
            // BASE only updates the base register. TOPS changes on OFFSET/MSCAL.
            vif1_regs.base = imm & 0x3FFu;
            continue;
        }
        else if (opcode == VIF_ITOP)
        {
            // ITOP VIFcode writes pending ITOPS; VU XITOP observes it after MSCAL/MSCNT.
            vif1_regs.itops = imm & 0x3FFu;
            continue;
        }
        else if (opcode == VIF_STMOD)
        {
            vif1_regs.mode = imm & 3u;
            continue;
        }
        else if (opcode == VIF_MSKPATH3)
        {
            // VIF command docs: MSKPATH3 uses IMMEDIATE bit 15.
            const bool wasMasked = m_path3Masked;
            m_path3Masked = (imm & 0x8000u) != 0u;
            if (wasMasked && !m_path3Masked)
                flushMaskedPath3Packets();
            continue;
        }
        else if (opcode == VIF_MARK)
        {
            vif1_regs.mark = imm;
            vif1_regs.stat |= (1u << 6); // MRK
            continue;
        }
        else if (opcode == VIF_FLUSHE || opcode == VIF_FLUSH || opcode == VIF_FLUSHA)
        {
            continue;
        }
        else if (opcode == VIF_MSCAL || opcode == VIF_MSCALF)
        {
            uint32_t startPC = (uint32_t)imm * 8u;

            // Values visible to the VU program for this MSCAL.
            // DobieStation semantics: ITOP = ITOPS; TOP = current TOPS;
            // then TOPS/DBF are prepared for the next buffer.
            const uint32_t runTop = vif1_regs.tops & 0x3FFu;
            const uint32_t runItop = vif1_regs.itops & 0x3FFu;
            vif1_regs.top = runTop;
            vif1_regs.itop = runItop;

            const bool dbf = (vif1_regs.stat & (1u << 7)) != 0u;
            if (dbf)
                vif1_regs.tops = vif1_regs.base & 0x3FFu;
            else
                vif1_regs.tops = (vif1_regs.base + vif1_regs.ofst) & 0x3FFu;
            vif1_regs.stat ^= (1u << 7); // toggle DBF

            if (m_vu1MscalCallback)
                executeObserved(cmd, [&] { m_vu1MscalCallback(startPC, runTop, runItop); });
            continue;
        }
        else if (opcode == VIF_MSCNT)
        {
            const uint32_t runTop = vif1_regs.tops & 0x3FFu;
            const uint32_t runItop = vif1_regs.itops & 0x3FFu;
            vif1_regs.top = runTop;
            vif1_regs.itop = runItop;

            const bool dbf = (vif1_regs.stat & (1u << 7)) != 0u;
            if (dbf)
                vif1_regs.tops = vif1_regs.base & 0x3FFu;
            else
                vif1_regs.tops = (vif1_regs.base + vif1_regs.ofst) & 0x3FFu;
            vif1_regs.stat ^= (1u << 7); // toggle DBF

            if (m_vu1MscntCallback)
                executeObserved(cmd, [&] { m_vu1MscntCallback(runTop, runItop); });
            continue;
        }
        else if (opcode == VIF_STMASK)
        {
            if (pos + 4 > sizeBytes)
                break;
            uint32_t maskValue = 0;
            std::memcpy(&maskValue, data + pos, sizeof(maskValue));
            vif1_regs.mask = maskValue;
            pos += 4;
            continue;
        }
        else if (opcode == VIF_STROW)
        {
            if (pos + 16 > sizeBytes)
                break;
            std::memcpy(vif1_regs.row, data + pos, 16);
            pos += 16;
            continue;
        }
        else if (opcode == VIF_STCOL)
        {
            if (pos + 16 > sizeBytes)
                break;
            std::memcpy(vif1_regs.col, data + pos, 16);
            pos += 16;
            continue;
        }
        else if (opcode == VIF_MPG)
        {
            uint32_t destAddr = (uint32_t)imm * 8u;
            // VIF MPG semantics: NUM==0 means 256 instructions (2048 bytes).
            // MPG payload is instruction-packed and should not be QW-aligned.
            const uint32_t instructionCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);
            const uint32_t mpgBytes = instructionCount * 8u;
            if (m_vu1Code && destAddr < PS2_VU1_CODE_SIZE && mpgBytes > 0)
            {
                uint32_t copyBytes = mpgBytes;
                if (destAddr + copyBytes > PS2_VU1_CODE_SIZE)
                    copyBytes = PS2_VU1_CODE_SIZE - destAddr;
                if (pos + copyBytes <= sizeBytes)
                {
                    std::memcpy(m_vu1Code + destAddr, data + pos, copyBytes);
                    markVU1CodeModified();
                }
            }
            pos += mpgBytes;
            if (pos > sizeBytes)
                break;
            continue;
        }
        else if (opcode == VIF_DIRECT || opcode == VIF_DIRECTHL)
        {
            uint32_t qwCount = imm;
            if (qwCount == 0)
                qwCount = 65536;
            const uint32_t availableQw = (sizeBytes - pos) / 16u;
            const bool truncated = qwCount > availableQw;
            if (qwCount > availableQw)
                qwCount = availableQw;

            if (qwCount > 0)
            {
                const bool directHl = (opcode == VIF_DIRECTHL);
                submitGifPacket(GifPathId::Path2, data + pos, qwCount * 16, true, directHl);

                const uint32_t imageQw = gifImageQwcFromTag(data + pos, qwCount * 16u);
                if (imageQw != 0u)
                {
                    const uint32_t inlineImageQw = (qwCount > 0u) ? (qwCount - 1u) : 0u;
                    if (imageQw > inlineImageQw)
                    {
                        m_vif1PendingPath2ImageQwc = imageQw - inlineImageQw;
                        m_vif1PendingPath2DirectHl = directHl;
                    }
                }
            }

            pos += qwCount * 16;
            if (truncated)
            {
                pos = sizeBytes;
                break;
            }
            continue;
        }
        else if ((opcode & 0x60) == 0x60)
        {
            uint8_t vn = (opcode >> 2) & 0x3;
            uint8_t vl = opcode & 0x3;
            const bool maskEnable = (opcode & 0x10u) != 0u;
            int components = vn + 1;
            int bitsPerComponent = 32;
            switch (vl)
            {
            case 0:
                bitsPerComponent = 32;
                break;
            case 1:
                bitsPerComponent = 16;
                break;
            case 2:
                bitsPerComponent = 8;
                break;
            case 3:
                bitsPerComponent = (vn == 3) ? 4 : 16;
                break;
            default:
                break;
            }
            int bitsPerVector = (vl == 3 && vn == 3) ? 16 : (components * bitsPerComponent);
            uint32_t bytesPerVector = (bitsPerVector + 7) / 8;
            // UNPACK semantics: NUM is 8-bit and NUM==0 means 256 vectors (writes).
            const uint32_t writeVectorCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);

            // STCYCL controls write cycles for UNPACK.
            uint32_t cl = vif1_regs.cycle & 0xFFu;
            uint32_t wl = (vif1_regs.cycle >> 8) & 0xFFu;
            if (cl == 0u)
                cl = 1u;
            if (wl == 0u)
                wl = 1u;

            uint32_t sourceVectorCount = writeVectorCount;
            if (cl < wl)
            {
                const uint32_t fullBlocks = writeVectorCount / wl;
                uint32_t remainder = writeVectorCount % wl;
                if (remainder > cl)
                    remainder = cl;
                sourceVectorCount = fullBlocks * cl + remainder;
            }

            uint32_t totalBytes = sourceVectorCount * bytesPerVector;
            totalBytes = (totalBytes + 3) & ~3u;

            uint32_t vuAddr = (uint32_t)imm & 0x3FFu;
            if ((imm & 0x8000u) != 0u)
                vuAddr = (vuAddr + (vif1_regs.tops & 0x3FFu)) & 0x3FFu;

            const bool zeroExtend = (imm & 0x4000u) != 0u;

            // PS2_TEST_VUSRC=n: the constants (not the double-buffered vertices) sent to VU1 in list n and where in the RAM they come from.
            if (static const uint32_t seeAt = [] { const char *e = std::getenv("PS2_TEST_VUSRC"); return e ? uint32_t(std::atoi(e)) : 0u; }(); seeAt)
            {
                static uint32_t lists = 0, lastPos = 0; if (pos < lastPos) ++lists; lastPos = pos;
                if (lists >= seeAt && lists < seeAt + 2 && !(imm & 0x8000u) && vn == 3u && vl == 0u && pos + totalBytes <= sizeBytes)
                {
                    std::fprintf(stderr, "[vusrc] list %u to %03x x%u from %x:", lists, vuAddr, writeVectorCount, rumbleVifRam(sizeBytes, pos));
                    for (uint32_t k = 0; k < std::min(totalBytes / 4, 48u); ++k) { float f; std::memcpy(&f, data + pos + k * 4, 4); std::fprintf(stderr, k % 4 ? " %.3g" : " | %.3g", f); }
                    std::fputc(10, stderr);
                }
            }
            if (m_vu1Data && totalBytes > 0 && pos + totalBytes <= sizeBytes)
            {
                const uint8_t *srcBase = data + pos;
                // Plain V4-32 with equal read/write cycles is already in VU
                // layout. Own no extra buffer; retain byte-exact wrapping.
                // Aliasing inputs keep sequential vector semantics below.
                const auto sourceAddress = reinterpret_cast<uintptr_t>(srcBase);
                const auto vuAddress = reinterpret_cast<uintptr_t>(m_vu1Data);
                const bool separateSource = sourceAddress >= vuAddress + PS2_VU1_DATA_SIZE ||
                    (sourceAddress < vuAddress && vuAddress - sourceAddress >= totalBytes);
                if (vn == 3u && vl == 0u && !maskEnable && vif1_regs.mode == 0u && cl == wl && separateSource)
                {
                    const uint32_t dest = vuAddr * 16u;
                    const uint32_t first = std::min(totalBytes, PS2_VU1_DATA_SIZE - dest);
                    std::memcpy(m_vu1Data + dest, srcBase, first);
                    if (first < totalBytes)
                        std::memcpy(m_vu1Data, srcBase + first, totalBytes - first);
                    pos += totalBytes;
                    continue;
                }
                // Common mode-0 uploads fully specify all four destination
                // lanes: V4-8 data, or V2/V3-32 data with remaining lanes from
                // ROW. Equal cycles have no skip/fill. With WL=1 only the low
                // mask byte is read; otherwise require the same selectors in
                // all four mask rows. Keep overlapping input sequential below.
                if (vif1_regs.mode == 0u && cl == wl && separateSource)
                {
                    const bool bytes4 = vn == 3u && vl == 2u && !maskEnable;
                    const bool row2 = vn == 1u && vl == 0u && maskEnable &&
                        (wl == 1u ? (vif1_regs.mask & 255u) == 0x50u : vif1_regs.mask == 0x50505050u);
                    const bool row3 = vn == 2u && vl == 0u && maskEnable &&
                        (wl == 1u ? (vif1_regs.mask & 255u) == 0x40u : vif1_regs.mask == 0x40404040u);
                    if (bytes4)
                    {
                        const auto copyBytes = [&]<bool unsignedValues>() {
#if defined(__aarch64__)
                            for (uint32_t i = 0; i < writeVectorCount; ++i)
                            {
                                uint32_t four; std::memcpy(&four, srcBase + i * 4u, 4);
                                const uint8x8_t raw = vreinterpret_u8_u32(vdup_n_u32(four));
                                const uint32x4_t wide = unsignedValues ? vmovl_u16(vget_low_u16(vmovl_u8(raw)))
                                    : vreinterpretq_u32_s32(vmovl_s16(vget_low_s16(vmovl_s8(vreinterpret_s8_u8(raw)))));
                                vst1q_u8(m_vu1Data + ((vuAddr + i) & 1023u) * 16u, vreinterpretq_u8_u32(wide));
                            }
                            return;
#endif
                            for (uint32_t i = 0; i < writeVectorCount; ++i)
                            {
                                uint32_t lanes[4];
                                for (unsigned lane = 0; lane < 4; ++lane)
                                {
                                    const uint8_t raw = srcBase[i * 4u + lane];
                                    lanes[lane] = unsignedValues ? uint32_t(raw) : uint32_t(int32_t(int8_t(raw)));
                                }
                                std::memcpy(m_vu1Data + ((vuAddr + i) & 1023u) * 16u, lanes, 16);
                            }
                        };
                        if (zeroExtend) copyBytes.template operator()<true>();
                        else copyBytes.template operator()<false>();
                    }
                    else if (row2 || row3)
                    {
                        const auto copyRows = [&]<unsigned components>() {
#if defined(__aarch64__)
                            uint32_t fixed[4]; std::memcpy(fixed, vif1_regs.row, 16);
                            const uint32x4_t rest = vld1q_u32(fixed);
                            for (uint32_t i = 0; i < writeVectorCount; ++i)
                            {
                                const uint8_t *from = srcBase + i * components * 4u;
                                uint32x4_t v = vcombine_u32(vreinterpret_u32_u8(vld1_u8(from)), vget_high_u32(rest));
                                if constexpr (components == 3) { uint32_t z; std::memcpy(&z, from + 8, 4); v = vsetq_lane_u32(z, v, 2); }
                                vst1q_u8(m_vu1Data + ((vuAddr + i) & 1023u) * 16u, vreinterpretq_u8_u32(v));
                            }
                            return;
#endif
                            for (uint32_t i = 0; i < writeVectorCount; ++i)
                            {
                                uint8_t *dest = m_vu1Data + ((vuAddr + i) & 1023u) * 16u;
                                std::memcpy(dest, srcBase + i * components * 4u, components * 4u);
                                std::memcpy(dest + components * 4u, vif1_regs.row + components, (4u - components) * 4u);
                            }
                        };
                        if (row2) copyRows.template operator()<2>();
                        else copyRows.template operator()<3>();
                    }
                    if (bytes4 || row2 || row3)
                    {
                        pos += totalBytes;
                        continue;
                    }
                }
                uint32_t srcIndex = 0u;
                for (uint32_t writeIndex = 0; writeIndex < writeVectorCount; ++writeIndex)
                {
                    const uint32_t cyclePos = writeIndex % wl;
                    const bool sourceAvailable = (cl >= wl) || (cyclePos < cl);

                    uint32_t destVec = 0;
                    if (cl >= wl)
                    {
                        destVec = (vuAddr + (writeIndex / wl) * cl + cyclePos) & 0x3FFu;
                    }
                    else
                    {
                        destVec = (vuAddr + writeIndex) & 0x3FFu;
                    }

                    uint32_t destOff = destVec * 16u;
                    if (destOff + 16u > PS2_VU1_DATA_SIZE)
                    {
                        if (sourceAvailable && srcIndex < sourceVectorCount)
                            ++srcIndex;
                        continue;
                    }

                    uint32_t lanes[4] = {0u, 0u, 0u, 0u};
                    std::memcpy(lanes, m_vu1Data + destOff, sizeof(lanes));
                    uint32_t decompressed[4] = {lanes[0], lanes[1], lanes[2], lanes[3]};
                    bool decoded = false;

                    const uint8_t *srcVec = nullptr;
                    if (sourceAvailable && srcIndex < sourceVectorCount)
                    {
                        srcVec = srcBase + srcIndex * bytesPerVector;
                        ++srcIndex;
                        decoded = true;
                    }

                    auto extend16 = [&](uint16_t raw) -> uint32_t
                    {
                        if (zeroExtend)
                            return static_cast<uint32_t>(raw);
                        return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(raw)));
                    };

                    auto extend8 = [&](uint8_t raw) -> uint32_t
                    {
                        if (zeroExtend)
                            return static_cast<uint32_t>(raw);
                        return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(raw)));
                    };

                    bool handledFormat = true;
                    if (!decoded)
                    {
                        handledFormat = false;
                    }
                    else if (vl == 0u)
                    {
                        if (components == 1)
                        {
                            uint32_t scalar = 0;
                            std::memcpy(&scalar, srcVec, sizeof(scalar));
                            decompressed[0] = scalar;
                            decompressed[1] = scalar;
                            decompressed[2] = scalar;
                            decompressed[3] = scalar;
                        }
                        else
                        {
                            const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                uint32_t scalar = 0;
                                std::memcpy(&scalar, srcVec + c * 4u, sizeof(scalar));
                                decompressed[c] = scalar;
                            }
                        }
                    }
                    else if (vl == 1u)
                    {
                        if (components == 1)
                        {
                            uint16_t raw = 0;
                            std::memcpy(&raw, srcVec, sizeof(raw));
                            const uint32_t scalar = extend16(raw);
                            decompressed[0] = scalar;
                            decompressed[1] = scalar;
                            decompressed[2] = scalar;
                            decompressed[3] = scalar;
                        }
                        else
                        {
                            const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                uint16_t raw = 0;
                                std::memcpy(&raw, srcVec + c * 2u, sizeof(raw));
                                decompressed[c] = extend16(raw);
                            }
                        }
                    }
                    else if (vl == 2u)
                    {
                        if (components == 1)
                        {
                            const uint32_t scalar = extend8(srcVec[0]);
                            decompressed[0] = scalar;
                            decompressed[1] = scalar;
                            decompressed[2] = scalar;
                            decompressed[3] = scalar;
                        }
                        else
                        {
                            const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                decompressed[c] = extend8(srcVec[c]);
                            }
                        }
                    }
                    else if (vl == 3u && vn == 3u)
                    {
                        // V4-5: packed color-like format in a single 16-bit value.
                        uint16_t packed = 0;
                        std::memcpy(&packed, srcVec, sizeof(packed));
                        decompressed[0] = packed & 0x1Fu;
                        decompressed[1] = (packed >> 5) & 0x1Fu;
                        decompressed[2] = (packed >> 10) & 0x1Fu;
                        decompressed[3] = (packed >> 15) & 0x01u;
                    }
                    else
                    {
                        handledFormat = false;
                    }

                    // Unknown compressed format fallback: preserve legacy raw-copy behavior.
                    if (!handledFormat && decoded && !maskEnable && (vif1_regs.mode == 0u || vif1_regs.mode == 3u))
                    {
                        uint32_t copyBytes = (bytesPerVector < 16u) ? bytesPerVector : 16u;
                        std::memcpy(m_vu1Data + destOff, srcVec, copyBytes);
                        continue;
                    }

                    const bool canAdd = (vl != 3u || vn != 3u);
                    const uint32_t mode = vif1_regs.mode & 3u;
                    const uint32_t colIdx = (cyclePos > 3u) ? 3u : cyclePos;
                    const uint32_t maskCycle = (cyclePos > 3u) ? 3u : cyclePos;

                    for (uint32_t field = 0u; field < 4u; ++field)
                    {
                        uint32_t maskSpec = 0u;
                        if (maskEnable)
                        {
                            const uint32_t shift = ((maskCycle * 4u) + field) * 2u;
                            maskSpec = (vif1_regs.mask >> shift) & 0x3u;
                        }

                        // In fill-write cycles with suspended source reads, treat raw-data selections as row-fill.
                        if (!decoded && maskSpec == 0u)
                            maskSpec = 1u;

                        uint32_t writeVal = lanes[field];
                        if (maskSpec == 0u)
                        {
                            if (handledFormat)
                            {
                                writeVal = decompressed[field];
                                if (canAdd && (mode == 1u || mode == 2u))
                                {
                                    writeVal = writeVal + vif1_regs.row[field];
                                    if (mode == 2u)
                                        vif1_regs.row[field] = writeVal;
                                }
                            }
                        }
                        else if (maskSpec == 1u)
                        {
                            writeVal = vif1_regs.row[field];
                        }
                        else if (maskSpec == 2u)
                        {
                            writeVal = vif1_regs.col[colIdx];
                        }
                        else
                        {
                            continue; // write-protect
                        }

                        lanes[field] = writeVal;
                    }

                    std::memcpy(m_vu1Data + destOff, lanes, sizeof(lanes));
                }
            }
            pos += totalBytes;

            if (pos > sizeBytes)
                break;
            continue;
        }
        else
        {
            continue;
        }
    }
}
// local: built here so the generated build files stay unchanged.
#include "graphics_thread.cpp"
