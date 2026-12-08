#include "Common.h"
#include "IPU.h"
#include "runtime/ee_scheduler.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#if PS2X_HAS_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
}
#endif

// local: dependency-free decoder for the same single intra picture.
namespace
{
    struct IpuPlanes { uint32_t width, height; std::vector<uint8_t> y, cb, cr; };
    class IpuIntraDecoder
    {
        std::span<const uint8_t> m_data; size_t m_bit = 0;
        uint32_t peek(unsigned n) const
        {
            uint32_t v = 0;
            for (unsigned i = 0; i < 4; ++i) { const size_t at = m_bit / 8 + i; v = v << 8 | (at < m_data.size() ? m_data[at] : 0u); }
            return (v << (m_bit & 7)) >> (32 - n); // n <= 24
        }
        uint32_t get(unsigned n) { const uint32_t v = peek(n); m_bit += n; return v; }
        struct Code { uint8_t length = 0, run = 0; uint8_t level = 0; }; // run 64 = end, 65 = escape
        static const std::vector<Code> &table()
        {
            static const std::vector<Code> codes = [] {
                static const uint8_t vlc[113][2] = {
                    {3,2},{4,4},{5,5},{6,7},{0x26,8},{0x21,8},{0xa,10},{0x1d,12},{0x18,12},{0x13,12},{0x10,12},{0x1a,13},{0x19,13},{0x18,13},{0x17,13},
                    {0x1f,14},{0x1e,14},{0x1d,14},{0x1c,14},{0x1b,14},{0x1a,14},{0x19,14},{0x18,14},{0x17,14},{0x16,14},{0x15,14},{0x14,14},{0x13,14},{0x12,14},{0x11,14},{0x10,14},
                    {0x18,15},{0x17,15},{0x16,15},{0x15,15},{0x14,15},{0x13,15},{0x12,15},{0x11,15},{0x10,15},
                    {3,3},{6,6},{0x25,8},{0xc,10},{0x1b,12},{0x16,13},{0x15,13},{0x1f,15},{0x1e,15},{0x1d,15},{0x1c,15},{0x1b,15},{0x1a,15},{0x19,15},{0x13,16},{0x12,16},{0x11,16},{0x10,16},
                    {5,4},{4,7},{0xb,10},{0x14,12},{0x14,13},{7,5},{0x24,8},{0x1c,12},{0x13,13},{6,5},{0xf,10},{0x12,12},{7,6},{9,10},{0x12,13},{5,6},{0x1e,12},{0x14,16},
                    {4,6},{0x15,12},{7,7},{0x11,12},{5,7},{0x11,13},{0x27,8},{0x10,13},{0x23,8},{0x1a,16},{0x22,8},{0x19,16},{0x20,8},{0x18,16},{0xe,10},{0x17,16},{0xd,10},{0x16,16},{8,10},{0x15,16},
                    {0x1f,12},{0x1a,12},{0x19,12},{0x17,12},{0x16,12},{0x1f,13},{0x1e,13},{0x1d,13},{0x1c,13},{0x1b,13},{0x1f,16},{0x1e,16},{0x1d,16},{0x1c,16},{0x1b,16},
                    {1,6},{2,2}};
                static const uint8_t levels[32] = {40,18,5,4,3,3,3,2,2,2,2,2,2,2,2,2,2,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1};
                std::vector<Code> out(65536);
                const auto add = [&](unsigned index, uint8_t run, uint8_t level) {
                    const unsigned length = vlc[index][1], first = unsigned(vlc[index][0]) << (16 - length);
                    for (unsigned i = 0; i < (1u << (16 - length)); ++i) out[first + i] = {uint8_t(length), run, level};
                };
                unsigned index = 0;
                for (unsigned run = 0; run < 32; ++run)
                    for (unsigned level = 1; level <= levels[run]; ++level) add(index++, uint8_t(run), uint8_t(level));
                add(111, 65, 0); add(112, 64, 0);
                return out;
            }();
            return codes;
        }
        int dcSize(bool chroma)
        {
            if (!chroma)
            {
                const uint32_t v = peek(3);
                if (v < 4) { m_bit += 2; return v < 2 ? 1 : 2; }
                if (v < 7) { m_bit += 3; return v == 4 ? 0 : v == 5 ? 3 : 4; }
                m_bit += 3; int n = 5;
                while (n < 11 && get(1)) ++n;
                return n;
            }
            if (!get(1)) return int(get(1));
            int n = 2;
            while (n < 11 && get(1)) ++n;
            return n;
        }
        static void transform(const int16_t *block, uint8_t *out, uint32_t stride)
        {
            static const auto basis = [] {
                std::array<std::array<float, 8>, 8> t{};
                for (int x = 0; x < 8; ++x) for (int u = 0; u < 8; ++u)
                    t[x][u] = float((u ? 0.5 : 0.35355339059327373) * std::cos((2 * x + 1) * u * 3.14159265358979323846 / 16));
                return t;
            }();
            float middle[64];
            for (int r = 0; r < 8; ++r) for (int x = 0; x < 8; ++x)
            { float sum = 0; for (int u = 0; u < 8; ++u) sum += block[r * 8 + u] * basis[x][u]; middle[r * 8 + x] = sum; }
            for (int x = 0; x < 8; ++x) for (int y = 0; y < 8; ++y)
            { float sum = 0; for (int v = 0; v < 8; ++v) sum += middle[v * 8 + x] * basis[y][v]; out[y * stride + x] = uint8_t(std::clamp(int(std::floor(sum + 0.5f)), 0, 255)); }
        }
    public:
        explicit IpuIntraDecoder(std::span<const uint8_t> data) : m_data(data) {}
        bool decode(IpuPlanes &out)
        {
            static const uint8_t zigzag[64] = {0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63};
            static const uint8_t matrix[64] = {8,16,19,22,26,27,29,34,16,16,22,24,27,29,34,37,19,22,26,27,29,34,34,38,22,22,26,27,29,34,37,40,22,26,27,29,32,35,40,48,26,27,29,32,35,40,48,58,26,27,29,34,38,46,56,69,27,29,35,38,46,56,69,83};
            const uint32_t w = out.width, h = out.height;
            out.y.resize(size_t(w) * h); out.cb.resize(size_t(w) * h / 4); out.cr.resize(size_t(w) * h / 4);
            int predictor[3] = {128, 128, 128}, scale = 2;
            for (uint32_t my = 0; my < h / 16; ++my)
                for (uint32_t mx = 0; mx < w / 16; ++mx)
                {
                    if ((mx || my) && !get(1)) return false;
                    if (!get(1)) { if (!get(1)) return false; scale = int(get(5)) * 2; }
                    for (unsigned n = 0; n < 6; ++n)
                    {
                        int16_t block[64] = {};
                        const unsigned component = n < 4 ? 0 : n - 3;
                        if (const int size = dcSize(n >= 4))
                        {
                            int difference = int(get(unsigned(size)));
                            if (difference < (1 << (size - 1))) difference -= (1 << size) - 1;
                            predictor[component] += difference;
                        }
                        block[0] = int16_t(predictor[component] * 8);
                        int mismatch = 1 ^ block[0];
                        for (unsigned at = 0;;)
                        {
                            const Code code = table()[peek(16)];
                            if (!code.length) return false;
                            m_bit += code.length;
                            if (code.run == 64) break;
                            unsigned run = code.run; int level = code.level; bool negative;
                            if (run == 65)
                            {
                                run = get(6); level = int(get(12));
                                if (level >= 2048) level -= 4096;
                                negative = level < 0; if (negative) level = -level;
                            }
                            else negative = get(1) != 0;
                            at += run + 1;
                            if (at > 63) return false;
                            const unsigned position = zigzag[at];
                            level = (level * scale * matrix[position]) >> 4;
                            if (negative) level = -level;
                            level = std::clamp(level, -2048, 2047);
                            mismatch ^= level;
                            block[position] = int16_t(level);
                        }
                        block[63] ^= int16_t(mismatch & 1);
                        if (n < 4) transform(block, out.y.data() + (my * 16 + (n >> 1) * 8) * w + mx * 16 + (n & 1) * 8, w);
                        else transform(block, (n == 4 ? out.cb : out.cr).data() + my * 8 * (w / 2) + mx * 8, w / 2);
                    }
                    if (m_bit / 8 > m_data.size()) return false;
                }
            return true;
        }
    };
}

