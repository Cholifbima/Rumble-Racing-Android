#include "MiniTest.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "ps2_iop_transport.h"
#include "ps2_syscalls.h"
#include "ps2_stubs.h"
#include "ps2_runtime_calls.h"
#include "runtime/ee_scheduler.h"
#include "runtime/ps2_audio_reverb.h"
#include "ps2x/iop/rumble_reverb.h"
#include "Kernel/Stubs/SIF.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <stdexcept>
#include <vector>

using namespace ps2_syscalls;

namespace ps2_stubs
{
    void resetSifState();
}

namespace ps2_vag
{
    bool decode(const uint8_t *, uint32_t, std::vector<int16_t> &, uint32_t &);
}

namespace
{
    constexpr int KE_OK = 0;
    constexpr int KE_SEMA_ZERO = -419;

    constexpr uint32_t K_SIF_RPC_MODE_NOWAIT = 0x01u;
    constexpr uint32_t K_STACK_ADDR = 0x00100000u;
    constexpr uint32_t IOP_SID_SNDDRV_COMMAND = 0x00000000u;
    constexpr uint32_t IOP_SID_SNDDRV_STATE = 0x00000001u;
    constexpr uint32_t IOP_SID_LOTR_CLFILE = 0x0000FF01u;
    constexpr uint32_t IOP_SID_LOTR_SOUND = 0x00012345u;
    constexpr uint32_t IOP_SID_MCSERV = 0x80000400u;
    constexpr uint32_t IOP_SID_LIBSD = 0x80000701u;
    constexpr uint32_t IOP_SID_FATAL_FRAME_SDRDRV = 0x19740512u;
    constexpr uint32_t IOP_RPC_SNDDRV_SUBMIT = 0x00000000u;
    constexpr uint32_t IOP_RPC_SNDDRV_GET_STATUS_ADDR = 0x00000012u;
    constexpr uint32_t IOP_RPC_SNDDRV_GET_ADDR_TABLE = 0x00000013u;

    #pragma pack(push, 1)
    struct SifRpcHeader
    {
        uint32_t pkt_addr;
        uint32_t rpc_id;
        int32_t sema_id;
        uint32_t mode;
    };

    struct SifRpcClientData
    {
        SifRpcHeader hdr;
        uint32_t command;
        uint32_t buf;
        uint32_t cbuf;
        uint32_t end_function;
        uint32_t end_param;
        uint32_t server;
    };

    struct SifRpcServerData
    {
        int32_t sid;
        uint32_t func;
        uint32_t buf;
        int32_t size;
        uint32_t cfunc;
        uint32_t cbuf;
        int32_t size2;
        uint32_t client;
        uint32_t pkt_addr;
        int32_t rpc_number;
        uint32_t recvbuf;
        int32_t rsize;
        int32_t rmode;
        int32_t rid;
        uint32_t link;
        uint32_t next;
        uint32_t base;
    };

    struct SifRpcDataQueue
    {
        int32_t thread_id;
        int32_t active;
        uint32_t link;
        uint32_t start;
        uint32_t end;
        uint32_t next;
    };

    struct McDescParam
    {
        int32_t fd;
        int32_t port;
        int32_t slot;
        int32_t size;
        int32_t offset;
        int32_t origin;
        uint32_t buffer;
        uint32_t param;
        uint8_t data[16];
    };
    #pragma pack(pop)

    static_assert(sizeof(SifRpcHeader) == 0x10u, "Unexpected SifRpcHeader size.");
    static_assert(sizeof(SifRpcClientData) == 0x28u, "Unexpected SifRpcClientData size.");
    static_assert(sizeof(SifRpcServerData) == 0x44u, "Unexpected SifRpcServerData size.");
    static_assert(sizeof(SifRpcDataQueue) == 0x18u, "Unexpected SifRpcDataQueue size.");
    static_assert(sizeof(McDescParam) == 0x30u, "Unexpected McDescParam size.");

    struct TestEnv
    {
        std::vector<uint8_t> rdram;
        R5900Context ctx{};
        PS2Runtime runtime;

        TestEnv() : rdram(PS2_RAM_SIZE, 0)
        {
            ps2_stubs::resetSifState();
            std::memset(&ctx, 0, sizeof(ctx));
        }
    };

    void configureProfile(TestEnv &env, std::string_view elfName)
    {
        std::string error;
        const bool configured = PS2IopTransport::configureForTesting(
            &env.runtime, {std::string(elfName), 0u, 0u}, &error);
        if (!configured)
        {
            throw std::runtime_error("failed to configure test IOP profile: " + error);
        }
    }

    ps2x::iop::RpcResult callIop(TestEnv &env,
                                 uint32_t sid,
                                 uint32_t function,
                                 uint32_t sendAddress,
                                 uint32_t sendSize,
                                 uint32_t receiveAddress,
                                 uint32_t receiveSize)
    {
        ps2x::iop::RpcRequest request{};
        request.sid = sid;
        request.function = function;
        request.send = {sendAddress, sendSize};
        request.receive = {receiveAddress, receiveSize};
        return PS2IopTransport::handleRpc(
            &env.runtime, env.rdram.data(), &env.ctx, std::move(request));
    }

    std::atomic<uint32_t> g_lotrSoundCallbackHits{0u};
    std::atomic<uint32_t> g_recvxSoundCallbackHits{0u};
    std::atomic<uint32_t> g_dtxDispatcherHits{0u};
    std::atomic<uint32_t> g_dtxDispatcherRpcNum{0u};
    std::atomic<uint32_t> g_dtxDispatcherSendBuf{0u};
    std::atomic<uint32_t> g_dtxDispatcherSendSize{0u};

    constexpr uint32_t K_DTX_DISPATCH_RESULT_ADDR = 0x0002D800u;
    constexpr uint32_t K_DTX_DISPATCH_RESULT_MARKER = 0xD15CA7C1u;
    constexpr uint32_t K_DTX_SCHEDULER_CALL = 0x00102000u;
    constexpr uint32_t K_DTX_SCHEDULER_RESUME = 0x00102010u;
    constexpr uint32_t K_LOTR_SOUND_SCHEDULER_CALL = 0x00102020u;
    constexpr uint32_t K_LOTR_SOUND_SCHEDULER_RESUME = 0x00102030u;
    uint32_t g_schedulerRpcClient = 0u;
    uint32_t g_schedulerRpcNumber = 0u;
    uint32_t g_schedulerRpcSend = 0u;
    uint32_t g_schedulerRpcReceive = 0u;
    uint32_t g_schedulerRpcResult = 0u;
    uint32_t g_schedulerLotrSoundClient = 0u;
    uint32_t g_schedulerLotrSoundSend = 0u;
    uint32_t g_schedulerLotrSoundReceive = 0u;
    uint32_t g_schedulerLotrSoundEndFunction = 0u;
    uint32_t g_schedulerLotrSoundSemaphore = 0u;
    uint32_t g_schedulerLotrSoundResult = 0u;

    void writeGuestU32(uint8_t *rdram, uint32_t addr, uint32_t value);

    void lotrSoundEndCallback(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        (void)rdram;
        (void)runtime;
        ++g_lotrSoundCallbackHits;
        ctx->pc = ::getRegU32(ctx, 31);
    }

    void recvxSoundEndCallbackShouldNotRun(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        (void)rdram;
        (void)runtime;
        ++g_recvxSoundCallbackHits;
        ctx->pc = ::getRegU32(ctx, 31);
    }

    void schedulerLotrSoundRpcCall(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        SET_GPR_U32(ctx, 4, g_schedulerLotrSoundClient);
        SET_GPR_U32(ctx, 5, 0u);
        SET_GPR_U32(ctx, 6, K_SIF_RPC_MODE_NOWAIT);
        SET_GPR_U32(ctx, 7, g_schedulerLotrSoundSend);
        SET_GPR_U32(ctx, 8, 0x2000u);
        SET_GPR_U32(ctx, 9, g_schedulerLotrSoundReceive);
        SET_GPR_U32(ctx, 10, 0x2000u);
        SET_GPR_U32(ctx, 11, g_schedulerLotrSoundEndFunction);
        writeGuestU32(rdram, ::getRegU32(ctx, 29), g_schedulerLotrSoundSemaphore);
        ctx->pc = K_LOTR_SOUND_SCHEDULER_RESUME;
        SifCallRpc(rdram, ctx, runtime);
    }

    void schedulerLotrSoundRpcResume(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_schedulerLotrSoundResult = ::getRegU32(ctx, 2);
        ctx->pc = 0u;
        runtime->requestStop();
    }

    void schedulerDtxRpcCall(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        SET_GPR_U32(ctx, 4, g_schedulerRpcClient);
        SET_GPR_U32(ctx, 5, g_schedulerRpcNumber);
        SET_GPR_U32(ctx, 6, 0u);
        SET_GPR_U32(ctx, 7, g_schedulerRpcSend);
        SET_GPR_U32(ctx, 8, 8u);
        SET_GPR_U32(ctx, 9, g_schedulerRpcReceive);
        SET_GPR_U32(ctx, 10, sizeof(uint32_t));
        SET_GPR_U32(ctx, 11, 0u);
        ctx->pc = K_DTX_SCHEDULER_RESUME;
        SifCallRpc(rdram, ctx, runtime);
    }

    void schedulerDtxRpcResume(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_schedulerRpcResult = ::getRegU32(ctx, 2);
        ctx->pc = 0u;
        runtime->requestStop();
    }

    void recvxDtxDispatcher(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        (void)runtime;
        ++g_dtxDispatcherHits;
        g_dtxDispatcherRpcNum = ::getRegU32(ctx, 4);
        g_dtxDispatcherSendBuf = ::getRegU32(ctx, 5);
        g_dtxDispatcherSendSize = ::getRegU32(ctx, 6);

        std::memcpy(rdram + K_DTX_DISPATCH_RESULT_ADDR,
                    &K_DTX_DISPATCH_RESULT_MARKER,
                    sizeof(K_DTX_DISPATCH_RESULT_MARKER));
        ctx->r[2] = _mm_set_epi64x(0, static_cast<int64_t>(K_DTX_DISPATCH_RESULT_ADDR));
        ctx->pc = ::getRegU32(ctx, 31);
    }

    void setRegU32(R5900Context &ctx, int reg, uint32_t value)
    {
        ctx.r[reg] = _mm_set_epi64x(0, static_cast<int64_t>(value));
    }

    int32_t getRegS32(const R5900Context &ctx, int reg)
    {
        return static_cast<int32_t>(::getRegU32(&ctx, reg));
    }

    uint32_t getRegU32Result(const R5900Context &ctx, int reg)
    {
        return ::getRegU32(&ctx, reg);
    }

    void writeGuestU32(uint8_t *rdram, uint32_t addr, uint32_t value)
    {
        std::memcpy(rdram + addr, &value, sizeof(value));
    }

    constexpr uint32_t K_RUMBLE_CALL = 0x12000, K_RUMBLE_RESUME = 0x12040, K_RUMBLE_HANDLER = 0x12100;
    constexpr uint32_t K_RUMBLE_REPLY_RESUME = 0x12140;
    uint32_t g_rumbleIop = 0, g_rumbleResult = 0;
    std::vector<uint32_t> g_rumbleStates, g_rumbleArgs, g_rumbleStacks;

    void rumbleControlCall(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        SET_GPR_U32(ctx, 4, 0);
        SET_GPR_U32(ctx, 5, 0x22000);
        SET_GPR_U32(ctx, 6, 64);
        SET_GPR_U32(ctx, 7, 0x30000);
        SET_GPR_U32(ctx, 8, g_rumbleIop);
        SET_GPR_U32(ctx, 9, 0xcc0);
        ctx->pc = K_RUMBLE_RESUME;
        ps2_syscalls::sceSifSendCmd(rdram, ctx, runtime);
    }

    void rumbleControlReply(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t packet = ::getRegU32(ctx, 4);
        g_rumbleStates.push_back(rdram[packet + 0x1c]);
        g_rumbleArgs.push_back(::getRegU32(ctx, 5));
        g_rumbleStacks.push_back(::getRegU32(ctx, 29));
        if (rdram[packet + 0x1c] == 2)
        {
            std::memcpy(rdram + 0x23000, rdram + packet, 64);
            rdram[0x2301c] = 3;
            rdram[0x2301d] = 0; // UAudioDMA_SendAck only fills state and its preassigned slot.
            SET_GPR_U32(ctx, 4, 0);
            SET_GPR_U32(ctx, 5, 0x23000);
            SET_GPR_U32(ctx, 6, 64);
            SET_GPR_U32(ctx, 7, 0);
            SET_GPR_U32(ctx, 8, 0);
            SET_GPR_U32(ctx, 9, 0);
            if (rdram[packet + 0x1d] == 6)
            {
                // isceSifSendCmd forwards to the seven-argument SDK helper.
                SET_GPR_U32(ctx, 5, 1);
                SET_GPR_U32(ctx, 6, 0x23000);
                SET_GPR_U32(ctx, 7, 64);
                SET_GPR_U32(ctx, 10, 0);
                ctx->pc = K_RUMBLE_REPLY_RESUME;
                ps2_syscalls::_sceSifSendCmd(rdram, ctx, runtime);
            }
            else ps2_syscalls::sceSifSendCmd(rdram, ctx, runtime);
        }
        SET_GPR_U32(ctx, 2, 0xbad);
        ctx->pc = ::getRegU32(ctx, 31);
    }

    void rumbleControlResume(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_rumbleResult = ::getRegU32(ctx, 2);
        ctx->pc = 0;
        runtime->requestStop();
    }

    uint32_t initRumbleTransport(TestEnv &env, uint32_t crc = 0x2aac3a88)
    {
        if (!PS2IopTransport::configureForTesting(&env.runtime, {"SLUS_201.74", 0x100008, crc}))
            throw std::runtime_error("configure Rumble transport");
        for (const auto entry : {std::pair{30u, 0x40000u}, std::pair{31u, 0x2800u}})
        {
            writeGuestU32(env.rdram.data(), 0x22010, entry.first);
            writeGuestU32(env.rdram.data(), 0x22014, entry.second);
            const auto result = PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                {0x80000001, {0x22000, 24}, {}, 0});
            if (entry.first == 31)
                for (const auto &reg : result.eeRegisters)
                    if (reg.index == 30) return reg.value;
        }
        throw std::runtime_error("missing IOP buffer");
    }

    void prepareRumbleControl(TestEnv &env, uint32_t iop)
    {
        std::memset(env.rdram.data() + 0x22000, 0, 64);
        env.rdram[0x2201c] = 2;
        env.rdram[0x2201d] = 5;
        env.rdram[0x2201e] = 7;
        writeGuestU32(env.rdram.data(), 0x22020, iop);
        env.rdram[0x30005] = 1;
        env.rdram[0x30007] = 100;
        env.rdram[0x30009] = 80;
        env.rdram[0x3000b] = 70;
        env.rdram[0x3000c] = 75;
        env.rdram[0x3000e] = 65;
        writeGuestU32(env.rdram.data(), 0x30000, 5);
        const std::array<uint8_t, 5> volumes{100, 80, 70, 75, 65};
        for (unsigned i = 0; i < volumes.size(); ++i)
        {
            env.rdram[0x30040 + i * 64] = 10;
            env.rdram[0x30041 + i * 64] = static_cast<uint8_t>(i + 1);
            env.rdram[0x30042 + i * 64] = volumes[i];
        }
    }

    struct ScopedTempDir
    {
        std::filesystem::path path;

        explicit ScopedTempDir(const std::string &name)
        {
            path = std::filesystem::temp_directory_path() /
                   ("ps2recomp_" + name + "_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
            std::filesystem::remove_all(path);
            std::filesystem::create_directories(path);
        }

        ~ScopedTempDir()
        {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    };

    void writeFile(const std::filesystem::path &path, const std::vector<uint8_t> &data)
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
    }

    template <typename T>
    void writeGuestStruct(uint8_t *rdram, uint32_t addr, const T &value)
    {
        std::memcpy(rdram + addr, &value, sizeof(value));
    }

    template <typename T>
    T readGuestStruct(const uint8_t *rdram, uint32_t addr)
    {
        T value{};
        std::memcpy(&value, rdram + addr, sizeof(value));
        return value;
    }
}

