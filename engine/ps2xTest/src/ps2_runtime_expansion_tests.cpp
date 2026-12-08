#include "MiniTest.h"
#include "ps2recomp/code_generator.h"
#include "ps2recomp/instructions.h"
#include "ps2recomp/r5900_decoder.h"
#include "ps2recomp/types.h"
#include "ps2_runtime.h"
#include "runtime/ps2_memory.h"
#include "ps2_syscalls.h"
#include "ps2_stubs.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ee_scheduler.h"
#include "runtime/gs/ps2_gs_psmct32.h"
#include "ps2_runtime_macros.h"
#include "Stubs/MPEG.h"
#include "Stubs/CD.h"
#include "Stubs/Audio.h"
#include "Stubs/GS.h"
#include "Stubs/VU.h"
#include "Stubs/IPU.h"
#include "game_overrides.h"

#include <atomic>
#include <cfenv>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string>
#include <thread>
#include <vector>

using namespace ps2recomp;
using namespace ps2_syscalls;

namespace
{
    enum class VideoAction { None, Up, Down, Confirm, Back, Left, Right };
    VideoAction gVideoAction = VideoAction::None;
    unsigned gVideoAllocations = 0, gVideoFrees = 0;
    bool gVideoRootSelectionValid = true;
    std::vector<std::string> gVideoLabels;
    void videoGuestDouble(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const auto read16 = [&](uint32_t at) { uint16_t v; std::memcpy(&v,ram+at,2); return v; };
        const auto read32 = [&](uint32_t at) { uint32_t v; std::memcpy(&v,ram+at,4); return v; };
        const auto put16 = [&](uint32_t at,uint16_t v) { std::memcpy(ram+at,&v,2); };
        const auto put32 = [&](uint32_t at,uint32_t v) { std::memcpy(ram+at,&v,4); };
        constexpr uint32_t fe = 0x5000;
        uint32_t result = 0;
        switch (ctx->pc)
        {
        case 0x2000: runtime->eeScheduler().requestStop(); ctx->pc = 0; return;
        case 0x120e60:
            if (getRegU32(ctx,4) != 2048) throw std::runtime_error("unexpected video allocation");
            ++gVideoAllocations; result = 0x8000; break;
        case 0x121230:
            if (getRegU32(ctx,4) != 0x8000) throw std::runtime_error("unexpected video free");
            ++gVideoFrees; std::memset(ram+0x8000,0xcd,2048); break;
        case 0x18a700:
            ram[fe+6] = 0;
            SET_GPR_U32(ctx,4,fe+0xe00); SET_GPR_U32(ctx,5,6);
            SET_GPR_U32(ctx,31,0x18a704); ctx->pc = 0x19f880;
            runtime->lookupFunction(ctx->pc)(ram,ctx,runtime); return;
        case 0x18a704:
            gVideoRootSelectionValid &= ram[fe+8] < 6;
            ctx->pc = 0; return; // Complete the synthetic root handler invocation.
        case 0x19f880:
        {
            const auto rows = getRegU32(ctx,4), count = getRegU32(ctx,5);
            auto &selected = ram[fe+8];
            if (!count || selected >= count) throw std::runtime_error("navigation outside table");
            if (gVideoAction == VideoAction::Up) { selected = uint8_t((selected+count-1)%count); result=1; }
            if (gVideoAction == VideoAction::Down) { selected = uint8_t((selected+1)%count); result=1; }
            if (gVideoAction == VideoAction::Confirm || gVideoAction == VideoAction::Back)
            {
                const auto target = read16(rows+selected*32+(gVideoAction == VideoAction::Confirm ? 0x14 : 0x16));
                put16(fe+4,target); result=1;
            }
            break;
        }
        case 0x189090:
            result = (gVideoAction == VideoAction::Left && getRegU32(ctx,4) == 0x8000) ||
                (gVideoAction == VideoAction::Right && getRegU32(ctx,4) == 0x2000); break;
        case 0x1a4800:
            put32(getRegU32(ctx,4),21); put32(getRegU32(ctx,5),21); put32(getRegU32(ctx,6),0); break;
        case 0x19ba90:
            gVideoLabels.emplace_back(reinterpret_cast<char *>(ram+read32(getRegU32(ctx,7)+getRegU32(ctx,8)*32))); break;
        }
        SET_GPR_U32(ctx,2,result); ctx->pc = getRegU32(ctx,31);
    }

    std::vector<uint32_t> gDevAiCalls;
    uint32_t gDevAllocation = 0;
    bool gDevHardProfile = false;
    void devAiGuestDouble(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const auto read = [&](uint32_t at) { uint32_t v; std::memcpy(&v, ram + at, 4); return v; };
        const auto write = [&](uint32_t at, uint32_t v) { std::memcpy(ram + at, &v, 4); };
        const auto entry = ctx->pc;
        if (entry == 0x2000) { runtime->eeScheduler().requestStop(); ctx->pc = 0; return; }
        gDevAiCalls.push_back(entry);
        if (entry == 0x120e60)
        {
            gDevAllocation = ::getRegU32(ctx, 4);
            SET_GPR_U32(ctx, 2, 0x8000);
        }
        if (entry == 0x17a680 || entry == 0x179e50)
        {
            auto call = *ctx;
            if (entry == 0x179e50)
            {
                call.pc = 0x175790;
                SET_GPR_U32(&call, 31, 0x179e78);
                runtime->lookupFunction(call.pc)(ram, &call, runtime);
            }
            call.pc = 0x120e60;
            SET_GPR_U32(&call, 4, entry == 0x17a680 ? 0x40 : 0xa0);
            SET_GPR_U32(&call, 31, entry == 0x17a680 ? 0x17a6dc : 0x179e88);
            runtime->lookupFunction(call.pc)(ram, &call, runtime);
            write(0x5158, ::getRegU32(&call, 2));
            if (entry == 0x179e50)
            {
                gDevHardProfile = ram[0x1f2175 + 7 * 8] == 2 && read(0x22873c) == 0x3f333333 && ram[0x50c6] == 7;
                ram[0x807e] = ram[0x1f2175 + 7 * 8];
                write(0x515c, read(0x1f2868)); write(0x1f2868, 0x5000);
            }
        }
        if (entry == 0x1760b0)
        {
            if (read(0x1f2868) != 0x5000 || read(0x515c) != 0 || read(0x5158) != 0x8040)
                throw std::runtime_error("Invalid temporary AI list in test");
            write(0x806c, 0x3e800000); // AI steering0.25
            write(0x8074, 0x3f800000); // throttle1
            ram[0x8078] = 0;
        }
        ctx->pc = ::getRegU32(ctx, 31);
    }

    // Hand-authored MPEG intra DC/EOB codes, not game bytes: four neutral-
    // chroma blocks with Y=16,80,160,235, arranged as a 32x32 IPUM image.
    const std::vector<uint8_t> kPictureFixture = {
        0x69,0x70,0x75,0x6d,0x25,0,0,0,0x20,0,0x20,0,1,0,0,0,
        0,0xfc,0x3e,0x94,0xa4,0x45,0xfd,0x02,0x94,0xa4,0x45,0xfd,
        0x42,0x94,0xa4,0x45,0xfd,0x2e,0x94,0xa4,0x44,0,0,1,0xb0,0,0,1,0xb1};
    std::vector<std::array<uint32_t, 7>> gPictureCalls;
    std::vector<uint8_t> gUploadedPicture;
    uint32_t gPictureReturned = 0, gPictureSavedS0 = 0;
    void pictureGuestDouble(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == 0x2000)
        {
            gPictureReturned = ::getRegU32(ctx, 2);
            gPictureSavedS0 = ::getRegU32(ctx, 16);
            runtime->requestStop();
            ctx->pc = 0;
            return;
        }
        std::array<uint32_t, 7> call{ctx->pc};
        for (int i = 0; i < 6; ++i) call[i + 1] = ::getRegU32(ctx, i + 4);
        gPictureCalls.push_back(call);
        if (ctx->pc == 0x1a8110) std::memset(ram + 0x1000, 0, kPictureFixture.size());
        if (ctx->pc == 0x120e60) SET_GPR_U32(ctx, 2, call[1] == 0x24 ? 0x3000 : 0x4000);
        if (ctx->pc == 0x12a9f0) SET_GPR_U32(ctx, 2, 0x240);
        if (ctx->pc == 0x1a7f90) gUploadedPicture.assign(ram + call[2], ram + call[2] + 4096);
        if (ctx->pc == 0x121230) std::memset(ram + call[1], 0xbb, 4096);
        ctx->pc = ::getRegU32(ctx, 31);
    }
    constexpr uint32_t COP0_CAUSE_BD = 0x80000000u;
    constexpr uint32_t COP0_CAUSE_EXCCODE_MASK = 0x0000007Cu;
    constexpr uint32_t COP0_STATUS_EXL = 0x00000002u;
    constexpr uint32_t COP0_STATUS_BEV = 0x00400000u;
    constexpr uint32_t EXCEPTION_VECTOR_GENERAL = 0x80000080u;
    constexpr uint32_t EXCEPTION_VECTOR_BOOT = 0xBFC00200u;

    constexpr int KE_OK = 0;

    void setRegU32(R5900Context &ctx, int reg, uint32_t value)
    {
        ctx.r[reg] = _mm_set_epi64x(0, static_cast<int64_t>(value));
    }

    int32_t getRegS32(const R5900Context &ctx, int reg)
    {
        return static_cast<int32_t>(::getRegU32(&ctx, reg));
    }

    uint32_t makeVifCmd(uint8_t opcode, uint8_t num, uint16_t imm)
    {
        return (static_cast<uint32_t>(opcode) << 24) |
               (static_cast<uint32_t>(num) << 16) |
               static_cast<uint32_t>(imm);
    }

    uint32_t makeVuLq(uint8_t dest, uint8_t targetVf, uint8_t baseVi, int16_t imm)
    {
        return (static_cast<uint32_t>(dest & 0xFu) << 21) |
               (static_cast<uint32_t>(targetVf & 0x1Fu) << 16) |
               (static_cast<uint32_t>(baseVi & 0x1Fu) << 11) |
               (static_cast<uint32_t>(imm) & 0x7FFu);
    }

    uint32_t makeVuSq(uint8_t dest, uint8_t sourceVf, uint8_t baseVi, int16_t imm)
    {
        return (0x01u << 25) |
               (static_cast<uint32_t>(dest & 0xFu) << 21) |
               (static_cast<uint32_t>(baseVi & 0x1Fu) << 16) |
               (static_cast<uint32_t>(sourceVf & 0x1Fu) << 11) |
               (static_cast<uint32_t>(imm) & 0x7FFu);
    }

    uint32_t makeVuAdd(uint8_t dest, uint8_t fd, uint8_t fs, uint8_t ft)
    {
        return (static_cast<uint32_t>(dest & 0xFu) << 21) |
               (static_cast<uint32_t>(ft & 0x1Fu) << 16) |
               (static_cast<uint32_t>(fs & 0x1Fu) << 11) |
               (static_cast<uint32_t>(fd & 0x1Fu) << 6) |
               0x28u;
    }

    uint32_t makeVuIaddiu(uint8_t it, uint8_t is, int16_t immediate)
    {
        return (0x08u << 25) |
               (static_cast<uint32_t>(it & 0xFu) << 16) |
               (static_cast<uint32_t>(is & 0xFu) << 11) |
               (static_cast<uint32_t>(immediate) & 0x7FFu);
    }

    uint32_t makeVuLowerSpecial(uint8_t specialOp, uint8_t is,
                                uint8_t it = 0u, uint8_t dest = 0u)
    {
        return (0x40u << 25) |
               (static_cast<uint32_t>(dest & 0xFu) << 21) |
               (static_cast<uint32_t>(it & 0x1Fu) << 16) |
               (static_cast<uint32_t>(is & 0x1Fu) << 11) |
               (static_cast<uint32_t>(specialOp & 0x7Cu) << 4) |
               static_cast<uint32_t>(specialOp & 0x3u) |
               0x3Cu;
    }

    void writeVuInstructionPair(uint8_t *code, uint32_t pc, uint32_t lower, uint32_t upper)
    {
        std::memcpy(code + pc, &lower, sizeof(lower));
        std::memcpy(code + pc + sizeof(lower), &upper, sizeof(upper));
    }

    uint64_t packVuInstructionPair(uint32_t lower, uint32_t upper)
    {
        return static_cast<uint64_t>(lower) |
               (static_cast<uint64_t>(upper) << 32);
    }

    bool hasSignedRdWrite(const std::string &generated, uint8_t rd)
    {
        if (rd == 0u)
        {
            return false;
        }

        const std::string needle = "SET_GPR_S32(ctx, " + std::to_string(rd) + ",";
        return generated.find(needle) != std::string::npos;
    }

    uint32_t frameOffsetBytes(uint32_t x, uint32_t y, uint32_t fbw)
    {
        return GSPSMCT32::addrPSMCT32(0u, (fbw != 0u) ? fbw : 1u, x, y);
    }

    void testResumeOwnerFallbackHandler(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        if (ctx)
        {
            setRegU32(*ctx, 2, 0x00ABC123u);
            ctx->pc = 0u;
        }
    }

    void testResumeNextFunctionHandler(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        if (ctx)
        {
            setRegU32(*ctx, 2, 0x00555555u);
            ctx->pc = 0u;
        }
    }

    void testGuestBranchImplicitReturnHandler(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        if (ctx)
        {
            setRegU32(*ctx, 2, 0x00FACE42u);
            // Leave ctx->pc at the entry point. dispatchGuestBranch should convert
            // unchanged call PC into the supplied fallthrough PC for call-like edges.
        }
    }

    void testGuestBranchTransferHandler(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        if (ctx)
        {
            setRegU32(*ctx, 2, 0x00BEEFu);
            ctx->pc = 0x33330000u;
        }
    }

    std::atomic<uint32_t> gGuestJumpTargetCount{0u};

    void testGuestJumpTargetHandler(uint8_t *, R5900Context *, PS2Runtime *)
    {
        gGuestJumpTargetCount.fetch_add(1u, std::memory_order_relaxed);
    }

    std::atomic<uint32_t> gMpegStreamCallbackCount{0u};
    std::atomic<uint32_t> gMpegStreamCallbackMpeg{0u};
    std::atomic<uint32_t> gMpegStreamCallbackType{0u};
    std::atomic<uint32_t> gMpegStreamCallbackDataAddr{0u};
    std::atomic<uint32_t> gMpegStreamCallbackLen{0u};
    std::atomic<uint32_t> gMpegStreamCallbackUserData{0u};
    constexpr uint32_t kMpegCallbackStopPc = 0x00124FF0u;
    std::atomic<int32_t> gMpegWaitResult{-999};
    std::atomic<uint32_t> gMpegWaitStage{0u};
    std::atomic<uint32_t> gMpegNoDuplicateStage{0u};
    std::atomic<uint32_t> gMpegNoDuplicateProducerStage{0u};

    constexpr uint32_t kMpegWaitMainPc = 0x00125000u;
    constexpr uint32_t kMpegWaitResumePc = 0x00125010u;
    constexpr uint32_t kMpegWaitProducerPc = 0x00125020u;
    constexpr uint32_t kMpegWaitHandle = 0x00123000u;
    constexpr uint32_t kMpegWaitImage = 0x00130000u;
    constexpr uint32_t kMpegNoDuplicateMainPc = 0x00125030u;
    constexpr uint32_t kMpegNoDuplicateResumePc = 0x00125040u;
    constexpr uint32_t kMpegNoDuplicateProducerPc = 0x00125050u;
    constexpr uint32_t kMpegNoDuplicateHandle = 0x00124000u;
    constexpr uint32_t kMpegNoDuplicateImage = 0x00131000u;
    constexpr uint32_t kIpuInitMainPc = 0x00125100u;
    constexpr uint32_t kIpuInitResumePc = 0x00125104u;
    constexpr uint32_t kIpuSetD4Pc = 0x00126428u;
    std::atomic<uint32_t> gIpuSetD4Hits{0u};
    std::atomic<uint32_t> gIpuSetD4Argument{0u};
    std::atomic<int32_t> gIpuInitResult{-999};

    void testIpuSetD4(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        gIpuSetD4Hits.fetch_add(1u, std::memory_order_acq_rel);
        gIpuSetD4Argument.store(::getRegU32(ctx, 4), std::memory_order_release);
        ctx->pc = 0u;
    }

    void testIpuInitMain(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ctx->pc = kIpuInitResumePc;
        ps2_stubs::sceIpuInit(rdram, ctx, runtime);
    }

    void testIpuInitResume(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        gIpuInitResult.store(getRegS32(*ctx, 2), std::memory_order_release);
        ctx->pc = 0u;
        runtime->requestStop();
    }

    void testMpegWaitMain(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        gMpegWaitStage.store(1u, std::memory_order_release);
        setRegU32(*ctx, 4, kMpegWaitHandle);
        setRegU32(*ctx, 5, kMpegWaitImage);
        ctx->pc = kMpegWaitResumePc;
        ps2_stubs::sceMpegGetPicture(rdram, ctx, runtime);
    }

    void testMpegWaitResume(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        gMpegWaitStage.store(3u, std::memory_order_release);
        gMpegWaitResult.store(static_cast<int32_t>(::getRegU32(ctx, 2)), std::memory_order_release);
        ctx->pc = 0u;
        runtime->requestStop();
    }

    void testStopAfterMpegCallback(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        ctx->pc = 0u;
        runtime->requestStop();
    }

    void testMpegWaitProducer(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        gMpegWaitStage.store(2u, std::memory_order_release);
        ps2_stubs::notifyMpegCdStreamEof(runtime);
        ctx->pc = 0u;
    }

    constexpr uint32_t kMpegRefillPc = 0x00125200u;
    constexpr uint32_t kMpegRefillData = 0x00127000u;
    uint32_t gMpegRefillCalls = 0;
    bool gMpegRefillArgsValid = false;
    bool gMpegRefillStall = false;
    R5900Context gMpegRefillCaller{};

    void testMpegRefill(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ++gMpegRefillCalls;
        const uint32_t callbackData = ::getRegU32(ctx, 5);
        gMpegRefillArgsValid = gMpegRefillArgsValid &&
            ::getRegU32(ctx, 4) == kMpegWaitHandle &&
            ::getRegU32(ctx, 6) == 0x76543210u &&
            Ps2FastRead32(rdram, callbackData) == 1u &&
            ::getRegU32(ctx, 28) == 0x001F1000u &&
            ::getRegU32(ctx, 29) != 0x01FFF000u;
        if (!gMpegRefillStall)
        {
            if (gMpegRefillCalls == 1u)
            {
                // A partial sequence header consumes input without producing a
                // picture. The continuation must request another chunk.
                rdram[kMpegRefillData] = 0;
                rdram[kMpegRefillData + 1] = 0;
                rdram[kMpegRefillData + 2] = 1;
                setRegU32(*ctx, 5, kMpegRefillData);
                setRegU32(*ctx, 6, 3u);
                ps2_stubs::sceMpegAddBs(rdram, ctx, runtime);
                std::memset(rdram + kMpegRefillData, 0xCC, 3);
            }
            else
            {
                ps2_stubs::enqueueMpegDecodedFrameForTesting(kMpegWaitHandle);
            }
        }
        // Clobber callback registers: these must not become GetPicture's args.
        setRegU32(*ctx, 4, 0xBADu);
        setRegU32(*ctx, 5, 0xBADu);
        setRegU32(*ctx, 28, 0xBADu);
        setRegU32(*ctx, 2, 1u);
        ctx->pc = 0;
    }

    void testMpegRefillResume(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        gMpegRefillCaller = *ctx;
        ctx->pc = 0;
        runtime->requestStop();
    }

    void testMpegNoDuplicateMain(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setRegU32(*ctx, 4, kMpegNoDuplicateHandle);
        setRegU32(*ctx, 5, kMpegNoDuplicateImage);
        ps2_stubs::sceMpegGetPicture(rdram, ctx, runtime);

        gMpegNoDuplicateStage.store(1u, std::memory_order_release);
        ctx->pc = kMpegNoDuplicateResumePc;
        ps2_stubs::sceMpegGetPicture(rdram, ctx, runtime);

        gMpegNoDuplicateStage.store(4u, std::memory_order_release);
        ctx->pc = 0u;
        runtime->requestStop();
    }

    void testMpegNoDuplicateResume(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        gMpegNoDuplicateStage.store(3u, std::memory_order_release);
        ctx->pc = 0u;
        runtime->requestStop();
    }

    void testMpegNoDuplicateProducer(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        gMpegNoDuplicateProducerStage.store(
            gMpegNoDuplicateStage.load(std::memory_order_acquire),
            std::memory_order_release);
        gMpegNoDuplicateStage.store(2u, std::memory_order_release);
        ps2_stubs::notifyMpegCdStreamEof(runtime);
        ctx->pc = 0u;
    }

    void testRecordMpegStreamCallback(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!rdram || !ctx)
        {
            return;
        }

        const uint32_t cbData = ::getRegU32(ctx, 5);
        uint32_t type = 0u;
        uint32_t dataAddr = 0u;
        uint32_t len = 0u;
        std::memcpy(&type, rdram + cbData + 0x00u, sizeof(type));
        std::memcpy(&dataAddr, rdram + cbData + 0x08u, sizeof(dataAddr));
        std::memcpy(&len, rdram + cbData + 0x0Cu, sizeof(len));

        gMpegStreamCallbackMpeg.store(::getRegU32(ctx, 4), std::memory_order_release);
        gMpegStreamCallbackType.store(type, std::memory_order_release);
        gMpegStreamCallbackDataAddr.store(dataAddr, std::memory_order_release);
        gMpegStreamCallbackLen.store(len, std::memory_order_release);
        gMpegStreamCallbackUserData.store(::getRegU32(ctx, 6), std::memory_order_release);
        gMpegStreamCallbackCount.fetch_add(1u, std::memory_order_acq_rel);
        ctx->pc = 0u;
        runtime->requestStop();
    }

}