namespace ps2_ipu
{
    bool decodePicture(std::span<const uint8_t> input, Picture &output, std::string &error)
    {
        auto fail = [&](const char *message) { error = message; return false; };
        auto u32 = [&](size_t at) {
            return uint32_t(input[at]) | uint32_t(input[at + 1]) << 8 |
                uint32_t(input[at + 2]) << 16 | uint32_t(input[at + 3]) << 24;
        };
        if (input.size() < 25 || input.size() > 32u * 1024u * 1024u ||
            std::memcmp(input.data(), "ipum", 4) != 0)
            return fail("invalid IPUM header/extent");
        const uint32_t width = input[8] | uint32_t(input[9]) << 8;
        const uint32_t height = input[10] | uint32_t(input[11]) << 8;
        const uint64_t logicalSize = uint64_t(u32(4)) + 8;
        if (logicalSize < 25 || logicalSize > input.size() ||
            (input.size() != logicalSize && input.size() != ((logicalSize + 3) & ~uint64_t(3))))
            return fail("invalid IPUM logical extent or resource padding");
        // SHOC picture resources round their size to four bytes. The padding
        // may be nonzero and follows B1; never pass it to the frame decoder or
        // mistake it for part of the end markers. Loose trailing data remains
        // rejected outside this exact alignment boundary.
        input = input.first(static_cast<size_t>(logicalSize));
        if (u32(12) != 1 ||
            !width || !height || width > 2048 || height > 2048 || width % 16 || height % 16)
            return fail("unsupported IPUM dimensions, size, or frame count");
        if (input[16] != 0)
            return fail("unsupported IPUM flags; only progressive default-matrix pictures verified");
        constexpr uint8_t endMarkers[] = {0, 0, 1, 0xb0, 0, 0, 1, 0xb1};
        if (std::memcmp(input.data() + input.size() - 8, endMarkers, 8) != 0)
            return fail("missing IPUM frame/sequence end");
#if PS2X_HAS_FFMPEG
        struct Decoder
        {
            AVCodecContext *context = nullptr;
            AVPacket *packet = nullptr;
            AVFrame *frame = nullptr;
            ~Decoder() { av_frame_free(&frame); av_packet_free(&packet); avcodec_free_context(&context); }
        } decoder;
        const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_IPU);
        if (!codec) return fail("FFmpeg IPU decoder unavailable");
        decoder.context = avcodec_alloc_context3(codec);
        decoder.packet = av_packet_alloc();
        decoder.frame = av_frame_alloc();
        if (!decoder.context || !decoder.packet || !decoder.frame) return fail("IPUM decoder allocation failed");
        decoder.context->width = static_cast<int>(width);
        decoder.context->height = static_cast<int>(height);
        decoder.context->thread_count = 1;
        decoder.context->err_recognition = AV_EF_EXPLODE;
        // Exactly one frame: skip the 16-byte container header and final B1.
        // The IPU decoder expects the B0 marker as its last four packet bytes.
        const int packetBytes = static_cast<int>(input.size() - 20);
        if (avcodec_open2(decoder.context, codec, nullptr) < 0 || av_new_packet(decoder.packet, packetBytes) < 0)
            return fail("IPUM decoder initialization failed");
        std::memcpy(decoder.packet->data, input.data() + 16, packetBytes);
        if (avcodec_send_packet(decoder.context, decoder.packet) < 0 ||
            avcodec_receive_frame(decoder.context, decoder.frame) < 0)
            return fail("invalid IPUM frame payload");
        const AVFrame &frame = *decoder.frame;
        if (frame.width != width || frame.height != height || frame.format != AV_PIX_FMT_YUV420P ||
            frame.decode_error_flags || !frame.data[0] || !frame.data[1] || !frame.data[2] ||
            frame.linesize[0] < static_cast<int>(width) || frame.linesize[1] < static_cast<int>(width / 2) ||
            frame.linesize[2] < static_cast<int>(width / 2))
            return fail("unexpected IPUM decoded frame");
        if (std::getenv("PS2_IPU_CHECK")) // local: own decoder against FFmpeg
        {
            IpuPlanes own{width, height};
            const bool ok = IpuIntraDecoder(input.subspan(17)).decode(own);
            long long worst = 0, total = 0;
            for (uint32_t y = 0; ok && y < height; ++y) for (uint32_t x = 0; x < width; ++x)
            {
                const int a = std::abs(int(own.y[y * width + x]) - int(frame.data[0][y * frame.linesize[0] + x]));
                const int b = std::abs(int(own.cb[y / 2 * (width / 2) + x / 2]) - int(frame.data[1][y / 2 * frame.linesize[1] + x / 2]));
                worst = std::max<long long>(worst, std::max(a, b)); total += a + b;
            }
            std::fprintf(stderr, "%c[ipu-check] %ux%u ok %d worst %lld total %lld%c", 10, width, height, int(ok), worst, total, 10);
        }
        Picture result{width, height, std::vector<uint8_t>(size_t(width) * height * 4)};
        size_t destination = 0;
        // Integer IPU color conversion documented by PCSX2's reference path:
        // https://github.com/PCSX2/pcsx2/blob/master/pcsx2/IPU/yuv2rgb.cpp
        // C++20 signed right shifts round toward negative infinity. Keep each
        // chroma product's rounding separate; swscale is not pixel-equivalent.
        for (uint32_t blockY = 0; blockY < height; blockY += 16)
            for (uint32_t blockX = 0; blockX < width; blockX += 16)
                for (uint32_t dy = 0; dy < 16; ++dy)
                    for (uint32_t dx = 0; dx < 16; ++dx)
                    {
                        const uint32_t x = blockX + dx, y = blockY + dy;
                        const int luma = (149 * std::max(0, int(frame.data[0][y * frame.linesize[0] + x]) - 16)) >> 6;
                        const int cb = int(frame.data[1][(y / 2) * frame.linesize[1] + x / 2]) - 128;
                        const int cr = int(frame.data[2][(y / 2) * frame.linesize[2] + x / 2]) - 128;
                        result.macroblocks[destination++] = static_cast<uint8_t>(std::clamp((luma + ((204 * cr) >> 6) + 1) >> 1, 0, 255));
                        result.macroblocks[destination++] = static_cast<uint8_t>(std::clamp((luma + ((-104 * cr) >> 6) + ((-50 * cb) >> 6) + 1) >> 1, 0, 255));
                        result.macroblocks[destination++] = static_cast<uint8_t>(std::clamp((luma + ((258 * cb) >> 6) + 1) >> 1, 0, 255));
                        result.macroblocks[destination++] = 128;
                    }
        output = std::move(result);
        error.clear();
        return true;
#else
        IpuPlanes planes{width, height};
        if (!IpuIntraDecoder(input.subspan(17)).decode(planes)) return fail("invalid IPUM frame payload");
        Picture result{width, height, std::vector<uint8_t>(size_t(width) * height * 4)};
        size_t destination = 0;
        // Integer IPU color conversion documented by PCSX2's reference path:
        // https://github.com/PCSX2/pcsx2/blob/master/pcsx2/IPU/yuv2rgb.cpp
        // C++20 signed right shifts round toward negative infinity. Keep each
        // chroma product's rounding separate; swscale is not pixel-equivalent.
        for (uint32_t blockY = 0; blockY < height; blockY += 16)
            for (uint32_t blockX = 0; blockX < width; blockX += 16)
                for (uint32_t dy = 0; dy < 16; ++dy)
                    for (uint32_t dx = 0; dx < 16; ++dx)
                    {
                        const uint32_t x = blockX + dx, y = blockY + dy;
                        const int luma = (149 * std::max(0, int(planes.y[y * width + x]) - 16)) >> 6;
                        const int cb = int(planes.cb[(y / 2) * (width / 2) + x / 2]) - 128;
                        const int cr = int(planes.cr[(y / 2) * (width / 2) + x / 2]) - 128;
                        result.macroblocks[destination++] = static_cast<uint8_t>(std::clamp((luma + ((204 * cr) >> 6) + 1) >> 1, 0, 255));
                        result.macroblocks[destination++] = static_cast<uint8_t>(std::clamp((luma + ((-104 * cr) >> 6) + ((-50 * cb) >> 6) + 1) >> 1, 0, 255));
                        result.macroblocks[destination++] = static_cast<uint8_t>(std::clamp((luma + ((258 * cb) >> 6) + 1) >> 1, 0, 255));
                        result.macroblocks[destination++] = 128;
                    }
        output = std::move(result);
        error.clear();
        return true;
#endif
    }
}