void register_ps2_sif_rpc_tests()
{
    MiniTest::Case("PS2SifRpc", [](TestCase &tc)
    {
        tc.Run("Rumble February SIF buffer exchange owns IOP memory and resets", [](TestCase &t)
        {
            TestEnv env;
            std::string error;
            t.IsTrue(PS2IopTransport::configureForTesting(&env.runtime,
                {"SLUS_201.74", 0x100008u, 0x2aac3a88u}, &error), "configure exact February build");
            constexpr uint32_t packet = 0x22000u;
            ps2_syscalls::SifInitRpc(env.rdram.data(), &env.ctx, &env.runtime);
            auto sendRegister = [&](uint32_t index, uint32_t value)
            {
                writeGuestU32(env.rdram.data(), packet + 16, index);
                writeGuestU32(env.rdram.data(), packet + 20, value);
                setRegU32(env.ctx, 4, 0x80000001u);
                setRegU32(env.ctx, 5, packet);
                setRegU32(env.ctx, 6, 24);
                setRegU32(env.ctx, 7, 0);
                setRegU32(env.ctx, 8, 0);
                setRegU32(env.ctx, 9, 0);
                ps2_syscalls::sceSifSendCmd(env.rdram.data(), &env.ctx, &env.runtime);
            };
            auto readRegister = [&](uint32_t index)
            {
                setRegU32(env.ctx, 4, index);
                ps2_stubs::sceSifGetSreg(env.rdram.data(), &env.ctx, &env.runtime);
                return getRegU32Result(env.ctx, 2);
            };
            sendRegister(30, 0x40000);
            t.Equals(readRegister(31), 0u, "wait until EE supplies size");
            sendRegister(31, 0x10000);
            const uint32_t iopBuffer = readRegister(30);
            t.Equals(readRegister(31), 0x100000u, "module advertises its one MiB buffer");
            t.Equals(iopBuffer & 63u, 0u, "buffer is aligned");
            t.IsTrue(ps2_stubs::isSifIopHeapRange(iopBuffer, 0x100000), "buffer is owned IOP storage");
            writeGuestU32(env.rdram.data(), 0x30000, 0x87654321u);
            t.IsTrue(ps2_stubs::copySifMemory(env.rdram.data(), iopBuffer, 0x30000, 4), "EE to IOP transfer");
            uint32_t stored = 0;
            t.IsTrue(ps2_stubs::readSifIopHeap(iopBuffer, &stored, 4), "read actual IOP allocation");
            t.Equals(stored, 0x87654321u, "IOP receives payload");
            ps2_syscalls::SifInitRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.IsTrue(ps2_stubs::readSifIopHeap(iopBuffer, &stored, 4), "repeated EE RPC init must preserve the running IOP service");
            t.Equals(stored, 0x87654321u, "RPC initialization does not discard audio data");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0), 0u, "IOP transfer cannot alias EE address zero");
            PS2IopTransport::reset(&env.runtime);
            t.IsFalse(ps2_stubs::readSifIopHeap(iopBuffer, &stored, 4), "reset frees owned IOP buffer");
            ps2_stubs::resetSifState();
            sendRegister(30, 0x40000);
            sendRegister(31, 1);
            t.Equals(readRegister(31), 1u, "EE allocation failure preserves failure protocol");
        });

        tc.Run("Rumble retail owns handshake buffers without inheriting February commands", [](TestCase &t)
        {
            TestEnv env;
            const uint32_t iop = initRumbleTransport(env, 0x5720d8d8);
            t.Equals(iop & 63u, 0u, "retail allocation is 64-byte aligned");
            t.IsTrue(ps2_stubs::isSifIopHeapRange(iop, 0x100000), "retail owns the advertised MiB");
            prepareRumbleControl(env, iop);
            env.rdram[0x30040] = 255; // Unknown command mixed with controls.
            t.IsTrue(ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0),
                "transfer the five-command payload into retail IOP memory");
            const auto result = PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            t.IsTrue(result.handled, "retail profile observes its control packet");
            t.IsFalse(result.success, "unimplemented retail sound remains unsupported");
            t.IsTrue(result.eeReplies.empty(), "no fabricated control ACK or status");
            env.rdram[0x2201d] = 6;
            env.rdram[0x2201f] = 4;
            const auto movie = PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                {0, {0x22000, 64}, {}, 0});
            t.IsTrue(movie.success, "verified retail movie-open command is accepted");
            t.Equals(movie.eeReplies.size(), size_t(1), "open returns its own command acknowledgement");
            PS2IopTransport::reset(&env.runtime);
            uint32_t word = 0;
            t.IsFalse(ps2_stubs::readSifIopHeap(iop, &word, sizeof(word)), "retail reset frees owned memory");
        });

        tc.Run("Rumble retail sound tables validate relocation and own two retained payloads", [](TestCase &t)
        {
            TestEnv env;
            const auto iop = initRumbleTransport(env, 0x5720d8d8);
            auto metric = [&](std::string_view name) -> uint64_t {
                for (const auto &service : env.runtime.iopDebugSnapshot().services)
                    for (const auto &entry : service.metrics)
                        if (entry.name == name) return entry.value;
                return 0;
            };
            // Synthetic Cshd resource: 64-byte resource header, one bank,
            // one 36-byte descriptor; padding is outside the 48-byte table.
            auto prepare = [&]() {
                std::memset(env.rdram.data() + 0x22000, 0, 64);
                std::memset(env.rdram.data() + 0x30000, 0, 128);
                writeGuestU32(env.rdram.data(), 0x22010, 0x30000);
                writeGuestU32(env.rdram.data(), 0x22014, 128);
                env.rdram[0x2201c] = 2;
                env.rdram[0x2201d] = 2;
                env.rdram[0x2201e] = 6;
                writeGuestU32(env.rdram.data(), 0x22020, iop + 0x1000);
                writeGuestU32(env.rdram.data(), 0x30000, 0x30040);
                writeGuestU32(env.rdram.data(), 0x3001c, 0x43736864);
                writeGuestU32(env.rdram.data(), 0x30024, 48);
                writeGuestU32(env.rdram.data(), 0x30040, 0x00010007);
                writeGuestU32(env.rdram.data(), 0x30044, 0x00010032);
                writeGuestU32(env.rdram.data(), 0x30048, 12);
                env.rdram[0x3004c] = 128;
            };
            auto send = [&]() {
                ps2_stubs::copySifMemory(env.rdram.data(), iop + 0x1000, 0x30000, 128);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, 128}, iop + 0x1000});
            };
            prepare();
            writeGuestU32(env.rdram.data(), 0x30000, 0x2ffff);
            t.IsFalse(send().success, "reject payload pointer before source");
            prepare();
            writeGuestU32(env.rdram.data(), 0x30048, 0xfffffff0);
            t.IsFalse(send().success, "reject wrapped descriptor extent");
            prepare();
            writeGuestU32(env.rdram.data(), 0x30024, 96);
            t.IsFalse(send().success, "reject payload beyond transfer");
            prepare();
            env.rdram[0x30040] = 6;
            t.IsFalse(send().success, "reject unknown table version");
            t.Equals(metric("sound_table_count"), uint64_t(0), "invalid packets retain nothing");
            prepare();
            const auto first = send();
            t.IsTrue(first.success, "verified table retained before acknowledgement");
            t.Equals(first.eeReplies.size(), size_t(1), "only incoming transfer ACK, no invented status event");
            if (!first.eeReplies.empty()) {
                t.Equals(unsigned(first.eeReplies[0].packet[0x1c]), 3u, "ACK state");
                t.Equals(unsigned(first.eeReplies[0].packet[0x1e]), 6u, "ACK original slot");
            }
            t.Equals(metric("sound_table_count"), uint64_t(1), "one table retained");
            t.Equals(metric("sound_table_0_bytes"), uint64_t(48), "exclude transfer padding");
            t.Equals(metric("sound_table_0_banks"), uint64_t(1), "validated bank count");
            t.Equals(metric("sound_table_0_descriptors"), uint64_t(1), "validated descriptor count");
            const auto digest = metric("sound_table_0_hash");
            // Reuse both transfer buffers. The first table must own its bytes.
            prepare();
            env.rdram[0x3004c] = 129;
            t.IsTrue(send().success, "second table retained in next free slot");
            t.Equals(metric("sound_table_0_hash"), digest, "first table survives source and IOP buffer overwrite");
            t.IsTrue(metric("sound_table_1_hash") != digest, "second table has independent content");
            t.IsFalse(send().success, "full table slots stay unsupported rather than silently discarding data");
            t.Equals(metric("sound_table_count"), uint64_t(2), "retention bounded to two tables");
            PS2IopTransport::reset(&env.runtime);
            initRumbleTransport(env, 0x5720d8d8);
            t.Equals(metric("sound_table_count"), uint64_t(0), "module reset discards owned tables");
        });

        tc.Run("Rumble retail bank pairing retains samples and registers variants atomically", [](TestCase &t)
        {
            TestEnv env;
            const auto iop = initRumbleTransport(env, 0x5720d8d8);
            auto metric = [&](std::string_view name) -> uint64_t {
                for (const auto &service : env.runtime.iopDebugSnapshot().services)
                    for (const auto &entry : service.metrics)
                        if (entry.name == name) return entry.value;
                return 0;
            };
            auto word = [](std::vector<uint8_t> &v, unsigned offset, uint32_t value) {
                for (unsigned i = 0; i < 4; ++i) v[offset + i] = uint8_t(value >> (i * 8));
            };
            auto send = [&](uint8_t kind, uint32_t tag, uint32_t identity, const std::vector<uint8_t> &payload) {
                const uint32_t size = (64 + uint32_t(payload.size()) + 63u) & ~63u;
                const uint32_t destination = kind == 1 ? iop : iop + 0x1000;
                std::memset(env.rdram.data() + 0x22000, 0, 64);
                std::memset(env.rdram.data() + 0x30000, 0, size);
                writeGuestU32(env.rdram.data(), 0x22010, 0x30000);
                writeGuestU32(env.rdram.data(), 0x22014, size);
                env.rdram[0x2201c] = 2; env.rdram[0x2201d] = kind; env.rdram[0x2201e] = 5;
                writeGuestU32(env.rdram.data(), 0x22020, destination);
                writeGuestU32(env.rdram.data(), 0x30000, 0x30040);
                writeGuestU32(env.rdram.data(), 0x3001c, tag);
                writeGuestU32(env.rdram.data(), 0x30020, identity);
                writeGuestU32(env.rdram.data(), 0x30024, uint32_t(payload.size()));
                std::copy(payload.begin(), payload.end(), env.rdram.begin() + 0x30040);
                ps2_stubs::copySifMemory(env.rdram.data(), destination, 0x30000, size);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, size}, destination});
            };
            std::vector<uint8_t> header(48), body(32), table(120);
            word(header, 0, 2); header[4] = 2; word(header, 12, 32);
            word(header, 16, 24); header[24] = 1; // program zero present, program one absent
            body[0] = body[16] = 12; body[1] = 6; body[17] = 3; // observed loop markers
            body[2] = 0x8f;
            word(table, 0, 0x00010007); word(table, 4, 0x00030032); word(table, 8, 12);
            for (unsigned i = 0; i < 3; ++i) {
                table[12 + i * 36] = i == 2 ? 129 : 128;
                table[16 + i * 36] = 7; table[17 + i * 36] = 6;
            }
            table[14 + 2 * 36] = 1; // real track banks register absent program slots too
            t.IsFalse(send(1, 0x43766b62, 50, body).success, "body without header is not acknowledged");
            auto badHeader = header;
            word(badHeader, 16, 0xfffffff0);
            t.IsFalse(send(0, 0x43766b68, 50, badHeader).success, "reject invalid program extent");
            const auto acceptedHeader = send(0, 0x43766b68, 50, header);
            t.IsTrue(acceptedHeader.success, "retain valid header before releasing its source");
            t.Equals(metric("bank_header_pending"), uint64_t(1), "header remains pending");
            t.Equals(metric("sound_bank_count"), uint64_t(0), "header alone is not a loaded bank");
            t.IsFalse(send(0, 0x43766b68, 51, header).success, "do not overwrite an unpaired header");
            t.IsFalse(send(1, 0x43766b62, 51, body).success, "mismatched body preserves pending pair");
            t.IsFalse(send(1, 0x43766b62, 50, body).success, "bank cannot register without a sound table");
            t.IsTrue(send(2, 0x43736864, 1, table).success, "retain matching bank descriptors");
            auto badBody = body;
            badBody[17] = 2;
            t.IsFalse(send(1, 0x43766b62, 50, badBody).success, "unterminated sample does not release body");
            badBody = body; badBody[1] = 2;
            t.IsFalse(send(1, 0x43766b62, 50, badBody).success, "loop end requires a loop-start marker");
            badBody = body; badBody[0] = 0x5c;
            t.IsFalse(send(1, 0x43766b62, 50, badBody).success, "unsupported predictor is not accepted");
            t.Equals(metric("bank_allocated_bytes"), uint64_t(0), "failed pairs consume no sound memory");
            t.Equals(metric("sound_definition_count"), uint64_t(0), "failed pairs register no definitions");
            const auto loaded = send(1, 0x43766b62, 50, body);
            t.IsTrue(loaded.success, "matching bank data owned and registered");
            t.Equals(loaded.eeReplies.size(), size_t(1), "IOP transfer completion adds only the command ACK");
            if (!loaded.eeReplies.empty()) {
                t.Equals(unsigned(loaded.eeReplies[0].packet[0x1c]), 3u, "incoming ACK state");
                t.Equals(unsigned(loaded.eeReplies[0].packet[0x1e]), 5u, "incoming ACK slot");
            }
            t.Equals(metric("bank_header_pending"), uint64_t(0), "pair consumes pending header");
            t.Equals(metric("sound_bank_count"), uint64_t(1), "one bank loaded");
            t.Equals(metric("sound_bank_0_id"), uint64_t(50), "retain bank identity");
            t.Equals(metric("sound_bank_0_bytes"), uint64_t(32), "retain exact sample data without padding");
            t.Equals(metric("sound_bank_0_samples"), uint64_t(1), "retain unique sample extent");
            t.Equals(metric("sound_bank_0_loops"), uint64_t(1), "preserve loop metadata");
            t.Equals(metric("bank_allocated_bytes"), uint64_t(64), "original sound allocation alignment");
            t.Equals(metric("sound_definition_count"), uint64_t(2), "sound IDs share definitions across variants");
            t.Equals(metric("sound_variant_count"), uint64_t(3), "absent program variant is registered without inventing samples");
            const auto hash = metric("sound_bank_0_hash");
            std::memset(env.rdram.data() + 0x30000, 0, 128);
            ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 128);
            t.Equals(metric("sound_bank_0_hash"), hash, "owned samples survive real base-buffer reuse");
            t.IsFalse(send(0, 0x43766b68, 50, header).success, "duplicate bank requires unsupported unload lifecycle");
            t.Equals(metric("sound_bank_0_hash"), hash, "sample storage survives both transfer-buffer overwrites");
            PS2IopTransport::reset(&env.runtime);
            initRumbleTransport(env, 0x5720d8d8);
            t.Equals(metric("sound_bank_count"), uint64_t(0), "module reset frees banks");
            t.Equals(metric("sound_definition_count"), uint64_t(0), "module reset clears registration");
        });

        tc.Run("Rumble silent diagnostic preserves transfer release and close ownership without PCM", [](TestCase &t)
        {
            struct Flag {
                std::string old;
                bool existed = std::getenv("PS2_RUMBLE_DEV_NO_AUDIO") != nullptr;
                static void set(const char *v) {
#ifdef _WIN32
                    _putenv_s("PS2_RUMBLE_DEV_NO_AUDIO", v);
#else
                    if (*v) setenv("PS2_RUMBLE_DEV_NO_AUDIO", v, 1); else unsetenv("PS2_RUMBLE_DEV_NO_AUDIO");
#endif
                }
                Flag() { if (existed) old = std::getenv("PS2_RUMBLE_DEV_NO_AUDIO"); set("1"); }
                ~Flag() { set(existed ? old.c_str() : ""); }
            } flag;
            TestEnv env;
            const auto iop = initRumbleTransport(env, 0x5720d8d8);
            auto metric = [&](std::string_view name) -> uint64_t {
                for (const auto &service : env.runtime.iopDebugSnapshot().services)
                    for (const auto &entry : service.metrics) if (entry.name == name) return entry.value;
                return 0;
            };
            auto send = [&](unsigned size = 0, uint32_t dest = 0) {
                if (size) ps2_stubs::copySifMemory(env.rdram.data(), dest, 0x30000, size);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, size}, dest});
            };
            auto packet = [&](uint8_t kind, uint8_t sub = 0) {
                std::memset(env.rdram.data() + 0x22000, 0, 64);
                env.rdram[0x2201c] = 2; env.rdram[0x2201d] = kind;
                env.rdram[0x2201e] = 7; env.rdram[0x2201f] = sub;
            };
            auto acknowledge = [&](uint8_t slot) {
                packet(5); env.rdram[0x2201c] = 3; env.rdram[0x2201e] = slot; return send();
            };
            auto batch = [&](std::initializer_list<uint8_t> ops) {
                std::memset(env.rdram.data() + 0x30000, 0, 0xcc0);
                prepareRumbleControl(env, iop);
                std::memset(env.rdram.data() + 0x30040, 0, 0xc80);
                writeGuestU32(env.rdram.data(), 0x30000, uint32_t(ops.size()));
                unsigned offset = 0x30040;
                for (auto op : ops) { env.rdram[offset] = op; offset += 64; }
                return send(0xcc0, iop);
            };
            t.Equals(metric("diagnostic_sound_disabled"), uint64_t(1), "explicit mode enabled");
            // Synthetic invalid sound payload: discard in diagnostic mode,
            // never decode it or allocate a real bank/voice.
            for (uint8_t kind : {0, 1, 2, 4}) {
                packet(kind); writeGuestU32(env.rdram.data(), 0x22014, 128);
                writeGuestU32(env.rdram.data(), 0x22020, iop + 0x1000);
                std::memset(env.rdram.data() + 0x30000, 0xff, 128);
                t.IsTrue(send(128, iop + 0x1000).success, "silently retire resource transfer");
            }
            auto result = batch({23, 24, 27, 28, 32, 33});
            t.IsTrue(result.success && result.eeReplies.size() == 2, "known sound operations complete without a sink");
            t.Equals(env.rdram[0x40040], uint8_t(8), "voiceover transfer released");
            t.Equals(env.rdram[0x40080], uint8_t(2), "silent speech completes");
            t.IsFalse(batch({27}).success, "pending status retains ownership");
            t.IsTrue(acknowledge(result.eeReplies.back().packet[0x1e]).success, "retire status");
            t.Equals(metric("sound_bank_count"), uint64_t(0), "no parsed banks");
            t.Equals(metric("bank_allocated_bytes"), uint64_t(0), "no retained sound data");
            t.Equals(env.runtime.audioBackend().activePcmVoiceMask(), uint64_t(0), "no active PCM voices");
            // Both independent FIFO protocols must work without real playback.
            for (bool music : {true, false}) {
                packet(6, music ? 2 : 4); t.IsTrue(send().success, "open silent FIFO");
                packet(music ? 3 : 7);
                writeGuestU32(env.rdram.data(), 0x22014, 128);
                writeGuestU32(env.rdram.data(), 0x22020, iop + 0x1000);
                std::memset(env.rdram.data() + 0x30000, 0xff, 128);
                writeGuestU32(env.rdram.data(), 0x30004, 128);
                t.IsTrue(send(128, iop + 0x1000).success, "retain only FIFO header");
                t.Equals(metric(music ? "music_queued_bytes" : "movie_queued_bytes"), uint64_t(64), "no ADPCM payload retained");
                result = batch({uint8_t(music ? 1 : 11)});
                t.IsTrue(result.success, "start silent stream");
                t.Equals(env.rdram[0x40040], uint8_t(music ? 6 : 12), "release consumed input");
                t.IsTrue(acknowledge(result.eeReplies.back().packet[0x1e]).success, "retire stream status");
                result = batch({uint8_t(music ? 9 : 14)});
                t.IsTrue(result.success && result.eeReplies.size() == 2, "serialized stream close");
                const auto slot = result.eeReplies.back().packet[0x1e];
                t.IsFalse(acknowledge((slot + 1) & 7).success, "status cannot retire before close");
                auto closed = acknowledge(slot);
                t.IsTrue(closed.success && closed.eeReplies.size() == 1, "close ACK releases deferred status");
                t.Equals(env.rdram[0x40040], uint8_t(music ? 7 : 13), "close completion event");
                t.IsTrue(acknowledge(closed.eeReplies.back().packet[0x1e]).success, "retire close status");
                t.Equals(metric(music ? "music_staged_frames" : "movie_staged_frames"), uint64_t(0), "no audio frames decoded");
            }
            t.IsFalse(batch({255}).success, "unknown protocol remains visible");
            // Environment scope is read per service, and February is untouched.
            TestEnv prototype;
            initRumbleTransport(prototype);
            for (const auto &service : prototype.runtime.iopDebugSnapshot().services)
                for (const auto &entry : service.metrics)
                    if (entry.name == "diagnostic_sound_disabled") t.Equals(entry.value, uint64_t(0), "retail-only diagnostic");
        });

        tc.Run("Rumble retail tornado layers preserve position lifetime and atomic ownership", [](TestCase &t)
        {
            TestEnv env;
            const auto iop = initRumbleTransport(env, 0x5720d8d8);
            auto metric = [&](std::string_view name) -> uint64_t {
                for (const auto &service : env.runtime.iopDebugSnapshot().services)
                    for (const auto &entry : service.metrics)
                        if (entry.name == name) return entry.value;
                return 0;
            };
            auto word = [](std::vector<uint8_t> &v, unsigned offset, uint32_t value) {
                for (unsigned i = 0; i < 4; ++i) v[offset + i] = uint8_t(value >> (i * 8));
            };
            auto send = [&](uint8_t kind, uint32_t tag, uint32_t identity, const std::vector<uint8_t> &payload) {
                const uint32_t size = (64 + uint32_t(payload.size()) + 63u) & ~63u;
                const uint32_t destination = kind == 1 ? iop : iop + 0x1000;
                std::memset(env.rdram.data() + 0x22000, 0, 64);
                std::memset(env.rdram.data() + 0x30000, 0, size);
                writeGuestU32(env.rdram.data(), 0x22010, 0x30000);
                writeGuestU32(env.rdram.data(), 0x22014, size);
                env.rdram[0x2201c] = 2; env.rdram[0x2201d] = kind; env.rdram[0x2201e] = 5;
                writeGuestU32(env.rdram.data(), 0x22020, destination);
                writeGuestU32(env.rdram.data(), 0x30000, 0x30040);
                writeGuestU32(env.rdram.data(), 0x3001c, tag);
                writeGuestU32(env.rdram.data(), 0x30020, identity);
                writeGuestU32(env.rdram.data(), 0x30024, uint32_t(payload.size()));
                std::copy(payload.begin(), payload.end(), env.rdram.begin() + 0x30040);
                ps2_stubs::copySifMemory(env.rdram.data(), destination, 0x30000, size);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, size}, destination});
            };
            std::vector<uint8_t> header(72), body(64), table(84);
            word(header, 0, 2); header[4] = 2; word(header, 12, 64);
            word(header, 16, 24); word(header, 20, 48);
            for (unsigned i = 0; i < 2; ++i) {
                const unsigned program = 24 + i * 24;
                header[program] = 1;
                word(header, program + 14, 0x5fcf80ff); // tone ADSR1/2
                header[program + 19] = i ? 8 : 16; // pitch 0x800 / 0x1000
                word(header, program + 20, i * 32);
                std::fill(body.begin() + i * 32, body.begin() + (i + 1) * 32, 0x11);
                body[i * 32] = body[i * 32 + 16] = 0;
                body[i * 32 + 1] = 6; body[i * 32 + 17] = 3;
            }
            word(table, 0, 0x00010007); word(table, 4, 0x00020032); word(table, 8, 12);
            for (unsigned i = 0; i < 2; ++i) {
                table[12 + i * 36] = uint8_t(128 + i); table[14 + i * 36] = uint8_t(i);
                table[16 + i * 36] = 7; table[17 + i * 36] = 6;
            }
            table[20] = 12; table[56] = 10;
            t.IsTrue(send(2, 0x43736864, 1, table).success, "register sound aliases");
            t.IsTrue(send(0, 0x43766b68, 50, header).success, "retain two program headers");
            t.IsTrue(send(1, 0x43766b62, 50, body).success, "own independent non-looping samples");

            auto ack = [&](const ps2x::iop::SifCommandResult &result) {
                if (!result.success || result.eeReplies.size() != 2) throw std::runtime_error("missing tornado status");
                env.rdram[0x2201c] = 3; env.rdram[0x2201e] = result.eeReplies.back().packet[0x1e];
                t.IsTrue(PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {}, 0}).success, "ack tornado status");
            };
            auto command = [&](uint8_t active, int32_t x = 0, uint8_t tail = 0, uint8_t opcode = 27) {
                std::memset(env.rdram.data() + 0x30000, 0, 0xcc0);
                prepareRumbleControl(env, iop);
                std::memset(env.rdram.data() + 0x30040, 0, 0xc80);
                writeGuestU32(env.rdram.data(), 0x30000, tail ? 3 : 2);
                env.rdram[0x30040] = 31; env.rdram[0x30041] = 1;
                env.rdram[0x30080] = opcode; env.rdram[0x30081] = active;
                writeGuestU32(env.rdram.data(), 0x30084, uint32_t(x));
                env.rdram[0x300c0] = tail;
                // Identity listener matrix; ignore environment selection.
                env.rdram[0x30c7c] = 4; env.rdram[0x30c7d] = 1;
                for (unsigned a = 0; a < 3; ++a) writeGuestU32(env.rdram.data(), 0x30c58 + a * 16, 0x10000);
                ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            };
            auto &audio = env.runtime.audioBackend();
            t.IsFalse(command(1).success, "unavailable sink retains the whole effect");
            t.Equals(metric("tornado_commands"), uint64_t(0), "sink rejection preserves ownership");
            audio.setAudioReady(true);
            t.IsFalse(command(1, 0, 255).success, "invalid trailing command cannot start any layer");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "failed batch leaves no partial playback");
            auto result = command(1);
            t.IsTrue(result.success, "start four original layers");
            if (!result.success) return;
            t.Equals(audio.activePcmVoiceMask(), uint64_t(15) << 24, "four distinct owners");
            t.Equals(metric("reverb_voice_mask"), uint64_t(12) << 24, "background dry, positional pair wet");
            t.IsFalse(command(1).success, "pending status cannot double-start");
            ack(result);
            std::array<int16_t, 2> pcm{};
            t.Equals(audio.readPcmVoices(pcm.data(), 1), 1u, "original sample data is audible");
            // Independent integer reference: first ADSR step14336 makes
            // sample1792; gains5056 and4346 twice, products shifted15.
            t.Equals(pcm[0], int16_t(750), "centered four-layer gain");
            t.Equals(pcm[1], pcm[0], "balanced stereo at listener");
            result = command(1, 0x10000);
            t.IsTrue(result.success, "update spatial layers without restarting background"); ack(result);
            t.Equals(audio.activePcmVoiceMask(), uint64_t(15) << 24, "updates preserve all owners");
            audio.readPcmVoices(pcm.data(), 1);
            t.IsTrue(pcm[0] > pcm[1], "positive X pans using the original listener matrix");
            result = command(1, 0x40000);
            t.IsTrue(result.success, "outside range stops only positional layers"); ack(result);
            t.Equals(audio.activePcmVoiceMask(), uint64_t(3) << 24, "background survives distance cutoff");
            result = command(1);
            t.IsTrue(result.success, "audible return restarts positional pair"); ack(result);
            t.Equals(audio.activePcmVoiceMask(), uint64_t(15) << 24, "no leaked voices after range transition");
            audio.setAudioReady(false);
            t.IsFalse(command(0).success, "failed stop retains committed owners");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(15) << 24, "stop failure cannot partially mute");
            audio.setAudioReady(true);
            result = command(0);
            t.IsTrue(result.success, "explicit zero releases every tornado layer"); ack(result);
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "no voice leaked on effect end");
            result = command(1);
            t.IsTrue(result.success, "effect can start again"); ack(result);
            result = command(0, 0, 0, 25);
            t.IsTrue(result.success, "pause retires tornado ownership"); ack(result);
            t.Equals(metric("tornado_voice_0"), uint64_t(0), "pause clears dry owner");
            t.Equals(metric("tornado_voice_2"), uint64_t(0), "pause clears positional owner");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "pause stops all four sounds");
            result = command(1);
            t.IsTrue(result.success, "new explicit command can reacquire voices after pause"); ack(result);
            result = command(0, 0, 0, 17);
            t.IsTrue(result.success, "level close releases voices before banks"); ack(result);
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "no dangling samples after level close");
            result = command(1);
            t.IsTrue(result.success, "missing aliases follow original no-op lookup"); ack(result);
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "missing aliases fabricate no playback");
        });

        tc.Run("Rumble retail independent bank sounds resolve aliases and commit voices atomically", [](TestCase &t)
        {
            TestEnv env;
            const auto iop = initRumbleTransport(env, 0x5720d8d8);
            auto metric = [&](std::string_view name) -> uint64_t {
                for (const auto &service : env.runtime.iopDebugSnapshot().services)
                    for (const auto &entry : service.metrics)
                        if (entry.name == name) return entry.value;
                return 0;
            };
            auto word = [](std::vector<uint8_t> &v, unsigned offset, uint32_t value) {
                for (unsigned i = 0; i < 4; ++i) v[offset + i] = uint8_t(value >> (i * 8));
            };
            auto send = [&](uint8_t kind, uint32_t tag, uint32_t identity, const std::vector<uint8_t> &payload) {
                const uint32_t size = (64 + uint32_t(payload.size()) + 63u) & ~63u;
                const uint32_t destination = kind == 1 ? iop : iop + 0x1000;
                std::memset(env.rdram.data() + 0x22000, 0, 64);
                std::memset(env.rdram.data() + 0x30000, 0, size);
                writeGuestU32(env.rdram.data(), 0x22010, 0x30000);
                writeGuestU32(env.rdram.data(), 0x22014, size);
                env.rdram[0x2201c] = 2; env.rdram[0x2201d] = kind; env.rdram[0x2201e] = 5;
                writeGuestU32(env.rdram.data(), 0x22020, destination);
                writeGuestU32(env.rdram.data(), 0x30000, 0x30040);
                writeGuestU32(env.rdram.data(), 0x3001c, tag);
                writeGuestU32(env.rdram.data(), 0x30020, identity);
                writeGuestU32(env.rdram.data(), 0x30024, uint32_t(payload.size()));
                std::copy(payload.begin(), payload.end(), env.rdram.begin() + 0x30040);
                ps2_stubs::copySifMemory(env.rdram.data(), destination, 0x30000, size);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, size}, destination});
            };
            std::vector<uint8_t> header(72), body(64), table(120);
            word(header, 0, 2); header[4] = 2; word(header, 12, 64);
            word(header, 16, 24); word(header, 20, 48);
            for (unsigned i = 0; i < 2; ++i) {
                const unsigned program = 24 + i * 24;
                header[program] = 1;
                word(header, program + 14, 0x5fcf80ff); // tone ADSR1/2
                header[program + 19] = i ? 8 : 16; // pitch 0x800 / 0x1000
                word(header, program + 20, i * 32);
                std::fill(body.begin() + i * 32, body.begin() + (i + 1) * 32, i ? 0x88 : 0x11);
                body[i * 32] = body[i * 32 + 16] = 0;
                body[i * 32 + 1] = 0; body[i * 32 + 17] = 1;
            }
            word(table, 0, 0x00010007); word(table, 4, 0x00030032); word(table, 8, 12);
            for (unsigned i = 0; i < 2; ++i) {
                table[12 + i * 36] = 128; table[14 + i * 36] = uint8_t(i);
                table[16 + i * 36] = 7; table[17 + i * 36] = 6;
            }
            table[20] = 70; table[22] = 71; // two aliases for one definition
            table[84] = 130; table[88] = 7; table[89] = 6; table[92] = 43;
            word(table, 104, 0x10000); word(table, 108, 0x10000); // near0, far65536, linear attenuation
            t.IsTrue(send(2, 0x43736864, 1, table).success, "register sound aliases");
            t.IsTrue(send(0, 0x43766b68, 50, header).success, "retain two program headers");
            t.IsTrue(send(1, 0x43766b62, 50, body).success, "own independent non-looping samples");
            auto control = [&](unsigned alias, int category = -1, uint8_t second = 0, uint8_t active = 1) {
                std::memset(env.rdram.data() + 0x30000, 0, 0xcc0);
                prepareRumbleControl(env, iop);
                std::memset(env.rdram.data() + 0x30040, 0, 0xc80);
                writeGuestU32(env.rdram.data(), 0x30000, second ? 2 : 1);
                env.rdram[0x30040] = 33; env.rdram[0x30041] = active;
                env.rdram[0x30042] = uint8_t(alias); env.rdram[0x30043] = uint8_t(alias >> 8);
                env.rdram[0x30044] = uint8_t(category); env.rdram[0x30080] = second;
                ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            };
            auto ack = [&](const ps2x::iop::SifCommandResult &result) {
                if (result.eeReplies.size() != 2) throw std::runtime_error("missing preview status");
                env.rdram[0x2201c] = 3; env.rdram[0x2201e] = result.eeReplies.back().packet[0x1e];
                t.IsTrue(PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {}, 0}).success, "ack preview status");
            };
            auto &audio = env.runtime.audioBackend();
            t.IsFalse(control(70).success, "unavailable output cannot advance variant or consume sound");
            audio.setAudioReady(true);
            t.IsFalse(control(70, -1, 255).success, "unsupported second command rejects the entire sound batch");
            t.IsFalse(control(70, 1).success, "category-controlled preview needs its update/release lifecycle");
            t.IsFalse(control(72).success, "unresolved alias cannot substitute another sample");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "rejected commands create no audible voice");
            t.Equals(metric("bank_voice_commands"), uint64_t(0), "rejected batches leave command state untouched");
            t.IsTrue(audio.beginStereoStream(22050), "start independent music output");
            const int16_t music[] = {123, 456};
            t.IsTrue(audio.queueStereoStream(music, 1), "stage music before one-shot");
            auto result = control(70);
            t.IsTrue(result.success, "play resolved bank sound");
            t.Equals(metric("bank_voice_last_frames"), uint64_t(112), "first multi-variant selection advances to program one");
            t.Equals(metric("bank_voice_last_pcm_hash"), uint64_t(0x9afc93bb62ef7ad9ull), "native pitch/envelope PCM matches Python synthetic reference");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "bank voice uses core one");
            t.IsFalse(control(70).success, "pending status prevents duplicate playback");
            t.Equals(metric("bank_voice_commands"), uint64_t(1), "no repeated sound while pending");
            std::array<int16_t, 2> output{};
            t.Equals(audio.readPcmVoices(output.data(), 1), 1u, "pull one-shot PCM");
            t.Equals(output[0], int16_t(-7168), "original gain and envelope applied");
            t.Equals(output[1], output[0], "independent preview routes equally to both channels");
            t.Equals(audio.readStereoStream(output.data(), 1), 1u, "one-shot preserves queued music");
            t.Equals(output[0], int16_t(123), "music samples unchanged");
            ack(result);
            result = control(71);
            t.IsTrue(result.success, "second alias shares the same variant sequence");
            t.Equals(metric("bank_voice_last_frames"), uint64_t(56), "second selection wraps to original-rate program zero");
            t.Equals(audio.activePcmVoiceMask(), (uint64_t(1) << 24) | (uint64_t(1) << 25), "independent sounds can overlap");
            ack(result);
            result = control(0, 0, 0, 0);
            t.IsTrue(result.success, "stop-selected-preview has no independent-voice side effect");
            t.Equals(audio.activePcmVoiceMask(), (uint64_t(1) << 24) | (uint64_t(1) << 25), "independent voice lifetime is preserved");
            ack(result);
            std::vector<int16_t> tail(224);
            t.Equals(audio.readPcmVoices(tail.data(), 112), 111u, "finite samples stop exactly at their end");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "completed voices release owned PCM");
            result = control(70);
            t.IsTrue(result.success, "completed core-one voice can be reused");
            ack(result);
            auto sparseHeader = header;
            word(sparseHeader, 20, 0);
            std::vector<uint8_t> sparseTable(84);
            word(sparseTable, 0, 0x00010007); word(sparseTable, 4, 0x00020033);
            word(sparseTable, 8, 12);
            sparseTable[12] = 129; sparseTable[14] = 0;
            sparseTable[16] = 7; sparseTable[17] = 6; sparseTable[20] = 72;
            std::copy_n(sparseTable.data() + 12, 36, sparseTable.data() + 48);
            sparseTable[50] = 1; // First selection advances to this empty program.
            t.IsTrue(send(2, 0x43736864, 2, sparseTable).success, "retain sparse bank descriptor table");
            t.IsTrue(send(0, 0x43766b68, 51, sparseHeader).success, "retain sparse program directory");
            t.IsTrue(send(1, 0x43766b62, 51, body).success, "register variant targeting an absent program");
            const auto beforeAbsent = audio.activePcmVoiceMask();
            const auto commandsBeforeAbsent = metric("bank_voice_commands");
            t.IsFalse(control(72).success, "absent program playback is not interpreted as header sample data");
            t.Equals(audio.activePcmVoiceMask(), beforeAbsent, "absent program leaves existing voices intact");
            t.Equals(metric("bank_voice_commands"), commandsBeforeAbsent, "refused absent program cannot commit playback state");
            audio.stopPcmVoices();
            auto shot = [&](uint16_t alias, uint32_t x, unsigned count = 1, uint8_t extra = 0, uint32_t gain = 48) {
                std::memset(env.rdram.data() + 0x30000, 0, 0xcc0);
                prepareRumbleControl(env, iop);
                std::memset(env.rdram.data() + 0x30040, 0, 0xc80);
                writeGuestU32(env.rdram.data(), 0x30000, 2 + count + unsigned(extra != 0));
                env.rdram[0x30040] = 31; env.rdram[0x30041] = 1;
                env.rdram[0x30080] = 4;
                for (unsigned i = 0; i < count; ++i) {
                    const auto address = 0x300c0 + i * 64;
                    env.rdram[address] = 26;
                    env.rdram[address + 2] = uint8_t(alias);
                    env.rdram[address + 3] = uint8_t(alias >> 8);
                    writeGuestU32(env.rdram.data(), address + 4, x);
                    writeGuestU32(env.rdram.data(), address + 16, gain);
                }
                if (extra) env.rdram[0x300c0 + count * 64] = extra;
                ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            };
            audio.setAudioReady(false);
            t.IsFalse(shot(70, 0, 2).success, "unavailable sink retains positional shots");
            audio.setAudioReady(true);
            t.IsFalse(shot(70, 0, 2, 255).success, "unknown tail rejects positional shots atomically");
            t.IsFalse(shot(70, 0, 2, 17).success, "mixed shot and bulk stop preserves ordered work for later support");
            t.Equals(metric("positional_shot_rng_cursor"), uint64_t(20), "rejections do not advance RNG");
            t.Equals(metric("positional_shot_requests"), uint64_t(0), "rejections do not commit requests");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "rejections create no partial shot playback");
            t.IsTrue(audio.queueStereoStream(music, 1), "stage independent music before spatial shots");
            result = shot(70, 0, 2);
            t.IsTrue(result.success, "two original positional sounds can start together");
            t.Equals(metric("positional_shot_requests"), uint64_t(2), "both shot requests committed");
            t.Equals(metric("positional_shot_starts"), uint64_t(2), "both finite sounds started");
            // Python reference: Park-Miller seed modulo 2^31-1, followed by
            // cyclic lag-3 unsigned additions. Draws1/2 yield57993/54053 Q16.
            t.Equals(metric("positional_shot_last_pitch"), uint64_t(54053), "pitch matches independent Python reference");
            t.Equals(audio.activePcmVoiceMask(), (uint64_t(1) << 24) | (uint64_t(1) << 25), "shots allocate distinct core-one voices");
            t.Equals(metric("positional_emitters"), uint64_t(0), "one-shots do not register persistent emitters");
            t.IsFalse(shot(70, 0).success, "pending reply cannot replay positional shots");
            t.Equals(metric("positional_shot_rng_cursor"), uint64_t(18), "pending reply cannot consume another random draw");
            t.Equals(audio.readPcmVoices(output.data(), 1), 1u, "finite spatial PCM is audible");
            t.IsTrue(output[0] != 0, "spatial shots contain real sample data");
            t.Equals(output[0], output[1], "centered positional shots have balanced gain");
            t.Equals(audio.readStereoStream(output.data(), 1), 1u, "spatial shots preserve music");
            t.Equals(output[1], int16_t(456), "music payload unchanged by positional playback");
            ack(result);
            std::vector<int16_t> shotTail(1024);
            // Program0 pitch3624 ends at64 frames; program1 pitch1689 ends
            // at136. One frame was already consumed above.
            t.Equals(audio.readPcmVoices(shotTail.data(), 512), 135u, "randomized pitch controls actual finite playback duration");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "finite shots finish without explicit stop");
            result = shot(70, 1, 22);
            t.IsTrue(result.success, "out-of-range sounds consume requests without allocating voices"); ack(result);
            t.Equals(metric("positional_shot_last_pitch"), uint64_t(50825), "RNG wraps its ring at draw24 correctly");
            t.Equals(metric("positional_shot_starts"), uint64_t(2), "inaudible shots do not start samples");
            result = shot(73, 0);
            t.IsTrue(result.success, "original unresolved-alias path is a no-op"); ack(result);
            t.Equals(metric("positional_shot_requests"), uint64_t(25), "missing alias still consumes original random draw");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "no fabricated voice for absent alias");
            result = shot(0, 0);
            t.IsTrue(result.success, "alias zero follows original missing-alias no-op"); ack(result);
            result = shot(0x180, 0);
            t.IsTrue(result.success, "out-of-table alias follows original no-op"); ack(result);
            t.Equals(metric("positional_shot_starts"), uint64_t(2), "descriptor padding is never treated as an alias");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "invalid aliases cannot fabricate playback");
            using VoiceUpdate = ps2x::iop::PcmLoopVoiceUpdate;
            std::array<VoiceUpdate, 48> held{};
            for (unsigned slot = 24; slot < 47; ++slot) {
                auto &v = held[slot]; v.action = VoiceUpdate::Action::Start;
                v.samples = {512, -512}; v.repeats = true; v.loopStart = 0;
                v.pitch = 4096; v.left = v.right = 0x1000;
                v.adsr1 = 0; v.adsr2 = 0x1fc0;
            }
            t.IsTrue(audio.queuePcmVoiceBatch({}, held), "retain 23 independent looping voices");
            const uint64_t heldMask = ((uint64_t(1) << 23) - 1) << 24;
            t.IsFalse(shot(70, 0, 2).success, "enabled direct cues keep their core-zero reservation");
            t.Equals(metric("control_rejection_stage"), uint64_t(7), "capacity rejection identifies positional-shot preparation");
            t.Equals(audio.activePcmVoiceMask(), heldMask, "rejected batch cannot play its first shot partially");
            // Reproduce the race: 23 retained voices plus two simultaneous
            // effects. Level initialization disables the direct core-zero cue.
            prepareRumbleControl(env, iop);
            std::memset(env.rdram.data() + 0x30040, 0, 0xc80);
            writeGuestU32(env.rdram.data(), 0x30000, 1);
            env.rdram[0x30040] = 16; env.rdram[0x30041] = 7;
            env.rdram[0x30042] = 1; env.rdram[0x30044] = 1;
            ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
            result = PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            t.IsTrue(result.success, "initialize original shared voice pool"); ack(result);
            t.Equals(metric("general_voice_capacity"), uint64_t(48), "level init exposes both cores");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "level init retires previous core-one playback");
            t.IsTrue(audio.queuePcmVoiceBatch({}, held), "restore captured race occupancy after initialization");
            t.Equals(audio.activePcmVoiceMask(), heldMask, "captured race occupancy reproduced");
            result = shot(70, 0, 2);
            t.IsTrue(result.success, "48-voice pool admits both shots after 23 retained voices");
            if (!result.success) return; // Report the actual capacity failure before dependent checks.
            ack(result);
            t.Equals(audio.activePcmVoiceMask(), heldMask | (uint64_t(1) << 47) | 1,
                "new shots use both cores without replacing any held voice");
            result = shot(70, 0, 23);
            t.IsTrue(result.success, "all 48 original voice slots are usable"); ack(result);
            const uint64_t fullMask = (uint64_t(1) << 48) - 1;
            t.Equals(audio.activePcmVoiceMask(), fullMask, "shared pool owns all 48 distinct slots");
            const auto fullRequests = metric("positional_shot_requests");
            t.IsFalse(shot(70, 0).success, "unimplemented full-pool stealing never overwrites an active voice");
            t.Equals(metric("positional_shot_requests"), fullRequests, "full-pool rejection preserves random and variant transaction");
            t.Equals(metric("control_rejection_stage"), uint64_t(7), "full-pool failure retains the correct stage");
            t.Equals(audio.activePcmVoiceMask(), fullMask, "full pool remains intact after rejection");
            audio.readPcmVoices(shotTail.data(), 512);
            t.Equals(audio.activePcmVoiceMask(), heldMask, "finite shots on either core expire while loops survive");
            audio.stopPcmVoices();
            result = shot(70, 0); // Restore even variant parity for the emitter checks below.
            t.IsTrue(result.success, "completed voices can be allocated again"); ack(result);
            audio.readPcmVoices(shotTail.data(), 512);
            t.IsTrue(audio.queuePcmVoiceBatch({}, held), "retain unrelated loops during failed key-on");
            const auto sparseRequests = metric("positional_shot_requests");
            const auto sparseStarts = metric("positional_shot_starts");
            const auto sparseRandom = metric("positional_shot_rng_cursor");
            t.IsFalse(shot(72, 0, 2, 255).success, "invalid tail rolls back missing and present variants");
            audio.setAudioReady(false);
            t.IsFalse(shot(72, 0, 2).success, "sink failure rolls back staged empty-program selection too");
            audio.setAudioReady(true);
            t.Equals(metric("positional_shot_requests"), sparseRequests, "rejected sparse requests do not commit");
            t.Equals(metric("positional_shot_rng_cursor"), sparseRandom, "rejected sparse requests preserve RNG");
            result = shot(72, 0);
            t.IsTrue(result.success, "original empty-program key-on fails without rejecting the batch");
            if (!result.success) return;
            ack(result);
            t.Equals(metric("positional_shot_requests"), sparseRequests + 1, "empty sample consumes its request");
            t.Equals(metric("positional_shot_starts"), sparseStarts, "empty sample has no invented playback");
            t.Equals(audio.activePcmVoiceMask(), heldMask, "failed key-on releases reservation and preserves other owners");
            result = shot(72, 0);
            t.IsTrue(result.success, "empty selection advances so the next real variant plays"); ack(result);
            t.Equals(metric("positional_shot_starts"), sparseStarts + 1, "only the real sample starts");
            t.Equals(audio.activePcmVoiceMask(), heldMask | (uint64_t(1) << 47), "failed attempt leaked no voice slot");
            audio.readPcmVoices(shotTail.data(), 512);
            result = shot(72, 0, 2);
            t.IsTrue(result.success, "missing and present samples can share one accepted batch"); ack(result);
            t.Equals(metric("positional_shot_starts"), sparseStarts + 2, "mixed batch starts exactly one real sample");
            audio.readPcmVoices(shotTail.data(), 512);
            t.Equals(audio.activePcmVoiceMask(), heldMask, "mixed batch releases finite voice without touching loops");
            audio.stopPcmVoices();
            auto explicitShot = [&](uint32_t x, uint32_t pitch, uint8_t extra = 0, uint8_t alias = 70, uint32_t gain = 0x8000, uint32_t matrixX = 0) {
                std::memset(env.rdram.data() + 0x30000, 0, 0xcc0);
                prepareRumbleControl(env, iop);
                std::memset(env.rdram.data() + 0x30040, 0, 0xc80);
                writeGuestU32(env.rdram.data(), 0x30000, extra ? 4 : 3);
                env.rdram[0x30040] = 31; env.rdram[0x30041] = 1;
                env.rdram[0x30080] = 4;
                env.rdram[0x300c0] = 3; env.rdram[0x300c2] = alias;
                // +4 is not the position; keep it nonzero to catch offset errors.
                writeGuestU32(env.rdram.data(), 0x300c4, 1);
                writeGuestU32(env.rdram.data(), 0x300c8, x);
                writeGuestU32(env.rdram.data(), 0x300d4, gain);
                writeGuestU32(env.rdram.data(), 0x300d8, pitch);
                writeGuestU32(env.rdram.data(), 0x30c58, matrixX);
                env.rdram[0x30c7c] = 255; // Keep reverb selection unchanged in this synthetic fixture.
                env.rdram[0x30c7d] = 1;
                env.rdram[0x30100] = extra;
                ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            };
            const auto explicitRandom = metric("positional_shot_rng_cursor");
            const auto explicitRequests = metric("positional_shot_requests");
            t.IsFalse(explicitShot(0, 0x8000, 255).success, "invalid tail rolls back explicit shot");
            audio.setAudioReady(false);
            t.IsFalse(explicitShot(0, 0x8000).success, "failed sink rolls back explicit shot");
            audio.setAudioReady(true);
            t.Equals(metric("positional_shot_requests"), explicitRequests, "failed explicit shot preserves request count");
            result = explicitShot(0, 0x8000);
            t.IsTrue(result.success, "explicit positional gain and pitch start a real sample");
            if (!result.success) return;
            ack(result);
            t.Equals(metric("positional_shot_last_pitch"), uint64_t(0x8000), "explicit pitch is retained exactly");
            t.Equals(audio.readPcmVoices(shotTail.data(), 512), 112u, "half pitch doubles program-zero duration");
            t.IsTrue(shotTail[0] != 0, "explicit gain produces real PCM");
            t.Equals(shotTail[0], shotTail[1], "explicit centered sound has balanced channels");
            result = explicitShot(0, 0x10000);
            t.IsTrue(result.success, "explicit shot advances the common variant sequence"); ack(result);
            t.Equals(audio.readPcmVoices(shotTail.data(), 512), 112u, "unity pitch preserves program-one duration");
            result = explicitShot(1, 0x10000);
            t.IsTrue(result.success, "explicit position outside range consumes no voice"); ack(result);
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "explicit shots finish and release their voices");
            t.Equals(metric("positional_shot_rng_cursor"), explicitRandom, "explicit shots never consume randomized-shot draws");
            const auto beforeSpecialRequests = metric("positional_shot_requests");
            t.IsFalse(explicitShot(0, 0x20000, 255, 43).success, "alias43 cannot partially commit a rejected batch");
            audio.setAudioReady(false);
            t.IsFalse(explicitShot(0, 0x20000, 0, 43).success, "alias43 rolls back on sink failure");
            audio.setAudioReady(true);
            t.Equals(metric("positional_shot_requests"), beforeSpecialRequests, "rejected special pitch preserves requests");
            // Python reference: pitch=max(0x4000, attenuation*3/4), then
            // ceil(56 source frames *4096/tonePitch). Verify real PCM duration.
            for (const auto &test : std::array<std::array<uint32_t, 4>, 5>{{
                     {0, 0x8000, 0xc000, 75}, {32768, 0x10000, 0x6000, 150},
                     {49152, 0x10000, 0x4000, 224}, {16384, 0x8000, 0x4800, 200},
                     {16384, 0x20000, 0x12000, 50}}}) {
                result = explicitShot(test[0], 0x20000, 0, 43, test[1]);
                t.IsTrue(result.success, "alias43 derives pitch from listener attenuation");
                if (!result.success) return;
                ack(result);
                t.Equals(metric("positional_shot_last_pitch"), uint64_t(test[2]), "special pitch overrides explicit ratio");
                t.Equals(audio.readPcmVoices(shotTail.data(), 512), test[3], "special pitch controls actual finite sample lifetime");
                t.IsTrue(shotTail[0] || shotTail[1], "special sound produces audible PCM");
                t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "special sound completes and releases its slot");
            }
            const auto specialStarts = metric("positional_shot_starts");
            for (uint32_t x : {65536u, 65537u}) {
                result = explicitShot(x, 0x20000, 0, 43, 0x10000);
                t.IsTrue(result.success, "inaudible alias43 is consumed without fabricated audio"); ack(result);
                t.Equals(metric("positional_shot_starts"), specialStarts, "zero and out-of-range attenuation skip allocation");
                t.Equals(metric("positional_shot_last_pitch"), uint64_t(0x20000), "inaudible requests skip special pitch override");
            }
            t.Equals(metric("positional_shot_rng_cursor"), explicitRandom, "explicit special sounds consume no random draws");
            // Captured collision gain76/64 exceeds unity. At distance4096,
            // the fixture attenuation15/16 produces72960 Q16 after gain;
            // alias43 derives54720 pitch and its56-frame sample lasts68 frames.
            const auto boostedRequests = metric("positional_shot_requests");
            const auto boostedRandom = metric("positional_shot_rng_cursor");
            t.IsFalse(shot(43, 4096, 1, 255, 76).success, "boosted shot rejects invalid batch tail atomically");
            audio.setAudioReady(false);
            t.IsFalse(shot(43, 4096, 1, 0, 76).success, "boosted shot rolls back on unavailable sink");
            audio.setAudioReady(true);
            t.Equals(metric("positional_shot_requests"), boostedRequests, "failed boosted shot retains request count");
            t.Equals(metric("positional_shot_rng_cursor"), boostedRandom, "failed boosted shot retains RNG");
            result = shot(43, 4096, 1, 0, 76);
            t.IsTrue(result.success, "original randomized shot permits above-unity gain");
            if (!result.success) return;
            ack(result);
            t.Equals(metric("positional_shot_last_pitch"), uint64_t(54720), "above-unity attenuation survives without clipping");
            t.Equals(audio.readPcmVoices(shotTail.data(), 512), 68u, "boosted sound has independently calculated PCM duration");
            t.IsTrue(shotTail[0] || shotTail[1], "boosted shot produces audible output");
            // Original6050 /2->short and2A98 &7FFF, followed by signed15
            // fixed SPU volume. Python reference at x4096, identity X pan:
            // gains198/64 and255/64 yield channel registers29328/37771,
            // interpreted as -3440/+5003. Fixture PCM first sample1792.
            const auto wrappedRequests = metric("positional_shot_requests");
            t.IsFalse(explicitShot(4096, 0x10000, 255, 43, 198u << 10, 0x10000).success,
                "volume wrapping still rejects an invalid tail atomically");
            audio.setAudioReady(false);
            t.IsFalse(explicitShot(4096, 0x10000, 0, 43, 198u << 10, 0x10000).success,
                "volume wrapping retains work when the sink is unavailable");
            audio.setAudioReady(true);
            t.Equals(metric("positional_shot_requests"), wrappedRequests, "failed loud sounds commit no request");
            for (const auto &test : std::array<std::array<int32_t, 2>, 2>{{{198, -189}, {255, 273}}}) {
                result = explicitShot(4096, 0x10000, 0, 43, uint32_t(test[0]) << 10, 0x10000);
                t.IsTrue(result.success, "loud panned sound follows original fixed-volume register semantics");
                if (!result.success) return;
                ack(result);
                t.IsTrue(audio.readPcmVoices(shotTail.data(), 512) > 0, "loud sound actually plays and completes");
                t.Equals(shotTail[0], int16_t(test[1]), "wrapped volume produces the independently calculated PCM amplitude and phase");
                t.Equals(shotTail[1], int16_t(0), "opposite channel remains silent at full pan");
                t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "wrapped sound releases its finite voice");
            }
            const auto negativeRequests = metric("positional_shot_requests");
            const auto negativeRandom = metric("positional_shot_rng_cursor");
            t.IsFalse(shot(43, 4096, 1, 255, uint32_t(-76)).success,
                "signed collision gain still rejects invalid trailing commands atomically");
            audio.setAudioReady(false);
            t.IsFalse(shot(43, 4096, 1, 0, uint32_t(-76)).success,
                "signed collision gain preserves pending work when sink is unavailable");
            audio.setAudioReady(true);
            t.Equals(metric("positional_shot_requests"), negativeRequests, "rejected signed gain preserves requests");
            t.Equals(metric("positional_shot_rng_cursor"), negativeRandom, "rejected signed gain preserves random state");
            // Independent signed Q16 reference: at distance4096 the fixture's
            // attenuation is15/16; gains-76/64 and-1/64 yield SPU volumes
            // -11258 and-149 at full left pan. First source sample is1792.
            for (const auto &test : std::array<std::array<int32_t, 2>, 2>{{{-76, -616}, {-1, -9}}}) {
                result = explicitShot(4096, 0x10000, 0, 43, uint32_t(test[0]) << 10, 0x10000);
                t.IsTrue(result.success, "negative positional gain follows original signed arithmetic");
                if (!result.success) return;
                ack(result);
                t.Equals(metric("positional_shot_last_pitch"), uint64_t(0x4000),
                    "negative attenuation uses alias43 minimum pitch, not an unsigned overflow");
                t.Equals(audio.readPcmVoices(shotTail.data(), 512), 224u,
                    "signed sound actually plays its finite sample at quarter pitch");
                t.Equals(shotTail[0], int16_t(test[1]), "signed gain preserves independently calculated PCM phase");
                t.Equals(shotTail[1], int16_t(0), "full pan keeps opposite channel silent");
                t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "signed sound finishes and releases its voice");
            }
            result = shot(43, 4096, 1, 0, uint32_t(-75));
            t.IsTrue(result.success, "captured negative opcode26 gain also uses signed spatial playback");
            if (!result.success) return;
            ack(result);
            t.Equals(metric("positional_shot_rng_cursor"), negativeRandom == 0 ? uint64_t(19) : negativeRandom - 1,
                "accepted randomized negative gain consumes exactly one random draw");
            t.Equals(audio.readPcmVoices(shotTail.data(), 512), 224u, "randomized alias43 retains minimum pitch");
            result = explicitShot(0, 0x10000, 0, 43); ack(result);
            audio.readPcmVoices(shotTail.data(), 512); // Restore the centered listener for the following emitter tests.
            auto emitter = [&](uint8_t operation, uint32_t x, uint8_t extra = 0) {
                std::memset(env.rdram.data() + 0x30000, 0, 0xcc0);
                prepareRumbleControl(env, iop);
                std::memset(env.rdram.data() + 0x30040, 0, 0xc80);
                writeGuestU32(env.rdram.data(), 0x30000, extra ? 4 : 3);
                env.rdram[0x30040] = 31; env.rdram[0x30041] = 1;
                env.rdram[0x30080] = 4;
                env.rdram[0x300c0] = 28; env.rdram[0x300c1] = operation;
                env.rdram[0x300c2] = 70;
                writeGuestU32(env.rdram.data(), 0x300c8, x);
                writeGuestU32(env.rdram.data(), 0x300d4, 65536);
                writeGuestU32(env.rdram.data(), 0x300d8, 65536);
                env.rdram[0x30100] = extra;
                if (extra == 33) {
                    env.rdram[0x30101] = 1; env.rdram[0x30102] = 71;
                    env.rdram[0x30104] = 255;
                }
                ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            };
            // This fixture has near/far zero: x=1 is outside, x=0 audible.
            result = emitter(0, 1);
            t.IsTrue(result.success, "out-of-range emitter still registers"); ack(result);
            t.Equals(metric("positional_emitters"), uint64_t(1), "retain inaudible emitter");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "inaudible registration consumes no voice");
            audio.setAudioReady(false);
            t.IsFalse(emitter(1, 0).success, "failed sink cannot commit an audible emitter");
            audio.setAudioReady(true);
            result = emitter(1, 0);
            t.IsTrue(result.success, "moving inside range starts original sample"); ack(result);
            t.Equals(env.rdram[0x40007], uint8_t(100), "emitter update does not fall through into master-volume control");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "emitter owns core-one voice");
            t.Equals(metric("positional_voices"), uint64_t(1), "one retained emitter handle");
            t.IsFalse(emitter(1, 1, 255).success, "unsupported trailing command rejects emitter movement");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "rejected movement cannot stop audio");
            t.Equals(audio.readPcmVoices(tail.data(), 112), 56u, "failed start preserves variant and original pitch");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "finite emitter releases at exact end");
            result = emitter(1, 0, 33);
            t.IsTrue(result.success, "completed emitter and independent sound safely share one batch"); ack(result);
            t.Equals(audio.activePcmVoiceMask(), (uint64_t(1) << 24) | (uint64_t(1) << 25),
                "new independent sound cannot be mistaken for the emitter's old handle");
            result = emitter(1, 1);
            t.IsTrue(result.success, "moving out of range releases only emitter voice"); ack(result);
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "independent voice survives emitter release");
            t.Equals(metric("positional_emitters"), uint64_t(1), "range exit retains registration");
            result = emitter(1, 0);
            t.IsTrue(result.success, "registered emitter becomes audible again"); ack(result);
            result = emitter(2, 0);
            t.IsTrue(result.success, "explicit stop unregisters emitter"); ack(result);
            t.Equals(metric("positional_emitters"), uint64_t(0), "stop removes registration");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "stop preserves independent sound");
            result = emitter(0, 0);
            t.IsTrue(result.success, "stopped slot accepts a new registration"); ack(result);
            const auto pauseBanks = metric("bank_allocated_bytes");
            result = emitter(1, 0, 25);
            t.IsTrue(result.success, "pause releases playback while retaining emitter registration"); ack(result);
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "pause stops all non-speech playback");
            t.Equals(metric("positional_emitters"), uint64_t(1), "pause retains source registration");
            t.Equals(metric("bank_allocated_bytes"), pauseBanks, "pause retains sample banks");
            result = emitter(1, 0); // Existing helper includes opcode4 before the update.
            t.IsTrue(result.success, "resume uses retained emitter and sample bank"); ack(result);
            t.IsTrue(audio.activePcmVoiceMask() != 0, "resumed emitter produces playback");
            result = emitter(1, 0, 17);
            t.IsTrue(result.success, "level close releases registered emitter and banks"); ack(result);
            t.Equals(metric("positional_emitters"), uint64_t(0), "level close retains no stale emitter");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "level close stops all owned sounds");
            PS2IopTransport::reset(&env.runtime);
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "reset frees one-shot audio");
            initRumbleTransport(env, 0x5720d8d8);
            t.Equals(metric("positional_shot_requests"), uint64_t(0), "reset clears shot history");
            t.Equals(metric("positional_shot_rng_cursor"), uint64_t(20), "reset restores seeded random ring");
        });

        tc.Run("Rumble retail control status uses retail levels and preserves reply ownership", [](TestCase &t)
        {
            TestEnv env;
            const uint32_t iop = initRumbleTransport(env, 0x5720d8d8);
            prepareRumbleControl(env, iop);
            env.rdram[0x30006] = 2; // Retail does not read player count from this byte.
            const std::array<uint8_t, 5> retailVolumes{75, 56, 64, 75, 64};
            for (unsigned i = 0; i < retailVolumes.size(); ++i)
                env.rdram[0x30042 + i * 64] = retailVolumes[i];
            auto send = [&]() {
                ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            };
            const auto result = send();
            t.IsTrue(result.success && result.eeReplies.size() == 2, "retail sends incoming-slot ACK then status");
            if (result.eeReplies.size() != 2) return;
            t.Equals(uint32_t(result.eeReplies[0].packet[0x1c]), 3u, "first reply acknowledges the command");
            t.Equals(uint32_t(result.eeReplies[0].packet[0x1e]), 7u, "ACK retains incoming slot");
            t.Equals(uint32_t(result.eeReplies[1].packet[0x1d]), 5u, "second reply carries status data");
            const std::array<uint8_t, 16> expected{0, 1, 0, 75, 59, 56, 42, 64, 75, 75, 64, 64, 0, 0, 0, 0};
            t.IsTrue(std::equal(expected.begin(), expected.end(), env.rdram.begin() + 0x40004),
                "retail music is 3/4, engine is full volume, and header does not change players");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x40000), 0u, "no invented sound completion events");
            env.rdram[0x30042] = 20;
            t.IsFalse(send().success, "status payload remains owned until matching ACK");
            t.IsTrue(std::equal(expected.begin(), expected.end(), env.rdram.begin() + 0x40004), "pending status is unchanged");
            const uint8_t slot = result.eeReplies[1].packet[0x1e];
            env.rdram[0x2201c] = 3;
            env.rdram[0x2201d] = 0; // The original EE ACK does not repeat the outgoing kind.
            env.rdram[0x2201e] = (slot + 1) & 7;
            t.IsFalse(PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                {0, {0x22000, 64}, {}, 0}).success, "wrong slot cannot release the reply");
            env.rdram[0x2201e] = slot;
            t.IsTrue(PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                {0, {0x22000, 64}, {}, 0}).success, "correct ACK releases the reply");
            prepareRumbleControl(env, iop);
            writeGuestU32(env.rdram.data(), 0x30000, 2);
            env.rdram[0x30040] = 31;
            env.rdram[0x30041] = 1;
            env.rdram[0x30080] = 11; // Still-unimplemented retail movie start.
            t.IsFalse(send().success, "mixed unsupported batch cannot partially change player state");
            writeGuestU32(env.rdram.data(), 0x30000, 0);
            auto empty = send();
            t.IsTrue(empty.success, "empty retail control batch still returns status");
            t.Equals(uint32_t(env.rdram[0x40006]), 0u, "rejected mixed batch did not change players");
            if (empty.eeReplies.size() != 2) return;
            env.rdram[0x2201c] = 3;
            env.rdram[0x2201e] = empty.eeReplies[1].packet[0x1e];
            PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(), {0, {0x22000, 64}, {}, 0});
            env.rdram[0x2201c] = 2;
            writeGuestU32(env.rdram.data(), 0x30000, 1);
            t.IsTrue(send().success, "verified opcode 31 sets retail player count");
            t.Equals(uint32_t(env.rdram[0x40006]), 1u, "player count follows the command");
        });

        tc.Run("Rumble opponent effect preserves activation history and offset loop playback", [](TestCase &t)
        {
            TestEnv env;
            const auto iop = initRumbleTransport(env, 0x5720d8d8);
            auto metric = [&](std::string_view name) -> uint64_t {
                for (const auto &service : env.runtime.iopDebugSnapshot().services)
                    for (const auto &entry : service.metrics)
                        if (entry.name == name) return entry.value;
                throw std::runtime_error("missing engine metric");
            };
            auto word = [](std::vector<uint8_t> &v, unsigned offset, uint32_t value) {
                for (unsigned i = 0; i < 4; ++i) v[offset + i] = uint8_t(value >> (i * 8));
            };
            auto resource = [&](uint8_t kind, uint32_t tag, const std::vector<uint8_t> &payload, uint32_t identity = 50) {
                const uint32_t size = (64 + uint32_t(payload.size()) + 63u) & ~63u;
                const uint32_t destination = iop + 0x1000;
                std::memset(env.rdram.data() + 0x22000, 0, 64);
                std::memset(env.rdram.data() + 0x30000, 0, size);
                writeGuestU32(env.rdram.data(), 0x22010, 0x30000);
                writeGuestU32(env.rdram.data(), 0x22014, size);
                env.rdram[0x2201c] = 2; env.rdram[0x2201d] = kind; env.rdram[0x2201e] = 5;
                writeGuestU32(env.rdram.data(), 0x22020, destination);
                writeGuestU32(env.rdram.data(), 0x30000, 0x30040);
                writeGuestU32(env.rdram.data(), 0x3001c, tag);
                writeGuestU32(env.rdram.data(), 0x30020, identity);
                writeGuestU32(env.rdram.data(), 0x30024, uint32_t(payload.size()));
                std::copy(payload.begin(), payload.end(), env.rdram.begin() + 0x30040);
                ps2_stubs::copySifMemory(env.rdram.data(), destination, 0x30000, size);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, size}, destination});
            };
            // Synthetic bank: two engine loops, finite alias19, and alias18
            // with a loop marker just BEFORE its original 3A00 resume offset.
            std::vector<uint8_t> table(676, 0), header(128, 0), body(96 + 0x3a20, 0);
            word(table, 0, 0x00030007);
            for (unsigned bank = 0; bank < 3; ++bank) {
                word(table, 4 + bank * 8, 0x00060032 + bank);
                word(table, 8 + bank * 8, 28 + bank * 216);
            }
            constexpr std::array<uint16_t, 16> aliases{2,1,3,0,0,11,23,20,25,26,290,21,128,130,129,145};
            for (unsigned i = 0; i < 6; ++i) {
                const auto at = 28 + i * 36;
                table[at] = uint8_t(128 + i); table[at + 4] = table[at + 5] = 1;
                if (i < 4) {
                    for (unsigned j = 0; j < 4; ++j) {
                        table[at + 8 + j * 2] = uint8_t(aliases[i * 4 + j]);
                        table[at + 9 + j * 2] = uint8_t(aliases[i * 4 + j] >> 8);
                    }
                } else {
                    table[at + 2] = i == 4 ? 3 : 2;
                    table[at + 8] = i == 4 ? 18 : 19;
                }
            }
            std::copy_n(table.begin() + 28, 216, table.begin() + 244);
            std::copy_n(table.begin() + 28, 216, table.begin() + 460);
            word(header, 0, 2); header[4] = 4; word(header, 12, uint32_t(body.size()));
            for (unsigned program = 0; program < 4; ++program) {
                const auto at = 32 + program * 24;
                word(header, 16 + program * 4, at); header[at] = 1;
                word(header, at + 14, 0x1fc000ff);
                header[at + 19] = program < 2 ? 8 : 16;
                word(header, at + 20, program * 32);
            }
            for (unsigned at = 0; at < body.size(); at += 16) {
                std::fill_n(body.begin() + at + 2, 14, at >= 32 && at < 64 ? 0xff : 0x11);
            }
            body[1] = body[33] = 4; body[17] = body[49] = 3;
            std::fill_n(body.begin() + 66, 14, 0xff); // Alias19 starts negative, then positive.
            body[81] = 1; // Alias19 ends after 56 frames.
            body[96 + 0x39f1] = 6; body.back() = 0xff;
            for (unsigned at = 96 + 0x3a00; at < body.size(); at += 16)
                std::fill_n(body.begin() + at + 2, 14, 0xff);
            body[96 + 0x3a11] = 3;
            t.IsTrue(resource(2, 0x43736864, table).success, "load common aliases and separate opponent definitions");
            for (unsigned identity : {50u, 51u, 52u}) {
                t.IsTrue(resource(0, 0x43766b68, header, identity).success, "load effect header");
                t.IsTrue(resource(1, 0x43766b62, body, identity).success, "load synthetic effect samples");
            }
            std::memset(env.rdram.data() + 0x30000, 0, 0xcc0);
            prepareRumbleControl(env, iop);
            std::memset(env.rdram.data() + 0x30040, 0, 40 * 64);
            auto send = [&](unsigned count) {
                writeGuestU32(env.rdram.data(), 0x30000, count);
                ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            };
            auto ack = [&](const ps2x::iop::SifCommandResult &result) {
                if (result.eeReplies.size() != 2) throw std::runtime_error("missing engine status reply: stage=" +
                    std::to_string(metric("control_rejection_stage")) + " updates=" + std::to_string(metric("engine_updates")) +
                    " resets=" + std::to_string(metric("level_resets")) + " opcode=" + std::to_string(metric("last_opcode")));
                env.rdram[0x2201c] = 3;
                env.rdram[0x2201e] = result.eeReplies.back().packet[0x1e];
                t.IsTrue(PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {}, 0}).success, "release engine status ownership");
                env.rdram[0x2201c] = 2;
            };
            auto *record = env.rdram.data() + 0x30040;
            auto *engine = env.rdram.data() + 0x30a40;
            record[0] = 16; record[1] = 5; record[3] = record[4] = 1; record[6] = 1; record[7] = 255;
            ack(send(1));
            std::memset(record, 0, 64); record[0] = 4;
            env.rdram[0x30014] = 1; env.rdram[0x3000e] = 64;
            engine[0] = 1; engine[2] = engine[0x21] = engine[0x3d] = 255; engine[0x22] = 1;
            writeGuestU32(env.rdram.data(), 0x30a70, 38400);
            writeGuestU32(env.rdram.data(), 0x30a74, 4267);
            writeGuestU32(env.rdram.data(), 0x30a78, 0x20);
            auto &audio = env.runtime.audioBackend();
            t.IsFalse(send(1).success, "unavailable sink rejects effect and initialization atomically");
            t.Equals(metric("engine_0_flags") & 0x100, uint64_t(0), "failed sink cannot advance activation history");
            audio.setAudioReady(true);
            auto started = send(1);
            t.IsTrue(started.success, "opponent activation accepts original first alias");
            if (!started.success) return;
            ack(started); engine[0x22] = 0;
            const auto firstHandle = metric("engine_0_effect32_voice_handle");
            t.IsTrue(firstHandle != 0, "first activation owns a separate voice");
            t.Equals(metric("engine_0_effect32_alias"), uint64_t(19), "first activation selects alias19");
            t.Equals(metric("engine_0_flags") & 0x100, uint64_t(0x100), "successful activation records history");
            ack(send(1));
            t.Equals(metric("engine_0_effect32_voice_handle"), firstHandle, "held flag updates same voice");
            t.Equals(metric("engine_0_effect32_alias"), uint64_t(19), "held sound retains its chosen tone after history changes");
            std::vector<int16_t> output(4000);
            audio.readPcmVoices(output.data(), 2000);
            t.Equals(audio.activePcmVoiceMask() & (uint64_t(1) << (firstHandle - 1)), uint64_t(0),
                "first sound completes naturally even after an update");
            // Clearing after completion retains history: callback already removed ownership.
            writeGuestU32(env.rdram.data(), 0x30a78, 0);
            ack(send(1));
            t.Equals(metric("engine_0_effect32_voice_handle"), uint64_t(0), "completed ownership clears before voice reuse");
            t.Equals(metric("engine_0_flags") & 0x100, uint64_t(0x100), "completed flag release retains history");
            writeGuestU32(env.rdram.data(), 0x30a78, 0x20);
            ack(send(1));
            t.Equals(metric("engine_0_effect32_alias"), uint64_t(18), "completed activation resumes with alias18");
            t.Equals(metric("engine_0_effect32_start_offset"), uint64_t(0x3a00), "resume starts at original byte offset");
            audio.readPcmVoices(output.data(), 2000);
            t.IsTrue(output[80] + 500 < output[400],
                "offset tail starts negative then returns to original sample base before installing skipped loop marker");
            record[0] = 25; ack(send(1));
            t.Equals(metric("engine_0_effect32_voice_handle"), uint64_t(0), "pause releases opponent sound");
            t.Equals(metric("engine_0_flags") & 0x100, uint64_t(0x100), "pause preserves activation history");
            record[0] = 4; ack(send(1));
            t.Equals(metric("engine_0_effect32_alias"), uint64_t(18), "pause resume keeps offset alias");
            const auto resumed = metric("engine_0_effect32_voice_handle");
            writeGuestU32(env.rdram.data(), 0x30a78, 0);
            record[64] = 255;
            t.IsFalse(send(2).success, "rejected release cannot clear activation or stop audio");
            t.Equals(metric("engine_0_effect32_voice_handle"), resumed, "failed release retains owned voice");
            record[64] = 0; ack(send(1));
            t.Equals(metric("engine_0_flags") & 0x100, uint64_t(0), "release while playing clears activation history");
            writeGuestU32(env.rdram.data(), 0x30a78, 0x20); ack(send(1));
            t.Equals(metric("engine_0_effect32_alias"), uint64_t(19), "fresh activation returns to alias19");
            engine[0x3c] = 2; ack(send(1));
            t.Equals(metric("engine_0_effect32_alias"), uint64_t(18), "bank change retires owner but preserves history");
            for (unsigned axis = 0; axis < 3; ++axis)
                writeGuestU32(env.rdram.data(), 0x30a44 + axis * 4, 0x3e8000);
            ack(send(1));
            t.Equals(metric("engine_0_effect32_voice_handle"), uint64_t(0), "range retirement releases effect");
            t.Equals(metric("engine_0_effect32_alias"), uint64_t(0), "retirement clears cached selection");
            t.Equals(metric("engine_0_flags") & 0x100, uint64_t(0x100), "range retirement preserves activation history");
            for (unsigned axis = 0; axis < 3; ++axis)
                writeGuestU32(env.rdram.data(), 0x30a44 + axis * 4, 0);
            ack(send(1));
            t.Equals(metric("engine_0_effect32_alias"), uint64_t(18), "return into range resumes offset sound");
            // After the full positive prefix, the true loop is 28 positive and
            // 56 negative frames. It must never replay the long prefix again.
            for (unsigned i = 0; i < 14; ++i) audio.readPcmVoices(output.data(), 2000);
            unsigned negative = 0;
            for (unsigned i = 0; i < 2000; ++i) if (output[i * 2] < -500) ++negative;
            t.IsTrue(negative > 1100 && negative < 1500, "skipped loop marker becomes active on the first full pass");
            env.rdram[0x30014] = 0; std::memset(record, 0, 64);
            record[0] = 16; record[1] = 5; record[3] = record[4] = 1; record[6] = 1; record[7] = 255;
            ack(send(1));
            t.Equals(metric("engine_0_effect32_alias"), uint64_t(0), "level reset clears effect cache");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "level reset clears playback");

            // The same original B730 function has a distinct player branch.
            // Reuse real synthetic bank/transport ownership with no game assets.
            record[7] = 0; ack(send(1));
            std::memset(record, 0, 64); record[0] = 4;
            env.rdram[0x30014] = 1; env.rdram[0x3000e] = 0;
            engine[0x22] = 1; engine[0x3c] = 1;
            writeGuestU32(env.rdram.data(), 0x30a78, 0x21);
            engine[0x12] = engine[0x13] = 0;
            ack(send(1)); engine[0x22] = 0;
            t.Equals(metric("engine_0_effect32_alias"), uint64_t(19), "player untriggered effect uses alias19");
            t.Equals(metric("engine_0_effect32_start_offset"), uint64_t(0), "untriggered primary starts at sample base");
            t.Equals(metric("engine_0_effect32_secondary_handle"), uint64_t(0), "no trigger creates no crossfade voice");
            t.Equals(metric("engine_0_flags") & 0x100, uint64_t(0), "player branch does not set opponent activation history");
            const auto playerFirst = metric("engine_0_effect32_voice_handle");
            ack(send(1));
            t.Equals(metric("engine_0_effect32_voice_handle"), playerFirst, "untriggered held player effect retains owner");
            engine[0x12] = 1;
            ack(send(1));
            auto primary = metric("engine_0_effect32_voice_handle");
            auto secondary = metric("engine_0_effect32_secondary_handle");
            t.IsTrue(primary && secondary && primary != secondary, "trigger owns two independent voices");
            t.Equals(metric("engine_0_effect32_start_offset"), uint64_t(16), "player trigger skips exactly one ADPCM block");
            t.Equals(metric("engine_0_effect32_countdown"), uint64_t(60), "small trigger clamps to minimum countdown");
            t.Equals(metric("engine_0_effect32_ramp"), uint64_t(0), "retrigger resets crossfade ramp");
            engine[0x12] = 0;
            record[64] = 255;
            t.IsFalse(send(2).success, "invalid batch cannot advance player crossfade");
            t.Equals(metric("engine_0_effect32_countdown"), uint64_t(60), "rejected batch retains countdown");
            t.Equals(metric("engine_0_effect32_secondary_handle"), secondary, "rejected batch retains secondary owner");
            record[64] = 0;
            ack(send(1));
            t.Equals(metric("engine_0_effect32_countdown"), uint64_t(59), "held update decrements countdown");
            t.Equals(metric("engine_0_effect32_ramp"), uint64_t(128), "held update applies original gain step");
            for (unsigned i = 0; i < 49; ++i) ack(send(1));
            t.Equals(metric("engine_0_effect32_ramp"), uint64_t(5056), "crossfade reaches SFX-volume gain cap");
            for (unsigned i = 0; i < 9; ++i) ack(send(1));
            t.IsTrue(metric("engine_0_effect32_secondary_handle") != 0, "secondary survives positive countdown");
            ack(send(1));
            t.Equals(metric("engine_0_effect32_countdown"), uint64_t(0), "countdown reaches zero");
            t.Equals(metric("engine_0_effect32_ramp"), uint64_t(5056), "crossfade gain stays capped");
            t.Equals(metric("engine_0_effect32_secondary_handle"), uint64_t(0), "secondary stops exactly when countdown expires");
            t.Equals(metric("engine_0_effect32_voice_handle"), primary, "primary survives end of crossfade");
            engine[0x12] = 0x40; engine[0x13] = 6; // 1600 >> 4 = 100.
            ack(send(1));
            t.Equals(metric("engine_0_effect32_countdown"), uint64_t(100), "interior trigger duration preserves original shift");
            engine[0x12] = engine[0x13] = 255;
            ack(send(1));
            t.Equals(metric("engine_0_effect32_countdown"), uint64_t(180), "unsigned trigger clamps to maximum countdown");
            t.Equals(metric("engine_0_effect32_ramp"), uint64_t(0), "new trigger restarts both channels");
            primary = metric("engine_0_effect32_voice_handle");
            secondary = metric("engine_0_effect32_secondary_handle");
            audio.readPcmVoices(output.data(), 2000);
            int64_t prefixLeft = 0, prefixRight = 0;
            for (unsigned i = 0; i < 20; ++i) { prefixLeft += output[i * 2]; prefixRight += output[i * 2 + 1]; }
            t.IsTrue(prefixLeft > 0 && prefixRight < 0, "primary skips negative block while secondary plays original prefix");
            bool audibleLeft = false, audibleRight = false;
            for (unsigned i = 0; i < 100; ++i) {
                audibleLeft |= output[i * 2] != 0;
                audibleRight |= output[i * 2 + 1] != 0;
            }
            t.IsTrue(audibleLeft && audibleRight, "triggered sample voices produce both stereo channels");
            t.Equals(audio.activePcmVoiceMask() & ((uint64_t(1) << (primary - 1)) |
                (uint64_t(1) << (secondary - 1))), uint64_t(0), "finite primary and secondary complete naturally");
            engine[0x12] = engine[0x13] = 0;
            ack(send(1));
            t.IsTrue(metric("engine_0_effect32_voice_handle") != 0, "completed primary restarts while flag remains active");
            t.Equals(metric("engine_0_effect32_secondary_handle"), uint64_t(0), "completed secondary cannot retain a reused slot");
            t.Equals(metric("engine_0_effect32_start_offset"), uint64_t(0), "restart without trigger uses sample base");
            engine[0x12] = 1; ack(send(1));
            record[0] = 25; ack(send(1));
            t.Equals(metric("engine_0_effect32_voice_handle"), uint64_t(0), "pause retires player primary");
            t.Equals(metric("engine_0_effect32_secondary_handle"), uint64_t(0), "pause retires player secondary");
            record[0] = 4; ack(send(1));
            engine[0x3c] = 2; ack(send(1));
            t.IsTrue(metric("engine_0_effect32_secondary_handle") != 0, "bank change safely recreates triggered secondary");
            engine[0x12] = 0;
            for (unsigned axis = 0; axis < 3; ++axis)
                writeGuestU32(env.rdram.data(), 0x30a44 + axis * 4, 0x3e8000);
            ack(send(1));
            t.Equals(metric("engine_0_effect32_voice_handle"), uint64_t(0), "range retirement releases player primary");
            t.Equals(metric("engine_0_effect32_secondary_handle"), uint64_t(0), "range retirement releases player secondary");
            for (unsigned axis = 0; axis < 3; ++axis)
                writeGuestU32(env.rdram.data(), 0x30a44 + axis * 4, 0);
            engine[0x12] = 1; ack(send(1));
            writeGuestU32(env.rdram.data(), 0x30a78, 1); ack(send(1));
            t.Equals(metric("engine_0_effect32_secondary_handle"), uint64_t(0), "flag release retires both player voices");
            t.Equals(metric("engine_0_effect32_voice_handle"), uint64_t(0), "flag release clears primary ownership");
        });

        for (const auto scenario : std::array<std::array<uint32_t, 2>, 3>{{{4, 10}, {8, 10}, {4, 0}}})
        tc.Run(scenario[1] == 0 ? "Rumble retail environment zero retains race engine and road playback" :
            scenario[0] == 4 ? "Rumble retail engine loops own playback and reject incomplete batches" :
            "Rumble retail BBFC effect8 owns independent activation and playback", [scenario](TestCase &t)
        {
            const uint32_t bbfcFlag = scenario[0];
            const uint32_t bbfcLatch = bbfcFlag << 8;
            const auto effectMetric = bbfcFlag == 4 ? "engine_0_effect4_voice_handle" : "engine_0_effect8_voice_handle";
            TestEnv env;
            const auto iop = initRumbleTransport(env, 0x5720d8d8);
            auto metric = [&](std::string_view name) -> uint64_t {
                for (const auto &service : env.runtime.iopDebugSnapshot().services)
                    for (const auto &entry : service.metrics)
                        if (entry.name == name) return entry.value;
                throw std::runtime_error("missing engine metric");
            };
            auto word = [](std::vector<uint8_t> &v, unsigned offset, uint32_t value) {
                for (unsigned i = 0; i < 4; ++i) v[offset + i] = uint8_t(value >> (i * 8));
            };
            auto resource = [&](uint8_t kind, uint32_t tag, const std::vector<uint8_t> &payload, uint32_t identity = 50) {
                const uint32_t size = (64 + uint32_t(payload.size()) + 63u) & ~63u;
                const uint32_t destination = iop + 0x1000;
                std::memset(env.rdram.data() + 0x22000, 0, 64);
                std::memset(env.rdram.data() + 0x30000, 0, size);
                writeGuestU32(env.rdram.data(), 0x22010, 0x30000);
                writeGuestU32(env.rdram.data(), 0x22014, size);
                env.rdram[0x2201c] = 2; env.rdram[0x2201d] = kind; env.rdram[0x2201e] = 5;
                writeGuestU32(env.rdram.data(), 0x22020, destination);
                writeGuestU32(env.rdram.data(), 0x30000, 0x30040);
                writeGuestU32(env.rdram.data(), 0x3001c, tag);
                writeGuestU32(env.rdram.data(), 0x30020, identity);
                writeGuestU32(env.rdram.data(), 0x30024, uint32_t(payload.size()));
                std::copy(payload.begin(), payload.end(), env.rdram.begin() + 0x30040);
                ps2_stubs::copySifMemory(env.rdram.data(), destination, 0x30000, size);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, size}, destination});
            };
            // Three synthetic definitions expose the ten original common aliases.
            std::vector<uint8_t> table(120), header(44), body(16);
            word(table, 0, 0x00010007); word(table, 4, 0x00030032); word(table, 8, 12);
            constexpr std::array<uint8_t, 12> aliases{2, 1, 3, 19, 18, 11, 23, 20, 25, 26, 133, 0};
            for (unsigned i = 0; i < 3; ++i)
            {
                table[12 + i * 36] = uint8_t(128 + i);
                table[16 + i * 36] = 1;
                table[17 + i * 36] = 1;
                for (unsigned alias = 0; alias < 4; ++alias)
                    table[20 + i * 36 + alias * 2] = aliases[i * 4 + alias];
            }
            word(header, 0, 2); header[4] = 1; word(header, 12, 16);
            word(header, 16, 20); header[20] = 1; body[0] = 12; body[1] = 1;
            t.IsTrue(resource(2, 0x43736864, table).success, "load synthetic engine aliases");
            t.IsTrue(resource(0, 0x43766b68, header).success, "retain synthetic bank header");
            t.IsTrue(resource(1, 0x43766b62, body).success, "register definitions");
            prepareRumbleControl(env, iop);
            std::memset(env.rdram.data() + 0x30040, 0, 40 * 64);
            auto send = [&](unsigned count) {
                writeGuestU32(env.rdram.data(), 0x30000, count);
                ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            };
            auto ack = [&](const ps2x::iop::SifCommandResult &result) {
                if (result.eeReplies.size() != 2) throw std::runtime_error("missing engine status reply: stage=" +
                    std::to_string(metric("control_rejection_stage")) + " updates=" + std::to_string(metric("engine_updates")) +
                    " resets=" + std::to_string(metric("level_resets")) + " opcode=" + std::to_string(metric("last_opcode")));
                env.rdram[0x2201c] = 3;
                env.rdram[0x2201e] = result.eeReplies.back().packet[0x1e];
                t.IsTrue(PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {}, 0}).success, "release engine status ownership");
                env.rdram[0x2201c] = 2;
            };
            auto *record = env.rdram.data() + 0x30040;
            record[0] = 16; record[1] = 7; record[2] = 1; record[3] = 1; record[4] = 1;
            ack(send(1));
            std::memset(record, 0, 64);
            record[0] = 10; record[1] = 2; record[2] = 54;
            auto *engine = env.rdram.data() + 0x30a40;
            env.rdram[0x30014] = 1;
            engine[0] = 1; engine[2] = 0xff; engine[0x3c] = 6;
            writeGuestU32(env.rdram.data(), 0x30a44, 0x12345678);
            record[64] = 255;
            t.IsFalse(send(2).success, "unsupported command cannot commit engine preparation");
            t.Equals(metric("engine_updates"), uint64_t(0), "rejected packet has no retained updates");
            record[64] = 0;
            const auto prepared = send(1);
            t.IsTrue(prepared.success, "neutral pre-initialization update accepts ordinary volume command");
            t.Equals(metric("engine_updates"), uint64_t(1), "one retained engine preparation");
            t.Equals(metric("engine_aliases_ready"), uint64_t(1), "required common aliases resolved");
            t.Equals(metric("engine_0_bank_slot"), uint64_t(6), "bank slot is distinct from resource bank ID");
            t.Equals(metric("engine_0_gear"), uint64_t(255), "retain signed neutral gear");
            t.Equals(metric("engine_0_flags"), uint64_t(1), "no playback initialization or invented key-on");
            t.Equals(metric("engine_0_x"), uint64_t(0x12345678), "own position update");
            t.Equals(metric("bank_voice_commands"), uint64_t(0), "preparation starts no one-shot voice");
            engine[0x3c] = 4;
            t.IsFalse(send(1).success, "pending status prevents another engine update");
            t.Equals(metric("engine_0_bank_slot"), uint64_t(6), "reused transfer cannot mutate owned state");
            ack(prepared);
            engine[0x22] = 1;
            t.IsFalse(send(1).success, "invalid initialization cannot start a missing loop bank");
            t.Equals(metric("engine_rejection_reason"), uint64_t(4), "identify zero RPM range, not just engine stage");
            t.Equals(metric("engine_rejection_index"), uint64_t(0), "retain rejected engine index");
            t.Equals(metric("engine_rejection_bank_slot"), uint64_t(4), "diagnostic owns speculative bank selection");
            t.Equals(metric("engine_rejection_record_8"), uint64_t(0x00010000), "retain initialization bytes");
            const auto initializationCommand = metric("engine_rejection_command");
            t.Equals(metric("last_engine_init_mask"), uint64_t(1), "diagnostics identify actual initialization request");
            t.Equals(metric("engine_0_bank_slot"), uint64_t(6), "unsupported initialization preserves bank slot");
            engine[0x22] = 0;
            writeGuestU32(env.rdram.data(), 0x30a54, 100);
            t.IsFalse(send(1).success, "RPM before valid initialization remains pending");
            t.Equals(metric("engine_rejection_reason"), uint64_t(6), "next rejection replaces the reason");
            t.Equals(metric("engine_rejection_record_5"), uint64_t(100), "next rejection replaces input evidence");
            t.Equals(metric("engine_rejection_record_8"), uint64_t(0), "stale initialization byte is cleared");
            t.IsTrue(metric("engine_rejection_command") > initializationCommand, "rejection is tied to its own command");
            t.Equals(metric("engine_updates"), uint64_t(1), "rejected RPM update does not increment state");
            // Add a real looping engine bank in slot 1 (resource ID 51).
            // Program 0 accelerates with +4096; program 1 coasts with -4096.
            // These constant ADPCM fixtures have a known stable predictor cycle.
            word(table, 4, 0x00030033);
            t.IsTrue(resource(2, 0x43736864, table, 51).success, "load engine bank descriptors");
            header.assign(72, 0); body.assign(64, 0);
            word(header, 0, 2); header[4] = 2; word(header, 12, 64);
            word(header, 16, 24); word(header, 20, 48);
            for (unsigned program = 0; program < 2; ++program)
            {
                const unsigned at = 24 + program * 24;
                header[at] = 1; word(header, at + 14, 0x1fc000ff);
                header[at + 19] = 8; word(header, at + 20, program * 32);
                std::fill(body.begin() + program * 32, body.begin() + (program + 1) * 32,
                    program ? 0xff : 0x11);
                body[program * 32] = body[program * 32 + 16] = 0;
                body[program * 32 + 1] = 4; body[program * 32 + 17] = 3;
            }
            t.IsTrue(resource(0, 0x43766b68, header, 51).success, "retain engine loop programs");
            t.IsTrue(resource(1, 0x43766b62, body, 51).success, "retain repeating engine samples");
            prepareRumbleControl(env, iop);
            std::memset(record, 0, 0xc80);
            env.rdram[0x3000e] = 64;
            env.rdram[0x30014] = 1;
            record[0] = 4;
            engine[0] = 1; engine[2] = 0xff; engine[0x21] = 0xff;
            engine[0x22] = 1; engine[0x3c] = 1;
            writeGuestU32(env.rdram.data(), 0x30a48, 1664);
            writeGuestU32(env.rdram.data(), 0x30a70, 38400);
            writeGuestU32(env.rdram.data(), 0x30a74, 4267);
            writeGuestU32(env.rdram.data(), 0x30a78, 0xc0000000);
            auto &audio = env.runtime.audioBackend();
            t.IsFalse(send(1).success, "unavailable output rejects engine initialization");
            t.Equals(metric("engine_updates"), uint64_t(1), "failed sink preserves engine state");
            t.Equals(metric("positional_shot_rng_cursor"), uint64_t(20), "failed initialization rolls back both random draws");
            audio.setAudioReady(true);
            record[64] = 255;
            t.IsFalse(send(2).success, "unimplemented trailing command cannot key on engine");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "failed batch has no engine voice");
            record[64] = 0;
            auto started = send(1);
            t.IsTrue(started.success, "initialize and play the retail neutral engine");
            t.Equals(metric("engine_0_voice_handle"), uint64_t(25), "engine owns core-one voice 24");
            t.Equals(metric("engine_0_mapped_rpm"), uint64_t(4096), "zero requested RPM clamps to original minimum");
            t.Equals(metric("engine_0_flags"), uint64_t(0x201), "initialization commits after real playback submission");
            // Independently calculated Python 4C88 draws: 1318286993,2006883825.
            t.Equals(metric("engine_0_program2_pitch_scale"), uint64_t(64999), "C2C0 uses the second shared random draw");
            t.Equals(metric("positional_shot_rng_cursor"), uint64_t(18), "initialization consumes two random values");
            t.IsFalse(send(1).success, "pending reply cannot restart the engine");
            std::vector<int16_t> output(4000);
            t.Equals(audio.readPcmVoices(output.data(), 2000), 2000u, "engine continues beyond first source pass");
            t.Equals(output.back(), int16_t(-512), "coast program uses original minimum pitch and volume");
            ack(started);
            engine[0x22] = 0;
            writeGuestU32(env.rdram.data(), 0x30a78, 0xd0000000); // Motion flag has no secondary audio effect.
            writeGuestU32(env.rdram.data(), 0x30a4c, 517);
            record[0] = 10; record[1] = 5; record[2] = 32;
            ack(send(1));
            t.Equals(audio.readPcmVoices(output.data(), 1), 1u, "volume update keeps active engine");
            t.Equals(output[0], int16_t(-256), "engine volume command applies to both channels");
            engine[0x21] = 0; // Original frontend has no alias 0x80 road loop.
            engine[0x20] = 4;
            ack(send(1));
            t.Equals(metric("engine_0_skid_voice_handle"), uint64_t(0), "threshold alone cannot key on skid");
            engine[0x20] = 13;
            record[64] = 255;
            const auto beforeSkid = metric("engine_updates");
            t.IsFalse(send(2).success, "invalid trailing command cannot partially start skid");
            t.Equals(metric("engine_updates"), beforeSkid, "rejected skid batch keeps retained state");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "rejected skid does not allocate voice");
            record[64] = 0;
            ack(send(1));
            t.Equals(metric("engine_0_skid_voice_handle"), uint64_t(26), "skid owns a separate voice");
            audio.readPcmVoices(output.data(), 2000);
            t.Equals(output.back(), int16_t(-256), "first skid key-on inherits zero road gain");
            ack(send(1));
            audio.readPcmVoices(output.data(), 1);
            // SFX 100 -> 79; excess 9 -> strength 2027 -> gain 312,
            // each channel 156. +4096 sample contributes 19 after envelope.
            t.Equals(output[0], int16_t(-237), "sustained skid uses original gain calculation");
            engine[0x20] = 1;
            ack(send(1));
            t.Equals(metric("engine_0_skid_voice_handle"), uint64_t(26), "skid hysteresis retains voice below start threshold");
            audio.readPcmVoices(output.data(), 1);
            t.Equals(output[0], int16_t(-256), "retained subthreshold skid has zero gain");
            engine[0x20] = 0;
            ack(send(1));
            t.Equals(metric("engine_0_skid_voice_handle"), uint64_t(0), "zero skid releases only skid voice");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "engine survives skid release");
            // Next alias variant is deliberately finite: rejecting it proves
            // we do not acknowledge an unsupported looping sound or consume
            // its variant/handle when preparation fails.
            engine[0x20] = 13;
            t.IsFalse(send(1).success, "finite next variant cannot masquerade as a loop");
            t.Equals(metric("engine_0_skid_voice_handle"), uint64_t(0), "failed variant does not allocate skid");
            engine[0x20] = 0;
            engine[3] = 1;
            ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "program change reuses engine voice");
            audio.readPcmVoices(output.data(), 2000);
            t.Equals(output.back(), int16_t(255), "acceleration selects program zero and restarts its envelope");
            writeGuestU32(env.rdram.data(), 0x30a54, 20000);
            for (unsigned n = 0; n < 3; ++n) ack(send(1));
            t.Equals(metric("engine_0_mapped_rpm"), uint64_t(5640), "neutral RPM follows original slew and integer mapping");
            auto *listener = env.rdram.data() + 0x30c40;
            std::memset(listener, 0, 64);
            listener[0x3d] = 1; listener[0x3c] = 255; // Position-only sentinel; no module fixtures.
            for (unsigned diagonal : {24u, 40u, 56u})
                writeGuestU32(env.rdram.data(), 0x30c40 + diagonal, 0x10000);
            for (unsigned axis = 0; axis < 3; ++axis)
                writeGuestU32(env.rdram.data(), 0x30a44 + axis * 4, axis == 0 ? 4096 : 0);
            record[64] = 255;
            t.IsFalse(send(2).success, "rejected batch cannot commit a listener update");
            t.Equals(metric("listener_0_matrix_xx"), uint64_t(0), "listener matrix remains unchanged on rejection");
            record[64] = 0;
            ack(send(1));
            t.Equals(metric("listener_0_matrix_xx"), uint64_t(0x10000), "listener owns supplied Q16 matrix");
            audio.readPcmVoices(output.data(), 1);
            t.Equals(output[0], int16_t(511), "positive listener-local X applies original left pan");
            t.Equals(output[1], int16_t(0), "opposite channel is silent at full pan");
            listener[0x3c] = 1;
            t.IsFalse(send(1).success, "effect selection without original modules is rejected");
            std::memset(listener, 0, 64);
            listener[0x3d] = 1; listener[0x3c] = 255; // Position-only sentinel; no module fixtures.
            ack(send(1));
            listener[0x3d] = 0;
            engine[0x22] = 1; engine[0x23] = 1;
            const auto retainedUpdates = metric("engine_updates");
            t.IsFalse(send(1).success, "alternate engine with unavailable thrust sample cannot partially commit");
            t.Equals(metric("engine_updates"), retainedUpdates, "failed alternate engine leaves original state intact");
            engine[0x22] = 0; engine[0x23] = 0;
            // Track selection retires the preview by sending gear zero, zero
            // RPM, and a far-away position, not a dedicated engine-stop opcode.
            engine[2] = 0;
            writeGuestU32(env.rdram.data(), 0x30a54, 0);
            for (unsigned axis = 0; axis < 3; ++axis)
                writeGuestU32(env.rdram.data(), 0x30a44 + axis * 4, 0x3e8000);
            ack(send(1));
            t.Equals(metric("engine_0_gear"), uint64_t(0), "retirement retains the actual gear change");
            t.IsTrue((metric("engine_0_flags") & 2) != 0, "gear change starts original downward RPM ramp");
            t.Equals(metric("engine_0_voice_handle"), uint64_t(0), "far-away engine releases its loop");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "inaudible retirement removes owned playback");
            for (uint32_t pendingFlag : {0u})
            {
                engine[0x21] = pendingFlag ? 0xff : 8; // Surface8 has a transient sound.
                writeGuestU32(env.rdram.data(), 0x30a78, pendingFlag);
                for (unsigned axis = 0; axis < 3; ++axis)
                    writeGuestU32(env.rdram.data(), 0x30a44 + axis * 4, 0x3e8000);
                const auto farEffect = send(1);
                t.IsTrue(farEffect.success, "inaudible surface/effect updates must not request playback");
                ack(farEffect);
                t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "inaudible effect changes allocate no voice");
                const auto farUpdates = metric("engine_updates");
                for (unsigned axis = 0; axis < 3; ++axis)
                    writeGuestU32(env.rdram.data(), 0x30a44 + axis * 4, 0);
                audio.setAudioReady(false);
                t.IsFalse(send(1).success, "an audible surface effect remains pending if its sink refuses playback");
                t.Equals(metric("engine_updates"), farUpdates, "rejected audible effect preserves retained state");
                t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "rejected effect cannot partially restart an engine");
                audio.setAudioReady(true);
            }
            engine[0x21] = 0xff;
            writeGuestU32(env.rdram.data(), 0x30a78, 0);
            engine[2] = 0xff;
            writeGuestU32(env.rdram.data(), 0x30a54, 20000);
            for (unsigned axis = 0; axis < 3; ++axis)
                writeGuestU32(env.rdram.data(), 0x30a44 + axis * 4, 0);
            ack(send(1));
            t.Equals(metric("engine_0_flags") & 6, uint64_t(0), "higher requested RPM completes descending ramp");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "returning within range resumes owned engine");
            writeGuestU32(env.rdram.data(), 0x30a78, 0x20000000);
            ack(send(1));
            t.Equals(metric("engine_0_program2_voice_handle"), uint64_t(0), "absent program2 fails key-on without fabricating a sample");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "absent effect leaves the engine running");
            writeGuestU32(env.rdram.data(), 0x30a78, 0);
            env.rdram[0x30014] = 0;
            record[0] = 25;
            ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "pause releases engine playback");
            t.Equals(metric("engine_0_voice_handle"), uint64_t(0), "pause clears engine voice ownership");
            record[0] = 4;
            ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "resume rebuilds engine voice from retained configuration");
            record[0] = 5;
            ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "disable releases persistent engine voice");
            t.Equals(metric("engine_0_voice_handle"), uint64_t(0), "disable clears owned handle");
            record[0] = 4;
            ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "enable resumes engine with retained bank and RPM");
            const auto retainedBanks = metric("bank_allocated_bytes");
            record[0] = 15; record[64] = 17; record[128] = 255;
            t.IsFalse(send(3).success, "invalid trailing work cannot partially tear down frontend audio");
            t.Equals(metric("bank_allocated_bytes"), retainedBanks, "rejected teardown retains banks");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "rejected teardown keeps playing engine");
            record[128] = 0;
            ack(send(1));
            t.Equals(metric("level_engine_count"), uint64_t(0), "engine close clears original engine count");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "engine close releases persistent voice");
            t.Equals(metric("bank_allocated_bytes"), retainedBanks, "engine close alone retains loaded banks");
            record[0] = 17; record[64] = 0;
            ack(send(1));
            t.Equals(metric("bank_allocated_bytes"), uint64_t(0), "module close returns bank allocation budget");
            t.Equals(metric("sound_definition_count"), uint64_t(0), "module close releases aliases and variants");
            t.Equals(metric("sound_table_count"), uint64_t(0), "module close releases descriptor tables");
            t.Equals(metric("sound_enabled"), uint64_t(0), "module close disables normal sound");
            record[0] = 15; record[64] = 17;
            ack(send(2));
            t.Equals(metric("bank_allocated_bytes"), uint64_t(0), "repeated close does not double-release banks");
            // Fresh race banks expose the road and extra common race aliases.
            // Both use the existing independently known looping PCM fixture.
            table.assign(308, 0);
            word(table, 0, 0x00020007);
            word(table, 4, 0x00040032); word(table, 8, 20);
            word(table, 12, 0x00040033); word(table, 16, 164);
            constexpr std::array<uint16_t, 16> raceAliases{2,1,3,19,18,11,23,20,25,26,290,21,128,130,129,145};
            for (unsigned bankIndex = 0; bankIndex < 2; ++bankIndex)
                for (unsigned i = 0; i < 4; ++i) {
                    const unsigned at = 20 + bankIndex * 144 + i * 36;
                    table[at] = uint8_t(128 + i); table[at + 4] = 1; table[at + 5] = 1;
                    for (unsigned j = 0; j < 4; ++j) {
                        table[at + 8 + j * 2] = uint8_t(raceAliases[i * 4 + j]);
                        table[at + 9 + j * 2] = uint8_t(raceAliases[i * 4 + j] >> 8);
                    }
                }
            t.IsTrue(resource(2, 0x43736864, table).success, "load race alias table");
            // Add a third independent program without changing either engine
            // fixture. Program2 is a +4096 loop with the same ADSR/base pitch.
            auto engineHeader = header;
            header.assign(100, 0);
            std::copy_n(engineHeader.begin(), 16, header.begin());
            header[4] = 3; word(header, 12, 96);
            for (unsigned program = 0; program < 3; ++program) {
                const unsigned at = 28 + program * 24;
                word(header, 16 + program * 4, at);
                std::copy_n(engineHeader.begin() + 24 + (program == 1 ? 24 : 0), 24, header.begin() + at);
                word(header, at + 20, program * 32);
            }
            body.resize(96);
            std::copy_n(body.begin(), 32, body.begin() + 64);
            for (unsigned identity : {50u, 51u}) {
                t.IsTrue(resource(0, 0x43766b68, header, identity).success, "retain race bank header");
                t.IsTrue(resource(1, 0x43766b62, body, identity).success, "retain race looping samples");
            }
            prepareRumbleControl(env, iop);
            std::memset(record, 0, 0xc80);
            env.rdram[0x30014] = 0; env.rdram[0x3000e] = 64;
            record[0] = 16; record[1] = uint8_t(scenario[1] / 2); record[2] = uint8_t(scenario[1] % 2);
            record[3] = 2; record[4] = 1;
            record[6] = 1; record[7] = 255; record[10] = 1;
            ack(send(1));
            t.Equals(metric("level_environment"), uint64_t(scenario[1]), "retain selected race environment independently of engine banks");
            std::memset(record, 0, 64); record[0] = 4;
            env.rdram[0x30014] = 1;
            for (unsigned i = 0; i < 2; ++i) {
                auto *e = engine + i * 64;
                e[0] = 1; e[1] = uint8_t(i); e[2] = 255; e[0x21] = i ? 255 : 0;
                e[0x22] = 1; e[0x3d] = 255;
                writeGuestU32(env.rdram.data(), 0x30a70 + i * 64, 38400);
                writeGuestU32(env.rdram.data(), 0x30a74 + i * 64, 4267);
                writeGuestU32(env.rdram.data(), 0x30a78 + i * 64, i ? 1 : 0x10000);
            }
            record[64] = 255;
            t.IsFalse(send(2).success, "rejected race update cannot start either car or road voice");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "race batch remains atomic");
            record[64] = 0;
            ack(send(1));
            t.Equals(metric("engine_1_voice_handle"), uint64_t(25), "louder player allocates before opponent");
            t.Equals(metric("engine_0_voice_handle"), uint64_t(26), "opponent retains independent engine");
            t.Equals(metric("engine_0_road_voice_handle"), uint64_t(27), "road loop starts even at zero speed");
            t.Equals(metric("engine_0_program2_pitch_scale"), uint64_t(65071), "first race engine continues shared random sequence");
            t.Equals(metric("engine_1_program2_pitch_scale"), uint64_t(70851), "second race engine has its own pitch variation");
            audio.readPcmVoices(output.data(), 2000);
            t.Equals(output.back(), int16_t(-896), "opponent engine mixes at original three-quarter attenuation");
            engine[0x22] = engine[64 + 0x22] = 0;
            engine[0x23] = 0x48; engine[64 + 0x23] = 0x62; // Unused outside initialization.
            writeGuestU32(env.rdram.data(), 0x30a50, 64);
            ack(send(1));
            audio.readPcmVoices(output.data(), 1);
            t.Equals(output[0], int16_t(-808), "road loop gain follows original speed and SFX volume arithmetic");
            engine[0x21] = 11;
            ack(send(1));
            t.Equals(metric("engine_0_road_voice_handle"), uint64_t(27), "surface eleven selects its road alias without losing the engine");
            engine[0x21] = 8;
            const auto beforeMissingTransient = metric("positional_shot_rng_cursor");
            ack(send(1));
            t.Equals(metric("positional_shot_rng_cursor"), beforeMissingTransient,
                "B114 missing transient alias consumes no random draw");
            t.Equals(metric("engine_0_road_voice_handle"), uint64_t(27),
                "missing transient alias still permits the defined road loop");
            t.Equals(audio.activePcmVoiceMask(), (uint64_t(7) << 24),
                "missing transient does not fabricate another voice");
            engine[0x21] = 255;
            ack(send(1));
            t.Equals(metric("engine_0_road_voice_handle"), uint64_t(0), "surface exit releases road loop only");
            audio.readPcmVoices(output.data(), 1);
            t.Equals(output[0], int16_t(-896), "surface exit preserves both engine phases and gains");
            engine[0x21] = 0;
            ack(send(1));
            t.Equals(metric("engine_0_road_voice_handle"), uint64_t(27), "returning to road resumes owned surface sound");
            const auto beforeProgram2 = audio.activePcmVoiceMask();
            writeGuestU32(env.rdram.data(), 0x30a78, 0x20000000);
            record[64] = 255;
            t.IsFalse(send(2).success, "rejected batch cannot partially start program2");
            t.Equals(audio.activePcmVoiceMask(), beforeProgram2, "program2 start is transactional");
            record[64] = 0;
            ack(send(1));
            const auto program2Handle = metric("engine_0_program2_voice_handle");
            t.IsTrue(program2Handle != 0, "audible vehicle flag owns program2 voice");
            t.Equals(audio.activePcmVoiceMask(), beforeProgram2 | (uint64_t(1) << (program2Handle - 1)),
                "program2 coexists with engine and road voices");
            ack(send(1));
            t.Equals(metric("engine_0_program2_voice_handle"), program2Handle, "held flag updates the same program2 voice");
            audio.readPcmVoices(output.data(), 2000);
            t.Equals(output.back(), int16_t(-335), "program2 uses original SFX volume and opponent attenuation");
            record[0] = 25;
            ack(send(1));
            t.Equals(metric("engine_0_program2_voice_handle"), uint64_t(0), "pause clears program2 ownership");
            record[0] = 4;
            ack(send(1));
            t.IsTrue(metric("engine_0_program2_voice_handle") != 0, "resume restarts held program2 from retained state");
            const auto resumedOtherVoices = audio.activePcmVoiceMask() &
                ~(uint64_t(1) << (metric("engine_0_program2_voice_handle") - 1));
            writeGuestU32(env.rdram.data(), 0x30a78, 0);
            ack(send(1));
            t.Equals(metric("engine_0_program2_voice_handle"), uint64_t(0), "clearing flag stops program2");
            t.Equals(audio.activePcmVoiceMask(), resumedOtherVoices, "program2 release preserves other owners");
            // Retail BBFC owns alias20 while vehicle flag0x2000 is held.
            writeGuestU32(env.rdram.data(), 0x30a78, 0x2000);
            record[64] = 255;
            const auto beforeSecondary = audio.activePcmVoiceMask();
            t.IsFalse(send(2).success, "rejected batch cannot start secondary vehicle effect");
            t.Equals(audio.activePcmVoiceMask(), beforeSecondary, "secondary effect is transactional");
            record[64] = 0;
            auto secondary = send(1);
            t.IsTrue(secondary.success, "vehicle flag0x2000 starts original alias20 effect");
            if (!secondary.success) return;
            ack(secondary);
            const auto effectHandle = metric("engine_0_effect20_voice_handle");
            t.IsTrue(effectHandle != 0, "secondary effect owns a distinct voice");
            t.Equals(audio.activePcmVoiceMask(), beforeSecondary | (uint64_t(1) << (effectHandle - 1)),
                "secondary effect preserves both engines and road voice");
            audio.readPcmVoices(output.data(), 2000);
            t.Equals(output.back(), int16_t(-335), "secondary effect uses original SFX gain and opponent attenuation: actual " + std::to_string(output.back()));
            ack(send(1));
            t.Equals(metric("engine_0_effect20_voice_handle"), effectHandle, "held flag updates existing effect");
            writeGuestU32(env.rdram.data(), 0x30a78, 0);
            ack(send(1));
            t.Equals(metric("engine_0_effect20_voice_handle"), uint64_t(0), "flag release stops secondary effect");
            t.Equals(audio.activePcmVoiceMask(), beforeSecondary, "flag release preserves other owners");
            writeGuestU32(env.rdram.data(), 0x30a78, 0x80000);
            engine[0x3d] = 0;
            record[64] = 255;
            t.IsFalse(send(2).success, "rejected batch cannot start selector effect");
            t.Equals(audio.activePcmVoiceMask(), beforeSecondary, "selector effect rollback preserves owners");
            record[64] = 0;
            auto selectorStart = send(1);
            t.IsTrue(selectorStart.success, "flag0x80000 starts selector-zero alias145");
            if (!selectorStart.success) return;
            ack(selectorStart);
            const auto selectorHandle = metric("engine_0_selector_effect_voice_handle");
            t.IsTrue(selectorHandle != 0, "selector effect owns an independent voice");
            t.Equals(audio.activePcmVoiceMask(), beforeSecondary | (uint64_t(1) << (selectorHandle - 1)),
                "selector key-on preserves existing engine and road voices");
            audio.readPcmVoices(output.data(), 2000);
            // +4096 at full envelope, SFX79, strength64/256, opponent3/4,
            // centered half gain: (4095 * 948)>>15 =118 over baseline -808.
            t.Equals(output.back(), int16_t(-690), "selector effect uses original strength and spatial gain");
            engine[0x3d] = 4; // Alias zero does not replace an already owned voice.
            ack(send(1));
            t.Equals(metric("engine_0_selector_effect_voice_handle"), selectorHandle, "held voice survives selector changes");
            writeGuestU32(env.rdram.data(), 0x30a78, 0);
            ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), beforeSecondary, "flag release stops only selector effect");
            writeGuestU32(env.rdram.data(), 0x30a78, 0x80000);
            ack(send(1));
            t.Equals(metric("engine_0_selector_effect_voice_handle"), uint64_t(0), "unmapped selector has no fabricated voice");
            engine[0x3d] = 255;
            ack(send(1));
            t.Equals(metric("engine_0_selector_effect_voice_handle"), uint64_t(0), "negative selector skips key-on");
            engine[0x3d] = 19;
            ack(send(1));
            t.IsTrue(metric("engine_0_selector_effect_voice_handle") != 0, "out-of-table nonnegative selector falls back to zero");
            writeGuestU32(env.rdram.data(), 0x30a78, 0);
            ack(send(1));
            auto finiteBody = body;
            finiteBody[1] = 0; finiteBody[17] = 1;
            finiteBody[65] = 0; finiteBody[81] = 1;
            std::array<uint8_t, 0xcc0> savedEngineBatch{};
            std::copy_n(env.rdram.data() + 0x30000, savedEngineBatch.size(), savedEngineBatch.begin());
            std::vector<uint8_t> finiteTable(224, 0);
            word(finiteTable, 0, 0x00050007);
            const std::array<uint16_t, 4> finiteAliases{146, 147,
                uint16_t(bbfcFlag == 4 ? 25 : 290), uint16_t(bbfcFlag == 4 ? 26 : 21)};
            for (unsigned i = 0; i < 4; ++i) {
                word(finiteTable, 4 + i * 8, 0x00010034 + i);
                word(finiteTable, 8 + i * 8, 44 + i * 36);
                const unsigned at = 44 + i * 36;
                finiteTable[at] = uint8_t(132 + i); finiteTable[at + 4] = 1;
                finiteTable[at + 5] = 1; finiteTable[at + 8] = uint8_t(finiteAliases[i]);
                finiteTable[at + 9] = uint8_t(finiteAliases[i] >> 8);
            }
            word(finiteTable, 36, 0x00010038); word(finiteTable, 40, 188);
            finiteTable[188] = 240; finiteTable[192] = finiteTable[193] = 1;
            finiteTable[196] = 133; finiteTable[198] = 161;
            t.IsTrue(resource(2, 0x43736864, finiteTable, 52).success, "register independent finite effect alias");
            t.IsTrue(resource(0, 0x43766b68, header, 52).success, "retain finite effect header");
            t.IsTrue(resource(1, 0x43766b62, finiteBody, 52).success, "retain finite effect sample");
            prepareRumbleControl(env, iop);
            std::copy(savedEngineBatch.begin(), savedEngineBatch.end(), env.rdram.begin() + 0x30000);
            writeGuestU32(env.rdram.data(), 0x30a78, 0x80000); engine[0x3d] = 1;
            ack(send(1));
            t.IsTrue(metric("engine_0_selector_effect_voice_handle") != 0, "finite selected effect keys on");
            ack(send(1)); // Updating must retain finite semantics, not turn it into a loop.
            audio.readPcmVoices(output.data(), 2000);
            t.Equals(audio.activePcmVoiceMask(), beforeSecondary, "finite effect expires through real sink consumption");
            engine[0x3d] = 4;
            ack(send(1));
            t.Equals(metric("engine_0_selector_effect_voice_handle"), uint64_t(0), "completed effect loses ownership before slot reuse");
            engine[0x3d] = 0;
            ack(send(1));
            // Bank switching retires secondary owners; program2 can also be
            // finite. Updating it must not change its original repeat flag.
            engine[0x3c] = 2;
            writeGuestU32(env.rdram.data(), 0x30a78, 0x20000000);
            ack(send(1));
            const auto finiteProgram2 = metric("engine_0_program2_voice_handle");
            t.IsTrue(finiteProgram2 != 0, "bank switch starts finite program2 from new bank");
            t.Equals(metric("engine_0_selector_effect_voice_handle"), uint64_t(0), "bank switch retires the prior selector owner");
            ack(send(1));
            audio.readPcmVoices(output.data(), 2000);
            t.Equals(audio.activePcmVoiceMask() & (uint64_t(1) << (finiteProgram2 - 1)), uint64_t(0),
                "finite program2 expires even after updates");
            ack(send(1));
            t.IsTrue(metric("engine_0_program2_voice_handle") != 0, "held flag can restart a completed finite effect");
            audio.readPcmVoices(output.data(), 2000);
            writeGuestU32(env.rdram.data(), 0x30a78, 0x2000);
            ack(send(1));
            t.Equals(metric("engine_0_program2_voice_handle"), uint64_t(0), "completion clears program2 before another effect reuses its slot");
            // A synthetic predictor-dependent loop needs a settling pass.
            // Initial +4096 decays through predictor1; subsequent loops reach
            // zero. Exact recurrence must preserve that prefix, not reject it.
            std::copy_n(env.rdram.data() + 0x30000, savedEngineBatch.size(), savedEngineBatch.begin());
            auto settlingBody = body;
            settlingBody.resize(112, 0);
            std::fill(settlingBody.begin() + 64, settlingBody.end(), 0);
            std::fill(settlingBody.begin() + 66, settlingBody.begin() + 80, 0x11);
            settlingBody[80] = settlingBody[96] = 0x1c;
            settlingBody[81] = 6; settlingBody[97] = 3;
            auto settlingHeader = header;
            word(settlingHeader, 12, uint32_t(settlingBody.size()));
            t.IsTrue(resource(0, 0x43766b68, settlingHeader, 53).success, "retain settling header");
            t.IsTrue(resource(1, 0x43766b62, settlingBody, 53).success, "retain settling samples");
            prepareRumbleControl(env, iop);
            std::copy(savedEngineBatch.begin(), savedEngineBatch.end(), env.rdram.begin() + 0x30000);
            engine[0x3c] = 3;
            writeGuestU32(env.rdram.data(), 0x30a78, 0x20000000);
            ack(send(1));
            const auto settlingHandle = metric("engine_0_program2_voice_handle");
            t.IsTrue(settlingHandle != 0, "nonstationary first loop is retained until exact recurrence");
            audio.readPcmVoices(output.data(), 2000);
            t.IsTrue(output[80] > output.back() + 100,
                "predictor loop retains its audible prefix before settling to silence");
            t.IsTrue((audio.activePcmVoiceMask() & (uint64_t(1) << (settlingHandle - 1))) != 0,
                "settled loop continues after its transient prefix");
            for (unsigned axis = 0; axis < 3; ++axis)
                writeGuestU32(env.rdram.data(), 0x30a44 + axis * 4, 0x3e8000);
            ack(send(1));
            t.Equals(metric("engine_0_road_voice_handle"), uint64_t(0), "inaudible opponent releases road effect");
            t.Equals(metric("engine_0_voice_handle"), uint64_t(0), "inaudible opponent releases engine");
            t.Equals(metric("engine_0_effect20_voice_handle"), uint64_t(0), "inaudible opponent releases secondary effect");
            t.Equals(metric("engine_0_selector_effect_voice_handle"), uint64_t(0), "selector voice is retired independently");
            t.Equals(metric("engine_0_program2_voice_handle"), uint64_t(0), "inaudible opponent releases program2");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "player survives opponent retirement");
            // Exercise both BBFC pairs through the same independent transport/PCM checks.
            // Override the activation alias with a synthetic finite bank, preserving
            // its owned loop and ordinary player/opponent engine fixtures.
            std::copy_n(env.rdram.data() + 0x30000, savedEngineBatch.size(), savedEngineBatch.begin());
            t.IsTrue(resource(0, 0x43766b68, header, 54).success, "retain activation bank header");
            t.IsTrue(resource(1, 0x43766b62, finiteBody, 54).success, "retain finite activation sample");
            prepareRumbleControl(env, iop);
            std::copy(savedEngineBatch.begin(), savedEngineBatch.end(), env.rdram.begin() + 0x30000);
            engine[0x3c] = 1;
            for (unsigned axis = 0; axis < 3; ++axis)
                writeGuestU32(env.rdram.data(), 0x30a44 + axis * 4, 0);
            writeGuestU32(env.rdram.data(), 0x30a78, 0);
            ack(send(1));
            ack(send(1)); // Stabilize the listener-relative distance/Doppler.
            audio.readPcmVoices(output.data(), 2000);
            const auto beforeEffect4 = audio.activePcmVoiceMask();
            const auto beforeEffect4Rng = metric("positional_shot_rng_cursor");
            writeGuestU32(env.rdram.data(), 0x30a78, bbfcFlag);
            record[64] = 255;
            t.IsFalse(send(2).success, "rejected batch cannot start activation or owned BBFC effect");
            t.Equals(audio.activePcmVoiceMask(), beforeEffect4, "BBFC effect rejection preserves PCM");
            t.Equals(metric("engine_0_flags") & bbfcLatch, uint64_t(0), "rejection preserves activation latch");
            record[64] = 0;
            audio.setAudioReady(false);
            t.IsFalse(send(1).success, "unavailable sink rolls back both BBFC effect voices");
            t.Equals(metric(effectMetric), uint64_t(0), "failed sink publishes no BBFC effect owner");
            t.Equals(metric("engine_0_flags") & bbfcLatch, uint64_t(0), "failed sink preserves activation latch");
            audio.setAudioReady(true);
            ack(send(1));
            const auto ownedBbfcHandle = metric(effectMetric);
            t.IsTrue(ownedBbfcHandle != 0, "effect flag owns its loop");
            const uint64_t ownedBbfcBit = uint64_t(1) << (ownedBbfcHandle - 1);
            const auto activationBit = audio.activePcmVoiceMask() & ~(beforeEffect4 | ownedBbfcBit);
            t.IsTrue(activationBit && !(activationBit & (activationBit - 1)), "activation has one independent voice");
            t.Equals(metric("engine_0_flags") & bbfcLatch, uint64_t(bbfcLatch), "accepted activation sets latch");
            ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), beforeEffect4 | ownedBbfcBit | activationBit,
                "held effect updates owner without replaying activation");
            writeGuestU32(env.rdram.data(), 0x30a78, 0);
            ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), beforeEffect4 | activationBit,
                "flag release stops owned loop but lets detached activation finish");
            t.Equals(metric("engine_0_flags") & bbfcLatch, uint64_t(0), "audible release with owner clears latch");
            audio.readPcmVoices(output.data(), 2000);
            t.Equals(audio.activePcmVoiceMask(), beforeEffect4, "finite activation expires through PCM consumption");
            t.IsTrue(output[20] > output.back() + 100, "detached activation contributes audible PCM before finishing");
            writeGuestU32(env.rdram.data(), 0x30a78, bbfcFlag);
            ack(send(1));
            const auto restarted4 = metric(effectMetric);
            audio.readPcmVoices(output.data(), 2000);
            t.Equals(audio.activePcmVoiceMask(), beforeEffect4 | (uint64_t(1) << (restarted4 - 1)),
                "retriggered activation finishes while owned loop continues");
            record[0] = 25;
            ack(send(1));
            t.Equals(metric(effectMetric), uint64_t(0), "pause clears BBFC effect ownership");
            t.Equals(metric("engine_0_flags") & bbfcLatch, uint64_t(bbfcLatch), "pause retains activation history");
            record[0] = 4;
            ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), beforeEffect4 |
                (uint64_t(1) << (metric(effectMetric) - 1)),
                "resume restarts loop without another detached activation");
            t.Equals(metric("positional_shot_rng_cursor"), beforeEffect4Rng, "BBFC effect consumes no random pitch draws");
            for (unsigned axis = 0; axis < 3; ++axis)
                writeGuestU32(env.rdram.data(), 0x30a44 + axis * 4, 0x3e8000);
            ack(send(1));
            t.Equals(metric(effectMetric), uint64_t(0), "range retirement clears owned BBFC effect");
            t.Equals(metric("engine_0_flags") & bbfcLatch, uint64_t(bbfcLatch), "range retirement retains activation history");
            for (unsigned axis = 0; axis < 3; ++axis)
                writeGuestU32(env.rdram.data(), 0x30a44 + axis * 4, 0);
            ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), beforeEffect4 |
                (uint64_t(1) << (metric(effectMetric) - 1)),
                "range return resumes owned loop without activation");
            engine[0x3c] = 2;
            ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), beforeEffect4 |
                (uint64_t(1) << (metric(effectMetric) - 1)),
                "bank change preserves activation history and retires old ownership");
            // A different valid bank may supply a finite26. Completion must
            // clear ownership before reuse while retaining the original latch.
            writeGuestU32(env.rdram.data(), 0x30a78, 0);
            ack(send(1));
            std::copy_n(env.rdram.data() + 0x30000, savedEngineBatch.size(), savedEngineBatch.begin());
            t.IsTrue(resource(0, 0x43766b68, header, 55).success, "retain finite owned-effect header");
            t.IsTrue(resource(1, 0x43766b62, finiteBody, 55).success, "retain finite owned-effect sample");
            prepareRumbleControl(env, iop);
            std::copy(savedEngineBatch.begin(), savedEngineBatch.end(), env.rdram.begin() + 0x30000);
            writeGuestU32(env.rdram.data(), 0x30a78, bbfcFlag);
            ack(send(1));
            ack(send(1)); // Held updates must preserve finite repeat semantics.
            audio.readPcmVoices(output.data(), 2000);
            t.Equals(audio.activePcmVoiceMask(), beforeEffect4, "finite activation and owned sample finish through actual mixing");
            writeGuestU32(env.rdram.data(), 0x30a78, 0);
            ack(send(1));
            t.Equals(metric(effectMetric), uint64_t(0), "completion clears BBFC effect before slot reuse");
            t.Equals(metric("engine_0_flags") & bbfcLatch, uint64_t(bbfcLatch),
                "flag-off after completion retains history because no owned voice remains");
            writeGuestU32(env.rdram.data(), 0x30a78, bbfcFlag);
            ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), beforeEffect4 |
                (uint64_t(1) << (metric(effectMetric) - 1)),
                "completed activation history suppresses detached retrigger");
            // Both flags may coexist; one release must not clear the other's
            // owner or activation latch, even when their samples share a bank.
            writeGuestU32(env.rdram.data(), 0x30a78, 12); ack(send(1));
            const auto otherMetric = bbfcFlag == 4 ? "engine_0_effect8_voice_handle" : "engine_0_effect4_voice_handle";
            const auto otherHandle = metric(otherMetric);
            t.IsTrue(otherHandle && metric(effectMetric) && otherHandle != metric(effectMetric),
                "simultaneous BBFC effects own separate voices");
            t.Equals(metric("engine_0_flags") & 0xc00, uint64_t(0xc00), "both independent activation bits are set");
            writeGuestU32(env.rdram.data(), 0x30a78, 12 ^ bbfcFlag); ack(send(1));
            t.Equals(metric(effectMetric), uint64_t(0), "releasing one BBFC flag clears only its owner");
            t.Equals(metric(otherMetric), otherHandle, "other BBFC effect survives independent flag release");
            t.Equals(metric("engine_0_flags") & 0xc00, uint64_t(0xc00 ^ bbfcLatch), "other activation history survives");
            record[64] = 0;
            env.rdram[0x30014] = 0;
            std::memset(record, 0, 64);
            record[0] = 16; record[1] = 7; record[2] = 1; record[3] = 1; record[4] = 1;
            const auto resetForSurface = send(1);
            t.IsTrue(resetForSurface.success, "level reset clears playing engines");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "level reset releases engine PCM");
            t.Equals(metric("engine_0_x"), uint64_t(0), "level reset clears retained position");
            t.Equals(metric("engine_aliases_ready"), uint64_t(0), "level reset requires a fresh alias lookup");
            t.Equals(metric(effectMetric), uint64_t(0), "level reset clears owned BBFC effect");
            ack(resetForSurface);

            // A finite synthetic sound exposes B114's two transient aliases.
            // Register it after the missing-alias checks above.
            std::vector<uint8_t> transientHeader(44, 0), transientBody(32, 0x11);
            word(transientHeader, 0, 2); transientHeader[4] = 1; word(transientHeader, 12, 32);
            word(transientHeader, 16, 20); transientHeader[20] = 1;
            transientHeader[34] = 0x0f; transientHeader[35] = 0; // Immediate ADSR attack/sustain.
            transientHeader[38] = 0; transientHeader[39] = 0x10; // Unity pitch.
            transientBody[0] = transientBody[16] = 0;
            transientBody[1] = 0; transientBody[17] = 1; // Finite two-block sample.
            t.IsTrue(resource(0, 0x43766b68, transientHeader, 56).success, "retain finite surface header");
            t.IsTrue(resource(1, 0x43766b62, transientBody, 56).success, "retain finite surface sample");
            prepareRumbleControl(env, iop);
            std::memset(record, 0, 0xc80);
            record[0] = 16; record[1] = 5; record[3] = 1; record[4] = 1; record[6] = 1;
            env.rdram[0x30014] = 0; ack(send(1));
            std::memset(record, 0, 64); record[0] = 4; env.rdram[0x30014] = 1;
            engine[0] = 1; engine[1] = 1; engine[2] = 255; engine[0x21] = 8; engine[0x22] = 1; engine[0x3d] = 255;
            writeGuestU32(env.rdram.data(), 0x30a50, 64);
            writeGuestU32(env.rdram.data(), 0x30a70, 38400);
            writeGuestU32(env.rdram.data(), 0x30a74, 4267);
            writeGuestU32(env.rdram.data(), 0x30a78, 0x10000);
            const auto beforeSurfaceRandom = metric("positional_shot_rng_cursor");
            audio.setAudioReady(false);
            t.IsFalse(send(1).success, "surface start cannot commit when audio sink refuses");
            t.Equals(metric("positional_shot_rng_cursor"), beforeSurfaceRandom, "failed surface batch rolls back random state");
            audio.setAudioReady(true); ack(send(1));
            const auto entryRandom = metric("positional_shot_rng_cursor");
            const auto engineHandle = metric("engine_0_voice_handle"), roadHandle = metric("engine_0_road_voice_handle");
            if (!engineHandle || !roadHandle) throw std::runtime_error("surface fixture must retain engine and road voices");
            const auto steadyMask = (uint64_t(1) << (engineHandle - 1)) | (uint64_t(1) << (roadHandle - 1));
            t.IsTrue(engineHandle && roadHandle && audio.activePcmVoiceMask() != steadyMask, "surface entry starts a separate transient voice");
            engine[0x22] = 0;
            audio.readPcmVoices(output.data(), 2000);
            t.Equals(audio.activePcmVoiceMask(), steadyMask, "finite surface voice completes without retiring engine or road");
            ack(send(1));
            t.Equals(metric("positional_shot_rng_cursor"), entryRandom, "unchanged surface at same distance does not retrigger");
            // Speed64: 0x300 + 64*(0xa00-0x300)/128 = 1664; strict greater-than.
            writeGuestU32(env.rdram.data(), 0x30a64, 1664); ack(send(1));
            t.Equals(metric("positional_shot_rng_cursor"), entryRandom, "exact surface interval does not retrigger");
            writeGuestU32(env.rdram.data(), 0x30a64, 1665); ack(send(1));
            t.Equals(metric("positional_shot_rng_cursor"), entryRandom ? entryRandom - 1 : uint64_t(19), "passing interval consumes one original random draw");
            t.IsTrue(audio.activePcmVoiceMask() != steadyMask, "distance interval launches another detached sound");
            audio.readPcmVoices(output.data(), 2000);
            engine[0x21] = 17; ack(send(1));
            const auto surface17Random = metric("positional_shot_rng_cursor");
            audio.readPcmVoices(output.data(), 2000);
            writeGuestU32(env.rdram.data(), 0x30a64, 1665 + 4096); ack(send(1));
            t.Equals(metric("positional_shot_rng_cursor"), surface17Random, "surface17 uses its longer strict interval");
            writeGuestU32(env.rdram.data(), 0x30a64, 1665 + 4097); ack(send(1));
            t.Equals(metric("positional_shot_rng_cursor"), surface17Random ? surface17Random - 1 : uint64_t(19), "surface17 interval advances RNG once");

            // AC64: Thor/XXS-TOMCAT keep program1 at Doppler-only pitch
            // and add alias18 while accelerating. All samples are synthetic.
            prepareRumbleControl(env, iop);
            std::memset(record, 0, 0xc80);
            env.rdram[0x30014] = 0; env.rdram[0x3000e] = 64;
            record[0] = 16; record[1] = 7; record[2] = 1; record[3] = 1; record[4] = 1; record[6] = 1;
            ack(send(1));
            std::memset(record, 0, 64); record[0] = 4;
            env.rdram[0x30014] = 1;
            engine[0] = 1; engine[2] = 255; engine[0x21] = 255;
            engine[0x22] = 1; engine[0x23] = 1;
            writeGuestU32(env.rdram.data(), 0x30a70, 38400);
            writeGuestU32(env.rdram.data(), 0x30a74, 4267);
            ack(send(1));
            t.Equals(metric("engine_0_flags") & 0x280, uint64_t(0x280), "alternate initialization preserves original mode bit");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "coasting alternate owns only the main engine");
            audio.readPcmVoices(output.data(), 2000);
            t.Equals(output.back(), int16_t(-512), "alternate coasting plays program1");
            engine[0x22] = 0; engine[3] = 1;
            writeGuestU32(env.rdram.data(), 0x30a54, 24000);
            record[64] = 255;
            t.IsFalse(send(2).success, "invalid trailing command cannot start alternate thrust");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "rejected thrust leaves existing engine untouched");
            t.Equals(metric("engine_0_alternate_engine_voice_handle"), uint64_t(0), "rejected thrust has no owner");
            record[64] = 0; ack(send(1));
            t.Equals(metric("engine_0_alternate_engine_voice_handle"), uint64_t(26), "throttle allocates independent alias18 voice");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(3) << 24, "primary and thrust play together");
            audio.readPcmVoices(output.data(), 2000);
            // Alias18 selects program0: +4096 through Q15 ADSR32767
            // and Q15 gain4096 becomes +511. Program1 becomes -512; sum=-1.
            t.Equals(output.back(), int16_t(-1), "throttle mixes program1 primary and alias18 program0; actual=" + std::to_string(output.back()));
            ack(send(1));
            t.Equals(metric("engine_0_alternate_engine_voice_handle"), uint64_t(26), "held throttle retains its existing owner");
            audio.readPcmVoices(output.data(), 2000);
            t.Equals(output.back(), int16_t(-1), "held throttle continues both sample loops; actual=" + std::to_string(output.back()));
            engine[3] = 0; ack(send(1));
            t.Equals(metric("engine_0_alternate_engine_voice_handle"), uint64_t(0), "coasting releases thrust owner");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "coasting retains program1 engine");
            audio.readPcmVoices(output.data(), 2000);
            t.Equals(output.back(), int16_t(-512), "RPM changes do not switch alternate primary to acceleration program0");
            engine[3] = 1; ack(send(1));
            record[0] = 5; ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "pause releases both alternate voices");
            record[0] = 4; ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), uint64_t(3) << 24, "resume restores primary and thrust");
            for (unsigned axis = 0; axis < 3; ++axis)
                writeGuestU32(env.rdram.data(), 0x30a44 + axis * 4, 0x3e8000);
            ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "track-menu distance retires both alternate voices");
            t.Equals(metric("engine_0_alternate_engine_voice_handle"), uint64_t(0), "distance retirement clears thrust owner");
            for (unsigned axis = 0; axis < 3; ++axis)
                writeGuestU32(env.rdram.data(), 0x30a44 + axis * 4, 0);
            ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), uint64_t(3) << 24, "audible alternate returns with both voices");
            engine[0x22] = 1; engine[0x23] = 0; ack(send(1));
            t.Equals(metric("engine_0_flags") & 0x80, uint64_t(0), "ordinary initialization clears alternate mode");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "switching back stops thrust without leaking its voice");
            record[0] = 15; ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "engine close retires all owned voices");

            // The observed frontend stall combined opcode10/category2/value23
            // with this alternate-mode initialization (zero requested RPM,
            // Y=640, minimum RPM4266, flagsC0000000, engine bank slot2).
            // Replay those control values against synthetic sound banks; no
            // original samples or executable bytes belong in the regression.
            prepareRumbleControl(env, iop);
            std::memset(record, 0, 0xc80);
            env.rdram[0x30014] = 0;
            record[0] = 16; record[1] = 7; record[2] = 1;
            record[3] = 2; record[4] = 1; record[6] = 1;
            ack(send(1));
            std::memset(record, 0, 64); record[0] = 4;
            constexpr std::array<uint32_t, 16> stalledEngine{
                0x00ff0001, 0, 640, 0, 0, 0, 0, 0,
                0x0101ff00, 0, 0, 0, 38400, 4266, 0xc0000000, 2};
            for (unsigned i = 0; i < stalledEngine.size(); ++i)
                writeGuestU32(env.rdram.data(), 0x30a40 + i * 4, stalledEngine[i]);
            // Establish an ordinary preview first, so this is a bank/mode
            // transition rather than only a cold alternate-engine start.
            engine[0x23] = 0; engine[0x3c] = 1; env.rdram[0x30014] = 1;
            ack(send(1));
            const auto beforeObservedRequest = metric("engine_updates");
            engine[0x23] = 1; engine[0x3c] = 2;
            record[0] = 10; record[1] = 2; record[2] = 23;
            const auto observedRequest = send(1);
            t.IsTrue(observedRequest.success, "observed alternate preview request completes instead of leaving EE waiting");
            ack(observedRequest);
            t.Equals(metric("engine_updates"), beforeObservedRequest + 1, "observed request commits exactly one engine update");
            t.Equals(metric("engine_0_bank_slot"), uint64_t(2), "observed request switches to bank slot2");
            t.Equals(metric("engine_0_flags") & 0x280, uint64_t(0x280), "observed request retains alternate initialization");
            t.Equals(metric("engine_0_alternate_engine_voice_handle"), uint64_t(0), "zero-throttle preview does not fabricate thrust");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "bank transition retains one owned primary voice");
            audio.readPcmVoices(output.data(), 2000);
            t.IsTrue(output.back() < 0, "observed request plays the synthetic program1 sample");
            engine[0x22] = 0;
            ack(send(1));
            t.Equals(metric("engine_updates"), beforeObservedRequest + 2, "next preview update proceeds after the completion acknowledgement");
            env.rdram[0x30014] = 0; std::memset(record, 0, 64); record[0] = 15;
            ack(send(1));
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "observed request leaves no owned voices after close");
        });

        tc.Run("Rumble retail level initialization owns parameters and closes startup voices atomically", [](TestCase &t)
        {
            TestEnv env;
            const auto iop = initRumbleTransport(env, 0x5720d8d8);
            prepareRumbleControl(env, iop);
            auto metric = [&](std::string_view name) -> uint64_t {
                for (const auto &service : env.runtime.iopDebugSnapshot().services)
                    for (const auto &entry : service.metrics)
                        if (entry.name == name) return entry.value;
                throw std::runtime_error("missing retail metric");
            };
            auto send = [&](unsigned count) {
                writeGuestU32(env.rdram.data(), 0x30000, count);
                ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            };
            auto ack = [&](const ps2x::iop::SifCommandResult &result) {
                if (result.eeReplies.size() != 2) throw std::runtime_error("missing retail replies");
                env.rdram[0x2201c] = 3;
                env.rdram[0x2201e] = result.eeReplies.back().packet[0x1e];
                t.IsTrue(PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {}, 0}).success, "acknowledge status ownership");
                env.rdram[0x2201c] = 2;
            };
            std::memset(env.rdram.data() + 0x30040, 0, 40 * 64);
            env.rdram[0x30040] = 2;
            env.rdram[0x30080] = 20;
            writeGuestU32(env.rdram.data(), 0x30084, 0xffffffffu);
            auto *level = env.rdram.data() + 0x300c0;
            level[0] = 16; level[1] = 7; level[2] = 1; level[3] = 2; level[4] = 1;
            level[6] = 3; level[7] = 8; level[10] = 4; level[11] = 9;
            env.rdram[0x30100] = 255; // Unknown trailing command.
            auto &audio = env.runtime.audioBackend();
            audio.setAudioReady(true);
            const std::array<int16_t, 4> cue{7, 9, 11, 13};
            t.IsTrue(audio.queuePcmVoices(cue.data(), 2, 1), "stage a startup voice");
            t.IsFalse(send(4).success, "unsupported tail prevents partial level initialization");
            t.Equals(metric("level_resets"), uint64_t(0), "no early reset");
            t.Equals(metric("cue_enabled"), uint64_t(1), "rejected batch preserves cue settings");
            std::array<int16_t, 2> pcm{};
            t.Equals(audio.readPcmVoices(pcm.data(), 1), 1u, "rejected cleanup keeps queued audio");
            t.Equals(pcm[0], int16_t(7), "queued PCM remains intact");
            level[3] = 9;
            t.IsFalse(send(3).success, "reject overflow of eight engine configurations");
            level[3] = 2; level[4] = 3;
            t.IsFalse(send(3).success, "reject unsupported player count");
            level[4] = 1;
            const auto result = send(3);
            t.IsTrue(result.success, "retail stop/ambient-disable/level-init batch accepted");
            t.Equals(uint32_t(env.rdram[0x40006]), 1u, "player count follows retail record byte four");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x40000), 0u, "no invented completion events");
            t.Equals(metric("level_environment"), uint64_t(15), "retain environment selection");
            t.Equals(metric("level_engine_count"), uint64_t(2), "retain engine count");
            t.Equals(metric("level_environment_enabled"), uint64_t(1), "level init enables environment independently of normal sound");
            std::memset(level, 0, 64);
            t.Equals(metric("level_engine_config_0"), uint64_t(0x0803), "first engine settings are owned");
            t.Equals(metric("level_engine_config_1"), uint64_t(0x0904), "second engine settings are owned");
            t.Equals(metric("stream_stop_requested"), uint64_t(1), "stop flag set without event two");
            t.Equals(metric("cue_enabled"), uint64_t(0), "level init clears startup voice settings");
            t.Equals(audio.readPcmVoices(pcm.data(), 1), 0u, "level init removes remaining cue PCM");
            ack(result);
            // Original key-on still rotates after cleanup, but zeroed voice
            // parameters cannot play the startup cue again or require its file.
            std::memset(env.rdram.data() + 0x30040, 0, 40 * 64);
            for (unsigned command = 0; command < 26; ++command) env.rdram[0x30040 + command * 64] = 32;
            auto silent = send(26);
            t.IsTrue(silent.success, "silent post-cleanup key-ons preserve protocol");
            t.Equals(metric("cue_next_voice"), uint64_t(2), "key-on mask rotates after 24 voices");
            t.Equals(metric("cue_commands"), uint64_t(26), "all key-ons are accounted for");
            t.Equals(audio.readPcmVoices(pcm.data(), 1), 0u, "cleared cue cannot resurrect audio");
            ack(silent);
            env.rdram[0x30040] = 4;
            auto enabled = send(1);
            t.IsTrue(enabled.success, "retail normal audio enable accepted with empty streams");
            t.Equals(metric("sound_enabled"), uint64_t(1), "normal audio flag enabled");
            ack(enabled);
            t.IsTrue(audio.queuePcmVoices(cue.data(), 2, 1), "stage voice to verify all-voice shutdown");
            env.rdram[0x30040] = 5;
            auto disabled = send(1);
            t.IsTrue(disabled.success, "retail normal audio disable accepted");
            t.Equals(metric("sound_enabled"), uint64_t(0), "normal audio flag disabled");
            t.Equals(metric("level_environment_enabled"), uint64_t(0), "environment flag disabled");
            t.Equals(audio.readPcmVoices(pcm.data(), 1), 0u, "normal audio disable keys off host voices");
            PS2IopTransport::reset(&env.runtime);
            t.Equals(metric("level_environment"), uint64_t(0), "reset discards level configuration");
            t.Equals(metric("cue_enabled"), uint64_t(1), "module reset restores initial cue setup");
        });

        tc.Run("Rumble retail race listener owns environment ten updates atomically", [](TestCase &t)
        {
            TestEnv env;
            const auto iop = initRumbleTransport(env, 0x5720d8d8);
            prepareRumbleControl(env, iop);
            auto metric = [&](std::string_view name) -> uint64_t {
                for (const auto &service : env.runtime.iopDebugSnapshot().services)
                    for (const auto &entry : service.metrics)
                        if (entry.name == name) return entry.value;
                throw std::runtime_error("missing listener metric");
            };
            auto send = [&](unsigned count) {
                env.rdram[0x2201c] = 2;
                writeGuestU32(env.rdram.data(), 0x30000, count);
                ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            };
            auto ack = [&](const ps2x::iop::SifCommandResult &result) {
                if (result.eeReplies.size() != 2) throw std::runtime_error("missing listener status");
                env.rdram[0x2201c] = 3; env.rdram[0x2201e] = result.eeReplies.back().packet[0x1e];
                t.IsTrue(PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {}, 0}).success, "ack listener status");
            };
            std::memset(env.rdram.data() + 0x30040, 0, 0xc80);
            env.rdram[0x30040] = 16; env.rdram[0x30041] = 5; env.rdram[0x30044] = 1;
            auto result = send(1);
            t.IsTrue(result.success, "initialize environment ten with one player"); ack(result);
            auto *listener = env.rdram.data() + 0x30c40;
            listener[0x3d] = 1; listener[0x3c] = 255; // Position-only sentinel; no module fixtures.
            writeGuestU32(env.rdram.data(), 0x30c40, 487101);
            writeGuestU32(env.rdram.data(), 0x30c58, uint32_t(-56077));
            env.rdram[0x30040] = 255;
            t.IsFalse(send(1).success, "unsupported command prevents partial listener commit");
            t.Equals(metric("listener_0_x"), uint64_t(0), "rejection preserves position");
            result = send(0);
            t.IsTrue(result.success, "admitted race preset accepts translated rotated listener"); ack(result);
            t.Equals(metric("listener_0_x"), uint64_t(487101), "own race listener position");
            t.Equals(metric("listener_0_matrix_xx"), uint64_t(uint32_t(-56077)), "own signed Q16 matrix");
            listener[0x3c] = 1;
            writeGuestU32(env.rdram.data(), 0x30c40, 123);
            t.IsFalse(send(0).success, "effect selection without original modules is rejected");
            t.Equals(metric("listener_0_x"), uint64_t(487101), "failed preset preserves previous listener");
            t.Equals(env.runtime.audioBackend().activePcmVoiceMask(), uint64_t(0), "listener update invents no sound");
        });

        tc.Run("Rumble February SIF profile excludes other SLUS builds", [](TestCase &t)
        {
            TestEnv env;
            t.IsTrue(PS2IopTransport::configureForTesting(&env.runtime,
                {"SLUS_201.74", 0x100008u, 0x12345678u}), "configure another build");
            std::array<uint32_t, 6> packet = {0, 0, 0, 0, 31, 0x10000};
            writeGuestStruct(env.rdram.data(), 0x22000, packet);
            auto result = PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                {0x80000001u, {0x22000, 24}, {}, 0});
            t.IsFalse(result.handled, "no February behavior for mismatching CRC");
            t.IsTrue(result.eeRegisters.empty(), "no fabricated reply");
        });

        tc.Run("Rumble February control replies run in scheduler order and preserve caller", [](TestCase &t)
        {
            TestEnv env;
            t.IsTrue(env.runtime.memory().initialize(), "initialize runtime memory");
            g_rumbleIop = initRumbleTransport(env);
            prepareRumbleControl(env, g_rumbleIop);
            env.runtime.configureGuestHeap(0x180000, 0x190000);
            env.runtime.registerFunction(K_RUMBLE_CALL, rumbleControlCall);
            env.runtime.registerFunction(K_RUMBLE_RESUME, rumbleControlResume);
            env.runtime.registerFunction(K_RUMBLE_HANDLER, rumbleControlReply);
            setRegU32(env.ctx, 4, 0);
            setRegU32(env.ctx, 5, K_RUMBLE_HANDLER);
            setRegU32(env.ctx, 6, 0x12345678);
            ps2_stubs::sceSifAddCmdHandler(env.rdram.data(), &env.ctx, &env.runtime);
            env.ctx.pc = K_RUMBLE_CALL;
            setRegU32(env.ctx, 29, K_STACK_ADDR);
            g_rumbleStates.clear(); g_rumbleArgs.clear(); g_rumbleStacks.clear();
            g_rumbleResult = 0;
            env.runtime.eeScheduler().reset(env.rdram.data(), env.ctx);
            std::fill(env.rdram.begin() + 0x180000, env.rdram.begin() + 0x180100, uint8_t(0xa5));
            env.runtime.eeScheduler().run();
            t.IsTrue(g_rumbleStates == std::vector<uint32_t>{3, 2}, "ACK before incoming status");
            t.IsTrue(std::all_of(env.rdram.begin() + 0x180000, env.rdram.begin() + 0x180100,
                [](uint8_t value) { return value == 0xa5; }), "reply packets preserve game-owned heap data");
            t.IsTrue(g_rumbleArgs == std::vector<uint32_t>{0x12345678, 0x12345678}, "registered handler argument");
            t.Equals(g_rumbleResult, 1u, "handler register changes cannot clobber caller result");
            t.IsTrue(g_rumbleStacks.size() == 2 && g_rumbleStacks[0] != g_rumbleStacks[1], "disjoint callback frames");
            t.IsTrue(g_rumbleStacks.size() == 2 && g_rumbleStacks[0] >= 0x180000 && g_rumbleStacks[0] < 0x190000,
                     "callback stack is in tracked guest heap");
            t.Equals(env.rdram[0x40007], uint8_t(100), "status SFX volume");
            t.Equals(env.rdram[0x40008], uint8_t(79), "status scaled SFX volume");
            t.Equals(env.rdram[0x4000b], uint8_t(70), "status movie volume");
            t.Equals(env.rdram[0x4000f], uint8_t(32), "status engine half volume");
            const auto result = PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                {0, {0x22000, 64}, {0x30000, 0xcc0}, g_rumbleIop});
            t.IsTrue(result.success && result.eeReplies.size() == 2, "status ACK releases receive buffer for next batch");
            t.Equals(result.eeReplies.empty() ? 99u : uint32_t(result.eeReplies.back().packet[0x1e]), 1u,
                     "outgoing status slots advance after ACK");
        });

        for (const auto crc : {0x2aac3a88u, 0x5720d8d8u})
        tc.Run(crc == 0x5720d8d8u ? "Rumble retail movie close delivers nested interrupt ACK and release status" :
            "Rumble February movie close delivers nested interrupt ACK and release status", [crc](TestCase &t)
        {
            TestEnv env;
            t.IsTrue(env.runtime.memory().initialize(), "initialize runtime memory");
            g_rumbleIop = initRumbleTransport(env, crc);
            std::memset(env.rdram.data() + 0x22000, 0, 64);
            env.rdram[0x2201c] = 2; env.rdram[0x2201d] = 6; env.rdram[0x2201f] = 4;
            t.IsTrue(PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                {0, {0x22000, 64}, {}, 0}).success, "open movie queue");
            prepareRumbleControl(env, g_rumbleIop);
            writeGuestU32(env.rdram.data(), 0x30000, 1);
            env.rdram[0x30040] = 14;
            env.runtime.configureGuestHeap(0x180000, 0x190000);
            env.runtime.registerFunction(K_RUMBLE_CALL, rumbleControlCall);
            env.runtime.registerFunction(K_RUMBLE_RESUME, rumbleControlResume);
            env.runtime.registerFunction(K_RUMBLE_HANDLER, rumbleControlReply);
            env.runtime.registerFunction(K_RUMBLE_REPLY_RESUME,
                [](uint8_t *, R5900Context *ctx, PS2Runtime *) { ctx->pc = ::getRegU32(ctx, 31); });
            setRegU32(env.ctx, 4, 0);
            setRegU32(env.ctx, 5, K_RUMBLE_HANDLER);
            setRegU32(env.ctx, 6, 0x12345678);
            ps2_stubs::sceSifAddCmdHandler(env.rdram.data(), &env.ctx, &env.runtime);
            env.ctx.pc = K_RUMBLE_CALL;
            setRegU32(env.ctx, 29, K_STACK_ADDR);
            g_rumbleStates.clear(); g_rumbleArgs.clear(); g_rumbleStacks.clear();
            g_rumbleResult = 0;
            env.runtime.eeScheduler().reset(env.rdram.data(), env.ctx);
            env.runtime.eeScheduler().run();
            t.IsTrue(g_rumbleStates == std::vector<uint32_t>{3, 2, 2}, "batch ACK, close, then release status");
            t.Equals(g_rumbleResult, 1u, "nested reply preserves sender result");
            t.Equals(env.rdram[0x40040], uint8_t(13), "release-all event reaches EE");
            for (const auto &service : env.runtime.iopDebugSnapshot().services)
                for (const auto &entry : service.metrics)
                {
                    if (entry.name == "movie_close_acknowledgements")
                        t.Equals(entry.value, uint64_t(1), "interrupt ACK reaches IOP profile");
                    if (entry.name == "status_pending" || entry.name == "movie_release_pending")
                        t.Equals(entry.value, uint64_t(0), "separate acknowledgements finish close");
                }
        });

        tc.Run("Rumble February rejects unknown sound work and protects unacknowledged status", [](TestCase &t)
        {
            TestEnv env;
            const uint32_t iop = initRumbleTransport(env);
            prepareRumbleControl(env, iop);
            auto send = [&]() {
                ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            };
            writeGuestU32(env.rdram.data(), 0x30000, 1);
            env.rdram[0x30040] = 3;
            auto result = send();
            t.IsFalse(result.success, "sound playback is not silently acknowledged");
            t.IsTrue(result.eeReplies.empty(), "no fabricated sound completion");
            writeGuestU32(env.rdram.data(), 0x30000, 0);
            result = send();
            t.IsTrue(result.success && result.eeReplies.size() == 2, "idle control batch returns ACK and status");
            env.rdram[0x30007] = 20;
            result = send();
            t.IsFalse(result.success, "unacknowledged receive buffer cannot be overwritten");
            t.Equals(env.rdram[0x40007], uint8_t(100), "previous status stays intact");
            env.rdram[0x2201c] = 3;
            env.rdram[0x2201d] = 0;
            env.rdram[0x2201e] = 1;
            t.IsFalse(send().success, "wrong slot cannot release status");
            env.rdram[0x2201e] = 0;
            t.IsTrue(send().success, "matching slot releases status");
            env.rdram[0x2201c] = 2;
            env.rdram[0x2201d] = 5;
            t.IsTrue(send().success, "next control batch now accepted");
            t.Equals(env.rdram[0x40007], uint8_t(20), "next status contains changed volume");
        });

        tc.Run("Rumble retail voiceover upload retains data and releases only copied inputs", [](TestCase &t)
        {
            TestEnv env;
            const auto iop = initRumbleTransport(env, 0x5720d8d8u);
            prepareRumbleControl(env, iop);
            auto metric = [&](std::string_view name) -> uint64_t {
                for (const auto &service : env.runtime.iopDebugSnapshot().services)
                    for (const auto &entry : service.metrics)
                        if (entry.name == name) return entry.value;
                throw std::runtime_error("missing voiceover metric");
            };
            auto upload = [&](uint16_t chunk, unsigned bytes, uint8_t value, bool badHeader = false) {
                std::fill(env.rdram.begin() + 0x50000, env.rdram.begin() + 0x50040 + bytes, value);
                writeGuestU32(env.rdram.data(), 0x50004, bytes + 0x40 + (badHeader ? 1 : 0));
                env.rdram[0x50016] = uint8_t(chunk); env.rdram[0x50017] = uint8_t(chunk >> 8);
                env.rdram[0x2201c] = 2; env.rdram[0x2201d] = 4;
                writeGuestU32(env.rdram.data(), 0x22014, bytes + 0x40);
                writeGuestU32(env.rdram.data(), 0x22020, iop + 0x2000);
                ps2_stubs::copySifMemory(env.rdram.data(), iop + 0x2000, 0x50000, bytes + 0x40);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x50000, bytes + 0x40}, iop + 0x2000});
            };
            auto batch = [&](bool bad = false) {
                env.rdram[0x2201c] = 2; env.rdram[0x2201d] = 5;
                writeGuestU32(env.rdram.data(), 0x22014, 0xcc0);
                writeGuestU32(env.rdram.data(), 0x22020, iop);
                writeGuestU32(env.rdram.data(), 0x30000, bad ? 1 : 0);
                env.rdram[0x30040] = 255;
                ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            };
            auto ack = [&](const ps2x::iop::SifCommandResult &result) {
                if (result.eeReplies.size() != 2) throw std::runtime_error("missing voiceover release status");
                env.rdram[0x2201c] = 3;
                env.rdram[0x2201e] = result.eeReplies.back().packet[0x1e];
                t.IsTrue(PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {}, 0}).success, "ack release status");
            };
            t.IsFalse(upload(2, 64, 0x11).success, "continuation needs an initial chunk");
            auto result = upload(1, 64, 0x11);
            t.IsTrue(result.success && result.eeReplies.size() == 1 &&
                result.eeReplies[0].packet[0x1c] == 3, "copied chunk gets incoming-slot ACK only");
            t.IsTrue(upload(2, 64, 0x22).success, "continuation appends to owned sample storage");
            uint64_t hash = 14695981039346656037ull;
            for (unsigned i = 0; i < 128; ++i) hash = (hash ^ (i < 64 ? 0x11 : 0x22)) * 1099511628211ull;
            t.Equals(metric("voiceover_data_hash"), hash, "retained sample bytes match both chunks");
            t.Equals(metric("voiceover_bytes"), uint64_t(128), "payload excludes transfer headers");
            t.IsFalse(upload(1, 64, 0x33, true).success, "malformed first chunk cannot erase retained data");
            t.Equals(metric("voiceover_data_hash"), hash, "source overwrite cannot change owned data");
            t.IsFalse(batch(true).success, "unsupported control preserves pending releases");
            t.Equals(metric("voiceover_pending_releases"), uint64_t(2), "no fabricated early completion");
            result = batch();
            t.IsTrue(result.success, "next control batch publishes copy completions");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x40000), 2u, "one release per copied input");
            t.Equals(env.rdram[0x40040], uint8_t(8), "first voiceover buffer release");
            t.Equals(env.rdram[0x40080], uint8_t(8), "second voiceover buffer release");
            t.Equals(env.runtime.audioBackend().activePcmVoiceMask(), uint64_t(0), "upload does not invent playback");
            t.IsFalse(batch().success, "pending status remains owned until acknowledged");
            ack(result);
            result = batch();
            t.IsTrue(result.success, "later batch accepted after status ACK");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x40000), 0u, "copy completions are not repeated");
            ack(result);
            t.IsTrue(upload(1, 0x18000, 0x44).success, "new first chunk replaces sample within reserved capacity");
            t.IsFalse(upload(2, 64, 0x55).success, "continuation cannot overwrite adjacent music storage");
            t.Equals(metric("voiceover_bytes"), uint64_t(0x18000), "overflow preserves full valid sample");
            for (unsigned i = 1; i < 10; ++i)
                t.IsTrue(upload(1, 64, uint8_t(i)).success, "retain bounded pending copy notifications");
            t.IsFalse(upload(1, 64, 0xaa).success, "full event queue cannot discard copy notifications");
            result = batch();
            t.IsTrue(result.success, "full event queue fits original ten-entry status");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x40000), 10u, "all pending inputs released");
            t.Equals(env.rdram[0x40280], uint8_t(8), "last release occupies final status record");
            ack(result);
            PS2IopTransport::reset(&env.runtime);
            t.Equals(metric("voiceover_bytes"), uint64_t(0), "reset releases voiceover storage");
        });

        tc.Run("Rumble effect controller preserves original fade switch and disable ordering", [](TestCase &t)
        {
            using namespace ps2x::iop::detail;
            RumbleReverbTables tables;
            tables.workWords.fill(4096);
            tables.environments[20] = {8, 5000, 3, 2};
            tables.environments[21] = {5, 9000, 0, 0};
            tables.environments[22] = {5, 7000, 0, 0};
            tables.registers[8][0] = 1; tables.registers[8][1] = 2;
            tables.registers[8][13] = 9; tables.registers[8][17] = 11;
            tables.registers[8][28] = 8; tables.registers[8][29] = 4;
            t.IsTrue(tables.valid(), "synthetic supplied tables satisfy bounds");
            auto invalid = tables; invalid.environments[63].mode = 10;
            t.IsFalse(invalid.valid(), "unknown final mode rejected");
            invalid = tables; invalid.workWords[9] = 0;
            t.IsFalse(invalid.valid(), "empty final work area rejected");
            RumbleReverbState state;
            state.initialize(5);
            t.IsTrue(state.select(255), "position-only sentinel leaves effect selection alone");
            t.Equals(state.preset, -1, "sentinel does not select a preset");
            t.IsTrue(state.select(0), "select synthetic delay");
            auto update = state.advance(tables, uint64_t(1) << 25);
            t.Equals(state.depth, 2048, "first update ramps target before mode mismatch disables it");
            t.Equals(state.mode, 0, "first update cannot switch at nonzero depth");
            t.IsTrue(update.action == ps2x::iop::PcmReverbUpdate::Action::Keep, "uninitialized hardware remains untouched");
            update = state.advance(tables, uint64_t(1) << 25);
            t.Equals(state.depth, 0, "next update fades to zero");
            t.Equals(state.mode, 8, "switch occurs exactly at zero");
            t.Equals(update.registers[7], uint16_t(516), "feedback uses LIBSD Q15 transform");
            t.Equals(update.registers[10], uint16_t(255), "left same destination uses twice delay minus APF");
            t.Equals(update.registers[11], uint16_t(126), "right same destination uses delay minus APF");
            t.Equals(update.registers[16], uint16_t(139), "same source adds delay");
            t.Equals(update.registers[12], uint16_t(137), "comb source adds delay");
            t.Equals(update.registers[26], uint16_t(136), "left allpass destination adds delay");
            t.Equals(update.registers[27], uint16_t(132), "right allpass destination adds delay");
            t.Equals(update.sendLeft, uint64_t(1) << 25, "core1 sends remain explicit");
            t.Equals(update.externalLeft, uint64_t(0xffffff), "core0 dry mix also feeds core1 wet via F0F MMIX");
            for (int expected : {2048,4096,5000})
            {
                update = state.advance(tables, 0);
                t.Equals(state.depth, expected, "bounded ramp reaches exact target");
            }
            t.Equals(update.depthLeft, int16_t(1249), "Q16 game depth converts to signed hardware volume");
            state.select(1);
            state.advance(tables, 0);
            t.Equals(state.depth, 7048, "new target is approached before mode-change fade begins");
            t.Equals(state.mode, 8, "old mode persists through nonzero fade");
            for (int expected : {5000,2952,904,0})
            {
                state.advance(tables, 0);
                t.Equals(state.depth, expected, "mode change fades by original fixed update step");
            }
            t.Equals(state.mode, 5, "hall selected at zero depth");
            for (unsigned i = 0; i < 5; ++i) state.advance(tables, 0);
            t.Equals(state.depth, 9000, "new mode fades up to target");
            state.enable(false);
            state.advance(tables, 0);
            t.Equals(state.depth, 6952, "disable starts original fade");
            state.enable(true);
            state.advance(tables, 0);
            t.Equals(state.depth, 9000, "resume restores requested effect without resetting depth");
            state.select(2);
            state.advance(tables, 0);
            t.Equals(state.depth, 7000, "same-mode preset approaches depth without forced zero");
            state.initialize(10);
            t.IsTrue(state.advance(tables, 0).action == ps2x::iop::PcmReverbUpdate::Action::Keep,
                "level init preserves physical tail until another effect update");
            state.initialize(16);
            t.IsFalse(state.select(0), "invalid environment cannot index tables");
        });

        tc.Run("SPU reverb network delays impulses and retains physical effect memory", [](TestCase &t)
        {
            PS2ReverbNetwork effect;
            PS2ReverbNetwork::Registers registers{};
            registers[0] = registers[1] = 1; // Four sample delays in each all-pass stage.
            registers[2] = registers[3] = registers[30] = registers[31] = 0x7fff;
            registers[10] = 100; registers[11] = 300;
            registers[12] = 99; registers[13] = 299; // Four samples from same reflection.
            registers[18] = 150; registers[19] = 350;
            registers[26] = 500; registers[27] = 700;
            registers[28] = 600; registers[29] = 800;
            t.IsTrue(effect.configure(registers, 123, 4096, true), "configure bounded work region");
            t.IsFalse(effect.configure({}, PS2ReverbNetwork::kRamWords - 1, 2, true),
                "invalid region cannot alter previous coefficients or memory");
            for (unsigned frame = 0; frame < 12; ++frame)
            {
                auto wet = effect.processFrame(frame == 0 ? 16384 : 0, 0);
                t.Equals(wet[0], int16_t(0), "no output before twelve sample delay");
                t.Equals(wet[1], int16_t(0), "isolated left impulse does not leak into right channel");
            }
            t.IsTrue(effect.configure(registers, 123, 4096), "coefficient update preserves delay memory and cursor");
            auto wet = effect.processFrame(0, 0);
            t.Equals(wet[0], int16_t(16381), "three Q15 multiplications produce the delayed impulse");
            effect.reset();
            t.IsTrue(effect.configure(registers, 123, 4096, true), "reset and reconfigure");
            for (unsigned frame = 0; frame <= 12; ++frame)
                wet = effect.processFrame(frame == 0 ? 100000 : 0, 0);
            t.Equals(wet[0], int16_t(32764), "input saturates before reflection instead of overflowing");
            effect.reset();
            t.IsTrue(effect.configure(registers, 123, 4096, true), "configure disabled-write experiment");
            for (unsigned frame = 0; frame < 32; ++frame)
            {
                wet = effect.processFrame(16384, -16384, false);
                t.Equals(wet[0], int16_t(0), "disabled writes cannot populate the effect buffer");
                t.Equals(wet[1], int16_t(0), "disabled writes preserve initial silence in both channels");
            }
        });

        tc.Run("SPU reverb network matches independent Python feedback reference", [](TestCase &t)
        {
            PS2ReverbNetwork effect;
            const PS2ReverbNetwork::Registers registers{
                2,3,0x6000,0x5000,0x3000,0xe000,0x1000,0x2000,
                0x4000,0x3000,40,90,39,89,38,88,35,85,50,100,
                49,99,48,98,45,95,70,120,80,130,0x6000,0x7000};
            t.IsTrue(effect.configure(registers, PS2ReverbNetwork::kRamWords - 1024, 1024, true),
                "configure synthetic feedback network at the RAM boundary");
            uint64_t hash = 14695981039346656037ull;
            unsigned first = 2048, peak = 0;
            bool tailWhileDisabled = false;
            for (unsigned frame = 0; frame < 2048; ++frame)
            {
                const int32_t left = frame == 0 ? 20000 : frame == 17 ? 32767 : frame == 23 ? -40000 : 0;
                const int32_t right = frame == 0 ? -17000 : frame == 17 ? 32767 : frame == 23 ? 50000 : 0;
                const bool enabled = frame < 300 || frame >= 400;
                const auto wet = effect.processFrame(left, right, enabled);
                for (int16_t sample : wet)
                {
                    if (sample) first = std::min(first, frame);
                    if (!enabled && sample) tailWhileDisabled = true;
                    peak = std::max(peak, unsigned(sample < 0 ? -int(sample) : sample));
                    for (unsigned byte = 0; byte < 2; ++byte)
                        hash = (hash ^ ((uint16_t(sample) >> (byte * 8)) & 255)) * 1099511628211ull;
                }
            }
            // Python uses unbounded integers, a separate pending-write list,
            // and canonical LE16 hashing: rumble_research.py reverb-reference.
            t.Equals(hash, uint64_t(6806561182807308310ull), "all 2048 stereo frames match Python");
            t.Equals(first, 4u, "first reflected output agrees with reference");
            t.Equals(peak, 6822u, "signed feedback and clipping agree with reference");
            t.IsTrue(tailWhileDisabled, "write disable preserves reads from the retained tail");
            effect.reset();
            t.Equals(effect.processFrame(0, 0)[0], int16_t(0), "reset removes prior tail");
        });

        tc.Run("SPU reverb resampler matches offline Python convolution", [](TestCase &t)
        {
            PS2ReverbProcessor effect;
            const PS2ReverbNetwork::Registers registers{
                2,3,0x6000,0x5000,0x3000,0xe000,0x1000,0x2000,
                0x4000,0x3000,40,90,39,89,38,88,35,85,50,100,
                49,99,48,98,45,95,70,120,80,130,0x6000,0x7000};
            t.IsTrue(effect.configure(registers, PS2ReverbNetwork::kRamWords - 1024, 1024, true), "configure FIR experiment");
            uint64_t hash = 14695981039346656037ull;
            unsigned first = 4096, peak = 0;
            for (unsigned frame = 0; frame < 4096; ++frame)
            {
                const auto wet = effect.processFrame(
                    frame == 0 ? 20000 : frame == 17 ? 32767 : frame == 23 ? -40000 : 0,
                    frame == 0 ? -17000 : frame == 17 ? 32767 : frame == 23 ? 50000 : 0,
                    frame < 600 || frame >= 800);
                for (int16_t sample : wet)
                {
                    if (sample) first = std::min(first, frame);
                    peak = std::max(peak, unsigned(sample < 0 ? -int(sample) : sample));
                    for (unsigned byte = 0; byte < 2; ++byte)
                        hash = (hash ^ ((uint16_t(sample) >> (byte * 8)) & 255)) * 1099511628211ull;
                }
            }
            // Python convolves complete histories; it has no streaming ring.
            t.Equals(hash, uint64_t(6426621908066174869ull), "all 4096 resampled stereo frames match Python");
            t.Equals(first, 13u, "alternating channel and FIR phase agree");
            t.Equals(peak, 4630u, "resampling gain and clipping agree");
            effect.reset();
            effect.configure(registers, 0, 1024);
            for (unsigned i = 0; i < 100; ++i)
            {
                const auto wet = effect.processFrame(0, 0, true);
                t.Equals(wet[0], int16_t(0), "reset clears FIR and delay history");
                t.Equals(wet[1], int16_t(0), "reset clears both channels");
            }
        });

        tc.Run("PCM reverb routing tail and configuration are atomic with voices", [](TestCase &t)
        {
            PS2AudioBackend audio;
            using Effect = ps2x::iop::PcmReverbUpdate;
            std::array<Effect, 2> effects{};
            auto &e = effects[0];
            e.action = Effect::Action::Configure;
            e.wordCount = 4096;
            e.registers[0] = e.registers[1] = 1;
            e.registers[2] = e.registers[3] = e.registers[30] = e.registers[31] = 0x7fff;
            e.registers[10] = 100; e.registers[11] = 300;
            e.registers[12] = 99; e.registers[13] = 299;
            e.registers[18] = 150; e.registers[19] = 350;
            e.registers[26] = 500; e.registers[27] = 700;
            e.registers[28] = 600; e.registers[29] = 800;
            e.sendLeft = uint64_t(1) << 24;
            e.externalLeft = 3; // Summed core-zero input must saturate before input gain.
            e.depthLeft = 0x4000; e.depthRight = 0x7fff;
            e.writeEnabled = true;
            effects[1] = e;
            effects[1].sendLeft = 0;
            effects[1].externalLeft = 0;
            effects[1].sendRight = 1;
            effects[1].depthRight = -0x4000;
            std::array<std::vector<int16_t>, 48> voices{};
            voices[0] = {30000, -16000};
            voices[1] = {30000, 0};
            voices[24] = {-20000, 12345};
            t.IsFalse(audio.queuePcmVoiceBatch(voices, {}, effects), "unavailable sink rejects effects and voices");
            audio.setAudioReady(true);
            t.IsTrue(audio.queuePcmVoiceBatch(voices, {}, effects), "start separately routed impulses and both effects");
            std::array<PS2ReverbProcessor, 2> reference;
            for (auto &processor : reference) processor.configure(e.registers, 0, 4096);
            bool tail = false;
            for (unsigned frame = 0; frame < 180; ++frame)
            {
                if (frame == 10)
                {
                    auto bad = effects;
                    bad[0].action = Effect::Action::Reset;
                    voices = {};
                    voices[47] = {1};
                    t.IsFalse(audio.queuePcmVoiceBatch(voices, {}, bad), "invalid final voice cannot erase a live tail");
                    voices[47] = {30000, 30000};
                    bad[1].sendRight = uint64_t(1) << 48;
                    t.IsFalse(audio.queuePcmVoiceBatch(voices, {}, bad), "invalid final routing mask cannot commit voice or reset");
                    bad[1] = effects[1]; bad[1].wordCount = PS2ReverbNetwork::kRamWords + 1;
                    t.IsFalse(audio.queuePcmVoiceBatch(voices, {}, bad), "invalid effect region rolls back whole batch");
                }
                if (frame == 45)
                {
                    e.depthLeft = -0x4000;
                    t.IsTrue(audio.queuePcmVoiceBatch({}, {}, effects), "gain update retains FIR phase and delayed impulse");
                }
                const auto wet0 = reference[0].processFrame(frame == 0 ? 12766 : 0, 0, true);
                const auto wet1 = reference[1].processFrame(0, frame == 0 ? -16000 : 0, true);
                const int expectedLeft = (frame == 0 ? 40000 : 0) + int((int64_t(wet0[0]) * e.depthLeft) >> 15);
                const int expectedRight = (frame == 0 ? -3655 : 0) + int((int64_t(wet1[1]) * effects[1].depthRight) >> 15);
                std::array<int16_t, 2> output{};
                t.Equals(audio.readPcmVoices(output.data(), 1), 1u, "effects keep the stream clock running after key-off");
                t.Equals(output[0], int16_t(std::clamp(expectedLeft, -32768, 32767)), "clamped external group plus direct send and signed depth match reference");
                t.Equals(output[1], int16_t(std::clamp(expectedRight, -32768, 32767)), "independent bus isolates right send");
                t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "tails do not retain voice ownership");
                if (frame > 1 && (output[0] || output[1])) tail = true;
            }
            t.IsTrue(tail, "delayed effect is actually mixed after source completion");
            for (auto &effect : effects) effect.action = Effect::Action::Reset;
            t.IsTrue(audio.queuePcmVoiceBatch({}, {}, effects), "reset all effects atomically");
            std::array<int16_t, 128> silence{};
            t.Equals(audio.readPcmVoices(silence.data(), 64), 0u, "reset retires tail work");
            t.IsTrue(std::all_of(silence.begin(), silence.end(), [](int16_t v) { return v == 0; }), "reset is silent");
        });

        tc.Run("Rumble retail speech prepares starts consumes and reports real completion", [](TestCase &t)
        {
            TestEnv env;
            const auto iop = initRumbleTransport(env, 0x5720d8d8u);
            prepareRumbleControl(env, iop);
            auto metric = [&](std::string_view name) -> uint64_t {
                for (const auto &service : env.runtime.iopDebugSnapshot().services)
                    for (const auto &entry : service.metrics)
                        if (entry.name == name) return entry.value;
                throw std::runtime_error("missing speech metric");
            };
            std::memset(env.rdram.data() + 0x50000, 0, 128);
            writeGuestU32(env.rdram.data(), 0x50004, 128);
            env.rdram[0x50016] = 1;
            for (unsigned i = 0; i < 4; ++i)
            {
                auto *block = env.rdram.data() + 0x50040 + i * 16;
                block[0] = 4; block[1] = i == 3 ? 1 : i == 0 ? 4 : 0;
                std::fill(block + 2, block + 16, uint8_t(0x77));
            }
            env.rdram[0x2201c] = 2; env.rdram[0x2201d] = 4;
            writeGuestU32(env.rdram.data(), 0x22014, 128);
            writeGuestU32(env.rdram.data(), 0x22020, iop + 0x2000);
            ps2_stubs::copySifMemory(env.rdram.data(), iop + 0x2000, 0x50000, 128);
            t.IsTrue(PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                {0, {0x22000, 64}, {0x50000, 128}, iop + 0x2000}).success, "upload finite speech sample");
            auto send = [&](std::initializer_list<uint8_t> opcodes) {
                env.rdram[0x2201c] = 2; env.rdram[0x2201d] = 5;
                writeGuestU32(env.rdram.data(), 0x22014, 0xcc0);
                writeGuestU32(env.rdram.data(), 0x22020, iop);
                std::memset(env.rdram.data() + 0x30040, 0, 0xc80);
                writeGuestU32(env.rdram.data(), 0x30000, uint32_t(opcodes.size()));
                unsigned i = 0;
                for (const auto opcode : opcodes)
                {
                    env.rdram[0x30040 + i * 64] = opcode;
                    writeGuestU32(env.rdram.data(), 0x30044 + i * 64, 426);
                    ++i;
                }
                ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            };
            auto ack = [&](const ps2x::iop::SifCommandResult &result) {
                if (result.eeReplies.size() != 2) throw std::runtime_error("missing speech status");
                env.rdram[0x2201c] = 3;
                env.rdram[0x2201e] = result.eeReplies.back().packet[0x1e];
                t.IsTrue(PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {}, 0}).success, "ack speech status");
            };
            t.IsFalse(send({23, 24, 255}).success, "unsupported tail cannot partially start speech");
            t.Equals(metric("speech_handle"), uint64_t(0), "rejected batch cannot reserve a voice");
            auto result = send({23});
            t.IsTrue(result.success, "prepare reserves a voice without an audio device");
            t.Equals(metric("speech_playing"), uint64_t(0), "prepare does not key on");
            t.Equals(env.rdram[0x40040], uint8_t(8), "copy completion is separate from playback");
            ack(result);
            auto &audio = env.runtime.audioBackend();
            t.IsFalse(send({24}).success, "unavailable sink preserves the prepared request");
            t.Equals(metric("speech_starts"), uint64_t(0), "failed sink cannot claim playback");
            audio.setAudioReady(true);
            result = send({24});
            t.IsTrue(result.success, "start submits owned native speech");
            t.Equals(metric("speech_pcm_frames"), uint64_t(112), "four decoded ADPCM blocks");
            t.Equals(metric("speech_id"), uint64_t(426), "original request identity retained");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x40000), 0u, "no early speech-done event");
            ack(result);
            std::array<int16_t, 1024> pcm{};
            t.Equals(audio.readPcmVoices(pcm.data(), 10), 10u, "consume initial speech before pausing");
            const auto speechVoice = audio.activePcmVoiceMask();
            const int16_t otherPcm[] = {101, 101, 102, 102};
            t.IsTrue(audio.queuePcmVoices(otherPcm, 2, 1), "stage another voice before pause");
            t.IsFalse(send({25, 255}).success, "invalid pause tail leaves all voices intact");
            t.Equals(audio.activePcmVoiceMask(), speechVoice | 1, "rejected pause stops nothing");
            audio.setAudioReady(false);
            t.IsFalse(send({25}).success, "failed sink cannot commit pause");
            t.Equals(metric("audio_paused"), uint64_t(0), "failed pause preserves module state");
            audio.setAudioReady(true);
            result = send({25});
            t.IsTrue(result.success, "pause retains the live speech voice"); ack(result);
            t.Equals(audio.activePcmVoiceMask(), speechVoice, "pause releases other voices only");
            t.Equals(metric("speech_paused"), uint64_t(1), "voice-over is retained at pitch zero");
            t.Equals(audio.readPcmVoices(pcm.data(), 512), 512u, "paused speech remains allocated beyond its ordinary duration");
            result = send({});
            t.IsTrue(result.success, "paused idle batch preserves voice ownership"); ack(result);
            t.Equals(metric("speech_completions"), uint64_t(0), "pause invents no completion event");
            t.IsFalse(send({4, 255}).success, "invalid resume tail cannot change pitch");
            t.Equals(metric("speech_paused"), uint64_t(1), "rejected resume remains paused");
            result = send({4});
            t.IsTrue(result.success, "resume restores original speech pitch"); ack(result);
            t.Equals(metric("audio_paused"), uint64_t(0), "resume clears pause state");
            t.Equals(metric("speech_starts"), uint64_t(1), "resume does not restart the sample");
            // ceil(112*4096/0x759)=244 total output frames; ten consumed above.
            t.Equals(audio.readPcmVoices(pcm.data(), 512), 234u, "resume continues exact remaining source duration");
            t.IsTrue(std::any_of(pcm.begin(), pcm.end(), [](int16_t v) { return v != 0; }), "native sink produces audible samples");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "finite speech finishes after consumption");
            result = send({});
            t.IsTrue(result.success, "consumption completion reported to EE");
            t.Equals(env.rdram[0x40040], uint8_t(2), "real completion emits event2");
            t.Equals(metric("speech_completions"), uint64_t(1), "completion counted once");
            ack(result);
            result = send({});
            t.IsTrue(result.success, "next idle batch accepted");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x40000), 0u, "completion is not repeated");
            ack(result);
            result = send({23, 24});
            t.IsTrue(result.success, "captured prepare/start pair accepted atomically"); ack(result);
            result = send({2});
            t.IsTrue(result.success, "explicit stop releases native voice");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "stop leaves no speech voice playing");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x40000), 0u, "original stop(0) sends no completion event");
            ack(result);
        });

        tc.Run("Rumble retail stream association retains state without starting playback", [](TestCase &t)
        {
            TestEnv env;
            const auto iop = initRumbleTransport(env, 0x5720d8d8u);
            prepareRumbleControl(env, iop);
            auto metric = [&](std::string_view name) -> uint64_t {
                for (const auto &service : env.runtime.iopDebugSnapshot().services)
                    for (const auto &entry : service.metrics)
                        if (entry.name == name) return entry.value;
                throw std::runtime_error("missing retail association metric");
            };
            auto send = [&](uint32_t stream, uint32_t player, bool unsupportedTail = false) {
                std::memset(env.rdram.data() + 0x30040, 0, 128);
                env.rdram[0x30040] = 22;
                writeGuestU32(env.rdram.data(), 0x30044, stream);
                writeGuestU32(env.rdram.data(), 0x30048, player);
                env.rdram[0x30080] = 0xff;
                writeGuestU32(env.rdram.data(), 0x30000, unsupportedTail ? 2 : 1);
                ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            };
            auto ack = [&](const ps2x::iop::SifCommandResult &result) {
                if (result.eeReplies.size() != 2) throw std::runtime_error("missing retail replies");
                env.rdram[0x2201c] = 3;
                env.rdram[0x2201e] = result.eeReplies.back().packet[0x1e];
                t.IsTrue(PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {}, 0}).success, "release status ownership");
                env.rdram[0x2201c] = 2;
            };
            auto &audio = env.runtime.audioBackend();
            audio.setAudioReady(true);
            const std::array<int16_t, 4> pcm{101, -103, 107, -109};
            t.IsTrue(audio.queuePcmVoices(pcm.data(), 2, uint64_t(1) << 24), "stage unrelated audio");
            auto result = send(423, 0);
            t.IsTrue(result.success, "retail countdown association accepted");
            t.Equals(metric("engine_stream"), uint64_t(423), "retain complete stream ID");
            t.Equals(metric("engine_player"), uint64_t(0), "retain associated player");
            t.Equals(metric("music_playing"), uint64_t(0), "association does not open music");
            t.Equals(metric("movie_playing"), uint64_t(0), "association does not open a movie");
            std::array<int16_t, 4> mixed{};
            t.Equals(audio.readPcmVoices(mixed.data(), 2), 2u, "existing audio remains queued");
            t.IsTrue(mixed == pcm, "association leaves existing samples unchanged");
            ack(result);
            t.IsFalse(send(424, 1, true).success, "unsupported tail rejects complete batch");
            t.Equals(metric("engine_stream"), uint64_t(423), "rejected batch preserves stream");
            t.Equals(metric("engine_player"), uint64_t(0), "rejected batch preserves player");
            result = send(0xffffffffu, 0xffffffffu);
            t.IsTrue(result.success, "sentinel association accepted");
            t.Equals(metric("engine_stream"), uint64_t(0xffffffffu), "sentinel retained without truncation");
            t.Equals(metric("engine_player"), uint64_t(0xffffffffu), "player sentinel retained");
            ack(result);
        });

        tc.Run("Rumble February idle stream cleanup and source controls follow original protocol", [](TestCase &t)
        {
            TestEnv env;
            const uint32_t iop = initRumbleTransport(env);
            prepareRumbleControl(env, iop);
            auto metric = [&](std::string_view name) -> uint64_t {
                for (const auto &service : env.runtime.iopDebugSnapshot().services)
                    for (const auto &entry : service.metrics)
                        if (entry.name == name) return entry.value;
                throw std::runtime_error("missing audio metric");
            };
            auto record = [&](unsigned index, uint8_t opcode, uint32_t id, uint32_t object, uint32_t x) {
                const uint32_t address = 0x30040 + index * 64;
                std::memset(env.rdram.data() + address, 0, 64);
                env.rdram[address] = opcode;
                writeGuestU32(env.rdram.data(), address + 4, id);
                writeGuestU32(env.rdram.data(), address + 8, object);
                writeGuestU32(env.rdram.data(), address + 12, x);
            };
            auto send = [&](unsigned count) {
                writeGuestU32(env.rdram.data(), 0x30000, count);
                ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            };
            auto ack = [&](const ps2x::iop::SifCommandResult &result) {
                if (result.eeReplies.size() != 2) throw std::runtime_error("missing control replies");
                env.rdram[0x2201c] = 3;
                env.rdram[0x2201e] = result.eeReplies.back().packet[0x1e];
                t.IsTrue(PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {}, 0}).success, "status slot acknowledged");
                env.rdram[0x2201c] = 2;
            };
            // Live front-end transition: stop sound, disable ambient source, init level.
            record(0, 2, 0, 0, 0);
            record(1, 20, 0xffffffffu, 0, 0);
            record(2, 16, 0, 0, 0);
            auto result = send(3);
            t.IsTrue(result.success, "captured front-end control sequence accepted");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x40000), 0u,
                "stop(0) and empty initialization produce no invented completion events");
            t.Equals(metric("stream_stop_requested"), uint64_t(1), "original stop flag set");
            t.Equals(metric("level_resets"), uint64_t(1), "empty per-level state initialized");
            ack(result);
            record(0, 20, 42, 7, 0x3f800000);
            record(1, 21, 42, 8, 0x40000000); // wrong object must not update
            record(2, 9, 0, 0, 0);
            record(3, 14, 0, 0, 0);
            record(4, 22, 11, 1, 0);
            result = send(5);
            t.IsTrue(result.success, "source settings and inactive music/movie stop accepted");
            t.Equals(metric("ambient_x_bits"), uint64_t(0x3f800000), "wrong object update ignored");
            t.Equals(metric("engine_player"), uint64_t(1), "engine association stored");
            ack(result);
            record(0, 21, 42, 7, 0x40000000);
            record(1, 20, 0xffffffffu, 99, 0);
            result = send(2);
            t.IsTrue(result.success, "matching update then disable accepted");
            t.Equals(metric("ambient_x_bits"), uint64_t(0x40000000), "disabled source retains position");
            t.Equals(metric("ambient_object"), uint64_t(7), "disabled source retains object");
            ack(result);
            record(0, 4, 0, 0, 0);
            result = send(1);
            t.IsTrue(result.success, "enable with no paused stream accepted");
            t.Equals(metric("sound_enabled"), uint64_t(1), "sound enabled");
            ack(result);
            record(0, 5, 0, 0, 0);
            record(1, 4, 0, 0, 0);
            record(2, 5, 0, 0, 0);
            result = send(3);
            t.IsTrue(result.success, "ordered empty-resource disable and enable accepted");
            t.Equals(metric("sound_enabled"), uint64_t(0), "last sound control wins");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x40000), 0u,
                "empty-resource disable invents no release or playback events");
            ack(result);
            record(0, 20, 123, 8, 0);
            record(1, 4, 0, 0, 0);
            record(2, 1, 0, 0, 0); // stream activation remains unsupported
            result = send(3);
            t.IsFalse(result.success, "unsupported stream start cannot be swallowed by controls");
            t.Equals(metric("ambient_stream"), uint64_t(0xffffffffu), "rejected batch leaves state unchanged");
            t.Equals(metric("sound_enabled"), uint64_t(0), "rejected batch cannot enable sound");
        });

        for (const unsigned mode : {0u, 1u, 2u})
        tc.Run(mode == 2 ? "Rumble retail music FIFO retains ten copied buffers and serializes close" :
            mode == 1 ? "Rumble retail movie FIFO retains three copied buffers without early release" :
            "Rumble February movie FIFO retains three copied buffers without early release", [mode](TestCase &t)
        {
            TestEnv env;
            const bool music = mode == 2;
            const unsigned capacity = music ? 10 : 3;
            const uint8_t inputKind = music ? 3 : 7, openSub = music ? 2 : 4;
            const uint8_t startOp = music ? 1 : 11, stopOp = music ? 9 : 14;
            const uint32_t queueOffset = music ? 0x10000 : 0x9a000;
            const uint32_t iop = initRumbleTransport(env, mode ? 0x5720d8d8u : 0x2aac3a88u);
            auto metric = [&](std::string_view name) -> uint64_t {
                for (const auto &service : env.runtime.iopDebugSnapshot().services)
                    for (const auto &entry : service.metrics)
                        if (entry.name == (music ? "music_" : "movie_") + std::string(name)) return entry.value;
                throw std::runtime_error("missing movie metric");
            };
            auto command = [&](uint8_t kind, uint8_t sub, uint32_t destination, uint32_t size) {
                std::memset(env.rdram.data() + 0x22000, 0, 64);
                env.rdram[0x2201c] = 2; env.rdram[0x2201d] = kind;
                env.rdram[0x2201e] = 5; env.rdram[0x2201f] = sub;
                writeGuestU32(env.rdram.data(), 0x22014, size);
                writeGuestU32(env.rdram.data(), 0x22020, destination);
                if (size) {
                    std::memset(env.rdram.data() + 0x30000, 0x5a, size);
                    writeGuestU32(env.rdram.data(), 0x30004, size);
                    ps2_stubs::copySifMemory(env.rdram.data(), destination, 0x30000, size);
                }
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, size}, destination});
            };
            t.IsFalse(command(inputKind, 0, iop + queueOffset, 0x5fc0).success,
                "movie data requires an open queue");
            auto stopped = command(6, 0, 0, 0);
            t.IsTrue(stopped.success && stopped.eeReplies.size() == 1,
                "inactive shared stream stop returns only its transport ACK");
            auto opened = command(6, openSub, 0, 0);
            t.IsTrue(opened.success && opened.eeReplies.size() == 1, "open movie FIFO");
            t.Equals(metric("queue_open"), uint64_t(1), "queue is open");
            t.IsFalse(command(inputKind, 0, iop, 0x5fc0).success, "reject control-buffer overlap");
            t.IsFalse(command(inputKind, 0, 0x60000, 0x5fc0).success, "reject EE address as IOP ownership");
            for (unsigned i = 0; i < capacity; ++i) {
                const uint32_t address = iop + queueOffset + i * 0x6000;
                auto result = command(inputKind, 0, address, 0x5fc0);
                t.IsTrue(result.success && result.eeReplies.size() == 1,
                    "copied data gets ACK without a fabricated consumption event");
                if (!result.eeReplies.empty()) {
                    t.Equals(result.eeReplies[0].packet[0x1c], uint8_t(3), "ACK state");
                    t.Equals(result.eeReplies[0].packet[0x1e], uint8_t(5), "ACK echoes incoming slot");
                }
                t.IsFalse(command(inputKind, 0, address, 0x5fc0).success,
                    "cannot reacquire an occupied IOP buffer");
            }
            t.Equals(metric("queued_buffers"), uint64_t(capacity), "original queue capacity");
            t.Equals(metric("queued_bytes"), uint64_t(capacity * 0x5fc0), "owned payloads retained");
            t.IsFalse(command(inputKind, 0, iop + queueOffset + capacity * 0x6000, 0x5fc0).success, "full queue cannot drop a fourth buffer");
            t.IsFalse(command(6, openSub, 0, 0).success, "reopen cannot silently discard owned audio");
            t.Equals(metric("queued_buffers"), uint64_t(capacity), "rejections preserve ownership");
            std::memset(env.rdram.data() + 0x30000, 0, 0xcc0);
            prepareRumbleControl(env, iop);
            writeGuestU32(env.rdram.data(), 0x30000, 2);
            env.rdram[0x30040] = stopOp;
            env.rdram[0x30080] = music ? 11 : 1; // Unsupported cross-stream activation after stop.
            ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
            t.IsFalse(PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                {0, {0x22000, 64}, {0x30000, 0xcc0}, iop}).success,
                "rejected batch must not partially close the movie");
            t.Equals(metric("queued_buffers"), uint64_t(capacity), "failed batch retains all input");
            writeGuestU32(env.rdram.data(), 0x30000, 1);
            ps2_stubs::copySifMemory(env.rdram.data(), iop, 0x30000, 0xcc0);
            auto closed = PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                {0, {0x22000, 64}, {0x30000, 0xcc0}, iop});
            t.IsTrue(closed.success && closed.eeReplies.size() == 2, "stop returns batch ACK and close notification");
            if (closed.eeReplies.size() != 2) return;
            const auto &close = closed.eeReplies[1].packet;
            t.Equals(close[0x1c], uint8_t(2), "close is an outgoing data command");
            t.Equals(close[0x1d], uint8_t(6), "close notification kind");
            t.Equals(close[0x1f], uint8_t(music ? 1 : 3), "queue close subcommand");
            const auto closeSlot = close[0x1e];
            auto acknowledge = [&](uint8_t slot) {
                std::memset(env.rdram.data() + 0x22000, 0, 64);
                env.rdram[0x2201c] = 3; env.rdram[0x2201e] = slot;
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {}, 0});
            };
            t.Equals(metric("queue_open"), uint64_t(0), "stop closes queue");
            t.Equals(metric("queued_buffers"), uint64_t(0), "stop releases owned input");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x40000), 1u, "one release-all record");
            t.Equals(env.rdram[0x40040], uint8_t(music ? 7 : 13), "queue release-all event");
            t.IsFalse(command(6, openSub, 0, 0).success, "cannot reopen before close acknowledgement");
            t.IsFalse(acknowledge((closeSlot + 1) & 7).success, "cannot ACK a status not yet sent");
            auto status = acknowledge(closeSlot);
            t.IsTrue(status.success && status.eeReplies.size() == 1, "close ACK sends deferred status");
            if (status.eeReplies.size() != 1) return;
            const auto statusSlot = status.eeReplies[0].packet[0x1e];
            t.IsTrue(statusSlot != closeSlot, "status has its own outgoing slot");
            t.Equals(status.eeReplies[0].packet[0x1d], uint8_t(5), "release event travels in status");
            t.IsFalse(acknowledge(closeSlot).success, "duplicate close ACK cannot release status ownership");
            t.IsFalse(command(6, openSub, 0, 0).success, "cannot reopen before status acknowledgement");
            t.IsTrue(acknowledge(statusSlot).success, "separate status acknowledgement");
            t.IsTrue(command(6, openSub, 0, 0).success, "reopen after both acknowledgements");
            PS2IopTransport::reset(&env.runtime);
            t.Equals(metric("queued_buffers"), uint64_t(0), "reset releases retained buffers");
            t.Equals(metric("queue_open"), uint64_t(0), "reset closes queue");
        });

        for (const unsigned mode : {0u, 1u, 2u, 3u, 4u, 5u})
        tc.Run(mode == 5 ? "Rumble retail pause closes active music while retaining state" :
            mode == 4 ? "Rumble retail level close drains active music before releasing banks" :
            mode == 3 ? "Rumble retail disable closes active music without losing ownership" :
            mode == 2 ? "Rumble retail music staging decodes PCM and respects ten-input ownership" :
            mode == 1 ? "Rumble retail movie staging decodes PCM and respects ownership" :
            "Rumble February movie staging decodes PCM and respects ownership", [mode](TestCase &t)
        {
            TestEnv env;
            const bool music = mode >= 2;
            const unsigned capacity = music ? 10 : 3;
            const uint8_t inputKind = music ? 3 : 7, openSub = music ? 2 : 4;
            const uint8_t startOp = music ? 1 : 11, stopOp = mode == 5 ? 25 : mode == 4 ? 17 : mode == 3 ? 5 : music ? 9 : 14;
            const uint32_t queueOffset = music ? 0x10000 : 0x9a000;
            const uint32_t iop = initRumbleTransport(env, mode ? 0x5720d8d8u : 0x2aac3a88u);
            auto &audio = env.runtime.audioBackend();
            // Exercise the production PCM queue without opening an audio device.
            auto command = [&](uint8_t kind, uint8_t sub, uint32_t dest, uint32_t size) {
                std::memset(env.rdram.data() + 0x22000, 0, 64);
                env.rdram[0x2201c] = 2; env.rdram[0x2201d] = kind;
                env.rdram[0x2201e] = 5; env.rdram[0x2201f] = sub;
                writeGuestU32(env.rdram.data(), 0x22014, size);
                writeGuestU32(env.rdram.data(), 0x22020, dest);
                if (size) ps2_stubs::copySifMemory(env.rdram.data(), dest, 0x30000, size);
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {0x30000, size}, dest});
            };
            auto control = [&](bool start, uint8_t extraOpcode = 0) {
                std::memset(env.rdram.data() + 0x30000, 0, 0xcc0);
                env.rdram[0x30005] = 1;
                env.rdram[0x30009] = 86; // music gain (86*3)>>2 = 64
                env.rdram[0x3000b] = music ? 8 : 64; // distinct movie gain
                writeGuestU32(env.rdram.data(), 0x30000, start || extraOpcode ? 1 : 0);
                env.rdram[0x30040] = start ? startOp : extraOpcode;
                return command(5, 0, iop, 0xcc0);
            };
            auto ack = [&](uint8_t slot) {
                std::memset(env.rdram.data() + 0x22000, 0, 64);
                env.rdram[0x2201c] = 3; env.rdram[0x2201e] = slot;
                return PS2IopTransport::sendCommand(&env.runtime, env.rdram.data(),
                    {0, {0x22000, 64}, {}, 0});
            };
            auto enqueue = [&](unsigned slot, bool predictor, bool other = false) {
                auto *data = env.rdram.data() + 0x30000;
                std::memset(data, 0, 0x5fc0);
                writeGuestU32(env.rdram.data(), 0x30004, 0x5fc0);
                for (unsigned channel = 0; channel < 2; ++channel)
                    for (unsigned offset = 0; offset < 0x2fc0; offset += 16) {
                        auto *block = data + 0x40 + channel * 0x2fc0 + offset;
                        block[0] = predictor ? 0x1c : 0x0c;
                        block[1] = 2;
                        // Filter zero gives +7,-8 left and +2,+1 right.
                        std::memset(block + 2, predictor ? 0 : (channel ? 0x12 : 0x87), 14);
                    }
                return command(other ? 7 : inputKind, 0, iop + (other ? 0x9a000 : queueOffset) + slot * 0x6000, 0x5fc0);
            };
            auto initialStatus = control(false);
            t.IsTrue(initialStatus.success && initialStatus.eeReplies.size() == 2, "initial controls before movie open");
            t.IsTrue(command(6, openSub, 0, 0).success, "initial movie open may overlap unrelated pending status");
            if (initialStatus.eeReplies.size() == 2)
                t.IsTrue(ack(initialStatus.eeReplies[1].packet[0x1e]).success, "ack initial controls");
            for (unsigned slot = 0; slot < capacity; ++slot)
                t.IsTrue(enqueue(slot, slot != 0).success, "prime all owned inputs");
            t.IsFalse(control(true).success, "no device readiness cannot acknowledge movie start");
            audio.setAudioReady(true);
            auto result = control(true);
            t.IsTrue(result.success && result.eeReplies.size() == 2, "start returns transport ACK and status");
            if (result.eeReplies.size() != 2) return;
            auto statusSlot = result.eeReplies[1].packet[0x1e];
            t.Equals(audio.stereoBlocksQueued(), 3u, "three owned PCM chunks");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x40000), 3u, "three releases after copying both channels");
            for (unsigned i = 0; i < 3; ++i)
                t.Equals(env.rdram[0x40040 + i * 64], uint8_t(music ? 6 : 12), "correct queue release event");
            for (unsigned slot = 0; slot < 3; ++slot)
                t.IsTrue(enqueue(slot, true).success, "released IOP slots can refill while host staging is full");
            t.IsFalse(control(false).success, "pending status prevents another batch");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x40000), 3u, "pending payload unchanged");
            t.IsTrue(ack(statusSlot).success, "acknowledge release status");
            result = control(false);
            t.IsTrue(result.success && result.eeReplies.size() == 2, "full staging accepts controls without consuming input");
            if (result.eeReplies.size() != 2) return;
            statusSlot = result.eeReplies[1].packet[0x1e];
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x40000), 0u, "no premature release when staging full");
            constexpr unsigned frames = 21392;
            std::vector<int16_t> pcm(frames * 2);
            t.Equals(audio.readStereoStream(pcm.data(), frames), frames, "consume exactly one chunk");
            t.Equals(pcm[0], int16_t(3), "low nibble first, left half-volume");
            t.Equals(pcm[1], int16_t(1), "separate right channel");
            t.Equals(pcm[2], int16_t(-4), "signed nibble decoding");
            t.Equals(pcm[3], int16_t(0), "integer gain rounds toward zero");
            t.Equals(audio.readStereoStream(pcm.data(), 1), 1u, "begin next chunk");
            t.Equals(pcm[0], int16_t(-3), "predictor history carries across chunks: -8*60/64=-7");
            t.Equals(pcm[1], int16_t(0), "channel histories stay independent");
            t.IsTrue(ack(statusSlot).success, "ack empty status");
            result = control(false);
            t.IsTrue(result.success, "pump next input after freeing one staging chunk");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x40000), 1u, "release only one newly accepted input");
            t.Equals(audio.stereoBlocksQueued(), 3u, "bounded staging refills to three");
            if (result.eeReplies.size() == 2) {
                t.IsTrue(ack(result.eeReplies[1].packet[0x1e]).success, "ack refilled status");
                result = control(false, music ? 14 : 9);
                t.IsTrue(result.success, "inactive other-stream stop preserves active audio");
                t.Equals(audio.stereoBlocksQueued(), 3u, "other-stream stop preserves active audio");
                if (result.eeReplies.size() == 2) {
                    t.IsTrue(ack(result.eeReplies[1].packet[0x1e]).success, "ack music stop status");
                    if (music) {
                        t.IsTrue(command(6, 4, 0, 0).success, "independent movie FIFO can open");
                        t.IsTrue(enqueue(0, false, true).success, "prime a movie independently of music");
                        t.IsFalse(control(false, 11).success, "movie cannot replace active music sink");
                        t.IsFalse(control(false, 14).success, "closing idle movie cannot stop active music sink");
                        t.IsFalse(control(false, 16).success, "level reset cannot discard active music");
                        t.IsFalse(command(6, 0, 0, 0).success, "unimplemented shared stop cannot consume music");
                        t.Equals(audio.stereoBlocksQueued(), 3u, "rejected controls preserve owned music PCM");
                    }
                    result = control(false, stopOp);
                    t.IsTrue(result.success && result.eeReplies.size() == 2, "stop active movie with outstanding input and PCM");
                    t.Equals(audio.stereoBlocksQueued(), 0u, "movie stop clears host PCM ownership");
                    t.IsFalse(audio.queueStereoStream(pcm.data(), 1), "stopped sink cannot accept new PCM");
                    if (result.eeReplies.size() == 2) {
                        auto closed = ack(result.eeReplies[1].packet[0x1e]);
                        t.IsTrue(closed.success && closed.eeReplies.size() == 1, "active stop also defers release status until close ACK");
                        if (closed.eeReplies.size() == 1)
                            t.IsTrue(ack(closed.eeReplies[0].packet[0x1e]).success, "ack movie release status");
                    }
                }
            }
            PS2IopTransport::reset(&env.runtime);
            t.Equals(audio.stereoBlocksQueued(), 0u, "reset also clears host-owned audio");
            t.Equals(audio.readStereoStream(pcm.data(), 1), 0u, "reset cannot replay stale audio");
            t.Equals(pcm[0], int16_t(0), "empty stream pads with silence");
        });

        tc.Run("VAG sample end excludes trailing ADPCM marker data", [](TestCase &t)
        {
            // Synthetic equivalent of the retail cue's end block followed by
            // a flag-7 marker with nonzero payload. No game data is embedded.
            std::array<uint8_t, 48 + 3 * 16> vag{};
            std::memcpy(vag.data(), "VAGp", 4);
            vag[15] = 3 * 16;
            vag[18] = 0x2e; vag[19] = 0xe0; // 12000 Hz.
            vag[49] = 4; // Loop-start flag is not a stop.
            std::fill(vag.begin() + 50, vag.begin() + 64, uint8_t(0x11));
            std::fill(vag.begin() + 66, vag.begin() + 80, uint8_t(0x88));
            vag[81] = 7;
            std::fill(vag.begin() + 82, vag.end(), uint8_t(0x77));
            std::vector<int16_t> pcm;
            uint32_t rate = 0;
            for (const uint8_t endFlag : {uint8_t(1), uint8_t(3)})
            {
                vag[65] = endFlag;
                t.IsTrue(ps2_vag::decode(vag.data(), uint32_t(vag.size()), pcm, rate), "decode bounded sample");
                t.Equals(rate, 12000u, "preserve declared sample rate");
                t.Equals(pcm.size(), size_t(56), "include end block, exclude marker and following data");
                if (pcm.size() >= 56)
                {
                    t.Equals(pcm[0], int16_t(4096), "decode first block");
                    t.Equals(pcm[55], int16_t(-32768), "decode negative end-block samples");
                }
            }
            vag[65] = 2; // Continuous stream block must not stop decoding.
            t.IsTrue(ps2_vag::decode(vag.data(), uint32_t(vag.size()), pcm, rate), "decode through non-end block");
            t.Equals(pcm.size(), size_t(84), "repeat bit alone is not an end flag");
        });

        tc.Run("PCM voices own bounded samples and preserve independent stream playback", [](TestCase &t)
        {
            PS2AudioBackend audio;
            std::array<int16_t, 4> input{20000, -20000, 1000, -1000};
            t.IsFalse(audio.queuePcmVoices(input.data(), 2, 1), "unavailable audio rejects key-on");
            audio.setAudioReady(true);
            t.IsTrue(audio.beginStereoStream(22050), "movie stream remains independent");
            t.IsTrue(audio.queueStereoStream(input.data(), 2), "stage movie samples");
            t.IsTrue(audio.queuePcmVoices(input.data(), 2, 3), "key on two voices atomically");
            input.fill(0);
            t.IsFalse(audio.queuePcmVoices(input.data(), 2, uint64_t(1) << 48), "reject out-of-range voice");
            t.IsFalse(audio.queuePcmVoices(input.data(), 65537, 1), "reject oversized PCM before reading input");
            std::array<int16_t, 6> output{};
            t.Equals(audio.readPcmVoices(output.data(), 1), 1u, "pull first mixed frame");
            t.Equals(output[0], int16_t(32767), "positive mix saturates");
            t.Equals(output[1], int16_t(-32768), "negative mix saturates");
            const std::array<int16_t, 2> replacement{7, 9};
            t.IsTrue(audio.queuePcmVoices(replacement.data(), 1, 1), "retrigger replaces only the keyed voice");
            t.Equals(audio.readPcmVoices(output.data(), 3), 1u, "voices finish and pad with silence");
            t.Equals(output[0], int16_t(1007), "untouched voice retains its remaining sample");
            t.Equals(output[1], int16_t(-991), "stereo channels mix independently");
            t.Equals(output[4], int16_t(0), "completed voices do not replay");
            t.IsTrue(audio.queuePcmVoices(replacement.data(), 1, uint64_t(1) << 47), "last voice is valid");
            audio.stopPcmVoices();
            t.Equals(audio.readPcmVoices(output.data(), 1), 0u, "reset discards owned voice PCM");
            t.Equals(audio.readStereoStream(output.data(), 2), 2u, "voice reset preserves movie queue");
            t.Equals(output[0], int16_t(20000), "movie samples and gain are unchanged");
        });

        tc.Run("PCM voice batch validates before changing any live sound", [](TestCase &t)
        {
            PS2AudioBackend audio;
            std::array<std::vector<int16_t>, 48> voices{};
            voices[24] = {100, -100, 200, -200};
            t.IsFalse(audio.queuePcmVoiceBatch(voices), "device unavailable rejects batch");
            audio.setAudioReady(true);
            t.IsTrue(audio.queuePcmVoiceBatch(voices), "copy valid batch");
            voices[24][0] = 999;
            voices[47] = {1};
            t.IsFalse(audio.queuePcmVoiceBatch(voices), "odd stereo extent cannot partially replace earlier voice");
            std::array<int16_t, 2> sample{};
            t.Equals(audio.readPcmVoices(sample.data(), 1), 1u, "original voice remains active");
            t.Equals(sample[0], int16_t(100), "owned sample survives caller mutation and rejected replacement");
            voices[47].resize(262144 * 2 + 2);
            t.IsFalse(audio.queuePcmVoiceBatch(voices), "oversized final entry rejects full batch");
            voices[24].clear(); voices[47] = {7, 9};
            t.IsTrue(audio.queuePcmVoiceBatch(voices), "empty entries preserve unrelated voices");
            t.Equals(audio.activePcmVoiceMask(), (uint64_t(1) << 24) | (uint64_t(1) << 47), "both voices retained");
            t.Equals(audio.readPcmVoices(sample.data(), 1), 1u, "mix both voices");
            t.Equals(sample[0], int16_t(207), "unchanged voice resumes at its next frame");
            t.Equals(sample[1], int16_t(-191), "separate stereo channels mix");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "finished voices become reusable");
        });

        tc.Run("PCM looping voices preserve phase envelope and atomic updates", [](TestCase &t)
        {
            using Update = ps2x::iop::PcmLoopVoiceUpdate;
            PS2AudioBackend audio;
            std::array<std::vector<int16_t>, 48> finite{};
            std::array<Update, 48> loops{};
            auto &loop = loops[24];
            loop.action = Update::Action::Start;
            loop.samples = {4096, 8192, 12288}; // Intro once, then two-frame cycle.
            loop.loopStart = 1;
            loop.pitch = 2048;
            loop.right = -0x4000;
            loop.adsr1 = 0;
            loop.adsr2 = 0x1fc0; // Fast attack/decay, then stationary sustain.
            t.IsFalse(audio.queuePcmVoiceBatch(finite, loops), "unavailable sink rejects loop start");
            audio.setAudioReady(true);
            t.IsTrue(audio.queuePcmVoiceBatch(finite, loops), "start owned loop");
            loop.samples.assign(3, 0); // Must not alter host-owned waveform.
            std::array<int16_t, 40> warmup{};
            t.Equals(audio.readPcmVoices(warmup.data(), 20), 20u, "loop continues beyond its first pass");
            std::array<int16_t, 8> output{};
            audio.readPcmVoices(output.data(), 4);
            // Envelope is 2047 after the fast decay. Q12 half-speed samples
            // cycle 12288,10240,8192,10240 here; gains are signed Q15.
            t.IsTrue(output == std::array<int16_t, 8>{383,-384,319,-320,255,-256,319,-320},
                     "interpolation crosses the repeat boundary without restarting ADSR");
            loops = {};
            loops[24].action = Update::Action::Update;
            loops[24].pitch = 4096;
            loops[24].right = -0x4000;
            loops[47].action = Update::Action::Start;
            loops[47].samples = {100};
            loops[47].loopStart = 1;
            finite[25] = {7, 9};
            t.IsFalse(audio.queuePcmVoiceBatch(finite, loops), "bad last loop rejects finite sound and earlier pitch update");
            audio.readPcmVoices(output.data(), 2);
            t.Equals(output[0], int16_t(383), "rejected batch keeps existing phase");
            t.Equals(output[2], int16_t(319), "rejected batch keeps half-speed pitch");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 24, "no partially started sound");
            finite = {}; loops[47] = {};
            t.IsTrue(audio.queuePcmVoiceBatch(finite, loops), "update pitch without key-on");
            audio.readPcmVoices(output.data(), 2);
            t.Equals(output[0], int16_t(255), "update retains loop position and sustain level");
            t.Equals(output[2], int16_t(383), "new pitch advances one source frame per output frame");
            loops = {};
            loops[24].action = Update::Action::Stop;
            finite[25] = {7, 9};
            t.IsTrue(audio.queuePcmVoiceBatch(finite, loops), "stop loop and start finite sound atomically");
            t.Equals(audio.readPcmVoices(output.data(), 2), 1u, "stop releases only its selected voice");
            t.Equals(output[0], int16_t(7), "unrelated finite sound plays");
            t.Equals(output[1], int16_t(9), "finite stereo channels remain independent");
            t.Equals(output[2], int16_t(0), "stopped loop leaves no residual output");
            finite = {};
            loops = {};
            loops[47].action = Update::Action::Update;
            t.IsFalse(audio.queuePcmVoiceBatch(finite, loops), "cannot update an inactive loop");
            loops[47].action = Update::Action::Start;
            loops[47].samples = {8192};
            loops[47].pitch = 0x3fff;
            loops[47].adsr2 = 0x1fc0;
            t.IsTrue(audio.queuePcmVoiceBatch(finite, loops), "single-sample cycle supports maximum pitch");
            audio.readPcmVoices(warmup.data(), 20);
            audio.readPcmVoices(output.data(), 4);
            t.Equals(output[0], int16_t(255), "large step wraps through short cycle safely");
            audio.stopPcmVoices();
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "reset releases owned loops");
        });

        tc.Run("PCM finite spatial voices preserve phase and release at sample end", [](TestCase &t)
        {
            using Update = ps2x::iop::PcmLoopVoiceUpdate;
            PS2AudioBackend audio;
            audio.setAudioReady(true);
            std::array<std::vector<int16_t>, 48> finite{};
            std::array<Update, 48> updates{};
            auto &voice = updates[24];
            voice.action = Update::Action::Start;
            voice.repeats = false;
            voice.pitch = 2048;
            voice.adsr2 = 0x1fc0;
            for (unsigned i = 0; i < 32; ++i) voice.samples.push_back(int16_t(i * 256));
            t.IsTrue(audio.queuePcmVoiceBatch(finite, updates), "start finite mono source at half pitch");
            voice.samples.assign(32, 0);
            std::array<int16_t, 120> warmup{};
            t.Equals(audio.readPcmVoices(warmup.data(), 60), 60u, "finite source remains active before its end");
            updates = {};
            updates[24].action = Update::Action::Update;
            updates[24].repeats = false;
            updates[24].pitch = 4096;
            updates[47].action = Update::Action::Start;
            updates[47].samples = {1};
            updates[47].loopStart = 1;
            finite[25] = {7, 9};
            t.IsFalse(audio.queuePcmVoiceBatch(finite, updates), "invalid later entry cannot commit finite pitch or new sound");
            finite = {}; updates[47] = {};
            updates[24].pitch = 2048;
            updates[24].left = 0x2000; updates[24].right = 0;
            t.IsTrue(audio.queuePcmVoiceBatch(finite, updates), "update finite gain without resetting phase or ADSR");
            std::array<int16_t, 10> output{};
            t.Equals(audio.readPcmVoices(output.data(), 5), 4u, "only the final four half-pitch frames remain");
            t.Equals(output[0], int16_t(119), "update preserves source position and envelope");
            t.Equals(output[1], int16_t(0), "gain update applies independently to right channel");
            t.Equals(output[4], int16_t(123), "last sample retains owned input data");
            t.Equals(output[6], output[4], "terminal interpolation holds last sample rather than wrapping");
            t.Equals(output[8], int16_t(0), "completed source produces no residual frame");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "finite playback releases its voice at the end");
            finite[25] = {17, 19};
            t.IsTrue(audio.queuePcmVoiceBatch(finite, updates), "late completed-voice update cannot block other valid work");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(1) << 25, "late update does not resurrect completed source");
            t.Equals(audio.readPcmVoices(output.data(), 2), 1u, "unrelated finite stereo voice still completes");
            t.Equals(output[0], int16_t(17), "other voice data preserved");
            finite = {}; updates = {};
            updates[24].action = Update::Action::Start;
            updates[24].repeats = false;
            updates[24].samples = {4096, 8192, 12288, 16384};
            updates[24].pitch = 2048;
            t.IsTrue(audio.queuePcmVoiceBatch(finite, updates), "start finite source for pitch-change check");
            audio.readPcmVoices(output.data(), 2); // Source phase is now exactly one.
            updates[24].action = Update::Action::Update;
            updates[24].samples.clear(); updates[24].pitch = 0x3fff;
            t.IsTrue(audio.queuePcmVoiceBatch(finite, updates), "finite source accepts a live pitch change");
            t.Equals(audio.readPcmVoices(output.data(), 3), 1u, "large pitch step ends the remaining source without wrapping");
            t.Equals(audio.activePcmVoiceMask(), uint64_t(0), "overshooting the end still releases the finite voice");
            updates = {};
            updates[24].action = Update::Action::Start;
            updates[24].samples = {100};
            t.IsTrue(audio.queuePcmVoiceBatch(finite, updates), "start repeating source");
            updates[24].action = Update::Action::Update;
            updates[24].samples.clear(); updates[24].repeats = false;
            t.IsFalse(audio.queuePcmVoiceBatch(finite, updates), "finite update cannot change a looping voice's lifetime");
            audio.stopPcmVoices();
        });

        tc.Run("Stereo PCM staging owns samples and mixes bounded output", [](TestCase &t)
        {
            PS2AudioBackend audio;
            audio.setAudioReady(true);
            t.IsTrue(audio.beginStereoStream(22050), "start PCM sink");
            std::array<int16_t, 4> input{30000, 30000, -30000, -30000};
            t.IsTrue(audio.queueStereoStream(input.data(), 2), "copy input");
            input.fill(0);
            audio.mixStereoStream(128, true);
            std::array<int16_t, 6> output{};
            t.Equals(audio.readStereoStream(output.data(), 3), 2u, "return actual audio frame count");
            t.Equals(output[0], int16_t(32767), "mono sum saturates positive");
            t.Equals(output[3], int16_t(-32768), "mono sum saturates negative");
            t.Equals(output[4], int16_t(0), "underrun pads final frame");
            t.Equals(audio.stereoBlocksQueued(), 0u, "complete consumption frees chunk");
            audio.stopStereoStream();
            t.IsFalse(audio.queueStereoStream(input.data(), 2), "stopped sink rejects new data");
        });

        tc.Run("send command uses EE register arguments for extra data", [](TestCase &t)
        {
            // Rumble Racing's SifMgr_SetRemoteRegister passes args 5/6 in t0/t1.
            // Poison the o32 stack slots to detect an unintended copy or length.
            for (const auto sendCommand : {ps2_syscalls::sceSifSendCmd, ps2_stubs::sceSifSendCmd})
            {
                TestEnv env;
                constexpr uint32_t source = 0x22000u;
                constexpr uint32_t destination = 0x23000u;
                constexpr uint32_t wrongDestination = 0x24000u;
                writeGuestU32(env.rdram.data(), source, 0x12345678u);
                writeGuestU32(env.rdram.data(), destination + 4u, 0xdeadbeefu);
                setRegU32(env.ctx, 29, K_STACK_ADDR);
                writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x10u, wrongDestination);
                writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x14u, 8u);
                setRegU32(env.ctx, 4, 0u);
                setRegU32(env.ctx, 5, 0x25000u);
                setRegU32(env.ctx, 6, 0x40u);
                setRegU32(env.ctx, 7, source);
                setRegU32(env.ctx, 8, destination);
                setRegU32(env.ctx, 9, 4u);
                sendCommand(env.rdram.data(), &env.ctx, &env.runtime);
                t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), destination), 0x12345678u, "copy to t0 destination");
                t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), destination + 4u), 0xdeadbeefu, "copy only t1 bytes");
                t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), wrongDestination), 0u, "ignore stale stack destination");
                writeGuestU32(env.rdram.data(), destination, 0u);
                setRegU32(env.ctx, 9, 0u);
                sendCommand(env.rdram.data(), &env.ctx, &env.runtime);
                t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), destination), 0u, "zero size performs no copy");
            }
        });

        tc.Run("internal SIF command helper keeps its mode argument separate from packet", [](TestCase &t)
        {
            t.IsTrue(ps2_runtime_calls::resolveSyscallName("_sceSifSendCmd") == "_sceSifSendCmd",
                     "internal ABI must not alias public ABI");
            t.IsTrue(ps2_runtime_calls::resolveSyscallName("sceSifSendCmd") == "sceSifSendCmd",
                     "public ABI remains unchanged");
            for (uint32_t mode : {0u, 1u})
            {
                TestEnv env;
                writeGuestU32(env.rdram.data(), 0x22000, 0x12345678);
                writeGuestU32(env.rdram.data(), 0x23004, 0xdeadbeef);
                setRegU32(env.ctx, 4, 0);
                setRegU32(env.ctx, 5, mode);
                setRegU32(env.ctx, 6, 0x25000);
                setRegU32(env.ctx, 7, 64);
                setRegU32(env.ctx, 8, 0x22000);
                setRegU32(env.ctx, 9, 0x23000);
                setRegU32(env.ctx, 10, 4);
                ps2_syscalls::_sceSifSendCmd(env.rdram.data(), &env.ctx, &env.runtime);
                t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x23000), 0x12345678u, "copy shifted source/destination");
                t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x23004), 0xdeadbeefu, "t2 sets exact copy length");
                writeGuestU32(env.rdram.data(), 0x23000, 0);
                setRegU32(env.ctx, 10, 0);
                ps2_syscalls::_sceSifSendCmd(env.rdram.data(), &env.ctx, &env.runtime);
                t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), 0x23000), 0u, "zero-length interrupt ACK has no extra transfer");
            }
        });

        tc.Run("register bind call updates descriptors and payload", [](TestCase &t)
        {
            TestEnv env;

            constexpr uint32_t kQdAddr = 0x00022000u;
            constexpr uint32_t kSdAddr = 0x00022100u;
            constexpr uint32_t kClientAddr = 0x00022200u;
            constexpr uint32_t kServerBufAddr = 0x00022300u;
            constexpr uint32_t kClientCbufAddr = 0x00022400u;
            constexpr uint32_t kSendAddr = 0x00022500u;
            constexpr uint32_t kRecvAddr = 0x00022600u;
            constexpr uint32_t kSid = 0x20000111u;

            SifInitRpc(env.rdram.data(), &env.ctx, &env.runtime);

            setRegU32(env.ctx, 4, kQdAddr);
            setRegU32(env.ctx, 5, 0x33u);
            SifSetRpcQueue(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifSetRpcQueue should succeed");

            setRegU32(env.ctx, 29, K_STACK_ADDR);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x10u, 0x9000u);          // cfunc
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x14u, kClientCbufAddr);  // cbuf
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x18u, kQdAddr);          // qd

            setRegU32(env.ctx, 4, kSdAddr);
            setRegU32(env.ctx, 5, kSid);
            setRegU32(env.ctx, 6, 0u); // no server callback
            setRegU32(env.ctx, 7, kServerBufAddr);
            SifRegisterRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifRegisterRpc should succeed");

            const SifRpcDataQueue qdAfterRegister = readGuestStruct<SifRpcDataQueue>(env.rdram.data(), kQdAddr);
            const SifRpcServerData sdAfterRegister = readGuestStruct<SifRpcServerData>(env.rdram.data(), kSdAddr);
            t.Equals(qdAfterRegister.link, kSdAddr, "queue link should point at registered server");
            t.Equals(static_cast<uint32_t>(sdAfterRegister.sid), kSid, "server sid should match registered sid");
            t.Equals(sdAfterRegister.buf, kServerBufAddr, "server buf should match register arg");
            t.Equals(sdAfterRegister.cbuf, kClientCbufAddr, "server cbuf should match stack arg");
            t.Equals(sdAfterRegister.base, kQdAddr, "server base should point to queue");

            setRegU32(env.ctx, 4, kClientAddr);
            setRegU32(env.ctx, 5, kSid);
            setRegU32(env.ctx, 6, 0u);
            SifBindRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifBindRpc should succeed");

            const SifRpcClientData clientAfterBind = readGuestStruct<SifRpcClientData>(env.rdram.data(), kClientAddr);
            t.Equals(clientAfterBind.server, kSdAddr, "client should bind to registered server");
            t.Equals(clientAfterBind.buf, kServerBufAddr, "client buf should mirror server buf");
            t.Equals(clientAfterBind.cbuf, kClientCbufAddr, "client cbuf should mirror server cbuf");

            std::array<uint8_t, 16> payload{};
            for (size_t i = 0; i < payload.size(); ++i)
            {
                payload[i] = static_cast<uint8_t>(0x50u + i);
            }
            std::memcpy(env.rdram.data() + kSendAddr, payload.data(), payload.size());
            std::memset(env.rdram.data() + kServerBufAddr, 0, payload.size());
            std::memset(env.rdram.data() + kRecvAddr, 0, payload.size());

            setRegU32(env.ctx, 4, kClientAddr);
            setRegU32(env.ctx, 5, 0x55u);
            setRegU32(env.ctx, 6, 0u);
            setRegU32(env.ctx, 7, kSendAddr);
            setRegU32(env.ctx, 8, static_cast<uint32_t>(payload.size()));
            setRegU32(env.ctx, 9, kRecvAddr);
            setRegU32(env.ctx, 10, static_cast<uint32_t>(payload.size()));
            setRegU32(env.ctx, 11, 0u);
            setRegU32(env.ctx, 29, K_STACK_ADDR);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x00u, 0u); // endParam

            SifCallRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifCallRpc should succeed");

            const SifRpcServerData sdAfterCall = readGuestStruct<SifRpcServerData>(env.rdram.data(), kSdAddr);
            t.Equals(sdAfterCall.client, kClientAddr, "server should record caller client pointer");
            t.Equals(static_cast<uint32_t>(sdAfterCall.rpc_number), 0x55u, "server rpc_number should match request");
            t.Equals(static_cast<uint32_t>(sdAfterCall.size), static_cast<uint32_t>(payload.size()), "server size should match sendSize");
            t.Equals(sdAfterCall.recvbuf, kRecvAddr, "server recvbuf should match request recv pointer");
            t.Equals(static_cast<uint32_t>(sdAfterCall.rsize), static_cast<uint32_t>(payload.size()), "server rsize should match recvSize");
            t.Equals(static_cast<uint32_t>(sdAfterCall.rmode), 1u, "blocking call should set rmode to 1");

            t.IsTrue(std::memcmp(env.rdram.data() + kServerBufAddr, payload.data(), payload.size()) == 0,
                     "send payload should be copied into server buffer");
            t.IsTrue(std::memcmp(env.rdram.data() + kRecvAddr, payload.data(), payload.size()) == 0,
                     "unhandled RPC should copy payload into recv buffer");

            setRegU32(env.ctx, 4, kClientAddr);
            SifCheckStatRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), 0, "SifCheckStatRpc should report not busy after synchronous completion");
        });

        tc.Run("Fatal Frame SDRDRV RPC initializes header and loads body archives", [](TestCase &t)
        {
            TestEnv env;
            configureProfile(env, "SLUS_203.88");
            ScopedTempDir temp("fatal_frame_sdrdrv");

            std::vector<uint8_t> header(64u, 0);
            const char headerPayload[] = "img-header";
            std::memcpy(header.data(), headerPayload, sizeof(headerPayload) - 1u);
            writeFile(temp.path / "img_hd.bin", header);

            constexpr uint32_t kSectorSize = 2048u;
            std::vector<uint8_t> body(kSectorSize * 2u, 0);
            const char bodyPayload[] = "archive-data";
            std::memcpy(body.data() + kSectorSize, bodyPayload, sizeof(bodyPayload) - 1u);
            writeFile(temp.path / "img_bd.bin", body);

            const PS2Runtime::IoPaths oldPaths = PS2Runtime::getIoPaths();
            PS2Runtime::IoPaths ioPaths;
            ioPaths.elfDirectory = temp.path;
            ioPaths.hostRoot = temp.path;
            ioPaths.cdRoot = temp.path;
            ioPaths.mcRoot = temp.path / "mc0";
            PS2Runtime::setIoPaths(ioPaths);

            constexpr uint32_t kSendAddr = 0x00030000u;
            constexpr uint32_t kRecvAddr = 0x00031000u;
            constexpr uint32_t kDstAddr = 0x00032000u;
            constexpr uint32_t kImgHeaderAddr = 0x012F0000u;
            constexpr uint32_t kLoadId = 3u;

            std::array<uint32_t, 8> commands{};
            commands[0] = 0x0Eu;
            commands[2] = 1u; // lbn
            commands[3] = sizeof(bodyPayload) - 1u;
            commands[4] = kDstAddr;
            commands[6] = kLoadId;
            std::memcpy(env.rdram.data() + kSendAddr, commands.data(), commands.size() * sizeof(uint32_t));
            std::memset(env.rdram.data() + kRecvAddr, 0xCC, 0x180u);

            const ps2x::iop::RpcResult initResult =
                callIop(env, IOP_SID_FATAL_FRAME_SDRDRV, 0u,
                        0u, 0u, kRecvAddr, 0x180u);
            t.IsTrue(initResult.handled, "Fatal Frame SDRDRV init RPC should be handled");
            t.Equals(std::memcmp(env.rdram.data() + kImgHeaderAddr, "img-header", 10), 0,
                     "SDRDRV init RPC should load img_hd.bin into the arrangement table");

            const ps2x::iop::RpcResult result =
                callIop(env, IOP_SID_FATAL_FRAME_SDRDRV, 1u,
                        kSendAddr,
                        static_cast<uint32_t>(commands.size() * sizeof(uint32_t)),
                        kRecvAddr, 0x180u);

            PS2Runtime::setIoPaths(oldPaths);

            t.IsTrue(result.handled, "Fatal Frame SDRDRV SID should be handled");
            t.Equals(result.resultAddress, kRecvAddr, "SDRDRV RPC should return recv buffer");
            t.IsFalse(result.signalNowaitCompletion, "SDRDRV RPC should not request special nowait signaling");
            t.Equals(std::memcmp(env.rdram.data() + kDstAddr, "archive-data", 12), 0,
                     "SDRDRV load command should copy bytes from img_bd.bin by LBN");
            t.Equals(env.rdram[kRecvAddr + 0x6Cu + (kLoadId * 8u)], static_cast<uint8_t>(0),
                     "SDRDRV load status should report completed");
        });

        tc.Run("MCSERV RPC init and get info report a formatted PS2 card", [](TestCase &t)
        {
            TestEnv env;
            ScopedTempDir temp("mcserv_rpc");

            const PS2Runtime::IoPaths oldPaths = PS2Runtime::getIoPaths();
            PS2Runtime::IoPaths ioPaths;
            ioPaths.elfDirectory = temp.path;
            ioPaths.hostRoot = temp.path;
            ioPaths.cdRoot = temp.path;
            ioPaths.mcRoot = temp.path / "mc0";
            PS2Runtime::setIoPaths(ioPaths);

            constexpr uint32_t kSendAddr = 0x00034000u;
            constexpr uint32_t kRecvAddr = 0x00035000u;
            constexpr uint32_t kEndParamAddr = 0x00036000u;

            const ps2x::iop::RpcResult initResult =
                callIop(env, IOP_SID_MCSERV, 0xFEu,
                        kSendAddr, sizeof(McDescParam), kRecvAddr, 12u);
            t.IsTrue(initResult.handled, "MCSERV init RPC should be handled");
            t.Equals(initResult.resultAddress, kRecvAddr, "MCSERV init should return recv buffer");
            t.IsFalse(initResult.signalNowaitCompletion, "MCSERV init should not request special nowait signaling");
            t.Equals(readGuestStruct<int32_t>(env.rdram.data(), kRecvAddr + 0u), 0,
                     "MCSERV init result should succeed");
            t.IsTrue(readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr + 4u) >= 0x205u,
                     "MCSERV init should expose a supported mcserv version");
            t.IsTrue(readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr + 8u) >= 0x206u,
                     "MCSERV init should expose a supported mcman version");

            McDescParam getInfo{};
            getInfo.port = 0;
            getInfo.slot = 0;
            getInfo.size = 1;   // formatted requested by XMCSERV libmc
            getInfo.offset = 1; // free clusters requested by XMCSERV libmc
            getInfo.origin = 1; // type requested by XMCSERV libmc
            getInfo.param = kEndParamAddr;
            writeGuestStruct(env.rdram.data(), kSendAddr, getInfo);
            std::memset(env.rdram.data() + kRecvAddr, 0xCC, 12u);
            std::memset(env.rdram.data() + kEndParamAddr, 0xCC, 192u);

            const ps2x::iop::RpcResult getInfoResult =
                callIop(env, IOP_SID_MCSERV, 0x01u,
                        kSendAddr, sizeof(McDescParam), kRecvAddr, 4u);

            PS2Runtime::setIoPaths(oldPaths);

            t.IsTrue(getInfoResult.handled, "MCSERV get info RPC should be handled");
            t.Equals(readGuestStruct<int32_t>(env.rdram.data(), kRecvAddr), 0,
                     "get info result should succeed");
            t.Equals(readGuestStruct<int32_t>(env.rdram.data(), kEndParamAddr + 0u), 2,
                     "get info should report PS2 card type");
            t.Equals(readGuestStruct<int32_t>(env.rdram.data(), kEndParamAddr + 4u), 0x2000,
                     "get info should report free clusters");
            t.Equals(readGuestStruct<int32_t>(env.rdram.data(), kEndParamAddr + 144u), 1,
                     "get info should report formatted card");
        });

        tc.Run("DBCMAN version RPC returns the 3.20 compatibility response", [](TestCase &t)
        {
            TestEnv env;

            constexpr uint32_t kDbcManSid = 0x80001300u;
            constexpr uint32_t kCheckVersionRpc = 0x80001363u;
            constexpr uint32_t kRecvAddr = 0x00035A00u;
            constexpr uint32_t kDbcManVersion = 0x0320u;

            std::memset(env.rdram.data() + kRecvAddr, 0xCC, 16u);
            const ps2x::iop::RpcResult result =
                callIop(env, kDbcManSid, kCheckVersionRpc,
                        0u, 0u, kRecvAddr, 16u);

            t.IsTrue(result.handled, "DBCMAN check-version RPC should be handled");
            t.Equals(result.resultAddress, kRecvAddr, "DBCMAN check-version RPC should return the receive buffer");
            t.IsFalse(result.signalNowaitCompletion, "DBCMAN check-version RPC should not request special nowait signaling");
            for (uint32_t index = 0u; index < 4u; ++index)
            {
                t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr + (index * 4u)),
                         kDbcManVersion,
                         "DBCMAN should repeat version 3.20 across the response words");
            }
        });

        tc.Run("LIBSD RPC routes through the IOP audio service", [](TestCase &t)
        {
            TestEnv env;

            constexpr uint32_t kSetVoiceRpc = 0x8010u;
            constexpr uint32_t kSendAddr = 0x00035B00u;
            constexpr uint32_t kRecvAddr = 0x00035C00u;

            std::array<uint32_t, 5> command{};
            command[0] = 3u;          // voice index
            command[2] = 0x1000u;    // neutral pitch
            command[3] = 0x00120000u; // plausible sample address
            writeGuestStruct(env.rdram.data(), kSendAddr, command);
            std::memset(env.rdram.data() + kRecvAddr, 0xA5, 16u);
            const ps2x::iop::RpcResult result =
                callIop(env, IOP_SID_LIBSD, kSetVoiceRpc,
                        kSendAddr, static_cast<uint32_t>(sizeof(command)),
                        kRecvAddr, 16u);

            t.IsTrue(result.handled, "LIBSD SID should be handled by the IOP audio service");
            t.Equals(result.resultAddress, kRecvAddr, "LIBSD should return the audio backend receive buffer");
            t.IsFalse(result.signalNowaitCompletion, "LIBSD should not request special nowait signaling");
            for (uint32_t index = 0u; index < 16u; ++index)
            {
                t.Equals(env.rdram[kRecvAddr + index], static_cast<uint8_t>(0xA5),
                         "LIBSD should preserve the backend-owned response buffer");
            }
        });

        tc.Run("LotR ClFile RPC opens reads and reports EOF", [](TestCase &t)
        {
            TestEnv env;
            configureProfile(env, "SLUS_205.78");
            ScopedTempDir temp("lotr_clfile_rpc");

            const std::vector<uint8_t> payload = {'a', 'b', 'c'};
            const std::vector<uint8_t> loadPayload = {'x', 'y', 'z', '!'};
            writeFile(temp.path / "boot.cfg", payload);
            writeFile(temp.path / "load.bin", loadPayload);

            const PS2Runtime::IoPaths oldPaths = PS2Runtime::getIoPaths();
            PS2Runtime::IoPaths ioPaths;
            ioPaths.elfDirectory = temp.path;
            ioPaths.hostRoot = temp.path;
            ioPaths.cdRoot = temp.path;
            ioPaths.mcRoot = temp.path / "mc0";
            PS2Runtime::setIoPaths(ioPaths);

            constexpr uint32_t kSendAddr = 0x00036000u;
            constexpr uint32_t kRecvAddr = 0x00037000u;
            constexpr uint32_t kDstAddr = 0x00038000u;

            auto callClFileRpc = [&](uint32_t rpcNum, uint32_t sendSize) {
                const ps2x::iop::RpcResult result =
                    callIop(env, IOP_SID_LOTR_CLFILE, rpcNum,
                            kSendAddr, sendSize, kRecvAddr, 0x40u);
                t.IsTrue(result.handled, "LotR ClFile SID should be handled");
                t.Equals(result.resultAddress, kRecvAddr, "ClFile RPC should return recv buffer");
                t.IsFalse(result.signalNowaitCompletion, "ClFile RPC should not request special nowait signaling");
            };

            std::memset(env.rdram.data() + kSendAddr, 0, 0x100u);
            std::memcpy(env.rdram.data() + kSendAddr, "boot.cfg", 9u);
            std::memset(env.rdram.data() + kRecvAddr, 0xAA, 0x40u);
            callClFileRpc(0x08u, 0x100u);

            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr + 0u), 0u,
                     "open should report success status");
            const uint32_t handle = readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr + 4u);
            t.IsTrue(handle != 0u, "open should return a non-zero remote file handle");

            std::memset(env.rdram.data() + kSendAddr, 0, 0x100u);
            std::memcpy(env.rdram.data() + kSendAddr, "missing.cfg", 12u);
            std::memset(env.rdram.data() + kRecvAddr, 0xAA, 0x40u);
            callClFileRpc(0x08u, 0x100u);
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr + 4u), 0u,
                     "missing file open should not manufacture a handle from path bytes");

            constexpr uint32_t kLoadDstAddr = 0x00039000u;
            std::memset(env.rdram.data() + kSendAddr, 0, 0x110u);
            std::memcpy(env.rdram.data() + kSendAddr, "load.bin", 9u);
            writeGuestU32(env.rdram.data(), kSendAddr + 0x100u, static_cast<uint32_t>(loadPayload.size()));
            writeGuestU32(env.rdram.data(), kSendAddr + 0x104u, kLoadDstAddr);
            std::memset(env.rdram.data() + kLoadDstAddr, 0xCC, 0x20u);
            callClFileRpc(0x01u, 0x110u);

            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr + 0u), 5u,
                     "direct load should report a queued load result");
            const uint32_t loadHandle = readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr + 4u);
            t.IsTrue(loadHandle >= 3u, "direct load should return a status handle usable by getStatus");
            t.Equals(std::memcmp(env.rdram.data() + kLoadDstAddr, loadPayload.data(), loadPayload.size()), 0,
                     "direct load should copy file bytes into the requested guest destination");

            writeGuestU32(env.rdram.data(), kSendAddr, loadHandle);
            callClFileRpc(0x05u, 0u);
            writeGuestU32(env.rdram.data(), kSendAddr, loadHandle);
            callClFileRpc(0x03u, sizeof(uint32_t));
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr + 0u), 7u,
                     "direct load getStatus should report completed");

            writeGuestU32(env.rdram.data(), kSendAddr, loadHandle);
            callClFileRpc(0x06u, sizeof(uint32_t));
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr + 4u),
                     static_cast<uint32_t>(loadPayload.size()),
                     "direct load getSize should report the loaded host file size");

            writeGuestU32(env.rdram.data(), kSendAddr, loadHandle);
            callClFileRpc(0x09u, sizeof(uint32_t));

            if (handle != 0u)
            {
                std::array<uint32_t, 4> readPacket = {handle, 2u, kDstAddr, 0u};
                writeGuestStruct(env.rdram.data(), kSendAddr, readPacket);
                std::memset(env.rdram.data() + kDstAddr, 0, 8u);
                callClFileRpc(0x0Au, static_cast<uint32_t>(readPacket.size() * sizeof(uint32_t)));
                t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr + 4u), 2u,
                         "first read should report actual byte count");
                t.Equals(std::memcmp(env.rdram.data() + kDstAddr, "ab", 2), 0,
                         "first read should copy file bytes into guest destination");

                writeGuestStruct(env.rdram.data(), kSendAddr, readPacket);
                std::memset(env.rdram.data() + kDstAddr, 0, 8u);
                callClFileRpc(0x0Au, static_cast<uint32_t>(readPacket.size() * sizeof(uint32_t)));
                t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr + 4u), 1u,
                         "short read should report remaining byte count");
                t.Equals(std::memcmp(env.rdram.data() + kDstAddr, "c", 1), 0,
                         "short read should copy remaining file byte");

                writeGuestStruct(env.rdram.data(), kSendAddr, readPacket);
                std::memset(env.rdram.data() + kDstAddr, 0xCC, 8u);
                callClFileRpc(0x0Au, static_cast<uint32_t>(readPacket.size() * sizeof(uint32_t)));
                t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr + 4u), 0u,
                         "EOF read should report zero bytes");

                writeGuestU32(env.rdram.data(), kSendAddr, handle);
                callClFileRpc(0x09u, sizeof(uint32_t));
            }

            PS2Runtime::setIoPaths(oldPaths);
        });

        tc.Run("LotR sound RPC invokes guest callback to consume HLE response", [](TestCase &t)
        {
            TestEnv env;
            configureProfile(env, "SLUS_205.78");

            constexpr uint32_t kClientAddr = 0x00039000u;
            constexpr uint32_t kSendAddr = 0x0003A000u;
            constexpr uint32_t kRecvAddr = 0x0003C000u;
            constexpr uint32_t kEndFunc = 0x001FFD70u;

            env.runtime.registerFunction(kEndFunc, lotrSoundEndCallback);
            g_lotrSoundCallbackHits = 0u;

            SifInitRpc(env.rdram.data(), &env.ctx, &env.runtime);

            setRegU32(env.ctx, 4, kClientAddr);
            setRegU32(env.ctx, 5, IOP_SID_LOTR_SOUND);
            setRegU32(env.ctx, 6, 0u);
            SifBindRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifBindRpc should succeed for LotR sound SID");

            writeGuestU32(env.rdram.data(), kSendAddr, 3u);
            std::memset(env.rdram.data() + kRecvAddr, 0xAA, 0x2000u);
            env.runtime.registerFunction(K_LOTR_SOUND_SCHEDULER_CALL, schedulerLotrSoundRpcCall);
            env.runtime.registerFunction(K_LOTR_SOUND_SCHEDULER_RESUME, schedulerLotrSoundRpcResume);
            g_schedulerLotrSoundClient = kClientAddr;
            g_schedulerLotrSoundSend = kSendAddr;
            g_schedulerLotrSoundReceive = kRecvAddr;
            g_schedulerLotrSoundEndFunction = kEndFunc;
            g_schedulerLotrSoundResult = static_cast<uint32_t>(-1);

            R5900Context mainContext{};
            mainContext.pc = K_LOTR_SOUND_SCHEDULER_CALL;
            setRegU32(mainContext, 29, K_STACK_ADDR);
            env.runtime.eeScheduler().reset(env.rdram.data(), mainContext);
            const int32_t semaId = env.runtime.eeScheduler().createSemaphore(0, 1, 0u, 0u);
            t.IsTrue(semaId > 0, "scheduler should create a positive semaphore id");
            g_schedulerLotrSoundSemaphore = static_cast<uint32_t>(semaId);
            env.runtime.eeScheduler().run();

            t.Equals(g_schedulerLotrSoundResult, static_cast<uint32_t>(KE_OK),
                     "SifCallRpc should resume with KE_OK for LotR sound RPC");
            t.Equals(g_lotrSoundCallbackHits.load(), 1u,
                     "LotR SOUND_JP callback should consume the HLE response");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr + 0u), 0u,
                     "LotR sound response should report no active stream records");
            t.IsTrue(readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr + 4u) != 0u,
                     "LotR sound response should advance the IOP update counter");

            t.Equals(env.runtime.eeScheduler().pollSemaphore(semaId), semaId,
                     "LotR sound callback completion should signal the sema");
        });

        tc.Run("RECVX sound callbacks complete in HLE and only clear busy on designated callbacks", [](TestCase &t)
        {
            TestEnv env;
            configureProfile(env, "slus_201.84");

            constexpr uint32_t kClientAddr = 0x0003D000u;
            constexpr uint32_t kSemaParamAddr = 0x0003D100u;
            constexpr uint32_t kCompletionOnlyCallback = 0x002EAC20u;
            constexpr uint32_t kClearBusyCallback = 0x002EAC30u;
            constexpr uint32_t kBusyFlagAddr = 0x01E212C8u;

            env.runtime.registerFunction(kCompletionOnlyCallback, recvxSoundEndCallbackShouldNotRun);
            env.runtime.registerFunction(kClearBusyCallback, recvxSoundEndCallbackShouldNotRun);
            g_recvxSoundCallbackHits = 0u;

            SifInitRpc(env.rdram.data(), &env.ctx, &env.runtime);

            const uint32_t semaParam[6] = {0u, 1u, 0u, 0u, 0u, 0u};
            std::memcpy(env.rdram.data() + kSemaParamAddr, semaParam, sizeof(semaParam));
            setRegU32(env.ctx, 4, kSemaParamAddr);
            CreateSema(env.rdram.data(), &env.ctx, &env.runtime);
            const int32_t semaId = getRegS32(env.ctx, 2);
            t.IsTrue(semaId > 0, "CreateSema should return a positive semaphore id");

            setRegU32(env.ctx, 4, kClientAddr);
            setRegU32(env.ctx, 5, IOP_SID_SNDDRV_COMMAND);
            setRegU32(env.ctx, 6, 0u);
            SifBindRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifBindRpc should succeed for RECVX snddrv command SID");

            auto callSoundDriver = [&](uint32_t endFunc) {
                setRegU32(env.ctx, 4, kClientAddr);
                setRegU32(env.ctx, 5, IOP_RPC_SNDDRV_SUBMIT);
                setRegU32(env.ctx, 6, K_SIF_RPC_MODE_NOWAIT);
                setRegU32(env.ctx, 7, 0u);
                setRegU32(env.ctx, 8, 0u);
                setRegU32(env.ctx, 9, 0u);
                setRegU32(env.ctx, 10, 0u);
                setRegU32(env.ctx, 11, endFunc);
                setRegU32(env.ctx, 29, K_STACK_ADDR);
                writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x00u, static_cast<uint32_t>(semaId));

                SifCallRpc(env.rdram.data(), &env.ctx, &env.runtime);
                t.Equals(getRegS32(env.ctx, 2), KE_OK, "RECVX snddrv submission should complete");
            };

            constexpr uint32_t kBusyBeforeCompletion = 0x11111111u;
            writeGuestU32(env.rdram.data(), kBusyFlagAddr, kBusyBeforeCompletion);
            callSoundDriver(kCompletionOnlyCallback);

            t.Equals(g_recvxSoundCallbackHits.load(), 0u,
                     "recognized RECVX completion callback should not execute guest code");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), kBusyFlagAddr), kBusyBeforeCompletion,
                     "completion-only callback should preserve the RECVX busy flag");
            setRegU32(env.ctx, 4, static_cast<uint32_t>(semaId));
            PollSema(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), semaId, "completion-only callback should signal its semaphore");

            writeGuestU32(env.rdram.data(), kBusyFlagAddr, 0x22222222u);
            callSoundDriver(kClearBusyCallback);

            t.Equals(g_recvxSoundCallbackHits.load(), 0u,
                     "recognized RECVX clear-busy callback should not execute guest code");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), kBusyFlagAddr), 0u,
                     "designated RECVX callback should clear the guest busy flag");
            setRegU32(env.ctx, 4, static_cast<uint32_t>(semaId));
            PollSema(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), semaId, "clear-busy callback should signal its semaphore");

            setRegU32(env.ctx, 4, kClientAddr);
            SifCheckStatRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), 0, "RECVX snddrv client should no longer be RPC-busy");
        });

        tc.Run("bind before register creates placeholder then remaps", [](TestCase &t)
        {
            TestEnv env;

            constexpr uint32_t kQdAddr = 0x00024000u;
            constexpr uint32_t kSdAddr = 0x00024100u;
            constexpr uint32_t kClientAddr = 0x00024200u;
            constexpr uint32_t kServerBufAddr = 0x00024300u;
            constexpr uint32_t kServerCbufAddr = 0x00024400u;
            constexpr uint32_t kSid = 0x20000122u;

            SifInitRpc(env.rdram.data(), &env.ctx, &env.runtime);

            setRegU32(env.ctx, 4, kClientAddr);
            setRegU32(env.ctx, 5, kSid);
            setRegU32(env.ctx, 6, 0u);
            SifBindRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "initial bind without registered server should still succeed");

            const SifRpcClientData clientBeforeRegister = readGuestStruct<SifRpcClientData>(env.rdram.data(), kClientAddr);
            t.IsTrue(clientBeforeRegister.server != 0u, "bind should allocate placeholder server when sid is missing");
            t.IsTrue(clientBeforeRegister.server >= 0x01F10000u && clientBeforeRegister.server < 0x01F20000u,
                     "placeholder server should come from rpc server pool");
            t.Equals(clientBeforeRegister.buf, 0u, "placeholder server starts with empty buf");
            t.Equals(clientBeforeRegister.cbuf, 0u, "placeholder server starts with empty cbuf");

            setRegU32(env.ctx, 4, kQdAddr);
            setRegU32(env.ctx, 5, 0x44u);
            SifSetRpcQueue(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifSetRpcQueue should succeed");

            setRegU32(env.ctx, 29, K_STACK_ADDR);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x10u, 0u);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x14u, kServerCbufAddr);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x18u, kQdAddr);

            setRegU32(env.ctx, 4, kSdAddr);
            setRegU32(env.ctx, 5, kSid);
            setRegU32(env.ctx, 6, 0u);
            setRegU32(env.ctx, 7, kServerBufAddr);
            SifRegisterRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifRegisterRpc should succeed");

            const SifRpcClientData clientAfterRegister = readGuestStruct<SifRpcClientData>(env.rdram.data(), kClientAddr);
            t.Equals(clientAfterRegister.server, kSdAddr, "register should remap pre-bound clients to concrete server descriptor");
            t.Equals(clientAfterRegister.buf, kServerBufAddr, "register should update client buf from server descriptor");
            t.Equals(clientAfterRegister.cbuf, kServerCbufAddr, "register should update client cbuf from server descriptor");
            t.IsTrue(clientAfterRegister.server != clientBeforeRegister.server, "client server pointer should switch from placeholder to real server");

            setRegU32(env.ctx, 4, kSdAddr);
            setRegU32(env.ctx, 5, kQdAddr);
            SifRemoveRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegU32Result(env.ctx, 2), kSdAddr, "SifRemoveRpc should return removed server pointer");

            const SifRpcDataQueue qdAfterRemove = readGuestStruct<SifRpcDataQueue>(env.rdram.data(), kQdAddr);
            const SifRpcServerData sdAfterRemove = readGuestStruct<SifRpcServerData>(env.rdram.data(), kSdAddr);
            t.Equals(qdAfterRemove.link, 0u, "queue link should detach removed server");
            t.Equals(sdAfterRemove.link, 0u, "removed server link should be cleared");
        });

        tc.Run("SifSetRpcQueue remove roundtrip is stable", [](TestCase &t)
        {
            TestEnv env;

            constexpr uint32_t kQdAddr = 0x00026000u;

            SifInitRpc(env.rdram.data(), &env.ctx, &env.runtime);

            setRegU32(env.ctx, 4, kQdAddr);
            setRegU32(env.ctx, 5, 0x55u);
            SifSetRpcQueue(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifSetRpcQueue should succeed");

            const SifRpcDataQueue qd = readGuestStruct<SifRpcDataQueue>(env.rdram.data(), kQdAddr);
            t.Equals(static_cast<uint32_t>(qd.thread_id), 0x55u, "queue thread id should match argument");

            setRegU32(env.ctx, 4, kQdAddr);
            SifRemoveRpcQueue(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegU32Result(env.ctx, 2), kQdAddr, "SifRemoveRpcQueue should return removed queue pointer");

            setRegU32(env.ctx, 4, kQdAddr);
            SifRemoveRpcQueue(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegU32Result(env.ctx, 2), 0u, "removing the same queue twice should return 0");
        });

        tc.Run("snddrv state RPC returns stable buffers and signals sema", [](TestCase &t)
        {
            TestEnv env;
            configureProfile(env, "slus_201.84");

            constexpr uint32_t kClientAddr = 0x00028000u;
            constexpr uint32_t kSemaParamAddr = 0x00028100u;
            constexpr uint32_t kRecvAddr = 0x00028200u;
            constexpr uint32_t kSid = IOP_SID_SNDDRV_STATE;

            SifInitRpc(env.rdram.data(), &env.ctx, &env.runtime);

            const uint32_t semaParam[6] = {
                0u, // count (unused by runtime decode)
                1u, // max_count
                0u, // init_count
                0u, // wait_threads
                0u, // attr
                0u  // option
            };
            std::memcpy(env.rdram.data() + kSemaParamAddr, semaParam, sizeof(semaParam));

            setRegU32(env.ctx, 4, kSemaParamAddr);
            CreateSema(env.rdram.data(), &env.ctx, &env.runtime);
            const int32_t semaId = getRegS32(env.ctx, 2);
            t.IsTrue(semaId > 0, "CreateSema should return a positive semaphore id");

            setRegU32(env.ctx, 4, kClientAddr);
            setRegU32(env.ctx, 5, kSid);
            setRegU32(env.ctx, 6, 0u);
            SifBindRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifBindRpc should succeed for snddrv state sid");

            setRegU32(env.ctx, 4, static_cast<uint32_t>(semaId));
            PollSema(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_SEMA_ZERO, "semaphore should start at zero before nowait rpc");

            std::memset(env.rdram.data() + kRecvAddr, 0, 16u);
            setRegU32(env.ctx, 4, kClientAddr);
            setRegU32(env.ctx, 5, IOP_RPC_SNDDRV_GET_STATUS_ADDR);
            setRegU32(env.ctx, 6, K_SIF_RPC_MODE_NOWAIT);
            setRegU32(env.ctx, 7, 0u);
            setRegU32(env.ctx, 8, 0u);
            setRegU32(env.ctx, 9, kRecvAddr);
            setRegU32(env.ctx, 10, 16u);
            setRegU32(env.ctx, 11, 0u);
            setRegU32(env.ctx, 29, K_STACK_ADDR);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x00u, static_cast<uint32_t>(semaId));
            SifCallRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifCallRpc(sound status) should succeed");
            const uint32_t statusAddr = readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr);
            t.IsTrue(statusAddr != 0u, "rpc 0x12 should return a nonzero sound-status pointer");

            setRegU32(env.ctx, 4, static_cast<uint32_t>(semaId));
            PollSema(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), semaId, "nowait rpc should signal completion sema");

            std::memset(env.rdram.data() + kRecvAddr, 0, 16u);
            setRegU32(env.ctx, 4, kClientAddr);
            setRegU32(env.ctx, 5, IOP_RPC_SNDDRV_GET_ADDR_TABLE);
            setRegU32(env.ctx, 6, K_SIF_RPC_MODE_NOWAIT);
            setRegU32(env.ctx, 7, 0u);
            setRegU32(env.ctx, 8, 0u);
            setRegU32(env.ctx, 9, kRecvAddr);
            setRegU32(env.ctx, 10, 16u);
            setRegU32(env.ctx, 11, 0u);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x00u, static_cast<uint32_t>(semaId));
            SifCallRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifCallRpc(sound addr table) should succeed");
            const uint32_t addrTableAddr = readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr);
            t.IsTrue(addrTableAddr != 0u, "rpc 0x13 should return a nonzero address-table pointer");
            t.IsTrue(addrTableAddr != statusAddr, "sound-status and address-table pointers should be distinct");

            setRegU32(env.ctx, 4, static_cast<uint32_t>(semaId));
            PollSema(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), semaId, "each nowait rpc should signal completion sema");

            std::memset(env.rdram.data() + kRecvAddr, 0, 16u);
            setRegU32(env.ctx, 4, kClientAddr);
            setRegU32(env.ctx, 5, IOP_RPC_SNDDRV_GET_STATUS_ADDR);
            setRegU32(env.ctx, 6, K_SIF_RPC_MODE_NOWAIT);
            setRegU32(env.ctx, 7, 0u);
            setRegU32(env.ctx, 8, 0u);
            setRegU32(env.ctx, 9, kRecvAddr);
            setRegU32(env.ctx, 10, 16u);
            setRegU32(env.ctx, 11, 0u);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x00u, static_cast<uint32_t>(semaId));
            SifCallRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr), statusAddr,
                     "sound-status pointer should remain stable across repeated rpc 0x12 calls");
        });

        tc.Run("snddrv state RPC returns low guest sound-driver addresses", [](TestCase &t)
        {
            TestEnv env;
            configureProfile(env, "slus_201.84");

            constexpr uint32_t kClientAddr = 0x00028300u;
            constexpr uint32_t kSemaParamAddr = 0x00028400u;
            constexpr uint32_t kRecvAddr = 0x00028500u;
            constexpr uint32_t kSid = IOP_SID_SNDDRV_STATE;

            SifInitRpc(env.rdram.data(), &env.ctx, &env.runtime);

            const uint32_t semaParam[6] = {0u, 1u, 0u, 0u, 0u, 0u};
            std::memcpy(env.rdram.data() + kSemaParamAddr, semaParam, sizeof(semaParam));

            setRegU32(env.ctx, 4, kSemaParamAddr);
            CreateSema(env.rdram.data(), &env.ctx, &env.runtime);
            const int32_t semaId = getRegS32(env.ctx, 2);
            t.IsTrue(semaId > 0, "CreateSema should return a positive semaphore id");

            setRegU32(env.ctx, 4, kClientAddr);
            setRegU32(env.ctx, 5, kSid);
            setRegU32(env.ctx, 6, 0u);
            SifBindRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifBindRpc should succeed for snddrv state sid");

            SifRpcClientData client = readGuestStruct<SifRpcClientData>(env.rdram.data(), kClientAddr);
            client.hdr.sema_id = semaId;
            writeGuestStruct(env.rdram.data(), kClientAddr, client);

            setRegU32(env.ctx, 4, kClientAddr);
            setRegU32(env.ctx, 5, IOP_RPC_SNDDRV_GET_STATUS_ADDR);
            setRegU32(env.ctx, 6, K_SIF_RPC_MODE_NOWAIT);
            setRegU32(env.ctx, 7, 0u);
            setRegU32(env.ctx, 8, 0u);
            setRegU32(env.ctx, 9, kRecvAddr);
            setRegU32(env.ctx, 10, 16u);
            setRegU32(env.ctx, 11, 0u);
            setRegU32(env.ctx, 29, K_STACK_ADDR);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x00u, static_cast<uint32_t>(semaId));
            SifCallRpc(env.rdram.data(), &env.ctx, &env.runtime);
            const uint32_t statusAddr = readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr);
            t.IsTrue(statusAddr > 0u && statusAddr < 0x00200000u,
                     "rpc 0x12 should return a low guest address like an IOP pointer");

            setRegU32(env.ctx, 4, kClientAddr);
            setRegU32(env.ctx, 5, IOP_RPC_SNDDRV_GET_ADDR_TABLE);
            setRegU32(env.ctx, 6, K_SIF_RPC_MODE_NOWAIT);
            setRegU32(env.ctx, 7, 0u);
            setRegU32(env.ctx, 8, 0u);
            setRegU32(env.ctx, 9, kRecvAddr);
            setRegU32(env.ctx, 10, 16u);
            setRegU32(env.ctx, 11, 0u);
            SifCallRpc(env.rdram.data(), &env.ctx, &env.runtime);
            const uint32_t addrTableAddr = readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr);
            t.IsTrue(addrTableAddr > 0u && addrTableAddr < 0x00200000u,
                     "rpc 0x13 should return a low guest address like an IOP pointer");

            const uint32_t hdBaseAddr = readGuestStruct<uint32_t>(env.rdram.data(), addrTableAddr + 0u);
            const uint32_t sqBaseAddr = readGuestStruct<uint32_t>(env.rdram.data(), addrTableAddr + 4u);
            const uint32_t dataBaseAddr = readGuestStruct<uint32_t>(env.rdram.data(), addrTableAddr + 8u);
            t.IsTrue(hdBaseAddr > 0u && hdBaseAddr < 0x00200000u,
                     "sound-driver hd base should stay in low guest address space");
            t.IsTrue(sqBaseAddr > hdBaseAddr && sqBaseAddr < 0x00200000u,
                     "sound-driver sq base should be a later low guest address");
            t.IsTrue(dataBaseAddr > sqBaseAddr && dataBaseAddr < 0x00200000u,
                     "sound-driver data base should be a later low guest address");
        });

        tc.Run("SifCallRpc falls back to stack ABI when register pack is implausible", [](TestCase &t)
        {
            TestEnv env;

            constexpr uint32_t kQdAddr = 0x0002A000u;
            constexpr uint32_t kSdAddr = 0x0002A100u;
            constexpr uint32_t kClientAddr = 0x0002A200u;
            constexpr uint32_t kServerBufAddr = 0x0002A300u;
            constexpr uint32_t kSendAddr = 0x0002A400u;
            constexpr uint32_t kRecvAddr = 0x0002A500u;
            constexpr uint32_t kSid = 0x20000133u;

            SifInitRpc(env.rdram.data(), &env.ctx, &env.runtime);

            setRegU32(env.ctx, 4, kQdAddr);
            setRegU32(env.ctx, 5, 0x66u);
            SifSetRpcQueue(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifSetRpcQueue should succeed");

            setRegU32(env.ctx, 29, K_STACK_ADDR);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x10u, 0u);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x14u, 0u);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x18u, kQdAddr);

            setRegU32(env.ctx, 4, kSdAddr);
            setRegU32(env.ctx, 5, kSid);
            setRegU32(env.ctx, 6, 0u);
            setRegU32(env.ctx, 7, kServerBufAddr);
            SifRegisterRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifRegisterRpc should succeed");

            setRegU32(env.ctx, 4, kClientAddr);
            setRegU32(env.ctx, 5, kSid);
            setRegU32(env.ctx, 6, 0u);
            SifBindRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifBindRpc should succeed");

            std::array<uint8_t, 12> payload{};
            for (size_t i = 0; i < payload.size(); ++i)
            {
                payload[i] = static_cast<uint8_t>(0xA0u + i);
            }
            std::memcpy(env.rdram.data() + kSendAddr, payload.data(), payload.size());
            std::memset(env.rdram.data() + kRecvAddr, 0, payload.size());

            setRegU32(env.ctx, 29, K_STACK_ADDR);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x10u, static_cast<uint32_t>(payload.size()));
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x14u, kRecvAddr);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x18u, static_cast<uint32_t>(payload.size()));
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x1Cu, 0u);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x20u, 0u);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x00u, 0u);

            setRegU32(env.ctx, 4, kClientAddr);
            setRegU32(env.ctx, 5, 0x99u);
            setRegU32(env.ctx, 6, 0u);
            setRegU32(env.ctx, 7, kSendAddr);
            setRegU32(env.ctx, 8, 0x03000000u); // implausible size (> 0x02000000 threshold)
            setRegU32(env.ctx, 9, 0x00000004u); // implausible guest pointer
            setRegU32(env.ctx, 10, 0x03000001u);
            setRegU32(env.ctx, 11, 0u);

            SifCallRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifCallRpc should succeed with stack ABI fallback");

            const SifRpcServerData sdAfterCall = readGuestStruct<SifRpcServerData>(env.rdram.data(), kSdAddr);
            t.Equals(static_cast<uint32_t>(sdAfterCall.size), static_cast<uint32_t>(payload.size()),
                     "stack ABI sendSize should be selected when register ABI is implausible");
            t.Equals(sdAfterCall.recvbuf, kRecvAddr, "stack ABI recvBuf should be selected");
            t.Equals(static_cast<uint32_t>(sdAfterCall.rsize), static_cast<uint32_t>(payload.size()),
                     "stack ABI recvSize should be selected");

            t.IsTrue(std::memcmp(env.rdram.data() + kRecvAddr, payload.data(), payload.size()) == 0,
                     "recv payload should match stack-selected transfer size");
        });

        tc.Run("DTX URPC uses the guest dispatcher only when its function-table slot is registered", [](TestCase &t)
        {
            TestEnv env;
            configureProfile(env, "slus_201.84");

            constexpr uint32_t kClientAddr = 0x0002C000u;
            constexpr uint32_t kDtxSid = 0x7D000000u;
            constexpr uint32_t kSendAddr = 0x0002C100u;
            constexpr uint32_t kRecvAddr = 0x0002C200u;
            constexpr uint32_t kUrpcCommand = 7u;
            constexpr uint32_t kRpcNum = 0x400u | kUrpcCommand;
            constexpr uint32_t kFnTableSlot = 0x0033FED0u + (kUrpcCommand * sizeof(uint32_t));
            constexpr uint32_t kObjTableSlot = 0x0033FFD0u + (kUrpcCommand * sizeof(uint32_t));
            constexpr uint32_t kWrongFnTableSlot = 0x0034FED0u + (kUrpcCommand * sizeof(uint32_t));
            constexpr uint32_t kWrongObjTableSlot = 0x0034FFD0u + (kUrpcCommand * sizeof(uint32_t));
            constexpr uint32_t kDispatcherAddr = 0x002FABC0u;
            constexpr uint32_t kRegisteredHandlerAddr = 0x002FADE0u;
            constexpr uint32_t kRegisteredObjectAddr = 0x01F18100u;
            constexpr uint32_t kFallbackValue = 0x13579BDFu;

            g_dtxDispatcherHits = 0u;
            g_dtxDispatcherRpcNum = 0u;
            g_dtxDispatcherSendBuf = 0u;
            g_dtxDispatcherSendSize = 0u;
            env.runtime.registerFunction(kDispatcherAddr, recvxDtxDispatcher);

            SifInitRpc(env.rdram.data(), &env.ctx, &env.runtime);

            setRegU32(env.ctx, 4, kClientAddr);
            setRegU32(env.ctx, 5, kDtxSid);
            setRegU32(env.ctx, 6, 0u);
            SifBindRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifBindRpc should succeed for DTX dispatcher test");

            writeGuestU32(env.rdram.data(), kSendAddr + 0u, kFallbackValue);
            writeGuestU32(env.rdram.data(), kSendAddr + 4u, 0x2468ACE0u);

            auto callUrpc = [&]() {
                setRegU32(env.ctx, 4, kClientAddr);
                setRegU32(env.ctx, 5, kRpcNum);
                setRegU32(env.ctx, 6, 0u);
                setRegU32(env.ctx, 7, kSendAddr);
                setRegU32(env.ctx, 8, 8u);
                setRegU32(env.ctx, 9, kRecvAddr);
                setRegU32(env.ctx, 10, sizeof(uint32_t));
                setRegU32(env.ctx, 11, 0u);
                setRegU32(env.ctx, 29, K_STACK_ADDR);
                writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x00u, 0u);

                SifCallRpc(env.rdram.data(), &env.ctx, &env.runtime);
                t.Equals(getRegS32(env.ctx, 2), KE_OK, "DTX URPC should complete");
            };

            writeGuestU32(env.rdram.data(), kFnTableSlot, 0u);
            writeGuestU32(env.rdram.data(), kObjTableSlot, kRegisteredObjectAddr);
            writeGuestU32(env.rdram.data(), kWrongFnTableSlot, kRegisteredHandlerAddr);
            writeGuestU32(env.rdram.data(), kWrongObjTableSlot, kRegisteredObjectAddr);
            writeGuestU32(env.rdram.data(), kRecvAddr, 0u);
            callUrpc();

            t.Equals(g_dtxDispatcherHits.load(), 0u,
                     "empty DTX function-table slot should use fallback emulation");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr), kFallbackValue,
                     "fallback DTX emulation should return the first send word for an unknown command");

            writeGuestU32(env.rdram.data(), kFnTableSlot, kRegisteredHandlerAddr);
            writeGuestU32(env.rdram.data(), kRecvAddr, 0u);
            env.runtime.registerFunction(K_DTX_SCHEDULER_CALL, schedulerDtxRpcCall);
            env.runtime.registerFunction(K_DTX_SCHEDULER_RESUME, schedulerDtxRpcResume);
            g_schedulerRpcClient = kClientAddr;
            g_schedulerRpcNumber = kRpcNum;
            g_schedulerRpcSend = kSendAddr;
            g_schedulerRpcReceive = kRecvAddr;
            g_schedulerRpcResult = static_cast<uint32_t>(-1);
            R5900Context mainContext{};
            mainContext.pc = K_DTX_SCHEDULER_CALL;
            setRegU32(mainContext, 29, K_STACK_ADDR);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x00u, 0u);
            env.runtime.eeScheduler().reset(env.rdram.data(), mainContext);
            env.runtime.eeScheduler().run();

            t.Equals(g_schedulerRpcResult, static_cast<uint32_t>(KE_OK),
                     "DTX URPC should resume its base context with KE_OK");

            t.Equals(g_dtxDispatcherHits.load(), 1u,
                     "registered DTX function-table slot should enter the guest dispatcher");
            t.Equals(g_dtxDispatcherRpcNum.load(), kRpcNum,
                     "DTX dispatcher should receive the full URPC number");
            t.Equals(g_dtxDispatcherSendBuf.load(), kSendAddr,
                     "DTX dispatcher should receive the send-buffer address");
            t.Equals(g_dtxDispatcherSendSize.load(), 8u,
                     "DTX dispatcher should receive the send-buffer size");
            t.Equals(readGuestStruct<uint32_t>(env.rdram.data(), kRecvAddr), K_DTX_DISPATCH_RESULT_MARKER,
                     "SifCallRpc should copy the dispatcher result into the receive buffer");
        });

        tc.Run("SifCallRpc prefers stack ABI for DTX URPC when both packs look plausible", [](TestCase &t)
        {
            TestEnv env;
            configureProfile(env, "slus_201.84");

            constexpr uint32_t kClientAddr = 0x0002B000u;
            constexpr uint32_t kDtxSid = 0x7D000000u;
            constexpr uint32_t kSendAddr = 0x0002B100u;
            constexpr uint32_t kRecvStackAddr = 0x0002B200u;
            constexpr uint32_t kRecvRegAddr = 0x0002B300u;

            SifInitRpc(env.rdram.data(), &env.ctx, &env.runtime);

            setRegU32(env.ctx, 4, kClientAddr);
            setRegU32(env.ctx, 5, kDtxSid);
            setRegU32(env.ctx, 6, 0u);
            SifBindRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifBindRpc should succeed for DTX sid");

            writeGuestU32(env.rdram.data(), kSendAddr + 0x00u, 1u);        // mode
            writeGuestU32(env.rdram.data(), kSendAddr + 0x04u, 0x1E21440u); // wk addr
            writeGuestU32(env.rdram.data(), kSendAddr + 0x08u, 0x100u);      // wk size
            writeGuestU32(env.rdram.data(), kRecvStackAddr, 0u);
            writeGuestU32(env.rdram.data(), kRecvRegAddr, 0u);

            setRegU32(env.ctx, 29, K_STACK_ADDR);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x10u, 12u);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x14u, kRecvStackAddr);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x18u, 4u);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x1Cu, 0u);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x20u, 0u);
            writeGuestU32(env.rdram.data(), K_STACK_ADDR + 0x00u, 0u);

            setRegU32(env.ctx, 4, kClientAddr);
            setRegU32(env.ctx, 5, 0x422u); // DTX URPC command 34 (SJUNI create)
            setRegU32(env.ctx, 6, 0u);
            setRegU32(env.ctx, 7, kSendAddr);
            // Plausible but intentionally wrong register-side packed args.
            setRegU32(env.ctx, 8, 4u);
            setRegU32(env.ctx, 9, kRecvRegAddr);
            setRegU32(env.ctx, 10, 12u);
            setRegU32(env.ctx, 11, 0u);

            SifCallRpc(env.rdram.data(), &env.ctx, &env.runtime);
            t.Equals(getRegS32(env.ctx, 2), KE_OK, "SifCallRpc should succeed for DTX URPC");

            const uint32_t stackHandle = readGuestStruct<uint32_t>(env.rdram.data(), kRecvStackAddr);
            const uint32_t regHandle = readGuestStruct<uint32_t>(env.rdram.data(), kRecvRegAddr);
            t.IsTrue(stackHandle != 0u, "DTX handle should be written to stack-selected recv buffer");
            t.Equals(regHandle, 0u, "register recv buffer should remain untouched when stack ABI is preferred");
        });
    });
}