void register_ps2_runtime_expansion_tests()
{
    MiniTest::Case("R5900Conversion", [](TestCase &tc)
    {
        tc.Run("CVT.W.S truncates independently of host rounding and saturates overflow", [](TestCase &t)
        {
            const int savedRounding = std::fegetround();
            const int modes[] = {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO};
            const uint32_t bits[] = {0x00000000u, 0x80000000u, 0x3FE00000u, 0xBFE00000u,
                0x3F400000u, 0xBF400000u, 0x4354C000u, 0x4EFFFFFFu, 0xCEFFFFFFu,
                0x4F000000u, 0xCF000000u, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0xFFC00000u};
            const int32_t expected[] = {0, 0, 1, -1, 0, 0, 212, 2147483520, -2147483520,
                INT32_MAX, INT32_MIN, INT32_MAX, INT32_MIN, INT32_MAX, INT32_MIN};
            for (int mode : modes)
            {
                t.Equals(std::fesetround(mode), 0, "host rounding mode should be selectable");
                for (size_t i = 0; i < sizeof(bits) / sizeof(bits[0]); ++i)
                {
                    float value;
                    std::memcpy(&value, &bits[i], sizeof(value));
                    t.Equals(FPU_CVT_W_S(value), expected[i], "EE conversion must use truncation and signed saturation");
                }
                t.Equals(std::fegetround(), mode, "conversion must preserve host floating-point state");
            }
            std::fesetround(savedRounding);
        });
    });
    MiniTest::Case("PS2RuntimeExpansion", [](TestCase &tc)
    {
        tc.Run("Display requests reject invalid settings and publish coherent snapshots across threads", [](TestCase &t)
        {
            PS2Runtime runtime;
            using Filter = PS2Runtime::DisplayFilter;
            using Aspect = PS2Runtime::DisplayAspect;
            const PS2Runtime::DisplaySettings sharp{1280, 720, Filter::Sharp, Aspect::FourThree};
            const PS2Runtime::DisplaySettings smooth{1920, 1080, Filter::Smooth, Aspect::Wide};
            t.IsTrue(runtime.requestDisplaySettings(sharp), "accept 720p output without a window or guest memory");
            for (auto invalid : {PS2Runtime::DisplaySettings{0, 720}, {8193, 720}, {1280, 63},
                    {1280, 8193}, {1280, 720, Filter(2)}, {1280, 720, Filter::Sharp, Aspect(3)}})
                t.IsTrue(!runtime.requestDisplaySettings(invalid), "invalid request is rejected");
            const auto retained = runtime.displaySettings();
            t.IsTrue(retained.width == 1280 && retained.height == 720 && retained.filter == Filter::Sharp &&
                retained.aspect == Aspect::FourThree, "rejection preserves all previous settings");
            std::atomic<bool> done{false};
            std::thread writer([&] {
                for (unsigned i = 0; i < 20000; ++i) runtime.requestDisplaySettings(i & 1 ? sharp : smooth);
                done.store(true);
            });
            bool coherent = true;
            do {
                const auto s = runtime.displaySettings();
                coherent &= (s.width == 1280 && s.height == 720 && s.filter == Filter::Sharp && s.aspect == Aspect::FourThree) ||
                    (s.width == 1920 && s.height == 1080 && s.filter == Filter::Smooth && s.aspect == Aspect::Wide);
            } while (!done.load());
            writer.join();
            t.IsTrue(coherent, "EE requests cannot tear dimensions, aspect or filtering on the rendering thread");
        });

        tc.Run("MPEG setup owns caller workspace without fixed game addresses", [](TestCase &t)
        {
            PS2Runtime runtime;
            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0);
            std::fill(rdram.begin() + 0x171700, rdram.begin() + 0x171e00, 0x5a);
            R5900Context ctx{};
            ps2_stubs::sceMpegInit(rdram.data(), &ctx, &runtime);
            setRegU32(ctx, 4, 0x1000);
            setRegU32(ctx, 5, 0x2003);
            setRegU32(ctx, 6, 0x2000);
            ps2_stubs::sceMpegCreate(rdram.data(), &ctx, &runtime);
            uint32_t allocation = 0, cursor = 0;
            std::memcpy(&allocation, rdram.data() + 0x2004 + 0x44, 4);
            std::memcpy(&cursor, rdram.data() + 0x2004 + 0x110, 4);
            t.Equals(allocation, 0x2120u, "SDK allocation aligns within the caller's workspace");
            t.Equals(cursor, 0x2720u, "SDK allocator cursor follows the owned 0x600-byte allocation");
            t.Equals(getRegU32(&ctx, 2), cursor, "create returns the dynamic workspace start");
            setRegU32(ctx, 4, 0x1000);
            ps2_stubs::sceMpegReset(rdram.data(), &ctx, &runtime);
            // The original ClearRefBuff has no argument; stale a0 is not a handle.
            setRegU32(ctx, 4, 0xdeadbeef);
            ps2_stubs::sceMpegClearRefBuff(rdram.data(), &ctx, &runtime);
            t.Equals(getRegU32(&ctx, 2), 1u, "reference clearing completes on the active native decoder");
            t.IsTrue(std::all_of(rdram.begin() + 0x171700, rdram.begin() + 0x171e00,
                [](uint8_t value) { return value == 0x5a; }), "unrelated game code/data must remain untouched");
            uint32_t defaultCallback = 1;
            std::memcpy(&defaultCallback, rdram.data() + 0x2004 + 0x1c, 4);
            t.Equals(defaultCallback, 0u, "native default callback must not be an address from another executable");
        });

        tc.Run("IPUM picture decoder validates inputs and preserves block order and PS2 alpha", [](TestCase &t)
        {
            ps2_ipu::Picture output;
            std::string error;
#if PS2X_HAS_FFMPEG
            t.IsTrue(ps2_ipu::decodePicture(kPictureFixture, output, error), error);
            t.Equals(output.width, 32u, "width");
            t.Equals(output.height, 32u, "height");
            t.Equals(output.macroblocks.size(), size_t(4096), "four owned macroblocks");
            const uint8_t gray[] = {0, 75, 168, 255};
            bool pixelsMatch = output.macroblocks.size() == 4096;
            for (size_t block = 0; pixelsMatch && block < 4; ++block)
                for (size_t pixel = 0; pixel < 256; ++pixel)
                {
                    const size_t at = block * 1024 + pixel * 4;
                    pixelsMatch &= output.macroblocks[at] == gray[block] &&
                        output.macroblocks[at + 1] == gray[block] && output.macroblocks[at + 2] == gray[block] &&
                        output.macroblocks[at + 3] == 128;
                }
            t.IsTrue(pixelsMatch, "macroblock raster order, integer luma rounding, saturation and PS2 alpha");
            // Stream resources include up to three arbitrary alignment bytes
            // after the logical IPUM extent; those are not compressed data.
            auto padded = kPictureFixture;
            padded.insert(padded.end(), {0x55, 0xa7, 0x3f});
            ps2_ipu::Picture paddedOutput;
            t.IsTrue(ps2_ipu::decodePicture(padded, paddedOutput, error), "accept word-aligned resource padding");
            t.IsTrue(paddedOutput.macroblocks == output.macroblocks, "padding must not change decoded pixels");
            padded.push_back(0);
            t.IsFalse(ps2_ipu::decodePicture(padded, paddedOutput, error), "reject bytes beyond word alignment");
            // Independent DC-only fixture: Y=128, Cb=16, Cr=240.
            const std::vector<uint8_t> color = {0x69,0x70,0x75,0x6d,0x18,0,0,0,0x10,0,0x10,0,1,0,0,0,
                0,0xca,0x52,0x97,0xe1,0xf7,0xee,0x10,0,0,1,0xb0,0,0,1,0xb1};
            ps2_ipu::Picture colorOutput;
            t.IsTrue(ps2_ipu::decodePicture(color, colorOutput, error), error);
            bool colorMatches = colorOutput.macroblocks.size() == 1024;
            for (size_t at = 0; colorMatches && at < colorOutput.macroblocks.size(); at += 4)
                colorMatches &= colorOutput.macroblocks[at] == 255 && colorOutput.macroblocks[at + 1] == 83 &&
                    colorOutput.macroblocks[at + 2] == 0 && colorOutput.macroblocks[at + 3] == 128;
            t.IsTrue(colorMatches, "separate signed chroma rounding and RGB clamping");
#else
            t.IsTrue(!ps2_ipu::decodePicture(kPictureFixture, output, error), "unavailable decoder must fail");
#endif
            const auto retained = output.macroblocks;
            for (size_t at : {size_t(0), size_t(4), size_t(8), size_t(12), size_t(16), kPictureFixture.size() - 1})
            {
                auto invalid = kPictureFixture;
                invalid[at] ^= 1;
                t.IsTrue(!ps2_ipu::decodePicture(invalid, output, error), "reject malformed or unverified format");
                t.IsTrue(output.macroblocks == retained, "failed decode must not replace output");
            }
            auto corrupt = kPictureFixture;
            std::fill(corrupt.begin() + 17, corrupt.end() - 8, 0);
            t.IsTrue(!ps2_ipu::decodePicture(corrupt, output, error), "reject corrupt entropy data");
            t.IsTrue(output.macroblocks == retained, "corrupt payload must not publish partial pixels");
        });

        tc.Run("Rumble Video Options preserves retail tables and contains private menu transitions", [](TestCase &t)
        {
            PS2Runtime runtime;
            t.IsTrue(runtime.memory().initialize(), "initialize synthetic guest memory");
            auto *ram = runtime.memory().getRDRAM();
            constexpr uint32_t fe = 0x5000;
            const auto put = [&](uint32_t at, uint32_t value) { std::memcpy(ram+at,&value,4); };
            const auto put16 = [&](uint32_t at, uint16_t value) { std::memcpy(ram+at,&value,2); };
            for (uint32_t at : {0x2000u,0x18a700u,0x18a704u,0x19f880u,0x19ba90u,0x120e60u,0x121230u,
                0x1a0180u,0x1a27a0u,0x1a4800u,0x188ed0u,0x189090u,0x189190u,0x1a83a0u,0x1a8110u,
                0x12a9f0u,0x1a7f90u,0x1a7eb0u,0x1a7f60u,0x1a8150u})
                runtime.registerFunction(at,videoGuestDouble);
            put(0x1f28fc,fe); put16(fe+4,0xffff); ram[fe+6]=1;
            for (unsigned row=0;row<6;++row)
            {
                put(fe+0xe00+row*32,0x7000+row*16);
                std::memcpy(ram+0x7000+row*16,"Stock row",10);
                put(fe+0xe08+row*32,0x7200+row*32); put(fe+0xe0c+row*32,0x7400+row*32);
                put16(fe+0xe14+row*32,uint16_t(1200+row)); put16(fe+0xe16+row*32,100);
            }
            std::memset(ram+fe+0xec0,0xab,192);
            const std::vector<uint8_t> retailTables(ram+fe+0xe00,ram+fe+0xf80);
            gVideoAllocations=gVideoFrees=0; gVideoRootSelectionValid=true; gVideoLabels.clear();
            ps2_game_overrides::applyMatching(runtime,"SLUS_201.74",0x100008,0x2aac3a88,true);
            t.IsTrue(runtime.lookupFunction(0x18a700)==videoGuestDouble,"prototype identity cannot receive retail hooks");
            ps2_game_overrides::applyMatching(runtime,"SLUS_201.74",0x100008,0x5720d8d8,true);
            const auto run = [&](VideoAction action)
            {
                gVideoAction=action;
                R5900Context ctx{}; ctx.pc=0x18a700;
                SET_GPR_U32(&ctx,29,0x100000); SET_GPR_U32(&ctx,31,0x2000);
                runtime.eeScheduler().reset(ram,ctx); runtime.eeScheduler().run();
            };
            run(VideoAction::None);
            t.IsTrue(gVideoLabels==std::vector<std::string>{"Video Options"},"added row is rendered with game font API");
            run(VideoAction::Up); t.Equals(ram[fe+8],uint8_t(5),"Video wraps upward to Controller Config");
            run(VideoAction::Down); t.Equals(ram[fe+8],uint8_t(0),"Controller wraps downward to added row");
            run(VideoAction::Confirm); // Enter video page; sentinel must never escape.
            t.IsTrue(ram[fe+4]==255 && ram[fe+5]==255,"private entry target consumed before frontend dispatch");
            run(VideoAction::None);
            t.IsTrue(gVideoLabels[gVideoLabels.size()-3]=="Window: 640 x 480","page reports requested output size");
            run(VideoAction::Right);
            auto settings=runtime.displaySettings();
            t.IsTrue(settings.width==960 && settings.height==720 && settings.aspect==PS2Runtime::DisplayAspect::FourThree,
                "resolution applies host output with original 4:3 proportions");
            run(VideoAction::Down); run(VideoAction::Right);
            t.IsTrue(runtime.displaySettings().filter==PS2Runtime::DisplayFilter::Smooth,"filter reaches host request API");
            run(VideoAction::Left);
            t.IsTrue(runtime.displaySettings().filter==PS2Runtime::DisplayFilter::Sharp,"filter can be reversed");
            run(VideoAction::Back); run(VideoAction::Down); run(VideoAction::Confirm);
            t.IsTrue(ram[fe+4]==uint8_t(1200) && ram[fe+5]==uint8_t(1200>>8),"stock Audio target remains functional");
            t.IsTrue(std::memcmp(ram+fe+0xe00,retailTables.data(),retailTables.size())==0,
                "all six original rows, descriptions and adjacent Audio Options are preserved");
            t.IsTrue(gVideoRootSelectionValid,"original handler never observes the added index");
            t.Equals(gVideoAllocations,gVideoFrees,"temporary menu storage is freed every frame");
        });

        tc.Run("Rumble pickup queue observer rejects partial groups without changing records", [](TestCase &t)
        {
            std::vector<uint8_t> records(7 * 48, 0);
            const auto put = [&](size_t at, uint32_t value) { std::memcpy(records.data() + at, &value, 4); };
            for (size_t group : {size_t(0), size_t(4)})
                for (size_t i = 0; i < 3; ++i)
                {
                    const auto at = (group + i) * 48;
                    put(at, uint32_t(group)); put(at + 20, i == 2 ? 0x80ffb8b8u : 0x60ffa8a8u);
                    records[at + 37] = i == 2 ? 4 : 2; records[at + 38] = 1;
                }
            const auto original = records;
            const auto count = [&] { return ps2_game_overrides::countDevelopmentPickupGroups(records.data(), uint32_t(records.size())); };
            t.Equals(count(), 2u, "Two complete groups separated by another producer");
            t.IsTrue(records == original, "Observer never writes the draw records");
            for (size_t changed : {size_t(48), size_t(48 + 16), size_t(48 + 20), size_t(48 + 36), size_t(48 + 37), size_t(48 + 38)})
            {
                records[changed] ^= 1;
                t.Equals(count(), 1u, "Different position, color or format cannot impersonate a pickup group");
                records = original;
            }
            t.Equals(ps2_game_overrides::countDevelopmentPickupGroups(records.data(), 2 * 48), 0u, "Partial group is not a pickup");
            t.Equals(ps2_game_overrides::countDevelopmentPickupGroups(nullptr, 0), 0u, "Empty queue");
            t.Equals(ps2_game_overrides::countDevelopmentPickupGroups(nullptr, 48), UINT32_MAX, "Null nonempty queue rejects");
            t.Equals(ps2_game_overrides::countDevelopmentPickupGroups(records.data(), 49), UINT32_MAX, "Partial record rejects");
            t.Equals(ps2_game_overrides::countDevelopmentPickupGroups(records.data(), 161 * 48), UINT32_MAX, "Oversized queue rejected before reading");
        });

        tc.Run("Rumble pickup observer is opt in and delegates entry and resume unchanged", [](TestCase &t)
        {
            struct Environment
            {
                std::string previous;
                bool existed = std::getenv("PS2_RUMBLE_PICKUP_PROFILE") != nullptr;
                Environment() { if (existed) previous = std::getenv("PS2_RUMBLE_PICKUP_PROFILE"); set(""); }
                static void set(const char *value)
                {
#ifdef _WIN32
                    _putenv_s("PS2_RUMBLE_PICKUP_PROFILE", value);
#else
                    if (*value) setenv("PS2_RUMBLE_PICKUP_PROFILE", value, 1); else unsetenv("PS2_RUMBLE_PICKUP_PROFILE");
#endif
                }
                ~Environment() { set(existed ? previous.c_str() : ""); }
            } env;
            PS2Runtime runtime;
            t.IsTrue(runtime.memory().initialize(), "initialize observer test memory");
            const PS2Runtime::RecompiledFunction original = [](uint8_t *, R5900Context *ctx, PS2Runtime *) {
                SET_GPR_U32(ctx, 2, getRegU32(ctx, 2) + 1); ctx->pc = getRegU32(ctx, 31);
            };
            runtime.registerFunction(0x1b6c70, original);
            // Matching installs the existing retail picture override too.
            for (uint32_t at : {0x1a83a0u,0x1a8110u,0x120e60u,0x12a9f0u,
                    0x1a7f90u,0x1a7eb0u,0x1a7f60u,0x1a8150u,0x121230u})
                runtime.registerFunction(at, original);
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x5720d8d8, true);
            t.IsTrue(runtime.lookupFunction(0x1b6c70) == original, "No observer installed by default");
            Environment::set("1");
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x2aac3a88, true);
            t.IsTrue(runtime.lookupFunction(0x1b6c70) == original, "Reject other executable identity");
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x5720d8d8, true);
            const auto observer = runtime.lookupFunction(0x1b6c70);
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x5720d8d8, true);
            t.IsTrue(observer != original && runtime.lookupFunction(0x1b6c70) == observer, "Repeated installation cannot wrap itself");
            auto *ram = runtime.memory().getRDRAM();
            ram[0x1f21e4] = 4;
            uint32_t queue = 0x200000;
            std::memcpy(ram + 0x1f4a90, &queue, 4);
            const std::vector<uint8_t> before(ram, ram + PS2_RAM_SIZE);
            R5900Context ctx{}; SET_GPR_U32(&ctx, 4, 0xabcdef); SET_GPR_U32(&ctx, 31, 0x100000);
            for (uint32_t pc : {0x1b6c70u, 0x1b713cu})
            {
                ctx.pc = pc; observer(ram, &ctx, &runtime);
                t.Equals(ctx.pc, 0x100000u, "Original continuation preserved");
                t.Equals(getRegU32(&ctx, 4), 0xabcdefu, "Original argument preserved");
            }
            t.Equals(getRegU32(&ctx, 2), 2u, "Original called exactly once at entry and resume");
            t.IsTrue(std::memcmp(ram, before.data(), before.size()) == 0, "No guest memory writes");
            queue = PS2_RAM_SIZE - 4; std::memcpy(ram + 0x1f4a90, &queue, 4);
            ctx.pc = 0x1b6c70; observer(ram, &ctx, &runtime);
            t.Equals(getRegU32(&ctx, 2), 3u, "Invalid observation still delegates original rendering");
        });

        tc.Run("Rumble object timing preserves calls and separates incomplete construction", [](TestCase &t)
        {
            struct Environment
            {
                std::string previous;
                bool existed = std::getenv("PS2_RUMBLE_OBJECT_PROFILE") != nullptr;
                Environment() { if (existed) previous = std::getenv("PS2_RUMBLE_OBJECT_PROFILE"); set(""); }
                static void set(const char *value)
                {
#ifdef _WIN32
                    _putenv_s("PS2_RUMBLE_OBJECT_PROFILE", value);
#else
                    if (*value) setenv("PS2_RUMBLE_OBJECT_PROFILE", value, 1); else unsetenv("PS2_RUMBLE_OBJECT_PROFILE");
#endif
                }
                ~Environment() { set(existed ? previous.c_str() : ""); }
            } environment;
            PS2Runtime runtime;
            t.IsTrue(runtime.memory().initialize(), "initialize timing test memory");
            const PS2Runtime::RecompiledFunction original = [](uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime) {
                SET_GPR_U32(ctx, 2, getRegU32(ctx, 2) + 1);
                if (getRegU32(ctx, 6))
                {
                    SET_GPR_U32(ctx, 4, 0x400000); SET_GPR_U32(ctx, 5, 1);
                    ctx->pc = 0x12c290;
                    runtime->lookupFunction(0x12c290)(ram, ctx, runtime);
                    return;
                }
                if (getRegU32(ctx, 5) == 2) throw std::runtime_error("original object exception");
                ctx->pc = getRegU32(ctx, 5) == 1 ? 0x168b64 : getRegU32(ctx, 31);
            };
            for (uint32_t at : {0x168580u,0x1a83a0u,0x1a8110u,0x120e60u,0x12a9f0u,
                    0x1a7f90u,0x1a7eb0u,0x1a7f60u,0x1a8150u,0x121230u})
                runtime.registerFunction(at, original);
            runtime.registerFunction(0x12c290, [](uint8_t *ram, R5900Context *ctx, PS2Runtime *) {
                // Synthetic list emitter; same two-argument tag contract.
                uint32_t address; std::memcpy(&address, ram + 0x32b144, 4);
                const uint64_t tag = (uint64_t(getRegU32(ctx, 4)) << 32) | 0x30000000u | getRegU32(ctx, 5);
                std::memcpy(ram + address, &tag, 8);
                std::memset(ram + address + 8, 0, 24);
                const uint64_t end = 0x70000000; std::memcpy(ram + address + 16, &end, 8);
                address += 32; std::memcpy(ram + 0x32b144, &address, 4);
                ctx->pc = getRegU32(ctx, 31);
            });
            runtime.registerFunction(0x12c470, [](uint8_t *, R5900Context *ctx, PS2Runtime *) {
                ctx->pc = getRegU32(ctx, 31);
            });
            runtime.registerFunction(0x12c340, [](uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime) {
                const auto returnPc = getRegU32(ctx, 31);
                SET_GPR_U32(ctx, 31, 0x12c360); ctx->pc = 0x12c290;
                runtime->lookupFunction(0x12c290)(ram, ctx, runtime);
                SET_GPR_U32(ctx, 31, returnPc); ctx->pc = returnPc;
            });
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x5720d8d8, true);
            t.IsTrue(runtime.lookupFunction(0x168580) == original, "timing is disabled by default");
            Environment::set("1");
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x2aac3a88, true);
            t.IsTrue(runtime.lookupFunction(0x168580) == original, "other game identity is untouched");
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x5720d8d8, true);
            const auto observer = runtime.lookupFunction(0x168580);
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x5720d8d8, true);
            t.IsTrue(observer != original && observer == runtime.lookupFunction(0x168580), "idempotent installation");
            auto *ram = runtime.memory().getRDRAM();
            ram[0x1f21e4] = 4;
            const uint32_t model = 0x210000;
            std::memcpy(ram + 0x200070, &model, 4);
            const std::vector<uint8_t> retained(ram, ram + PS2_RAM_SIZE);
            R5900Context ctx{};
            SET_GPR_U32(&ctx, 4, 0x200000); SET_GPR_U32(&ctx, 31, 0x100000);
            ctx.pc = 0x168580; observer(ram, &ctx, &runtime);
            const auto complete = ps2_game_overrides::developmentObjectTiming(model);
            t.Equals(complete.calls, uint64_t(1), "one model observation");
            t.Equals(complete.completed, uint64_t(1), "return to caller counts as completed");
            t.Equals(ctx.pc, 0x100000u, "original return is preserved");
            SET_GPR_U32(&ctx, 5, 1); ctx.pc = 0x168580; observer(ram, &ctx, &runtime);
            t.Equals(ctx.pc, 0x168b64u, "checkpoint continuation is preserved");
            SET_GPR_U32(&ctx, 5, 0); observer(ram, &ctx, &runtime);
            SET_GPR_U32(&ctx, 5, 2); ctx.pc = 0x168580;
            bool propagated = false;
            try { observer(ram, &ctx, &runtime); }
            catch (const std::runtime_error &error) { propagated = std::string(error.what()) == "original object exception"; }
            t.IsTrue(propagated, "original exception propagates");
            const auto after = ps2_game_overrides::developmentObjectTiming(model);
            t.Equals(after.calls, uint64_t(3), "resume is not another object entry");
            t.Equals(after.completed, uint64_t(1), "partial calls are not complete draws");
            t.Equals(after.interrupted, uint64_t(2), "yield and exception are counted separately from completed time");
            t.Equals(after.completedNanoseconds, complete.completedNanoseconds, "partial time cannot contaminate completed timing");
            t.Equals(after.maximumNanoseconds, complete.maximumNanoseconds, "partial time cannot change complete-call maximum");
            t.Equals(getRegU32(&ctx, 2), 4u, "original called exactly once per invocation");
            t.IsTrue(std::memcmp(ram, retained.data(), retained.size()) == 0, "observer never changes guest memory");
            SET_GPR_U32(&ctx, 5, 0); SET_GPR_U32(&ctx, 4, PS2_RAM_SIZE - 4);
            ctx.pc = 0x168580; observer(ram, &ctx, &runtime);
            t.Equals(getRegU32(&ctx, 2), 5u, "invalid observation still delegates");
            const uint32_t secondObject = 0x200100;
            std::memcpy(ram + secondObject + 0x70, &model, 4);
            SET_GPR_U32(&ctx, 4, secondObject); ctx.pc = 0x168580;
            observer(ram, &ctx, &runtime);
            const auto firstInstance = ps2_game_overrides::developmentObjectTiming(model, 0x200000);
            const auto secondInstance = ps2_game_overrides::developmentObjectTiming(model, secondObject);
            const auto combined = ps2_game_overrides::developmentObjectTiming(model);
            t.Equals(firstInstance.calls, uint64_t(3), "same-model instances retain distinct counters");
            t.Equals(secondInstance.calls, uint64_t(1), "second instance has its own observation");
            t.Equals(combined.calls, firstInstance.calls + secondInstance.calls, "model query aggregates instances");
            t.Equals(combined.completedNanoseconds, firstInstance.completedNanoseconds + secondInstance.completedNanoseconds,
                     "aggregate model time sums instance time");

            runtime.memory().write32(0x200000 - 0x7c3c, 0x220000);
            runtime.memory().write32(0x220008, 0x300000);
            runtime.memory().write32(0x32b144, 0x300000);
            runtime.memory().write32(0x400000, 0x14000010); // Synthetic MSCAL in both objects' shared payload.
            runtime.memory().setVu1MscalCallback([](uint32_t, uint32_t, uint32_t) {});
            SET_GPR_U32(&ctx, 28, 0x200000); SET_GPR_U32(&ctx, 6, 1);
            SET_GPR_U32(&ctx, 4, 0x200000); ctx.pc = 0x168580; observer(ram, &ctx, &runtime);
            SET_GPR_U32(&ctx, 4, secondObject); ctx.pc = 0x168580; observer(ram, &ctx, &runtime);
            t.Equals(ps2_game_overrides::developmentObjectTiming(model).submittedTags, uint64_t(0),
                     "building commands is not DMA submission");
            const auto submit = [&](uint32_t at) {
                runtime.memory().writeIORegister(0x10009030, at);
                runtime.memory().writeIORegister(0x10009000, 0x105);
            };
            const std::vector<uint8_t> emitted(ram, ram + PS2_RAM_SIZE);
            submit(0x300020); submit(0x300000); // Different order, identical payload pointer.
            t.Equals(ps2_game_overrides::developmentObjectTiming(model, 0x200000).submittedTags, uint64_t(1),
                     "first instance matched by actual submitted tag address");
            t.Equals(ps2_game_overrides::developmentObjectTiming(model, secondObject).submittedBytes, uint64_t(16),
                     "shared payload does not conflate object ownership");
            t.Equals(ps2_game_overrides::developmentObjectTiming(model, 0x200000).vuCompleted, uint64_t(1),
                     "deferred command is timed after the object construction scope has ended");
            t.Equals(ps2_game_overrides::developmentObjectTiming(model, secondObject).vuCompleted, uint64_t(1),
                     "same command payload keeps separate launching object identities");
            t.IsTrue(std::memcmp(ram, emitted.data(), emitted.size()) == 0, "submission diagnostics never write guest RAM");
            ram[0x300004] ^= 16; submit(0x300000); ram[0x300004] ^= 16;
            t.Equals(ps2_game_overrides::developmentObjectTiming(model).submittedTags, uint64_t(2),
                     "rewritten tag cannot reuse stale attribution");
            // An unowned emission replacing the same address must invalidate it.
            runtime.memory().write32(0x32b144, 0x300000);
            SET_GPR_U32(&ctx, 4, 0x400000); SET_GPR_U32(&ctx, 5, 1); ctx.pc = 0x12c290;
            runtime.lookupFunction(0x12c290)(ram, &ctx, &runtime); submit(0x300000);
            t.Equals(ps2_game_overrides::developmentObjectTiming(model).submittedTags, uint64_t(2),
                     "object scope does not leak into unrelated emission");
            SET_GPR_U32(&ctx, 4, 0x300000); ctx.pc = 0x12c470;
            runtime.lookupFunction(0x12c470)(ram, &ctx, &runtime); submit(0x300020);
            t.Equals(ps2_game_overrides::developmentObjectTiming(model).submittedTags, uint64_t(2),
                     "cleared buffer invalidates all its tag ownership");
            t.Equals(ps2_game_overrides::developmentObjectTiming(model).vuCompleted, uint64_t(2),
                     "unowned execution cannot inherit last object's timing");
            runtime.memory().write32(0x1a0000, 0x0c000000u | (0x12c290u >> 2));
            runtime.memory().write32(0x1b0000, 0x0c000000u | (0x12c340u >> 2));
            runtime.memory().write32(0x32b144, 0x300040);
            SET_GPR_U32(&ctx, 31, 0x1a0008); SET_GPR_U32(&ctx, 4, 0x400000); SET_GPR_U32(&ctx, 5, 1);
            ctx.pc = 0x12c290; runtime.lookupFunction(0x12c290)(ram, &ctx, &runtime); submit(0x300040);
            const auto producer = ps2_game_overrides::developmentProducerTiming(0x1a0000);
            t.Equals(producer.completed, uint64_t(1), "unowned object work linked to its validated producer call site");
            t.Equals(producer.submittedBytes, uint64_t(16), "producer payload counted separately");
            t.Equals(producer.exampleSource, 0x400000u, "source address is a diagnostic example, not an object ID");
            SET_GPR_U32(&ctx, 31, 0x1b0008); ctx.pc = 0x12c340;
            runtime.lookupFunction(0x12c340)(ram, &ctx, &runtime); submit(0x300060);
            t.Equals(ps2_game_overrides::developmentProducerTiming(0x1b0000).completed, uint64_t(1),
                     "copy helper preserves the caller that requested this data");
            t.Equals(ps2_game_overrides::developmentProducerTiming(0x12c358).completed, uint64_t(0),
                     "copy helper's generic call does not replace its known upstream producer");
            SET_GPR_U32(&ctx, 31, 0x1a0008); ctx.pc = 0x12c290;
            runtime.lookupFunction(0x12c290)(ram, &ctx, &runtime); submit(0x300080);
            t.Equals(ps2_game_overrides::developmentProducerTiming(0x1a0000).completed, uint64_t(2),
                     "producer scope restored after helper returns");
            t.Equals(ps2_game_overrides::developmentObjectTiming(model).vuCompleted, uint64_t(2),
                     "producer times never create fictitious object observations");
            // Two scenery meshes share a payload but retain distinct node IDs.
            // Change the first node after construction, before DMA consumption.
            runtime.memory().write32(0x161ab4, 0x0c000000u | (0x12c290u >> 2));
            for (uint32_t node : {0x250000u, 0x250040u})
            {
                runtime.memory().write32(node + 0x10, 0x260000);
                runtime.memory().write32(node + 0x28, 0x400000);
            }
            runtime.memory().write32(0x260004, 4);
            SET_GPR_U32(&ctx, 31, 0x161abc); SET_GPR_U32(&ctx, 19, 0x250000); ctx.pc = 0x12c290;
            runtime.lookupFunction(0x12c290)(ram, &ctx, &runtime);
            SET_GPR_U32(&ctx, 19, 0x250040); ctx.pc = 0x12c290;
            runtime.lookupFunction(0x12c290)(ram, &ctx, &runtime);
            runtime.memory().write32(0x250010, 0x260100);
            runtime.memory().write32(0x260104, 4);
            submit(0x3000c0); submit(0x3000a0);
            t.Equals(ps2_game_overrides::developmentProducerTiming(0x161ab4, 0x250000).completed, uint64_t(1),
                     "queued mesh retains its original node despite changed metadata");
            t.Equals(ps2_game_overrides::developmentProducerTiming(0x161ab4, 0x250040).completed, uint64_t(1),
                     "same payload at another mesh is timed separately");
            t.Equals(ps2_game_overrides::developmentProducerTiming(0x161ab4).completed, uint64_t(2),
                     "call-site aggregate includes both mesh nodes");
            runtime.memory().write32(0x250068, 0x400010); // Does not match the submitted payload.
            ctx.pc = 0x12c290; runtime.lookupFunction(0x12c290)(ram, &ctx, &runtime); submit(0x3000e0);
            t.Equals(ps2_game_overrides::developmentProducerTiming(0x161ab4, 0x250040).completed, uint64_t(1),
                     "unverified node cannot inherit a mesh's timing");
            t.Equals(ps2_game_overrides::developmentProducerTiming(0x161ab4).completed, uint64_t(3),
                     "unverified mesh still retains its known submitting function");
            runtime.memory().write32(0x16f944, 0x0c000000u | (0x12c290u >> 2));
            SET_GPR_U32(&ctx, 31, 0x16f94c); SET_GPR_U32(&ctx, 21, 0x250000);
            SET_GPR_U32(&ctx, 19, 0); ctx.pc = 0x12c290;
            runtime.lookupFunction(0x12c290)(ram, &ctx, &runtime); submit(0x300100);
            t.Equals(ps2_game_overrides::developmentProducerTiming(0x16f944, 0x250000).completed, uint64_t(1),
                     "track uses its verified s5 node, independently of scenery s3");
            runtime.memory().write32(0x260104, 8); // Metadata length disagrees with the submitted qwc.
            ctx.pc = 0x12c290; runtime.lookupFunction(0x12c290)(ram, &ctx, &runtime); submit(0x300120);
            t.Equals(ps2_game_overrides::developmentProducerTiming(0x16f944, 0x250000).completed, uint64_t(1),
                     "metadata extent disagreement cannot inherit mesh identity");
            t.Equals(ps2_game_overrides::developmentProducerTiming(0x16f944).completed, uint64_t(2),
                     "length disagreement keeps only the known producer");
            SET_GPR_U32(&ctx, 4, 0x300000); ctx.pc = 0x12c470;
            runtime.lookupFunction(0x12c470)(ram, &ctx, &runtime); submit(0x300060);
            t.Equals(ps2_game_overrides::developmentProducerTiming(0x1b0000).completed, uint64_t(1),
                     "buffer reuse also invalidates producer attribution");
            runtime.memory().write32(0x32b144, 0x300020); SET_GPR_U32(&ctx, 31, 0x100000);
            SET_GPR_U32(&ctx, 4, secondObject); ctx.pc = 0x168580; observer(ram, &ctx, &runtime);
            const auto beforeFailure = ps2_game_overrides::developmentObjectTiming(model, secondObject);
            runtime.memory().setVu1MscalCallback([](uint32_t, uint32_t, uint32_t) {
                throw std::runtime_error("synthetic VU failure");
            });
            bool vuException = false;
            try { submit(0x300020); }
            catch (const std::runtime_error &error) { vuException = std::string(error.what()) == "synthetic VU failure"; }
            t.IsTrue(vuException, "original VU exception is preserved");
            const auto afterFailure = ps2_game_overrides::developmentObjectTiming(model, secondObject);
            t.Equals(afterFailure.vuInterrupted, beforeFailure.vuInterrupted + 1, "failed VU execution is separate");
            t.Equals(afterFailure.vuNanoseconds, beforeFailure.vuNanoseconds, "failed command cannot contaminate completed cost");
        });

        tc.Run("Rumble dev glitch visuals are opt in and affect only the presentation copy", [](TestCase &t)
        {
            const uint32_t width = 72, height = 48;
            std::vector<uint8_t> original(width * height * 4u);
            for (size_t i = 0; i < original.size(); ++i) original[i] = static_cast<uint8_t>(i * 37u);
            auto frame = original;
            t.IsTrue(!ps2_game_overrides::applyDevelopmentGlitchFrame(frame, width, height, 0, false), "disabled by default");
            t.IsTrue(frame == original, "disabled output is bit-identical");
            t.IsTrue(ps2_game_overrides::applyDevelopmentGlitchFrame(frame, width, height, 0, true), "effect accepts complete RGBA frame");
            t.IsTrue(frame != original && frame.size() == original.size(), "only colors change, dimensions retained");
            bool alphaPreserved = true;
            for (size_t i = 3; i < frame.size(); i += 4) alphaPreserved &= frame[i] == original[i];
            t.IsTrue(alphaPreserved, "alpha unchanged");
            auto repeat = original;
            ps2_game_overrides::applyDevelopmentGlitchFrame(repeat, width, height, 0, true);
            t.IsTrue(repeat == frame, "repeatable without RNG or guest state");
            auto next = original;
            ps2_game_overrides::applyDevelopmentGlitchFrame(next, width, height, 120, true);
            t.IsTrue(next != frame, "bounded visual phase advances");
            auto malformed = original; malformed.pop_back(); const auto retained = malformed;
            t.IsTrue(!ps2_game_overrides::applyDevelopmentGlitchFrame(malformed, width, height, 0, true), "reject incomplete pixels");
            t.IsTrue(malformed == retained, "invalid frame unchanged");
            t.IsTrue(!ps2_game_overrides::applyDevelopmentGlitchFrame(frame, 0xffffffffu, 0xffffffffu, 0, true), "dimensions cannot overflow buffer checks");
            t.IsTrue(!ps2_game_overrides::applyDevelopmentGlitchFrame(frame, 0, height, 0, true), "reject zero width");
        });

        tc.Run("Rumble dev upgrades select Elite only for the human after grid preparation", [](TestCase &t)
        {
            struct Environment
            {
                std::string previous;
                bool existed = std::getenv("PS2_RUMBLE_DEV_UPGRADES") != nullptr;
                Environment() { if (existed) previous = std::getenv("PS2_RUMBLE_DEV_UPGRADES"); set(""); }
                static void set(const char *value)
                {
#ifdef _WIN32
                    _putenv_s("PS2_RUMBLE_DEV_UPGRADES", value);
#else
                    if (*value) setenv("PS2_RUMBLE_DEV_UPGRADES", value, 1); else unsetenv("PS2_RUMBLE_DEV_UPGRADES");
#endif
                }
                ~Environment() { set(existed ? previous.c_str() : ""); }
            } environment;
            PS2Runtime runtime;
            t.IsTrue(runtime.memory().initialize(), "initialize memory");
            auto *ram = runtime.memory().getRDRAM();
            for (uint32_t at : {0x1877d0u,0x2000u,0x1a83a0u,0x1a8110u,0x120e60u,0x12a9f0u,
                    0x1a7f90u,0x1a7eb0u,0x1a7f60u,0x1a8150u,0x121230u})
                runtime.registerFunction(at, devAiGuestDouble);
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x5720d8d8, true);
            t.IsTrue(runtime.lookupFunction(0x1877d0) == devAiGuestDouble, "off by default");
            Environment::set("player-elite");
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x2aac3a88, true);
            t.IsTrue(runtime.lookupFunction(0x1877d0) == devAiGuestDouble, "reject prototype identity");
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x5720d8d8, true);
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x5720d8d8, true);
            const uint32_t config = 0xc000;
            std::memcpy(ram + 0x1f21c0, &config, 4);
            ram[0x22871a] = 1;
            ram[0x1f2170] = 8;
            for (unsigned i = 0; i < 8; ++i)
            {
                auto *entry = ram + 0x1f2170 + i * 8;
                entry[1] = i == 6 ? 0 : 255; entry[2] = static_cast<uint8_t>(i);
                entry[3] = 1; entry[4] = static_cast<uint8_t>(i); entry[5] = 1; entry[6] = 1;
                ram[0x1eac86 + i * 28] = static_cast<uint8_t>(i + 2);
            }
            const std::vector<uint8_t> before(ram, ram + PS2_RAM_SIZE);
            const auto run = [&](unsigned demo)
            {
                R5900Context ctx{}; ctx.pc = 0x1877d0;
                SET_GPR_U32(&ctx, 4, demo); SET_GPR_U32(&ctx, 29, 0x100000); SET_GPR_U32(&ctx, 31, 0x2000);
                runtime.eeScheduler().reset(ram, ctx); runtime.eeScheduler().run();
            };
            gDevAiCalls.clear(); run(0);
            t.IsTrue(gDevAiCalls == std::vector<uint32_t>{0x1877d0}, "original grid preparation runs exactly once");
            auto expected = before;
            for (unsigned i = 0; i < 8; ++i)
            {
                expected[0x1f2173 + i * 8] = i == 6 ? 2 : 0;
                expected[0x1f2176 + i * 8] = static_cast<uint8_t>((i + 2) * 3 + (i == 6 ? 2 : 0));
            }
            // Scheduler owns its scratch stack; compare persistent game state.
            t.IsTrue(std::memcmp(ram + 0x1f0000, expected.data() + 0x1f0000, 0x40000) == 0,
                "only levels and matching model IDs change; preserve drivers, AI difficulties and save/unlock data");
            std::memcpy(ram, before.data(), before.size()); run(1);
            t.IsTrue(std::memcmp(ram + 0x1f0000, before.data() + 0x1f0000, 0x40000) == 0,
                "attract demo retains original behavior");
            // Invalid late entry must not cause a partial upgrade of earlier entries.
            ram[0x1f2172 + 7 * 8] = 36;
            bool rejected = false;
            try { run(0); } catch (const std::exception &) { rejected = true; }
            t.IsTrue(rejected || runtime.isStopRequested(), "invalid grid rejects the operation");
            t.Equals(ram[0x1f2173 + 6 * 8], uint8_t(1), "failure cannot partially upgrade the player");
        });

        tc.Run("Rumble dev AI is opt in and preserves player ownership around original NPC decisions", [](TestCase &t)
        {
            struct Environment
            {
                std::string previous;
                bool existed;
                Environment() : existed(std::getenv("PS2_RUMBLE_DEV_AI") != nullptr)
                { if (existed) previous = std::getenv("PS2_RUMBLE_DEV_AI"); set(""); }
                static void set(const char *value)
                {
#ifdef _WIN32
                    _putenv_s("PS2_RUMBLE_DEV_AI", value);
#else
                    if (*value) setenv("PS2_RUMBLE_DEV_AI", value, 1); else unsetenv("PS2_RUMBLE_DEV_AI");
#endif
                }
                ~Environment() { set(existed ? previous.c_str() : ""); }
            } environment;
            PS2Runtime runtime;
            t.IsTrue(runtime.memory().initialize(), "initialize memory");
            auto *ram = runtime.memory().getRDRAM();
            const auto read = [&](uint32_t at) { uint32_t v; std::memcpy(&v, ram + at, 4); return v; };
            const auto write = [&](uint32_t at, uint32_t v) { std::memcpy(ram + at, &v, 4); };
            for (uint32_t at : {0x17a680u,0x173f60u,0x175790u,0x120e60u,0x179e50u,0x17f790u,
                    0x178140u,0x178c90u,0x1760b0u,0x2000u,0x1a83a0u,0x1a8110u,0x12a9f0u,
                    0x1a7f90u,0x1a7eb0u,0x1a7f60u,0x1a8150u,0x121230u})
                runtime.registerFunction(at, devAiGuestDouble);
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x5720d8d8, true);
            t.IsTrue(runtime.lookupFunction(0x173f60) == devAiGuestDouble, "normal launch retains original input");
            Environment::set("no-mercy");
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x2aac3a88, true);
            t.IsTrue(runtime.lookupFunction(0x173f60) == devAiGuestDouble, "prototype identity cannot activate retail hooks");
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x5720d8d8, true);
            ram[0x50c6] = 1; ram[0x5137] = 7; ram[0x5134] = ram[0x5135] = 255;
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x5720d8d8, true); // Must be idempotent.
            write(0x50ec, 0xa000); write(0xa04c, 0x3f000000);
            write(0x1f21c0, 0xc000); write(0x1f21d0, 1); ram[0x1f21e4] = 4;
            write(0x1f2868, 0x7000); write(0x515c, 0x1234); write(0x1f22b8, 8000);
            write(0x22873c, 0x3e99999a); ram[0x1f2175 + 7 * 8] = 1;
            const auto run = [&](uint32_t pc)
            {
                R5900Context ctx{}; ctx.pc = pc;
                SET_GPR_U32(&ctx, 4, 0x5000); SET_GPR_U32(&ctx, 5, 0xa034);
                SET_GPR_U32(&ctx, 6, 20); SET_GPR_U32(&ctx, 29, 0x100000); SET_GPR_U32(&ctx, 31, 0x2000);
                runtime.eeScheduler().reset(ram, ctx); runtime.eeScheduler().run();
            };
            gDevAiCalls.clear(); gDevAllocation = 0; gDevHardProfile = false;
            run(0x17a680);
            t.Equals(gDevAllocation, 0xe0u, "one original allocation owns player and AI state");
            run(0x173f60);
            t.IsTrue(gDevHardProfile, "original AI init sees No Mercy only for this player");
            t.Equals(read(0x5158), 0x8000u, "player input pointer restored");
            t.Equals(read(0x1f2868), 0x7000u, "opponent list restored");
            t.Equals(read(0x515c), 0x1234u, "actor link restored");
            t.Equals(read(0x22873c), 0x3e99999au, "other drivers retain original difficulty scale");
            t.IsTrue(ram[0x50c6] == 1 && ram[0x1f2175 + 7 * 8] == 1, "player identity/entry restored");
            t.IsTrue(ram[0xa034] == 9 && read(0xa038) == 0x3f000000 && read(0xa040) == 0x3f800000,
                     "original NPC steering/throttle reach ordinary physics");
            const std::vector<uint32_t> expected{0x17a680,0x120e60,0x173f60,0x179e50,0x17f790,0x178140,0x178c90,0x1760b0};
            t.IsTrue(gDevAiCalls == expected, "AI init skips duplicate basic/physics setup and allocation");
            gDevAiCalls.clear(); run(0x173f60);
            t.IsTrue(gDevAiCalls == std::vector<uint32_t>{0x173f60,0x17f790,0x178140,0x178c90,0x1760b0}, "reuse AI state each frame");
            write(0x510c, 4400); gDevAiCalls.clear(); run(0x173f60);
            t.IsTrue(gDevAiCalls == std::vector<uint32_t>{0x173f60}, "finished player returns to original input behavior");
        });

        tc.Run("Rumble retail picture uses guarded native decode and guest allocation upload lifetime", [](TestCase &t)
        {
#if PS2X_HAS_FFMPEG
            PS2Runtime runtime;
            t.IsTrue(runtime.memory().initialize(), "initialize guest memory");
            auto *ram = runtime.memory().getRDRAM();
            for (uint32_t entry : {0x1a83a0u, 0x1a8110u, 0x120e60u, 0x12a9f0u, 0x1a7f90u,
                                  0x1a7eb0u, 0x1a7f60u, 0x1a8150u, 0x121230u, 0x2000u})
                runtime.registerFunction(entry, pictureGuestDouble);
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x2aac3a88, true);
            t.IsTrue(runtime.lookupFunction(0x1a83a0) == pictureGuestDouble, "February must not receive retail addresses");
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x5720d8d8, false);
            t.IsTrue(runtime.lookupFunction(0x1a83a0) == pictureGuestDouble, "unknown identity must not match");
            ps2_game_overrides::applyMatching(runtime, "SLUS_201.74", 0x100008, 0x5720d8d8, true);
            std::memcpy(ram + 0x1000, kPictureFixture.data(), kPictureFixture.size());
            const uint32_t manager = 0x6000;
            std::memcpy(ram + 0x1ece10, &manager, 4);
            std::memset(ram + 0x3000, 0xcc, 0x30);
            gPictureCalls.clear(); gUploadedPicture.clear(); gPictureReturned = 0; gPictureSavedS0 = 0;
            R5900Context context{};
            context.pc = 0x1a83a0;
            SET_GPR_U32(&context, 4, 0x1000);
            SET_GPR_U32(&context, 5, kPictureFixture.size());
            SET_GPR_U32(&context, 16, 0x12345678);
            SET_GPR_U32(&context, 29, 0x100000);
            SET_GPR_U32(&context, 31, 0x2000);
            runtime.eeScheduler().reset(ram, context);
            runtime.eeScheduler().run();
            const uint32_t order[] = {0x1a8110,0x120e60,0x120e60,0x12a9f0,0x1a7f90,0x1a7eb0,0x1a7f60,0x1a8150,0x121230};
            bool ordered = gPictureCalls.size() == std::size(order);
            for (size_t i = 0; ordered && i < std::size(order); ++i) ordered &= gPictureCalls[i][0] == order[i];
            t.IsTrue(ordered, "original guest allocation, upload, wait and cleanup order");
            if (ordered)
            {
                t.IsTrue(gPictureCalls[1][1] == 0x24 && gPictureCalls[1][2] == 2 && gPictureCalls[1][3] == 16, "descriptor allocator ABI");
                t.IsTrue(gPictureCalls[2][1] == 4096 && gPictureCalls[2][2] == 1 && gPictureCalls[2][3] == 64, "pixel allocator ABI");
                t.IsTrue(gPictureCalls[3][1] == 0x1f0260 && gPictureCalls[3][2] == 16, "GS allocation units");
                t.IsTrue(gPictureCalls[4] == std::array<uint32_t,7>{0x1a7f90,0x6004,0x4000,0x240,32,32,1}, "six-argument upload ABI and row order");
                t.Equals(gPictureCalls[8][1], 0x4000u, "free the pixel allocation after upload wait");
            }
            ps2_ipu::Picture reference; std::string error;
            t.IsTrue(ps2_ipu::decodePicture(kPictureFixture, reference, error), error);
            t.IsTrue(gUploadedPicture == reference.macroblocks, "owns input before guest helpers overwrite source; copies correct pixels before free");
            uint32_t descriptor[9]{};
            std::memcpy(descriptor, ram + 0x3000, sizeof(descriptor));
            t.IsTrue(descriptor[0] == 0x240 && descriptor[1] == 0 && descriptor[2] == 32 && descriptor[3] == 32 &&
                descriptor[4] == 1 && descriptor[5] == 5 && descriptor[6] == 5 && descriptor[7] == 0x3f800000 && descriptor[8] == 0x3f800000,
                "retail picture structure and normalized UV values");
            t.Equals(ram[0x3024], uint8_t(0xcc), "descriptor bounds");
            t.Equals(gPictureReturned, 0x3000u, "caller receives descriptor");
            t.Equals(gPictureSavedS0, 0x12345678u, "callee-saved register survives all continuations");