namespace
{
    constexpr uint32_t REG_IPU_CTRL = 0x10002010u;
    constexpr uint32_t REG_IPU_CMD = 0x10002000u;
    constexpr uint32_t REG_IPU_IN_FIFO = 0x10007010u;
    constexpr uint32_t IQVAL_BASE = 0x1721e0u;
    constexpr uint32_t VQVAL_BASE = 0x172230u;
    constexpr uint32_t SETD4_CHCR_ENTRY = 0x126428u;

    void completeIpuInit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        PS2Memory &mem = runtime->memory();
        mem.write32(REG_IPU_CTRL, 0x40000000u);
        mem.write32(REG_IPU_CMD, 0u);

        __m128i v;
        v = runtime->Load128(rdram, ctx, IQVAL_BASE + 0x00u);
        mem.write128(REG_IPU_IN_FIFO, v);
        v = runtime->Load128(rdram, ctx, IQVAL_BASE + 0x10u);
        mem.write128(REG_IPU_IN_FIFO, v);
        v = runtime->Load128(rdram, ctx, IQVAL_BASE + 0x20u);
        mem.write128(REG_IPU_IN_FIFO, v);
        v = runtime->Load128(rdram, ctx, IQVAL_BASE + 0x30u);
        mem.write128(REG_IPU_IN_FIFO, v);
        v = runtime->Load128(rdram, ctx, IQVAL_BASE + 0x40u);
        mem.write128(REG_IPU_IN_FIFO, v);
        mem.write128(REG_IPU_IN_FIFO, v);
        mem.write128(REG_IPU_IN_FIFO, v);
        mem.write128(REG_IPU_IN_FIFO, v);