#endif
        });

        tc.Run("differential decoder/codegen gpr-write contract for MULT and DIV families", [](TestCase &t)
        {
            R5900Decoder decoder;
            CodeGenerator generator({}, {});

            const struct
            {
                const char *name;
                uint32_t raw;
            } cases[] = {
                {"MULT rd!=0", (OPCODE_SPECIAL << 26) | (4u << 21) | (5u << 16) | (3u << 11) | SPECIAL_MULT},
                {"MULT rd==0", (OPCODE_SPECIAL << 26) | (4u << 21) | (5u << 16) | (0u << 11) | SPECIAL_MULT},
                {"DIV rd!=0", (OPCODE_SPECIAL << 26) | (6u << 21) | (7u << 16) | (9u << 11) | SPECIAL_DIV},
                {"MMI MULT1 rd!=0", (OPCODE_MMI << 26) | (8u << 21) | (9u << 16) | (10u << 11) | MMI_MULT1},
                {"MMI DIV1 rd!=0", (OPCODE_MMI << 26) | (8u << 21) | (9u << 16) | (10u << 11) | MMI_DIV1},
            };

            for (size_t i = 0; i < std::size(cases); ++i)
            {
                const Instruction inst = decoder.decodeInstruction(0x1000u + static_cast<uint32_t>(i * 4u), cases[i].raw);
                const std::string generated = generator.translateInstruction(inst);
                const bool emittedRdWrite = hasSignedRdWrite(generated, inst.rd);

                t.Equals(emittedRdWrite, inst.modificationInfo.modifiesGPR,
                         std::string("decoder/codegen mismatch for ") + cases[i].name);
                t.IsTrue(inst.modificationInfo.modifiesControl,
                         std::string("HI/LO control side-effect missing for ") + cases[i].name);
            }
        });

        tc.Run("lookupFunction rejects internal resume PCs without exact registration", [](TestCase &t)
        {
            PS2Runtime runtime;
            runtime.setMissingFunctionPolicy(PS2Runtime::MissingFunctionPolicy::Stop);
            runtime.registerFunction(0x1000u, &testResumeOwnerFallbackHandler);
            runtime.registerFunction(0x1100u, &testResumeNextFunctionHandler);

            R5900Context ctx{};
            ctx.pc = 0x1010u;
            auto fn = runtime.lookupFunction(ctx.pc);
            fn(nullptr, &ctx, &runtime);

            t.Equals(::getRegU32(&ctx, 2), 0u,
                     "unregistered resume PC should not alias to the nearest owner");
            t.IsTrue(runtime.isStopRequested(),
                     "missing exact dispatch target should request runtime stop");
        });

        tc.Run("lookupFunction rejects final-function PCs inside code regions without exact registration", [](TestCase &t)
        {
            PS2Runtime runtime;
            runtime.setMissingFunctionPolicy(PS2Runtime::MissingFunctionPolicy::Stop);
            runtime.memory().registerCodeRegion(0x2000u, 0x2100u);
            runtime.registerFunction(0x2000u, &testResumeOwnerFallbackHandler);

            R5900Context ctx{};
            ctx.pc = 0x2010u;
            auto fn = runtime.lookupFunction(ctx.pc);
            fn(nullptr, &ctx, &runtime);

            t.Equals(::getRegU32(&ctx, 2), 0u,
                     "code-region membership alone should not alias to the previous function");
            t.IsTrue(runtime.isStopRequested(),
                     "missing exact final-function target should request runtime stop");
        });

        tc.Run("dispatchGuestBranch call normalizes unchanged callee PC to fallthrough", [](TestCase &t)
        {
            PS2Runtime runtime;
            runtime.registerFunction(0x3000u, &testGuestBranchImplicitReturnHandler);

            R5900Context ctx{};
            ctx.pc = 0x2000u;

            const bool returnedToFallthrough = runtime.dispatchGuestBranch(
                nullptr,
                &ctx,
                0x3000u,
                0x2000u,
                0x2008u,
                PS2Runtime::GuestBranchKind::IndirectCall,
                "test-jalr");

            t.IsTrue(returnedToFallthrough,
                     "call-like dispatch should report true when it resumes at fallthrough");
            t.Equals(ctx.pc, 0x2008u,
                     "unchanged callee PC should be converted to call fallthrough");
            t.Equals(::getRegU32(&ctx, 2), 0x00FACE42u,
                     "callee should still execute normally");
        });

        tc.Run("dispatchGuestBranch jump returns to central dispatcher without nesting", [](TestCase &t)
        {
            PS2Runtime runtime;
            runtime.registerFunction(0x3400u, &testGuestJumpTargetHandler);
            gGuestJumpTargetCount.store(0u, std::memory_order_relaxed);

            R5900Context ctx{};
            ctx.pc = 0x2000u;

            const bool continuedInCaller = runtime.dispatchGuestBranch(
                nullptr,
                &ctx,
                0x3400u,
                0x2000u,
                0u,
                PS2Runtime::GuestBranchKind::IndirectJump,
                "test-jr");

            t.IsFalse(continuedInCaller,
                      "jump should stop the current generated wrapper");
            t.Equals(gGuestJumpTargetCount.load(std::memory_order_relaxed), 0u,
                     "jump target must not execute on a nested host stack frame");
            t.Equals(ctx.pc, 0x3400u,
                     "central dispatcher should receive the exact jump target");
        });

        tc.Run("dispatchGuestBranch call returns false when callee transfers elsewhere", [](TestCase &t)
        {
            PS2Runtime runtime;
            runtime.registerFunction(0x3100u, &testGuestBranchTransferHandler);

            R5900Context ctx{};
            ctx.pc = 0x2000u;

            const bool returnedToFallthrough = runtime.dispatchGuestBranch(
                nullptr,
                &ctx,
                0x3100u,
                0x2000u,
                0x2008u,
                PS2Runtime::GuestBranchKind::IndirectCall,
                "test-jalr-transfer");

            t.IsFalse(returnedToFallthrough,
                      "call-like dispatch should stop caller flow when callee transfers elsewhere");
            t.Equals(ctx.pc, 0x33330000u,
                     "callee transfer PC should be preserved");
        });

        tc.Run("dispatchGuestBranch rejects missing exact targets", [](TestCase &t)
        {
            PS2Runtime runtime;
            runtime.setMissingFunctionPolicy(PS2Runtime::MissingFunctionPolicy::Stop);
            runtime.registerFunction(0x3200u, &testGuestBranchImplicitReturnHandler);

            R5900Context ctx{};
            ctx.pc = 0x2000u;

            const bool returnedToFallthrough = runtime.dispatchGuestBranch(
                nullptr,
                &ctx,
                0x3210u,
                0x2000u,
                0x2008u,
                PS2Runtime::GuestBranchKind::IndirectCall,
                "test-missing");

            t.IsFalse(returnedToFallthrough,
                      "missing target should not resume caller flow");
            t.IsTrue(runtime.isStopRequested(),
                     "missing exact target should request runtime stop");
            t.Equals(ctx.pc, 0x3210u,
                     "missing target should remain visible in ctx->pc for diagnostics");
        });

        tc.Run("MPEG init and callback stubs return success instead of TODO errors", [](TestCase &t)
        {
            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0u);
            ps2_stubs::resetMpegStubState();

            R5900Context initCtx{};
            ps2_stubs::sceMpegInit(rdram.data(), &initCtx, nullptr);
            t.Equals(getRegS32(initCtx, 2), 0,
                     "sceMpegInit should succeed so games can continue through movie setup");

            R5900Context addCtx0{};
            setRegU32(addCtx0, 4, 0x00123000u);
            setRegU32(addCtx0, 5, 1u);
            setRegU32(addCtx0, 6, 0x00124000u);
            setRegU32(addCtx0, 7, 0u);
            ps2_stubs::sceMpegAddCallback(rdram.data(), &addCtx0, nullptr);
            t.Equals(getRegS32(addCtx0, 2), 1,
                     "first sceMpegAddCallback should hand back a non-error callback handle");

            R5900Context addCtx1{};
            setRegU32(addCtx1, 4, 0x00123000u);
            setRegU32(addCtx1, 5, 2u);
            setRegU32(addCtx1, 6, 0x00124010u);
            setRegU32(addCtx1, 7, 0u);
            ps2_stubs::sceMpegAddCallback(rdram.data(), &addCtx1, nullptr);
            t.Equals(getRegS32(addCtx1, 2), 2,
                     "subsequent sceMpegAddCallback calls should keep succeeding");

            R5900Context reinitCtx{};
            ps2_stubs::sceMpegInit(rdram.data(), &reinitCtx, nullptr);

            R5900Context addAfterReinit{};
            setRegU32(addAfterReinit, 4, 0x00123000u);
            setRegU32(addAfterReinit, 5, 3u);
            setRegU32(addAfterReinit, 6, 0x00124020u);
            setRegU32(addAfterReinit, 7, 0u);
            ps2_stubs::sceMpegAddCallback(rdram.data(), &addAfterReinit, nullptr);
            t.Equals(getRegS32(addAfterReinit, 2), 1,
                     "sceMpegInit should reset MPEG callback bookkeeping between runs");
        });

        tc.Run("sceMpegDemuxPssRing dispatches registered video and audio stream callbacks", [](TestCase &t)
        {
            PS2Runtime runtime;
            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0u);
            ps2_stubs::resetMpegStubState();

            constexpr uint32_t kMpegAddr = 0x00123000u;
            constexpr uint32_t kCallbackEntry = 0x00124000u;
            constexpr uint32_t kVideoUserData = 0x11223344u;
            constexpr uint32_t kAudioUserData = 0x55667788u;
            constexpr uint32_t kVideoPacketAddr = 0x00128000u;
            constexpr uint32_t kAudioPacketAddr = 0x00129000u;

            runtime.registerFunction(kCallbackEntry, &testRecordMpegStreamCallback);
            runtime.registerFunction(kMpegCallbackStopPc, &testStopAfterMpegCallback);
            auto prepareCallbackDispatch = [&]()
            {
                R5900Context idleContext{};
                idleContext.pc = kMpegCallbackStopPc;
                runtime.eeScheduler().reset(rdram.data(), idleContext);
            };

            auto registerGenericCallback = [&](uint32_t callbackType, uint32_t userData)
            {
                R5900Context addCtx{};
                setRegU32(addCtx, 4, kMpegAddr);
                setRegU32(addCtx, 5, callbackType);
                setRegU32(addCtx, 6, kCallbackEntry);
                setRegU32(addCtx, 7, userData);
                ps2_stubs::sceMpegAddCallback(rdram.data(), &addCtx, &runtime);
            };

            auto registerStreamCallback = [&](uint32_t streamType, uint32_t userData)
            {
                R5900Context addCtx{};
                setRegU32(addCtx, 4, kMpegAddr);
                setRegU32(addCtx, 5, streamType);
                setRegU32(addCtx, 6, 0u);
                setRegU32(addCtx, 7, kCallbackEntry);
                setRegU32(addCtx, 8, userData);
                ps2_stubs::sceMpegAddStrCallback(rdram.data(), &addCtx, &runtime);
            };

            auto writePesPacket = [&](uint32_t addr, uint8_t streamId, const std::vector<uint8_t> &payload)
            {
                const uint16_t packetLen = static_cast<uint16_t>(payload.size() + 3u);
                std::vector<uint8_t> packet = {
                    0x00u, 0x00u, 0x01u, streamId,
                    static_cast<uint8_t>(packetLen >> 8u),
                    static_cast<uint8_t>(packetLen & 0xFFu),
                    0x80u, 0x00u, 0x00u};
                packet.insert(packet.end(), payload.begin(), payload.end());
                std::memcpy(rdram.data() + addr, packet.data(), packet.size());
                return static_cast<uint32_t>(packet.size());
            };

            registerGenericCallback(0u, 0xDEAD0000u);
            registerGenericCallback(2u, 0xDEAD0002u);
            registerStreamCallback(0u, kVideoUserData);
            registerStreamCallback(2u, kAudioUserData);

            const std::vector<uint8_t> videoPayload = {
                0x00u, 0x00u, 0x01u, 0xB3u, 0x14u, 0x00u, 0xF0u, 0x13u};
            const uint32_t videoPacketSize = writePesPacket(kVideoPacketAddr, 0xE0u, videoPayload);

            gMpegStreamCallbackCount.store(0u, std::memory_order_release);
            prepareCallbackDispatch();
            R5900Context videoDemuxCtx{};
            setRegU32(videoDemuxCtx, 4, kMpegAddr);
            setRegU32(videoDemuxCtx, 5, kVideoPacketAddr);
            setRegU32(videoDemuxCtx, 6, videoPacketSize);
            setRegU32(videoDemuxCtx, 7, kVideoPacketAddr);
            setRegU32(videoDemuxCtx, 8, videoPacketSize);
            ps2_stubs::sceMpegDemuxPssRing(rdram.data(), &videoDemuxCtx, &runtime);
            runtime.eeScheduler().run();

            t.Equals(getRegS32(videoDemuxCtx, 2), static_cast<int32_t>(videoPacketSize),
                     "sceMpegDemuxPssRing should consume the video PES packet");
            t.Equals(gMpegStreamCallbackCount.load(std::memory_order_acquire), 1u,
                     "registered video stream callback should be invoked");
            t.Equals(gMpegStreamCallbackMpeg.load(std::memory_order_acquire), kMpegAddr,
                     "video callback should receive the MPEG handle");
            t.Equals(gMpegStreamCallbackType.load(std::memory_order_acquire), 0u,
                     "video callback data should report M2V stream type");
            t.Equals(gMpegStreamCallbackDataAddr.load(std::memory_order_acquire), kVideoPacketAddr + 9u,
                     "video callback data should point at PES payload");
            t.Equals(gMpegStreamCallbackLen.load(std::memory_order_acquire),
                     static_cast<uint32_t>(videoPayload.size()),
                     "video callback data should report PES payload length");
            t.Equals(gMpegStreamCallbackUserData.load(std::memory_order_acquire), kVideoUserData,
                     "video callback should receive registered user data");

            const std::vector<uint8_t> audioPayload = {0x80u, 0x01u, 0x02u, 0x03u, 0x04u, 0x05u};
            const uint32_t audioPacketSize = writePesPacket(kAudioPacketAddr, 0xBDu, audioPayload);

            gMpegStreamCallbackCount.store(0u, std::memory_order_release);
            prepareCallbackDispatch();
            R5900Context audioDemuxCtx{};
            setRegU32(audioDemuxCtx, 4, kMpegAddr);
            setRegU32(audioDemuxCtx, 5, kAudioPacketAddr);
            setRegU32(audioDemuxCtx, 6, audioPacketSize);
            setRegU32(audioDemuxCtx, 7, kAudioPacketAddr);
            setRegU32(audioDemuxCtx, 8, audioPacketSize);
            ps2_stubs::sceMpegDemuxPssRing(rdram.data(), &audioDemuxCtx, &runtime);
            runtime.eeScheduler().run();

            t.Equals(getRegS32(audioDemuxCtx, 2), static_cast<int32_t>(audioPacketSize),
                     "sceMpegDemuxPssRing should consume the audio PES packet");
            t.Equals(gMpegStreamCallbackCount.load(std::memory_order_acquire), 1u,
                     "registered audio stream callback should be invoked");
            t.Equals(gMpegStreamCallbackType.load(std::memory_order_acquire), 2u,
                     "audio callback data should report PCM stream type");
            t.Equals(gMpegStreamCallbackDataAddr.load(std::memory_order_acquire), kAudioPacketAddr + 9u,
                     "audio callback data should point at PES payload");
            t.Equals(gMpegStreamCallbackLen.load(std::memory_order_acquire),
                     static_cast<uint32_t>(audioPayload.size()),
                     "audio callback data should report PES payload length");
            t.Equals(gMpegStreamCallbackUserData.load(std::memory_order_acquire), kAudioUserData,
                     "audio callback should receive registered user data");

            ps2_stubs::notifyMpegCdStreamEof();

            gMpegStreamCallbackCount.store(0u, std::memory_order_release);
            R5900Context afterEofDemuxCtx{};
            setRegU32(afterEofDemuxCtx, 4, kMpegAddr);
            setRegU32(afterEofDemuxCtx, 5, kVideoPacketAddr);
            setRegU32(afterEofDemuxCtx, 6, videoPacketSize);
            setRegU32(afterEofDemuxCtx, 7, kVideoPacketAddr);
            setRegU32(afterEofDemuxCtx, 8, videoPacketSize);
            ps2_stubs::sceMpegDemuxPssRing(rdram.data(), &afterEofDemuxCtx, &runtime);

            t.Equals(getRegS32(afterEofDemuxCtx, 2), static_cast<int32_t>(videoPacketSize),
                     "post-EOF demux should continue consuming caller data");
            t.Equals(gMpegStreamCallbackCount.load(std::memory_order_acquire), 0u,
                     "post-EOF demux should not feed callbacks again");

            R5900Context resetCtx{};
            setRegU32(resetCtx, 4, kMpegAddr);
            ps2_stubs::sceMpegReset(rdram.data(), &resetCtx, &runtime);

            gMpegStreamCallbackCount.store(0u, std::memory_order_release);
            R5900Context afterResetDemuxCtx{};
            setRegU32(afterResetDemuxCtx, 4, kMpegAddr);
            setRegU32(afterResetDemuxCtx, 5, kVideoPacketAddr);
            setRegU32(afterResetDemuxCtx, 6, videoPacketSize);
            setRegU32(afterResetDemuxCtx, 7, kVideoPacketAddr);
            setRegU32(afterResetDemuxCtx, 8, videoPacketSize);
            ps2_stubs::sceMpegDemuxPssRing(rdram.data(), &afterResetDemuxCtx, &runtime);

            t.Equals(getRegS32(afterResetDemuxCtx, 2), static_cast<int32_t>(videoPacketSize),
                     "post-EOF reset demux should still drain caller data");
            t.Equals(gMpegStreamCallbackCount.load(std::memory_order_acquire), 0u,
                     "post-EOF reset demux should not restart callbacks on stale data");

            ps2_stubs::notifyMpegCdStreamStart();

            gMpegStreamCallbackCount.store(0u, std::memory_order_release);
            prepareCallbackDispatch();
            R5900Context afterNewStreamDemuxCtx{};
            setRegU32(afterNewStreamDemuxCtx, 4, kMpegAddr);
            setRegU32(afterNewStreamDemuxCtx, 5, kVideoPacketAddr);
            setRegU32(afterNewStreamDemuxCtx, 6, videoPacketSize);
            setRegU32(afterNewStreamDemuxCtx, 7, kVideoPacketAddr);
            setRegU32(afterNewStreamDemuxCtx, 8, videoPacketSize);
            ps2_stubs::sceMpegDemuxPssRing(rdram.data(), &afterNewStreamDemuxCtx, &runtime);
            runtime.eeScheduler().run();

            t.Equals(getRegS32(afterNewStreamDemuxCtx, 2), static_cast<int32_t>(videoPacketSize),
                     "new CD stream demux should reopen an ended MPEG handle");
            t.Equals(gMpegStreamCallbackCount.load(std::memory_order_acquire), 1u,
                     "new CD stream demux should allow callbacks on a reused MPEG handle");

            constexpr uint32_t kMpegWorkAddr = 0x00130000u;
            R5900Context createCtx{};
            setRegU32(createCtx, 4, kMpegAddr);
            setRegU32(createCtx, 5, kMpegWorkAddr);
            setRegU32(createCtx, 6, 0x2000u);
            ps2_stubs::sceMpegCreate(rdram.data(), &createCtx, &runtime);
            t.IsTrue(::getRegU32(&createCtx, 2) != 0u,
                     "sceMpegCreate should reopen the MPEG handle after an ended reset");

            gMpegStreamCallbackCount.store(0u, std::memory_order_release);
            prepareCallbackDispatch();
            R5900Context afterCreateDemuxCtx{};
            setRegU32(afterCreateDemuxCtx, 4, kMpegAddr);
            setRegU32(afterCreateDemuxCtx, 5, kVideoPacketAddr);
            setRegU32(afterCreateDemuxCtx, 6, videoPacketSize);
            setRegU32(afterCreateDemuxCtx, 7, kVideoPacketAddr);
            setRegU32(afterCreateDemuxCtx, 8, videoPacketSize);
            ps2_stubs::sceMpegDemuxPssRing(rdram.data(), &afterCreateDemuxCtx, &runtime);
            runtime.eeScheduler().run();

            t.Equals(gMpegStreamCallbackCount.load(std::memory_order_acquire), 1u,
                     "new MPEG create should allow callbacks for the next stream");

            runtime.requestStop();
        });

        tc.Run("sceMpegGetPicture blocks as a typed scheduler wait and resumes on EOF", [](TestCase &t)
        {
            PS2Runtime runtime;
            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0u);
            ps2_stubs::resetMpegStubState();
            ps2_stubs::notifyMpegCdStreamStart();
            runtime.registerFunction(kMpegWaitMainPc, testMpegWaitMain);
            runtime.registerFunction(kMpegWaitResumePc, testMpegWaitResume);
            runtime.registerFunction(kMpegWaitProducerPc, testMpegWaitProducer);
            gMpegWaitResult.store(-999, std::memory_order_release);
            gMpegWaitStage.store(0u, std::memory_order_release);

            R5900Context mainContext{};
            mainContext.pc = kMpegWaitMainPc;
            EeScheduler &ee = runtime.eeScheduler();
            ee.reset(rdram.data(), mainContext);
            const int producerId = ee.createThread(EeThreadCreateParams{
                0u, kMpegWaitProducerPc, 0u, 0u, 0u, 10, 0u});
            t.IsTrue(producerId > 1, "MPEG producer guest thread should be created");
            t.Equals(ee.startThread(producerId, 0u, mainContext, false), 0,
                     "MPEG producer guest thread should become ready");
            ee.run();

            t.Equals(gMpegWaitResult.load(std::memory_order_acquire), 0,
                     "EOF completion should resume GetPicture with success");
            t.Equals(gMpegWaitStage.load(std::memory_order_acquire), 3u,
                     "MPEG waiter should reach its continuation after the producer posts EOF");
            t.Equals(Ps2FastRead32(rdram.data(), kMpegWaitHandle + 0x00u), 320u,
                     "resumed GetPicture should publish the configured width");
            t.Equals(Ps2FastRead32(rdram.data(), kMpegWaitHandle + 0x04u), 240u,
                     "resumed GetPicture should publish the configured height");
        });

#if PS2X_HAS_FFMPEG
        tc.Run("sceMpegAddBs decodes across IPU lookahead transfer boundaries", [](TestCase &t)
        {
            // Three synthetic red 16x16 MPEG-2 frames, generated with FFmpeg's
            // color source (25 fps, all intra). No game data is used.
            const std::string hex =
                "000001b301001013ffffe018000001b5148a00010000000001b80008004000000100000ffff8000001b58ffff341800000010113f214a52f99bf7080"
                "000001b301001013ffffe018000001b5148a00010000000001b8000800c000000100000ffff8000001b58ffff341800000010113f214a52f99bf7080"
                "000001b301001013ffffe018000001b5148a00010000000001b80008014000000100000ffff8000001b58ffff341800000010113f214a52f99bf7080";
            PS2Runtime runtime;
            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0u);
            ps2_stubs::resetMpegStubState();
            ps2_stubs::notifyMpegCdStreamStart();
            runtime.registerFunction(kMpegWaitMainPc, testMpegWaitMain);
            runtime.registerFunction(kMpegWaitResumePc, testMpegRefillResume);
            runtime.registerFunction(kMpegWaitProducerPc, testMpegWaitProducer);
            R5900Context main{};
            main.pc = kMpegWaitMainPc;
            auto &ee = runtime.eeScheduler();
            ee.reset(rdram.data(), main);
            for (size_t i = 0; i < hex.size() / 2; ++i)
                rdram[kMpegRefillData + i] = static_cast<uint8_t>(std::stoul(hex.substr(i * 2, 2), nullptr, 16));
            for (uint32_t offset = 0; offset < 192u; offset += 32u)
            {
                R5900Context add{};
                setRegU32(add, 4, kMpegWaitHandle);
                setRegU32(add, 5, kMpegRefillData + offset);
                // The original SDK rounds (size + 19) down to a quadword.
                setRegU32(add, 6, 13u);
                ps2_stubs::sceMpegAddBs(rdram.data(), &add, &runtime);
                std::memset(rdram.data() + kMpegRefillData + offset, 0xCC, 32u);
            }
            // Avoid hanging if a broken input path never produces a picture.
            const int producer = ee.createThread(EeThreadCreateParams{
                0u, kMpegWaitProducerPc, 0u, 0u, 0u, 10, 0u});
            ee.startThread(producer, 0u, main, false);
            ee.run();
            t.Equals(Ps2FastRead32(rdram.data(), kMpegWaitHandle), 16u, "complete chunks decode the real picture width");
            t.Equals(Ps2FastRead32(rdram.data(), kMpegWaitHandle + 4), 16u, "complete chunks decode the real picture height");
            t.IsTrue(rdram[kMpegWaitImage] > 200u && rdram[kMpegWaitImage + 1] < 20u &&
                     rdram[kMpegWaitImage + 2] < 20u, "copied bitstream produces a red picture after guest buffers are recycled");
        });