        mem.write32(REG_IPU_CMD, 0x50000000u);
        mem.write32(REG_IPU_CMD, 0x58000000u);

        v = runtime->Load128(rdram, ctx, VQVAL_BASE + 0x00u);
        mem.write128(REG_IPU_IN_FIFO, v);
        v = runtime->Load128(rdram, ctx, VQVAL_BASE + 0x10u);
        mem.write128(REG_IPU_IN_FIFO, v);

        mem.write32(REG_IPU_CMD, 0x60000000u);
        mem.write32(REG_IPU_CMD, 0x90000000u);
        mem.write32(REG_IPU_CTRL, 0x40000000u);
        mem.write32(REG_IPU_CMD, 0u);
        setReturnS32(ctx, 0);
    }
}

namespace ps2_stubs
{
    void sceIpuInit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!runtime)
            return;

        if (!runtime->memory().getRDRAM())
        {
            if (!runtime->memory().initialize())
            {
                setReturnS32(ctx, -1);
                return;
            }
        }

        if (!runtime->syncCoreSubsystems())
        {
            setReturnS32(ctx, -1);
            return;
        }

        if (runtime->hasFunction(SETD4_CHCR_ENTRY))
        {
            EeScheduler &scheduler = runtime->eeScheduler();
            scheduler.bindMainContextForSyscall(*ctx, rdram);
            GuestInvocation invocation{};
            invocation.kind = GuestInvocationKind::HleCall;
            invocation.context = *ctx;
            invocation.context.pc = SETD4_CHCR_ENTRY;
            SET_GPR_U32(&invocation.context, 4, 1u);
            SET_GPR_U32(&invocation.context, 29, 0u);
            SET_GPR_U32(&invocation.context, 31, 0u);
            invocation.onComplete = [rdram, runtime](const R5900Context &, R5900Context &parent)
            {
                completeIpuInit(rdram, &parent, runtime);
            };
            scheduler.invokeCurrent(std::move(invocation));
        }

        completeIpuInit(rdram, ctx, runtime);
    }

    void sceIpuRestartDMA(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, 0);
    }

    void sceIpuStopDMA(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, 0);
    }

    void sceIpuSync(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, 0);
    }
}