#endif

        tc.Run("sceMpegIsEnd accepts elementary end without CD stream EOF", [](TestCase &t)
        {
            PS2Runtime runtime;
            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0u);
            ps2_stubs::resetMpegStubState();
            runtime.registerFunction(kMpegWaitMainPc, testMpegWaitMain);
            runtime.registerFunction(kMpegWaitResumePc, testMpegRefillResume);
            R5900Context main{}; main.pc = kMpegWaitMainPc;
            runtime.eeScheduler().reset(rdram.data(), main);
            R5900Context ctx{};
            setRegU32(ctx, 4, kMpegWaitHandle);
            setRegU32(ctx, 5, kMpegRefillData);
            setRegU32(ctx, 6, 13); // DMA spans 32 bytes
            std::memset(rdram.data() + kMpegRefillData, 0xCC, 32);
            rdram[kMpegRefillData + 30] = 0;
            rdram[kMpegRefillData + 31] = 0;
            ps2_stubs::sceMpegAddBs(rdram.data(), &ctx, &runtime);
            ps2_stubs::sceMpegIsEnd(rdram.data(), &ctx, nullptr);
            t.Equals(getRegS32(ctx, 2), 0, "partial start code cannot end stream");
            rdram[kMpegRefillData] = 1;
            rdram[kMpegRefillData + 1] = 0xb7;
            rdram[kMpegRefillData + 30] = 0xCC;
            rdram[kMpegRefillData + 31] = 0xCC;
            ps2_stubs::sceMpegAddBs(rdram.data(), &ctx, &runtime);
            ps2_stubs::enqueueMpegDecodedFrameForTesting(kMpegWaitHandle);
            ps2_stubs::sceMpegIsEnd(rdram.data(), &ctx, nullptr);
            t.Equals(getRegS32(ctx, 2), 0, "end marker cannot discard a queued final picture");
            runtime.eeScheduler().run();
            ps2_stubs::sceMpegIsEnd(rdram.data(), &ctx, nullptr);
            t.Equals(getRegS32(ctx, 2), 1, "drained elementary stream ends without a CD notification");
        });

        tc.Run("sceMpegGetPicture invokes no-data callbacks and preserves its continuation", [](TestCase &t)
        {
            for (bool stall : {false, true})
            {
                PS2Runtime runtime;
                std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0u);
                ps2_stubs::resetMpegStubState();
                ps2_stubs::notifyMpegCdStreamStart();
                runtime.registerFunction(kMpegWaitMainPc, testMpegWaitMain);
                runtime.registerFunction(kMpegWaitResumePc, testMpegRefillResume);
                runtime.registerFunction(kMpegWaitProducerPc, testMpegWaitProducer);
                runtime.registerFunction(kMpegRefillPc, testMpegRefill);
                R5900Context add{};
                setRegU32(add, 4, kMpegWaitHandle);
                setRegU32(add, 5, 1u);
                setRegU32(add, 6, kMpegRefillPc);
                setRegU32(add, 7, 0x76543210u);
                ps2_stubs::sceMpegAddCallback(rdram.data(), &add, &runtime);
                gMpegRefillCalls = 0;
                gMpegRefillArgsValid = true;
                gMpegRefillStall = stall;
                gMpegRefillCaller = {};
                R5900Context main{};
                main.pc = kMpegWaitMainPc;
                setRegU32(main, 28, 0x001F1000u);
                setRegU32(main, 29, 0x01FFF000u);
                setRegU32(main, 16, 0x12345678u);
                auto &ee = runtime.eeScheduler();
                ee.reset(rdram.data(), main);
                const int producer = ee.createThread(EeThreadCreateParams{
                    0u, kMpegWaitProducerPc, 0u, 0u, 0u, 10, 0u});
                t.IsTrue(producer > 1, "fallback EOF producer should exist");
                ee.startThread(producer, 0u, main, false);
                ee.run();
                t.Equals(gMpegRefillCalls, stall ? 1u : 2u,
                         "refill must continue on input progress and yield without progress");
                t.IsTrue(gMpegRefillArgsValid, "callback needs handle, type, user data, GP and isolated stack");
                t.Equals(::getRegU32(&gMpegRefillCaller, 4), kMpegWaitHandle, "caller handle survives callback");
                t.Equals(::getRegU32(&gMpegRefillCaller, 5), kMpegWaitImage, "caller image survives callback");
                t.Equals(::getRegU32(&gMpegRefillCaller, 28), 0x001F1000u, "caller GP survives callback");
                t.Equals(::getRegU32(&gMpegRefillCaller, 29), 0x01FFF000u, "caller SP survives callback");
                t.Equals(::getRegU32(&gMpegRefillCaller, 16), 0x12345678u, "caller saved register survives callback");
                t.Equals(Ps2FastRead32(rdram.data(), kMpegWaitHandle), stall ? 320u : 16u,
                         "continuation serves actual decoder output, or completes on EOF");
            }
        });

        tc.Run("sceMpegGetPicture waits for new decoder output instead of duplicating the last frame", [](TestCase &t)
        {
            PS2Runtime runtime;
            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0u);
            ps2_stubs::resetMpegStubState();
            ps2_stubs::notifyMpegCdStreamStart();
            ps2_stubs::enqueueMpegDecodedFrameForTesting(kMpegNoDuplicateHandle);
            runtime.registerFunction(kMpegNoDuplicateMainPc, testMpegNoDuplicateMain);
            runtime.registerFunction(kMpegNoDuplicateResumePc, testMpegNoDuplicateResume);
            runtime.registerFunction(kMpegNoDuplicateProducerPc, testMpegNoDuplicateProducer);
            gMpegNoDuplicateStage.store(0u, std::memory_order_release);
            gMpegNoDuplicateProducerStage.store(0u, std::memory_order_release);

            R5900Context mainContext{};
            mainContext.pc = kMpegNoDuplicateMainPc;
            EeScheduler &ee = runtime.eeScheduler();
            ee.reset(rdram.data(), mainContext);
            const int producerId = ee.createThread(EeThreadCreateParams{
                0u, kMpegNoDuplicateProducerPc, 0u, 0u, 0u, 10, 0u});
            t.IsTrue(producerId > 1, "MPEG producer guest thread should be created");
            t.Equals(ee.startThread(producerId, 0u, mainContext, false), 0,
                     "MPEG producer guest thread should become ready");
            ee.run();

            t.Equals(gMpegNoDuplicateProducerStage.load(std::memory_order_acquire), 1u,
                     "the producer should run while the second GetPicture is waiting");
            t.Equals(gMpegNoDuplicateStage.load(std::memory_order_acquire), 3u,
                     "EOF should resume the blocked GetPicture continuation");
            t.Equals(Ps2FastRead32(rdram.data(), kMpegNoDuplicateHandle + 0x08u), 1u,
                     "only the injected decoder frame should be counted as served");
        });

        tc.Run("sceSdRemote isolates voice transfers from block streaming state", [](TestCase &t)
        {
            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0u);
            constexpr uint32_t kStackAddr = 0x00100000u;
            constexpr uint32_t kBlockBase = 0x00012340u;
            constexpr uint32_t kBlockSize = 0x00003000u;
            constexpr uint32_t kBlockPause = 0x00012740u;

            R5900Context initCtx{};
            ps2_stubs::sceSdRemoteInit(rdram.data(), &initCtx, nullptr);

            R5900Context blockCtx{};
            setRegU32(blockCtx, 29, kStackAddr);
            setRegU32(blockCtx, 4, 1u);
            setRegU32(blockCtx, 5, 0x80E0u);
            setRegU32(blockCtx, 6, 1u);
            setRegU32(blockCtx, 7, 0x13u);
            setRegU32(blockCtx, 8, kBlockBase);
            setRegU32(blockCtx, 9, kBlockSize);
            setRegU32(blockCtx, 10, kBlockPause);
            ps2_stubs::sceSdRemote(rdram.data(), &blockCtx, nullptr);

            R5900Context blockStatusCtx{};
            setRegU32(blockStatusCtx, 29, kStackAddr);
            setRegU32(blockStatusCtx, 4, 1u);
            setRegU32(blockStatusCtx, 5, 0x8100u);
            setRegU32(blockStatusCtx, 6, 1u);
            setRegU32(blockStatusCtx, 7, 0u);
            ps2_stubs::sceSdRemote(rdram.data(), &blockStatusCtx, nullptr);
            t.Equals(getRegU32(&blockStatusCtx, 2), 0x00012B40u,
                     "initial block-status poll should advance the streaming ring");

            R5900Context voiceCtx{};
            setRegU32(voiceCtx, 29, kStackAddr);
            setRegU32(voiceCtx, 4, 1u);
            setRegU32(voiceCtx, 5, 0x80D0u);
            setRegU32(voiceCtx, 6, 0u);
            setRegU32(voiceCtx, 7, 0u);
            setRegU32(voiceCtx, 8, 0x00022000u);
            setRegU32(voiceCtx, 9, 0x00004000u);
            setRegU32(voiceCtx, 10, 0x00000800u);
            ps2_stubs::sceSdRemote(rdram.data(), &voiceCtx, nullptr);
            t.Equals(getRegU32(&voiceCtx, 2), 0x00000800u,
                     "DMA voice transfer should report its transferred byte count");

            R5900Context voiceStatusCtx{};
            setRegU32(voiceStatusCtx, 29, kStackAddr);
            setRegU32(voiceStatusCtx, 4, 1u);
            setRegU32(voiceStatusCtx, 5, 0x80F0u);
            setRegU32(voiceStatusCtx, 6, 0u);
            setRegU32(voiceStatusCtx, 7, 1u);
            ps2_stubs::sceSdRemote(rdram.data(), &voiceStatusCtx, nullptr);
            t.Equals(getRegU32(&voiceStatusCtx, 2), 1u,
                     "voice-transfer status should complete independently from block position");

            ps2_stubs::sceSdRemote(rdram.data(), &blockStatusCtx, nullptr);
            t.Equals(getRegU32(&blockStatusCtx, 2), 0x00012F40u,
                     "voice transfer should not replace or advance the block-streaming ring");
        });

        tc.Run("sceSdRemote keeps block cursors and loop banks isolated per core", [](TestCase &t)
        {
            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0u);
            constexpr uint32_t kStackAddr = 0x00100000u;

            R5900Context initCtx{};
            ps2_stubs::sceSdRemoteInit(rdram.data(), &initCtx, nullptr);

            auto remote = [&](uint32_t command,
                              uint32_t core,
                              uint32_t mode,
                              uint32_t arg4 = 0u,
                              uint32_t arg5 = 0u,
                              uint32_t arg6 = 0u)
            {
                R5900Context ctx{};
                setRegU32(ctx, 29, kStackAddr);
                setRegU32(ctx, 4, 1u);
                setRegU32(ctx, 5, command);
                setRegU32(ctx, 6, core);
                setRegU32(ctx, 7, mode);
                setRegU32(ctx, 8, arg4);
                setRegU32(ctx, 9, arg5);
                setRegU32(ctx, 10, arg6);
                ps2_stubs::sceSdRemote(rdram.data(), &ctx, nullptr);
                return getRegU32(&ctx, 2);
            };

            t.Equals(remote(0x80E0u, 0u, 0x10u, 0x00010000u, 0x00001000u, 0x00010000u), 0u,
                     "core 0 block stream should start successfully");
            t.Equals(remote(0x80E0u, 1u, 0x13u, 0x00020000u, 0x00002000u, 0x00020800u), 0u,
                     "core 1 block stream should start independently");

            t.Equals(remote(0x8100u, 0u, 0u), 0x00010400u,
                     "core 0 status should advance only the core 0 cursor");
            t.Equals(remote(0x8100u, 1u, 0u), 0x00020C00u,
                     "core 1 status should retain its independent pause position");
            t.Equals(remote(0x8100u, 0u, 0u), 0x01010800u,
                     "loop status should expose the second buffer in the high byte");

            t.Equals(remote(0x80E0u, 0u, 0x02u), 0x01010800u,
                     "block STOP should return the final core 0 cursor");
            t.Equals(remote(0x8100u, 0u, 0u), 0u,
                     "stopped block status should no longer expose a live cursor");
            t.Equals(remote(0x8100u, 1u, 0u), 0x01021000u,
                     "stopping core 0 should not stop or advance core 1");

            ps2_stubs::sceSdRemoteInit(rdram.data(), &initCtx, nullptr);
            t.Equals(remote(0x8100u, 1u, 0u), 0u,
                     "sceSdRemoteInit should reset block state for both cores");
            t.Equals(remote(0x80F0u, 1u, 0u), 1u,
                     "sceSdRemoteInit should restore idle voice status to complete");
        });

        tc.Run("IPU init skips missing optional helper instead of dispatching the default trap", [](TestCase &t)
        {
            PS2Runtime runtime;
            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0u);
            R5900Context ctx{};
            ctx.pc = 0x0010B470u;

            ps2_stubs::sceIpuInit(rdram.data(), &ctx, &runtime);

            t.IsFalse(runtime.isStopRequested(),
                      "sceIpuInit should tolerate the missing optional SetD4 helper");
            t.Equals(runtime.memory().read32(0x10002010u), 0x40000000u,
                     "sceIpuInit should still program IPU_CTRL");
            t.Equals(runtime.memory().read32(0x10002000u), 0u,
                     "sceIpuInit should leave IPU_CMD reset after initialization");
        });

        tc.Run("IPU init executes its guest helper as a scheduler invocation", [](TestCase &t)
        {
            PS2Runtime runtime;
            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0u);
            runtime.registerFunction(kIpuInitMainPc, testIpuInitMain);
            runtime.registerFunction(kIpuInitResumePc, testIpuInitResume);
            runtime.registerFunction(kIpuSetD4Pc, testIpuSetD4);
            gIpuSetD4Hits.store(0u, std::memory_order_release);
            gIpuSetD4Argument.store(0u, std::memory_order_release);
            gIpuInitResult.store(-999, std::memory_order_release);

            R5900Context context{};
            context.pc = kIpuInitMainPc;
            runtime.eeScheduler().reset(rdram.data(), context);
            runtime.eeScheduler().run();

            t.Equals(gIpuSetD4Hits.load(std::memory_order_acquire), 1u,
                     "the optional guest helper should execute exactly once through the dispatcher");
            t.Equals(gIpuSetD4Argument.load(std::memory_order_acquire), 1u,
                     "the invocation should receive the SetD4 enable argument");
            t.Equals(gIpuInitResult.load(std::memory_order_acquire), 0,
                     "the HLE completion should resume the preserved base context with success");
            t.Equals(runtime.memory().read32(0x10002010u), 0x40000000u,
                     "IPU initialization should finish only after the guest invocation completes");
        });

        tc.Run("sprintf consumes EE varargs from a2 a3 t0 and preserves width formatting", [](TestCase &t)
        {
            PS2Runtime runtime;
            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0u);
            R5900Context ctx{};

            constexpr uint32_t kDestAddr = 0x00002000u;
            constexpr uint32_t kFormatAddr = 0x00002100u;
            constexpr char kFormat[] = "rm_%1d%02d%1d.rdx";

            std::memcpy(rdram.data() + kFormatAddr, kFormat, sizeof(kFormat));
            setRegU32(ctx, 4, kDestAddr);
            setRegU32(ctx, 5, kFormatAddr);
            setRegU32(ctx, 6, 0u); // a2
            setRegU32(ctx, 7, 3u); // a3
            setRegU32(ctx, 8, 1u); // t0

            ps2_stubs::sprintf(rdram.data(), &ctx, &runtime);

            const std::string rendered(reinterpret_cast<const char *>(rdram.data() + kDestAddr));
            t.Equals(rendered, std::string("rm_0031.rdx"),
                     "sprintf should read the third variadic integer from t0 and honor %02d");
            t.Equals(getRegS32(ctx, 2), static_cast<int32_t>(rendered.size()),
                     "sprintf should return the rendered length");
        });

        tc.Run("multiply-add matrix writes rd only when R5900 requires it", [](TestCase &t)
        {
            R5900Decoder decoder;
            CodeGenerator generator({}, {});

            const struct
            {
                const char *name;
                uint32_t raw;
                bool expectedRdWrite;
            } cases[] = {
                {"MULTU rd!=0", (OPCODE_SPECIAL << 26) | (2u << 21) | (3u << 16) | (11u << 11) | SPECIAL_MULTU, true},
                {"MMI MADD rd!=0", (OPCODE_MMI << 26) | (2u << 21) | (3u << 16) | (12u << 11) | MMI_MADD, true},
                {"MMI MADDU rd!=0", (OPCODE_MMI << 26) | (2u << 21) | (3u << 16) | (13u << 11) | MMI_MADDU, true},
                {"MMI MADD1 rd!=0", (OPCODE_MMI << 26) | (2u << 21) | (3u << 16) | (14u << 11) | MMI_MADD1, true},
                {"MMI MADDU1 rd!=0", (OPCODE_MMI << 26) | (2u << 21) | (3u << 16) | (15u << 11) | MMI_MADDU1, true},
                {"MMI DIVU1 rd!=0", (OPCODE_MMI << 26) | (2u << 21) | (3u << 16) | (16u << 11) | MMI_DIVU1, false},
            };

            for (size_t i = 0; i < std::size(cases); ++i)
            {
                const Instruction inst = decoder.decodeInstruction(0x2000u + static_cast<uint32_t>(i * 4u), cases[i].raw);
                const std::string generated = generator.translateInstruction(inst);
                const bool emittedRdWrite = hasSignedRdWrite(generated, inst.rd);

                t.Equals(inst.modificationInfo.modifiesGPR, cases[i].expectedRdWrite,
                         std::string("decoder rd-write metadata mismatch for ") + cases[i].name);
                t.Equals(emittedRdWrite, cases[i].expectedRdWrite,
                         std::string("codegen rd-write mismatch for ") + cases[i].name);
            }
        });

        tc.Run("SignalException marks EPC and BD for delay-slot exceptions", [](TestCase &t)
        {
            PS2Runtime runtime;
            R5900Context ctx{};

            ctx.pc = 0x2000u;
            ctx.branch_pc = 0x1FFCu;
            ctx.in_delay_slot = true;
            ctx.cop0_status = 0u;
            ctx.cop0_cause = 0u;

            runtime.SignalException(&ctx, EXCEPTION_ADDRESS_ERROR_LOAD);

            t.Equals(ctx.cop0_epc, 0x1FFCu, "delay-slot exception should capture branch_pc in EPC");
            t.IsTrue((ctx.cop0_cause & COP0_CAUSE_BD) != 0u, "delay-slot exception should set CAUSE.BD");
            t.Equals(ctx.cop0_cause & COP0_CAUSE_EXCCODE_MASK,
                     (static_cast<uint32_t>(EXCEPTION_ADDRESS_ERROR_LOAD) << 2) & COP0_CAUSE_EXCCODE_MASK,
                     "CAUSE.EXCCODE should match exception");
            t.IsTrue((ctx.cop0_status & COP0_STATUS_EXL) != 0u, "exception should set STATUS.EXL");
            t.Equals(ctx.pc, EXCEPTION_VECTOR_GENERAL, "exception should jump to general vector when BEV=0");
            t.IsFalse(ctx.in_delay_slot, "exception delivery should clear delay-slot state");
        });

        tc.Run("SignalException uses current pc without BD and honors BEV vector", [](TestCase &t)
        {
            PS2Runtime runtime;
            R5900Context ctx{};

            ctx.pc = 0x3000u;
            ctx.in_delay_slot = false;
            ctx.cop0_status = COP0_STATUS_BEV;
            ctx.cop0_cause = COP0_CAUSE_BD;

            runtime.SignalException(&ctx, EXCEPTION_ADDRESS_ERROR_STORE);

            t.Equals(ctx.cop0_epc, 0x3000u, "non-delay exception should capture current pc in EPC");
            t.IsTrue((ctx.cop0_cause & COP0_CAUSE_BD) == 0u, "non-delay exception should clear CAUSE.BD");
            t.Equals(ctx.pc, EXCEPTION_VECTOR_BOOT, "BEV=1 should route exception to boot vector");
        });

        tc.Run("handleSyscall rejects invocation in delay slot", [](TestCase &t)
        {
            PS2Runtime runtime;
            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0u);
            R5900Context ctx{};
            ctx.in_delay_slot = true;

            bool threw = false;
            try
            {
                runtime.handleSyscall(rdram.data(), &ctx, 0x3Cu);
            }
            catch (const std::runtime_error &)
            {
                threw = true;
            }

            t.IsTrue(threw, "syscall from delay slot should throw to preserve block atomicity");
        });

        tc.Run("VIF MSCAL and MSCNT toggle DBF and keep TOPS/ITOPS coherent", [](TestCase &t)
        {
            PS2Memory mem;
            t.IsTrue(mem.initialize(), "PS2Memory initialize should succeed");

            mem.vif1_regs.base = 4u;
            mem.vif1_regs.ofst = 2u;
            mem.vif1_regs.tops = 4u;
            mem.vif1_regs.itops = 0x21u;
            mem.vif1_regs.stat &= ~(1u << 7); // DBF = 0

            uint32_t callbackPc = 0xFFFFFFFFu;
            uint32_t callbackTop = 0xFFFFFFFFu;
            uint32_t callbackItop = 0xFFFFFFFFu;
            uint32_t callbackCount = 0u;
            mem.setVu1MscalCallback([&](uint32_t startPC, uint32_t top, uint32_t itop)
            {
                callbackPc = startPC;
                callbackTop = top;
                callbackItop = itop;
                ++callbackCount;
            });

            const uint32_t mscal = makeVifCmd(0x14u, 0u, 3u); // start PC = 3 * 8
            mem.processVIF1Data(reinterpret_cast<const uint8_t *>(&mscal), sizeof(mscal));

            t.Equals(callbackCount, 1u, "MSCAL should invoke VU1 callback exactly once");
            t.Equals(callbackPc, 24u, "MSCAL should pass startPC=imm*8");
            t.Equals(callbackTop, 4u, "MSCAL callback should receive current TOPS");
            t.Equals(callbackItop, 0x21u, "MSCAL callback should receive pending ITOPS");
            t.Equals(mem.vif1_regs.top, 4u, "MSCAL should latch TOP from TOPS");
            t.Equals(mem.vif1_regs.itop, 0x21u, "MSCAL should latch ITOP from ITOPS");
            t.IsTrue((mem.vif1_regs.stat & (1u << 7)) != 0u, "MSCAL should toggle DBF on");
            t.Equals(mem.vif1_regs.tops, 6u, "DBF=1 should make TOPS=BASE+OFST");

            const uint32_t mscnt = makeVifCmd(0x17u, 0u, 0u);
            mem.processVIF1Data(reinterpret_cast<const uint8_t *>(&mscnt), sizeof(mscnt));

            t.Equals(callbackCount, 1u, "MSCNT should not invoke MSCAL callback");
            t.IsTrue((mem.vif1_regs.stat & (1u << 7)) == 0u, "MSCNT should toggle DBF back off");
            t.Equals(mem.vif1_regs.tops, 4u, "DBF=0 should make TOPS=BASE");
            t.Equals(mem.vif1_regs.top, 6u, "MSCNT should latch TOP from current TOPS before toggling");
            t.Equals(mem.vif1_regs.itop, 0x21u, "MSCNT should keep latching ITOP from ITOPS");
        });

        tc.Run("VU0 microprogram executes against VU0 code and data memory", [](TestCase &t)
        {
            PS2Runtime runtime;
            t.IsTrue(runtime.memory().initialize(), "PS2Memory initialize should succeed");
            t.IsTrue(runtime.syncCoreSubsystems(), "runtime core subsystems should bind");

            uint8_t *const code = runtime.memory().getVU0Code();
            uint8_t *const data = runtime.memory().getVU0Data();
            std::memset(code, 0, PS2_VU0_CODE_SIZE);
            std::memset(data, 0, PS2_VU0_DATA_SIZE);

            const float input[4] = {1.0f, 2.0f, 3.0f, 4.0f};
            std::memcpy(data, input, sizeof(input));

            constexpr uint32_t kVuNop = 0x0000003Fu;
            constexpr uint32_t kVuEndNop = 0x4000003Fu;
            writeVuInstructionPair(code, 0u, makeVuLq(0xFu, 1u, 0u, 0), kVuNop);
            writeVuInstructionPair(code, 8u, 0u, makeVuAdd(0xFu, 2u, 1u, 1u));
            writeVuInstructionPair(code, 16u, makeVuSq(0xFu, 2u, 0u, 1), kVuEndNop);

            R5900Context ctx{};
            runtime.executeVU0Microprogram(runtime.memory().getRDRAM(), &ctx, 0u);

            float output[4]{};
            std::memcpy(output, data + 16u, sizeof(output));
            t.Equals(output[0], 2.0f, "VU0 output x should be doubled");
            t.Equals(output[1], 4.0f, "VU0 output y should be doubled");
            t.Equals(output[2], 6.0f, "VU0 output z should be doubled");
            t.Equals(output[3], 8.0f, "VU0 output w should be doubled");

            alignas(16) float vf2[4]{};
            _mm_storeu_ps(vf2, ctx.vu0_vf[2]);
            t.Equals(vf2[0], 2.0f, "VU0 VF2.x should copy back to CPU context");
            t.Equals(static_cast<uint32_t>(ctx.vi[0]), 0u, "VU0 VI0 should remain zero");
        });

        tc.Run("VU0 microprogram preserves the architectural RNG state", [](TestCase &t)
        {
            PS2Runtime runtime;
            t.IsTrue(runtime.memory().initialize(), "PS2Memory initialize should succeed");
            t.IsTrue(runtime.syncCoreSubsystems(), "runtime core subsystems should bind");

            uint8_t *const code = runtime.memory().getVU0Code();
            std::memset(code, 0, PS2_VU0_CODE_SIZE);
            constexpr uint32_t kVuUpperNop = 0x000002FFu;
            constexpr uint32_t kVuUpperEndNop = 0x400002FFu;
            writeVuInstructionPair(
                code, 0u,
                makeVuLowerSpecial(0x40u, 0u, 1u, 0x8u),
                kVuUpperEndNop); // RNEXT.x vf1
            writeVuInstructionPair(code, 8u, 0u, kVuUpperNop);

            constexpr uint32_t seed = 0x3FC00000u;
            const uint32_t x = (seed >> 4) & 1u;
            const uint32_t y = (seed >> 22) & 1u;
            const uint32_t expected =
                (((seed << 1) ^ x ^ y) & 0x007FFFFFu) | 0x3F800000u;
            R5900Context ctx{};
            ctx.vu0_r = _mm_castsi128_ps(
                _mm_set1_epi32(static_cast<int32_t>(seed)));
            runtime.executeVU0Microprogram(runtime.memory().getRDRAM(), &ctx, 0u);

            alignas(16) uint32_t rWords[4]{};
            _mm_storeu_si128(reinterpret_cast<__m128i *>(rWords),
                             _mm_castps_si128(ctx.vu0_r));
            t.Equals(rWords[0], expected, "VU0 micro RNG should advance the imported R seed");
            t.Equals(rWords[1], expected, "VU0 R should remain replicated for macro-mode access");
            alignas(16) uint32_t vf1Words[4]{};
            _mm_storeu_si128(reinterpret_cast<__m128i *>(vf1Words),
                             _mm_castps_si128(ctx.vu0_vf[1]));
            t.Equals(vf1Words[0], expected, "RNEXT should expose the same R value through VF1.x");
        });

        tc.Run("VU0 direct MicroMem writes invalidate the fixed decode cache", [](TestCase &t)
        {
            PS2Runtime runtime;
            t.IsTrue(runtime.memory().initialize(), "PS2Memory initialize should succeed");
            t.IsTrue(runtime.syncCoreSubsystems(), "runtime core subsystems should bind");

            constexpr uint32_t kVuUpperNop = 0x000002FFu;
            constexpr uint32_t kVuUpperEndNop = 0x400002FFu;
            runtime.memory().write64(
                PS2_VU0_CODE_BASE,
                packVuInstructionPair(makeVuIaddiu(1u, 0u, 1), kVuUpperEndNop));
            runtime.memory().write64(
                PS2_VU0_CODE_BASE + 8u,
                packVuInstructionPair(0u, kVuUpperNop));

            R5900Context first{};
            runtime.executeVU0Microprogram(runtime.memory().getRDRAM(), &first, 0u);
            t.Equals(static_cast<uint32_t>(first.vi[1]), 1u,
                     "first cached VU0 microprogram should execute");

            runtime.memory().write64(
                PS2_VU0_CODE_BASE,
                packVuInstructionPair(makeVuIaddiu(1u, 0u, 2), kVuUpperEndNop));
            R5900Context second{};
            runtime.executeVU0Microprogram(runtime.memory().getRDRAM(), &second, 0u);
            t.Equals(static_cast<uint32_t>(second.vi[1]), 2u,
                     "VU0 cache should rebuild after a direct MicroMem write");
        });

        tc.Run("VU0 FBRST TE gates a T-bit microprogram stop", [](TestCase &t)
        {
            PS2Runtime runtime;
            t.IsTrue(runtime.memory().initialize(), "PS2Memory initialize should succeed");
            t.IsTrue(runtime.syncCoreSubsystems(), "runtime core subsystems should bind");

            uint8_t *const code = runtime.memory().getVU0Code();
            std::memset(code, 0, PS2_VU0_CODE_SIZE);
            constexpr uint32_t kVuUpperNop = 0x000002FFu;
            writeVuInstructionPair(
                code, 0u, makeVuIaddiu(1u, 0u, 7),
                kVuUpperNop | 0x08000000u);
            writeVuInstructionPair(
                code, 8u, makeVuIaddiu(2u, 0u, 9),
                kVuUpperNop);

            R5900Context ctx{};
            ctx.vu0_fbrst = 1u << 3; // TE0
            runtime.executeVU0Microprogram(runtime.memory().getRDRAM(), &ctx, 0u);

            t.Equals(static_cast<uint32_t>(ctx.vi[1]), 7u,
                     "the T-marked instruction should execute");
            t.Equals(static_cast<uint32_t>(ctx.vi[2]), 0u,
                     "TE0 should stop VU0 before the following instruction");
            t.IsTrue((ctx.vu0_vpu_stat & (1u << 2)) != 0u,
                     "VPU-STAT should report a VU0 T-bit stop");
            t.Equals(ctx.vu0_tpc, 8u,
                     "TPC should point at the first instruction not executed");
        });

        tc.Run("GS sprite draw applies XYOFFSET and fully-outside scissor should not render", [](TestCase &t)
        {
            std::vector<uint8_t> vram(PS2_GS_VRAM_SIZE, 0u);
            GS gs;
            gs.init(vram.data(), static_cast<uint32_t>(vram.size()), nullptr);

            const uint64_t frame1 =
                (0ull << 0) |   // FBP
                (1ull << 16) |  // FBW
                (0ull << 24) |  // PSM CT32
                (0ull << 32);   // FBMSK

            const uint64_t zbuf1 = (1ull << 32);

            gs.writeRegister(GS_REG_FRAME_1, frame1);
            gs.writeRegister(GS_REG_ZBUF_1, zbuf1);
            gs.writeRegister(GS_REG_TEST_1, 0x30000ull);

            // XYOFFSET=1,1 pixels (16.4 fixed point).
            const uint64_t xyoffset = (16ull) | (16ull << 32);
            gs.writeRegister(GS_REG_XYOFFSET_1, xyoffset);

            // Scissor initially includes pixel (1,1).
            const uint64_t scissorInside = (0ull) | (3ull << 16) | (0ull << 32) | (3ull << 48);
            gs.writeRegister(GS_REG_SCISSOR_1, scissorInside);

            gs.writeRegister(GS_REG_PRIM, static_cast<uint64_t>(GS_PRIM_SPRITE));
            gs.writeRegister(GS_REG_RGBAQ, 0xFF3214C8ull); // RGBA=(200,20,50,255)

            // With XYOFFSET=(1,1), vertex at (2,2) draws to pixel (1,1).
            const uint64_t xyz = (32ull) | (32ull << 16) | (0ull << 32);
            gs.writeRegister(GS_REG_XYZ2, xyz);
            gs.writeRegister(GS_REG_XYZ2, xyz);

            (void)gs.ReadVram(GS_PSM_CT32, 0, 1, 0, 0); // Fence before raw VRAM access.
            const uint32_t insideOff = frameOffsetBytes(1u, 1u, 1u);
            t.Equals(vram[insideOff + 0u], static_cast<uint8_t>(200u), "inside draw should write R");
            t.Equals(vram[insideOff + 1u], static_cast<uint8_t>(20u), "inside draw should write G");
            t.Equals(vram[insideOff + 2u], static_cast<uint8_t>(50u), "inside draw should write B");
            t.Equals(vram[insideOff + 3u], static_cast<uint8_t>(255u), "inside draw should write A");

            std::memset(vram.data(), 0, 1024u);

            // Move scissor so target pixel is fully outside.
            const uint64_t scissorOutside = (3ull) | (4ull << 16) | (3ull << 32) | (4ull << 48);
            gs.writeRegister(GS_REG_SCISSOR_1, scissorOutside);
            gs.writeRegister(GS_REG_XYZ2, xyz);
            gs.writeRegister(GS_REG_XYZ2, xyz);

            (void)gs.ReadVram(GS_PSM_CT32, 0, 1, 0, 0); // Fence before raw VRAM access.
            bool anyWrite = false;
            for (size_t i = 0; i < 1024u; ++i)
            {
                if (vram[i] != 0u)
                {
                    anyWrite = true;
                    break;
                }
            }
            t.IsFalse(anyWrite, "fully-outside sprite should not render any pixel");
        });

        tc.Run("GS alpha blend uses ALPHA register FIX factor", [](TestCase &t)
        {
            std::vector<uint8_t> vram(PS2_GS_VRAM_SIZE, 0u);
            GS gs;
            gs.init(vram.data(), static_cast<uint32_t>(vram.size()), nullptr);

            const uint64_t frame1 =
                (0ull << 0) |   // FBP
                (1ull << 16) |  // FBW
                (0ull << 24) |  // PSM CT32
                (0ull << 32);   // FBMSK
            const uint64_t zbuf1 = (1ull << 32);
            gs.writeRegister(GS_REG_FRAME_1, frame1);
            gs.writeRegister(GS_REG_ZBUF_1, zbuf1);
            gs.writeRegister(GS_REG_SCISSOR_1, (0ull) | (4ull << 16) | (0ull << 32) | (4ull << 48));
            gs.writeRegister(GS_REG_XYOFFSET_1, 0ull);
            gs.writeRegister(GS_REG_TEST_1, 0x30000ull);

            const uint32_t pxOff = frameOffsetBytes(1u, 1u, 1u);
            vram[pxOff + 0u] = 40u;
            vram[pxOff + 1u] = 40u;
            vram[pxOff + 2u] = 40u;
            vram[pxOff + 3u] = 255u;

            // ABE on sprite prim.
            gs.writeRegister(GS_REG_PRIM, static_cast<uint64_t>(GS_PRIM_SPRITE) | (1ull << 6));

            // ALPHA: (A-B)*FIX/128 + D
            // A=Cs(0), B=Cd(1), C=FIX(2), D=Cd(1), FIX=64.
            const uint64_t alpha = (0ull << 0) | (1ull << 2) | (2ull << 4) | (1ull << 6) | (64ull << 32);
            gs.writeRegister(GS_REG_ALPHA_1, alpha);
            gs.writeRegister(GS_REG_RGBAQ, 0xFFC8C8C8ull); // src RGB = 200

            const uint64_t xyz = (16ull) | (16ull << 16) | (0ull << 32); // pixel (1,1)
            gs.writeRegister(GS_REG_XYZ2, xyz);
            gs.writeRegister(GS_REG_XYZ2, xyz);

            (void)gs.ReadVram(GS_PSM_CT32, 0, 1, 0, 0); // Fence before raw VRAM access.
            // ((200 - 40) * 64 >> 7) + 40 = 120
            t.Equals(vram[pxOff + 0u], static_cast<uint8_t>(120u), "alpha blend should update R with FIX factor");
            t.Equals(vram[pxOff + 1u], static_cast<uint8_t>(120u), "alpha blend should update G with FIX factor");
            t.Equals(vram[pxOff + 2u], static_cast<uint8_t>(120u), "alpha blend should update B with FIX factor");
        });

        tc.Run("sceVu0ApplyMatrix uses libvux matrix math with the imported EE ABI", [](TestCase &t)
        {
            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0u);
            R5900Context ctx{};

            constexpr uint32_t kOutAddr = 0x00100000u;
            constexpr uint32_t kMatrixAddr = 0x00100040u;
            constexpr uint32_t kSrcAddr = 0x00100080u;

            const float matrix[16] = {
                1.0f, 2.0f, 3.0f, 4.0f,
                5.0f, 6.0f, 7.0f, 8.0f,
                9.0f, 10.0f, 11.0f, 12.0f,
                13.0f, 14.0f, 15.0f, 16.0f,
            };
            const float src[4] = {1.0f, 2.0f, 3.0f, 1.0f};
            std::memcpy(rdram.data() + kMatrixAddr, matrix, sizeof(matrix));
            std::memcpy(rdram.data() + kSrcAddr, src, sizeof(src));

            setRegU32(ctx, 4, kOutAddr);
            setRegU32(ctx, 5, kMatrixAddr);
            setRegU32(ctx, 6, kSrcAddr);

            ps2_stubs::sceVu0ApplyMatrix(rdram.data(), &ctx, nullptr);

            float out[4]{};
            std::memcpy(out, rdram.data() + kOutAddr, sizeof(out));
            t.Equals(out[0], 51.0f, "sceVu0ApplyMatrix should compute X with libvux layout");
            t.Equals(out[1], 58.0f, "sceVu0ApplyMatrix should compute Y with libvux layout");
            t.Equals(out[2], 65.0f, "sceVu0ApplyMatrix should compute Z with libvux layout");
            t.Equals(out[3], 72.0f, "sceVu0ApplyMatrix should compute W with libvux layout");
            t.Equals(getRegS32(ctx, 2), 0, "sceVu0ApplyMatrix should report success");
        });

        tc.Run("sceVu0TransposeMatrix transposes a 4x4 matrix with dst/src ABI", [](TestCase &t)
        {
            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0u);
            R5900Context ctx{};

            constexpr uint32_t kDstAddr = 0x00100100u;
            constexpr uint32_t kSrcAddr = 0x00100140u;
            const float src[16] = {
                1.0f, 2.0f, 3.0f, 4.0f,
                5.0f, 6.0f, 7.0f, 8.0f,
                9.0f, 10.0f, 11.0f, 12.0f,
                13.0f, 14.0f, 15.0f, 16.0f,
            };
            std::memcpy(rdram.data() + kSrcAddr, src, sizeof(src));

            setRegU32(ctx, 4, kDstAddr);
            setRegU32(ctx, 5, kSrcAddr);

            ps2_stubs::sceVu0TransposeMatrix(rdram.data(), &ctx, nullptr);

            float out[16]{};
            std::memcpy(out, rdram.data() + kDstAddr, sizeof(out));
            t.Equals(out[0], 1.0f, "transpose should preserve [0][0]");
            t.Equals(out[1], 5.0f, "transpose should swap row 0 col 1");
            t.Equals(out[2], 9.0f, "transpose should swap row 0 col 2");
            t.Equals(out[3], 13.0f, "transpose should swap row 0 col 3");
            t.Equals(out[4], 2.0f, "transpose should swap row 1 col 0");
            t.Equals(out[5], 6.0f, "transpose should preserve [1][1]");
            t.Equals(out[10], 11.0f, "transpose should preserve [2][2]");
            t.Equals(out[12], 4.0f, "transpose should swap row 3 col 0");
            t.Equals(out[15], 16.0f, "transpose should preserve [3][3]");
            t.Equals(getRegS32(ctx, 2), 0, "sceVu0TransposeMatrix should report success");
        });

        tc.Run("sceVif1PkReset preserves the packet base pointer and clears open tag state", [](TestCase &t)
        {
            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0u);
            R5900Context ctx{};

            constexpr uint32_t kStateAddr = 0x00100200u;
            constexpr uint32_t kBaseAddr = 0x00101000u;

            setRegU32(ctx, 4, kStateAddr);
            setRegU32(ctx, 5, kBaseAddr);
            ps2_stubs::sceVif1PkInit(rdram.data(), &ctx, nullptr);

            const uint32_t dirtyCurrent = kBaseAddr + 0x40u;
            const uint32_t dirtyPending = 0x12345678u;
            const uint32_t dirtyDirectOpen = 0x00ABCDEFu;
            const uint32_t dirtyGifOpen = 0x00112233u;
            std::memcpy(rdram.data() + kStateAddr + 0u, &dirtyCurrent, sizeof(dirtyCurrent));
            std::memcpy(rdram.data() + kStateAddr + 8u, &dirtyPending, sizeof(dirtyPending));
            std::memcpy(rdram.data() + kStateAddr + 12u, &dirtyDirectOpen, sizeof(dirtyDirectOpen));
            std::memcpy(rdram.data() + kStateAddr + 20u, &dirtyGifOpen, sizeof(dirtyGifOpen));

            std::memset(&ctx, 0, sizeof(ctx));
            setRegU32(ctx, 4, kStateAddr);
            ps2_stubs::sceVif1PkReset(rdram.data(), &ctx, nullptr);

            uint32_t current = 0u;
            uint32_t base = 0u;
            uint32_t pending = 0u;
            uint32_t directOpen = 0u;
            uint32_t gifOpen = 0u;
            std::memcpy(&current, rdram.data() + kStateAddr + 0u, sizeof(current));
            std::memcpy(&base, rdram.data() + kStateAddr + 4u, sizeof(base));
            std::memcpy(&pending, rdram.data() + kStateAddr + 8u, sizeof(pending));
            std::memcpy(&directOpen, rdram.data() + kStateAddr + 12u, sizeof(directOpen));
            std::memcpy(&gifOpen, rdram.data() + kStateAddr + 20u, sizeof(gifOpen));

            t.Equals(current, kBaseAddr, "sceVif1PkReset should restore current pointer to the packet base");
            t.Equals(base, kBaseAddr, "sceVif1PkReset should preserve the packet base pointer");
            t.Equals(pending, 0u, "sceVif1PkReset should clear pending count tracking");
            t.Equals(directOpen, 0u, "sceVif1PkReset should clear direct-code open state");
            t.Equals(gifOpen, 0u, "sceVif1PkReset should clear GIF-tag open state");
            t.Equals(::getRegU32(&ctx, 2), kBaseAddr, "sceVif1PkReset should return the packet base pointer");
        });

        tc.Run("Development benchmark spot validates pose and waits for a fresh countdown", [](TestCase &t)
        {
            using namespace ps2_game_overrides;
            DevelopmentRaceSpot spot;
            const std::string valid = "10 1 0 0 0 0 1 0 0 0 0 1 0 -46 .08 -89 1";
            t.IsTrue(parseDevelopmentRaceSpot(valid, spot), "Valid saved pose");
            t.Equals(spot.track, 10u, "Track identity retained");
            for (const auto &bad : {valid + " junk", std::string("15") + valid.substr(2),
                std::string("-1") + valid.substr(2), std::string("10 nan 0 0 0 0 1 0 0 0 0 1 0 0 0 0 1"),
                std::string("10 -1 0 0 0 0 1 0 0 0 0 1 0 0 0 0 1"),
                std::string("10 2 0 0 0 0 1 0 0 0 0 1 0 0 0 0 1"),
                std::string("10 1 0 0 0 0 1 0 0 0 0 1 0 100001 0 0 1")})
                t.IsTrue(!parseDevelopmentRaceSpot(bad, spot), "Malformed/reflected/out-of-range pose rejects");
            DevelopmentRaceSpotGate gate;
            t.IsTrue(!gate.update(9000, true), "Late attachment never teleports midrace");
            t.IsTrue(!gate.update(1200, true), "Fresh countdown arms");
            t.IsTrue(!gate.update(3600, true), "GO is not yet three seconds");
            t.IsTrue(!gate.update(3600, true), "Paused clock cannot advance wait");
            t.IsTrue(!gate.update(7199, true), "No early reset");
            t.IsTrue(gate.update(7200, true), "Exactly three game seconds after GO");
            t.IsTrue(!gate.update(7200, true) && !gate.update(10000, true), "One shot per race");
            t.IsTrue(!gate.update(100, false) && !gate.update(7300, false), "Wrong track cannot fire");
            t.IsTrue(!gate.update(7400, true), "Wrong-track countdown cannot arm another track");
            t.IsTrue(!gate.update(60, true) && gate.update(7220, true), "Next race rearms; crossing deadline fires");
        });

        tc.Run("sceVif1PkCloseDirectCode encodes DIRECT length in qwords", [](TestCase &t)
        {
            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0u);
            R5900Context ctx{};

            constexpr uint32_t kStateAddr = 0x00100400u;
            constexpr uint32_t kBaseAddr = 0x00102000u;

            setRegU32(ctx, 4, kStateAddr);
            setRegU32(ctx, 5, kBaseAddr);
            ps2_stubs::sceVif1PkInit(rdram.data(), &ctx, nullptr);

            std::memset(&ctx, 0, sizeof(ctx));
            setRegU32(ctx, 4, kStateAddr);
            setRegU32(ctx, 5, 0u);
            ps2_stubs::sceVif1PkCnt(rdram.data(), &ctx, nullptr);

            std::memset(&ctx, 0, sizeof(ctx));
            setRegU32(ctx, 4, kStateAddr);
            setRegU32(ctx, 5, 0u);
            ps2_stubs::sceVif1PkOpenDirectCode(rdram.data(), &ctx, nullptr);

            std::memset(&ctx, 0, sizeof(ctx));
            setRegU32(ctx, 4, kStateAddr);
            setRegU32(ctx, 5, 4u); // reserve one qword worth of GIF payload
            ps2_stubs::sceVif1PkReserve(rdram.data(), &ctx, nullptr);

            std::memset(&ctx, 0, sizeof(ctx));
            setRegU32(ctx, 4, kStateAddr);
            ps2_stubs::sceVif1PkCloseDirectCode(rdram.data(), &ctx, nullptr);

            uint32_t directCmd = 0u;
            std::memcpy(&directCmd, rdram.data() + kBaseAddr + 12u, sizeof(directCmd));
            t.Equals(directCmd, 0x50000001u, "sceVif1PkCloseDirectCode should store a 1-QW DIRECT length");
        });
    });
}
