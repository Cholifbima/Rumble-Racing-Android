#include "MiniTest.h"
#include "runtime/gs/ps2_gif_arbiter.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/ps2_gs_psmct32.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu1.h"
#include "rumble_vu_native.h"

#include <bit>
#include <atomic>
#include <cfenv>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <limits>
#include <vector>
#include <cstdlib>
#include <cstdio>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace ps2_vu_diagnostics { extern std::atomic<uint32_t> fmacReferenceMode; }

struct VU1ArithmeticTestAccess
{
    static bool schedulerResetProbe(VU1Interpreter &vu)
    {
        std::array<uint8_t, 16> data{};
        vu.m_activeVuData = data.data(); vu.m_activeVuDataSize = data.size();
        const float values[4] = {2, 3, 4, 5};
        const uint32_t words[4] = {11, 22, 33, 44};
        const auto queue = [&] {
            vu.queueClip(0x25); vu.queueFsset(0xfc0);
            vu.queueQ(7, 7, 0x20); vu.queueP(9, 11);
            vu.queueStore(0, words, 15);
            vu.queueVfWrite(1, 15, values, 4);
            vu.queueViWrite(1, 123, 4); vu.queueAccWrite(15, values, 4);
        };
        const auto initial = vu.m_state;
        queue(); vu.resetScheduler(); vu.resetScheduler();
        vu.advanceTo(vu.m_cycle + 20);
        auto expected = initial; expected.cycles = vu.m_state.cycles;
        bool good = std::memcmp(&expected, &vu.m_state, sizeof(expected)) == 0 &&
            std::all_of(data.begin(), data.end(), [](uint8_t b) { return b == 0; });
        // Reuse every pipeline after cancellation, then reset already-drained
        // slots. The old queued writes must neither leak nor block new ones.
        queue(); vu.advanceTo(vu.m_cycle + 20);
        good &= vu.m_state.vf[1][0] == 2 && vu.m_state.vi[1] == 123 &&
            vu.m_state.acc[3] == 5 && vu.m_state.q == 7 && vu.m_state.p == 9 &&
            std::memcmp(data.data(), words, sizeof(words)) == 0;
        const auto completed = vu.m_state;
        vu.resetScheduler(); vu.advanceTo(vu.m_cycle + 20);
        expected = completed; expected.cycles = vu.m_state.cycles;
        good &= std::memcmp(&expected, &vu.m_state, sizeof(expected)) == 0;
        vu.m_activeVuData = nullptr; vu.m_activeVuDataSize = 0;
        return good;
    }
    static uint64_t benchmarkSchedulerReset(VU1Interpreter &vu, bool pending)
    {
        uint64_t sum = 0;
        for (unsigned i = 0; i < 1000000; ++i)
        {
            if (pending) vu.queueViWrite(1, int32_t(i), 4);
            vu.resetScheduler();
            sum += ++vu.m_cycle;
        }
        return sum;
    }
    static bool nativeReady(VU1Interpreter &vu) { return vu.nativeRegistersReady(); }
    static bool referenceReady(const VU1Interpreter &vu)
    {
        bool ready = true;
        for (const auto &reg : vu.m_vfReady)
            for (uint64_t cycle : reg) ready &= cycle <= vu.m_cycle;
        for (uint64_t cycle : vu.m_viReady) ready &= cycle <= vu.m_cycle;
        for (uint64_t cycle : vu.m_accReady) ready &= cycle <= vu.m_cycle;
        return ready;
    }
    static void advanceReady(VU1Interpreter &vu) { vu.advanceOneCycle(); }
    static uint64_t benchmarkReady(VU1Interpreter &vu, bool reference)
    {
        uint64_t count = 0;
        for (unsigned i = 0; i < 1000000; ++i)
        {
            ++vu.m_cycle;
            count += reference ? referenceReady(vu) : nativeReady(vu);
        }
        vu.m_state.cycles = vu.m_cycle;
        return count;
    }

    static void beginTransfer(VU1Interpreter &vu, uint8_t *data, uint32_t size,
                              GS &gs, PS2Memory &memory, uint32_t source, bool pendingStore)
    {
        vu.resetScheduler();
        vu.m_cycle = vu.m_state.cycles = 37;
        vu.m_activeVuData = data; vu.m_activeVuDataSize = size;
        vu.m_activeGs = &gs; vu.m_activeMemory = &memory;
        vu.startXgkick(source);
        if (pendingStore)
        {
            const uint32_t replacement[4] = {0x11223344, 0x55667788, 0x99aabbcc, 0xddeeff00};
            vu.queueStore((source * 16u + 48u) % size, replacement, 15);
        }
    }
    static void advanceTransfer(VU1Interpreter &vu, uint64_t target, bool reference)
    {
        if (reference) while (vu.m_cycle < target) vu.advanceOneCycle();
        else vu.advanceTo(target);
    }
    static bool transferEqual(const VU1Interpreter &a, const VU1Interpreter &b)
    {
        const auto &x = a.m_xgkick; const auto &y = b.m_xgkick;
        return a.m_cycle == b.m_cycle && a.m_stopRequested == b.m_stopRequested &&
            std::memcmp(&a.m_state, &b.m_state, sizeof(a.m_state)) == 0 &&
            a.m_storeSlots == b.m_storeSlots && x.active == y.active &&
            x.sourceAddress == y.sourceAddress && x.totalBytes == y.totalBytes &&
            x.copiedBytes == y.copiedBytes && x.currentTagEnd == y.currentTagEnd &&
            x.currentTagEop == y.currentTagEop && x.cycleCredit == y.cycleCredit &&
            x.issueCycle == y.issueCycle &&
            std::memcmp(x.packet.data(), y.packet.data(), x.copiedBytes) == 0;
    }
    static bool executionEquivalent(VU1Interpreter &vu, uint32_t instruction)
    {
        const auto initial = vu.m_state;
        const auto prepare = [&]
        {
            vu.m_state = initial;
            vu.resetScheduler();
            vu.m_cycle = 13;
            vu.m_currentUpperInstruction = instruction;
            vu.queueClip(0x25);
            vu.queueFsset(0x840);
        };
        prepare();
        if (!vu.executeFmacCombined(instruction)) { vu.m_state = initial; return true; }
        const auto candidate = vu.m_state;
        const auto flags = vu.m_flagPipeline;
        const auto slots = vu.m_flagSlots;
        prepare();
        const auto previous = ps2_vu_diagnostics::fmacReferenceMode.exchange(1);
        vu.execUpper(instruction);
        ps2_vu_diagnostics::fmacReferenceMode.store(previous);
        bool equal = std::memcmp(&candidate, &vu.m_state, sizeof(candidate)) == 0 &&
            slots == vu.m_flagSlots && vu.m_cycle == 13;
        for (size_t index = 0; index < flags.size(); ++index)
        {
            const auto &a = flags[index], &b = vu.m_flagPipeline[index];
            equal &= a.readyCycle == b.readyCycle && a.issueCycle == b.issueCycle &&
                a.mac == b.mac && a.status == b.status && a.extraSticky == b.extraSticky &&
                a.clip == b.clip && a.valid == b.valid && a.writesMac == b.writesMac &&
                a.writesStatus == b.writesStatus && a.writesSticky == b.writesSticky && a.writesClip == b.writesClip;
        }
        vu.m_state = initial;
        return equal;
    }
    static uint8_t normalizeExact(VU1Interpreter &vu, float &value, long double exact)
    {
        return vu.normalizeFmacExactResult(value, exact);
    }
    static void replayIdle(VU1Interpreter &vu, const VU1State &entry, uint8_t *code,
                           uint8_t *data, GS &gs, PS2Memory &memory)
    {
        vu.m_state = entry;
        vu.m_cycle = entry.cycles;
        vu.resetScheduler();
        vu.resume(code, 16384, data, 16384, gs, &memory, entry.top, entry.itop, 65536);
    }
    static void applyPacket(VU1Interpreter &vu,const VU1State &entry,const rumble_vu::Packet &packet,
                            uint8_t *code,uint8_t *data,GS &gs,PS2Memory &memory)
    {
        vu.m_state=entry;vu.m_cycle=entry.cycles;vu.resetScheduler();
        struct Restore {int previous=std::fegetround();~Restore(){std::fesetround(previous);}} restore;
        std::fesetround(FE_TOWARDZERO);
        vu.applyNativePacket(packet,code,data,16384,gs,&memory);
    }
    static void applyClip(VU1Interpreter &vu,const VU1State &entry,const rumble_vu::ClipPacket &packet,
                          const rumble_vu::ClipTransfers &transfers,uint8_t *code,uint8_t *data,GS &gs,PS2Memory &memory)
    {
        vu.m_state=entry;vu.m_cycle=entry.cycles;vu.resetScheduler();
        struct Restore {int previous=std::fegetround();~Restore(){std::fesetround(previous);}} restore;
        std::fesetround(FE_TOWARDZERO);
        vu.applyNativeClip(packet,&transfers,code,data,16384,gs,&memory);
    }
    static bool equivalent(VU1Interpreter &vu, uint32_t instruction, const std::array<float, 4> &input)
    {
        vu.m_currentUpperInstruction = instruction;
        auto reference = input, combined = input;
        uint8_t referenceFlags[4]{}, combinedFlags[4]{};
        const uint8_t mask = (instruction >> 21) & 15;
        vu.normalizeFmacResult(reference.data(), mask, referenceFlags);
        const auto referenceSticky = vu.calculateFmacProductSticky(mask);
        const auto combinedSticky = vu.normalizeFmacCombined(combined.data(), mask, combinedFlags);
        return referenceSticky == combinedSticky &&
            std::memcmp(reference.data(), combined.data(), sizeof(reference)) == 0 &&
            std::memcmp(referenceFlags, combinedFlags, sizeof(referenceFlags)) == 0;
    }
};

namespace
{
    constexpr uint32_t kVuUpperNop = 0x000002FFu;

    struct Vu1Fixture
    {
        PS2Memory mem;
        GS gs;
        uint8_t *code = nullptr;
        uint8_t *data = nullptr;

        bool initialize()
        {
            if (!mem.initialize())
                return false;
            gs.init(mem.getGSVRAM(), static_cast<uint32_t>(PS2_GS_VRAM_SIZE), &mem.gs());
            code = mem.getVU1Code();
            data = mem.getVU1Data();
            std::memset(code, 0, PS2_VU1_CODE_SIZE);
            std::memset(data, 0, PS2_VU1_DATA_SIZE);
            return code != nullptr && data != nullptr;
        }
    };

    uint32_t makeVifCmd(uint8_t opcode, uint8_t num, uint16_t imm)
    {
        return (static_cast<uint32_t>(opcode) << 24) |
               (static_cast<uint32_t>(num) << 16) |
               static_cast<uint32_t>(imm);
    }

    uint64_t makeGifTag(uint16_t nloop, uint8_t flg, uint8_t nreg, bool eop = true)
    {
        uint64_t tag = static_cast<uint64_t>(nloop & 0x7FFFu);
        if (eop)
            tag |= (1ull << 15);
        tag |= (static_cast<uint64_t>(flg & 0x3u) << 58);
        tag |= (static_cast<uint64_t>(nreg & 0xFu) << 60);
        return tag;
    }

    uint32_t makeVuLowerSpecial(uint8_t specialOp, uint8_t is, uint8_t it = 0u, uint8_t id = 0u, uint8_t dest = 0u)
    {
        return (0x40u << 25) |
               (static_cast<uint32_t>(dest & 0xFu) << 21) |
               (static_cast<uint32_t>(it & 0x1Fu) << 16) |
               (static_cast<uint32_t>(is & 0x1Fu) << 11) |
               (static_cast<uint32_t>(id & 0x1Fu) << 6) |
               (static_cast<uint32_t>(specialOp & 0x7Cu) << 4) |
               static_cast<uint32_t>(specialOp & 0x3u) |
               0x3Cu;
    }

    uint32_t makeVuLowerDirect(uint8_t funct, uint8_t is, uint8_t it = 0u, uint8_t id = 0u, uint8_t dest = 0u)
    {
        return (0x40u << 25) |
               (static_cast<uint32_t>(dest & 0xFu) << 21) |
               (static_cast<uint32_t>(it & 0x1Fu) << 16) |
               (static_cast<uint32_t>(is & 0x1Fu) << 11) |
               (static_cast<uint32_t>(id & 0x1Fu) << 6) |
               static_cast<uint32_t>(funct & 0x3Fu);
    }

    uint32_t makeVuUpper(uint8_t op, uint8_t dest, uint8_t ft, uint8_t fs, uint8_t fd)
    {
        return (static_cast<uint32_t>(dest & 0xFu) << 21) |
               (static_cast<uint32_t>(ft & 0x1Fu) << 16) |
               (static_cast<uint32_t>(fs & 0x1Fu) << 11) |
               (static_cast<uint32_t>(fd & 0x1Fu) << 6) |
               static_cast<uint32_t>(op & 0x3Fu);
    }

    uint32_t makeVuUpperSpecial(uint8_t specialOp, uint8_t dest, uint8_t ft, uint8_t fs)
    {
        return (static_cast<uint32_t>(dest & 0xFu) << 21) |
               (static_cast<uint32_t>(ft & 0x1Fu) << 16) |
               (static_cast<uint32_t>(fs & 0x1Fu) << 11) |
               (static_cast<uint32_t>(specialOp & 0x7Cu) << 4) |
               static_cast<uint32_t>(specialOp & 0x3u) |
               0x3Cu;
    }

    uint32_t makeVuFlagImmediate(uint8_t opcode, uint8_t targetVi, uint16_t immediate)
    {
        return (static_cast<uint32_t>(opcode & 0x7Fu) << 25) |
               (static_cast<uint32_t>((immediate >> 11) & 0x1u) << 21) |
               (static_cast<uint32_t>(targetVi & 0xFu) << 16) |
               static_cast<uint32_t>(immediate & 0x7FFu);
    }

    uint32_t makeVuFlagRegister(uint8_t opcode, uint8_t targetVi, uint8_t sourceVi)
    {
        return (static_cast<uint32_t>(opcode & 0x7Fu) << 25) |
               (static_cast<uint32_t>(targetVi & 0xFu) << 16) |
               (static_cast<uint32_t>(sourceVi & 0xFu) << 11);
    }

    uint32_t makeVuLq(uint8_t dest, uint8_t targetVf, uint8_t baseVi, int16_t imm)
    {
        return (static_cast<uint32_t>(dest & 0xFu) << 21) |
               (static_cast<uint32_t>(targetVf & 0x1Fu) << 16) |
               (static_cast<uint32_t>(baseVi & 0xFu) << 11) |
               (static_cast<uint32_t>(imm) & 0x7FFu);
    }

    uint32_t makeVuSq(uint8_t dest, uint8_t sourceVf, uint8_t baseVi, int16_t imm)
    {
        return (0x01u << 25) |
               (static_cast<uint32_t>(dest & 0xFu) << 21) |
               (static_cast<uint32_t>(baseVi & 0xFu) << 16) |
               (static_cast<uint32_t>(sourceVf & 0x1Fu) << 11) |
               (static_cast<uint32_t>(imm) & 0x7FFu);
    }

    uint32_t makeVuIaddiu(uint8_t it, uint8_t is, int16_t imm)
    {
        return (0x08u << 25) |
               (static_cast<uint32_t>(it & 0xFu) << 16) |
               (static_cast<uint32_t>(is & 0xFu) << 11) |
               (static_cast<uint32_t>(imm) & 0x7FFu);
    }

    uint32_t makeVuBranch(int16_t imm)
    {
        return (0x20u << 25) | (static_cast<uint32_t>(imm) & 0x7FFu);
    }

    uint32_t makeVuJr(uint8_t is)
    {
        return (0x24u << 25) |
               (static_cast<uint32_t>(is & 0xFu) << 11);
    }

    uint32_t makeVuIbne(uint8_t is, uint8_t it, int16_t imm)
    {
        return (0x29u << 25) |
               (static_cast<uint32_t>(it & 0xFu) << 16) |
               (static_cast<uint32_t>(is & 0xFu) << 11) |
               (static_cast<uint32_t>(imm) & 0x7FFu);
    }

    uint32_t makeVuIlw(uint8_t dest, uint8_t targetVi, uint8_t baseVi, int16_t imm)
    {
        return (0x04u << 25) |
               (static_cast<uint32_t>(dest & 0xFu) << 21) |
               (static_cast<uint32_t>(targetVi & 0xFu) << 16) |
               (static_cast<uint32_t>(baseVi & 0xFu) << 11) |
               (static_cast<uint32_t>(imm) & 0x7FFu);
    }

    uint32_t makeVuDiv(uint8_t fs, uint8_t ft, uint8_t fsf, uint8_t ftf)
    {
        return makeVuLowerSpecial(0x38u, fs, ft, 0u, static_cast<uint8_t>(((ftf & 0x3u) << 2) | (fsf & 0x3u)));
    }

    uint32_t makeVuSqrt(uint8_t ft, uint8_t ftf)
    {
        return makeVuLowerSpecial(0x39u, 0u, ft, 0u, static_cast<uint8_t>((ftf & 0x3u) << 2));
    }

    void writeVuInstructionPair(uint8_t *code, uint32_t pc, uint32_t lower, uint32_t upper)
    {
        std::memcpy(code + pc, &lower, sizeof(lower));
        std::memcpy(code + pc + sizeof(lower), &upper, sizeof(upper));
    }

    uint64_t packVuInstructionPair(uint32_t lower, uint32_t upper)
    {
        return static_cast<uint64_t>(lower) | (static_cast<uint64_t>(upper) << 32);
    }

    void writeTrackedVuInstructionPair(Vu1Fixture &fx, uint32_t pc, uint32_t lower, uint32_t upper)
    {
        fx.mem.write64(PS2_VU1_CODE_BASE + pc, packVuInstructionPair(lower, upper));
    }

    void appendU32(std::vector<uint8_t> &bytes, uint32_t value)
    {
        const uint8_t *src = reinterpret_cast<const uint8_t *>(&value);
        bytes.insert(bytes.end(), src, src + sizeof(value));
    }

    void uploadVu1Mpg(PS2Memory &mem, uint16_t instructionAddress, uint32_t lower, uint32_t upper)
    {
        std::vector<uint8_t> packet;
        appendU32(packet, makeVifCmd(0x4Au, 1u, instructionAddress));
        appendU32(packet, lower);
        appendU32(packet, upper);
        mem.processVIF1Data(packet.data(), static_cast<uint32_t>(packet.size()));
    }

    void writeVuQword(uint8_t *data, uint32_t qwordIndex, const float values[4])
    {
        std::memcpy(data + qwordIndex * 16u, values, sizeof(float) * 4u);
    }

    void readVuQword(const uint8_t *data, uint32_t qwordIndex, float values[4])
    {
        std::memcpy(values, data + qwordIndex * 16u, sizeof(float) * 4u);
    }
}

void register_ps2_vu1_tests()
{
    MiniTest::Case("PS2VU1", [](TestCase &tc)
    {
        tc.Run("scheduler reset cancels pending writes and permits pipeline reuse", [](TestCase &t)
        {
            for (auto unit : {VU1Interpreter::Unit::VU0, VU1Interpreter::Unit::VU1})
            {
                VU1Interpreter vu(unit);
                t.IsTrue(VU1ArithmeticTestAccess::schedulerResetProbe(vu), "cancel, reuse, and drained reset preserve architectural state and memory");
            }
            if (const char *bench = std::getenv("PS2_VU_RESET_BENCH"); bench && std::strcmp(bench, "1") == 0)
            {
                VU1Interpreter vu;
                for (unsigned pass = 0; pass < 2; ++pass)
                    for (bool pending : {false, true})
                    {
                        const auto start = std::chrono::steady_clock::now();
                        const auto sum = VU1ArithmeticTestAccess::benchmarkSchedulerReset(vu, pending);
                        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
                        std::cout << "reset pending=" << pending << " us=" << us << " checksum=" << sum << '\n';
                    }
            }
        });
        tc.Run("native readiness cache preserves pending register hazards across resume", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "fixture should initialize");
            for (auto unit : {VU1Interpreter::Unit::VU0, VU1Interpreter::Unit::VU1})
                for (unsigned kind = 0; kind < 3; ++kind)
                {
                    const auto upper = kind == 0 ? makeVuUpper(0x28u, 0xFu, 2u, 1u, 31u) :
                        kind == 2 ? makeVuUpperSpecial(0x28u, 0xFu, 2u, 1u) : kVuUpperNop;
                    const auto lower = kind == 1 ? makeVuIlw(0x8u, 15u, 0u, 0) : 0u;
                    writeVuInstructionPair(fx.code, 0, lower, upper);
                    writeVuInstructionPair(fx.code, 8, lower, upper);
                    VU1Interpreter vu(unit);
                    t.IsTrue(VU1ArithmeticTestAccess::nativeReady(vu), "reset scoreboards are ready");
                    vu.execute(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE, fx.gs, nullptr, 0, 0, 0, 1);
                    for (unsigned pass = 0; pass < 2; ++pass)
                    {
                        if (kind != 2)
                            t.IsFalse(VU1ArithmeticTestAccess::nativeReady(vu), "new vector/load hazard invalidates cached readiness");
                        for (unsigned cycle = 0; cycle < 8; ++cycle)
                        {
                            t.Equals(VU1ArithmeticTestAccess::nativeReady(vu), VU1ArithmeticTestAccess::referenceReady(vu),
                                "cache agrees with every scoreboard during retirement");
                            VU1ArithmeticTestAccess::advanceReady(vu);
                        }
                        t.IsTrue(VU1ArithmeticTestAccess::nativeReady(vu), "retired writes cache ready state");
                        if (!pass) vu.resume(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE, fx.gs, nullptr, 0, 0, 1);
                    }
                    vu.reset();
                    t.IsTrue(VU1ArithmeticTestAccess::nativeReady(vu), "reset cannot retain an earlier not-ready cache");
                    if (kind == 0 && unit == VU1Interpreter::Unit::VU1)
                        if (const char *bench = std::getenv("PS2_VU_READINESS_BENCH"); bench && std::strcmp(bench, "1") == 0)
                            for (bool reference : {true, false, true, false})
                            {
                                const auto start = std::chrono::steady_clock::now();
                                const auto count = VU1ArithmeticTestAccess::benchmarkReady(vu, reference);
                                const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
                                t.Equals(count, uint64_t(1000000), "all idle readiness queries succeed");
                                std::cout << "native readiness reference=" << reference << " us/million=" << us << '\n';
                            }
                }
        });

        tc.Run("exact FMAC classification preserves numeric boundary behavior", [](TestCase &t)
        {
            VU1Interpreter vu;
            const auto reference=[](float &value,long double exact) {
                const bool negative=std::signbit(exact);
                const long double magnitude=std::fabs(exact);
                uint8_t flags=negative?2u:0u;
                uint32_t bits=negative?0x80000000u:0u;
                if (magnitude==0) flags|=1u;
                else if (magnitude>std::numeric_limits<float>::max()) {flags|=8u;bits|=0x7f7fffffu;}
                else if (magnitude<std::numeric_limits<float>::min()) flags|=5u;
                else return flags;
                std::memcpy(&value,&bits,4);return flags;
            };
            const long double low=std::numeric_limits<float>::min(),high=std::numeric_limits<float>::max();
            const long double infinity=std::numeric_limits<long double>::infinity();
            const long double edges[]={0.0L,-0.0L,low/2,-low/2,low,-low,
                std::nextafter(low,0.0L),std::nextafter(low,infinity),high,-high,
                std::nextafter(high,0.0L),std::nextafter(high,infinity),infinity,-infinity,
                std::numeric_limits<long double>::quiet_NaN(),-std::numeric_limits<long double>::quiet_NaN()};
            uint32_t seed=0x731618;
            const auto next=[&] {seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;return seed;};
            const int saved=std::fegetround();bool equal=true;
            for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
            {
                std::fesetround(mode);
                for (unsigned i=0;i<16384 && equal;++i)
                {
                    const uint64_t raw=(uint64_t(next())<<32)|next();
                    const long double exact=i<std::size(edges)?edges[i]:static_cast<long double>(std::bit_cast<double>(raw));
                    float expected=std::bit_cast<float>(next()),actual=expected;
                    const auto flags=reference(expected,exact);
                    equal=flags==VU1ArithmeticTestAccess::normalizeExact(vu,actual,exact) &&
                        std::bit_cast<uint32_t>(expected)==std::bit_cast<uint32_t>(actual);
                }
            }
            std::fesetround(saved);
            t.IsTrue(equal,"exact flags and preserved/clamped value bits across rounding modes and exceptional values");
        });

        tc.Run("24C0 native quad preserves packet bounds and saturated conversion", [](TestCase &t)
        {
            std::array<uint8_t,16384> data{};
            VU1State entry{}; entry.pc=0x24c0; entry.top=128; entry.cycles=1000;
            entry.vf[0][3]=entry.vf[1][0]=entry.vf[2][1]=entry.vf[3][2]=entry.vf[4][3]=1;
            entry.vf[20][3]=std::bit_cast<float>(0xff800000u);
            const auto set=[&](unsigned row,std::array<uint32_t,4> words) {std::memcpy(data.data()+row*16,words.data(),16);};
            const auto floats=[&](unsigned row,std::array<float,4> values) {std::memcpy(data.data()+row*16,values.data(),16);};
            floats(119,{0,0,0,512}); floats(120,{1,1,1,512}); floats(121,{0,0,0,0});
            set(128,{0,0,0,0}); set(129,{1,0x30000000,0x512,0});
            for (unsigned row : {130u,133u}) floats(row,{0,0,2,1});
            for (unsigned row : {131u,134u}) floats(row,{1,0,0,1});
            for (unsigned row : {132u,135u}) floats(row,{128,64,32,128});
            rumble_vu::ClipPacket out;
            const auto word=[&](unsigned row,unsigned lane) {uint32_t value;std::memcpy(&value,out.data.data()+row*16+lane*4,4);return value;};
            const int previous=std::fegetround();
            for (int mode : {FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD}) {
                std::fesetround(mode);
                t.IsTrue(rumble_vu::buildQuadPacket(data.data(),entry,out),"bounded synthetic quad accepted");
                t.Equals(out.packetStart,352u,"output bank"); t.Equals(out.packetQwords,13u,"one header plus four triples");
                t.Equals(out.kickCycles,86u,"quad kick timing");t.Equals(out.totalCycles,111u,"transfer completion timing");
                t.Equals(out.state.pc,0x24c0u,"resume boundary");
                t.Equals(word(352,0),0x8004u,"four-vertex EOP header");
                t.Equals(word(354,0),128u,"converted color");
                t.Equals(word(355,0),16u,"corner fixed X"); t.Equals(word(355,1),16u,"corner fixed Y");
                t.Equals(word(355,2),32u,"corner fixed Z");t.Equals(word(355,3),0x8000u,"first corner suppresses strip");
                t.Equals(word(364,3),0u,"last corner completes visible strip");
                t.Equals(std::bit_cast<uint32_t>(out.state.vf[20][3]),0x80000000u,"negative exceptional FTOI saturates");
                t.Equals(std::fegetround(),mode,"caller rounding restored");
            }
            std::fesetround(previous);
            entry.vf[4][3]=0;
            t.IsFalse(rumble_vu::buildQuadPacket(data.data(),entry,out),"zero projection denominator falls back");
            entry.vf[4][3]=1;entry.top=1000;
            t.IsFalse(rumble_vu::buildQuadPacket(data.data(),entry,out),"output wrap falls back");
            entry.top=128;set(129,{0,0x30000000,0x512,0});
            t.IsFalse(rumble_vu::buildQuadPacket(data.data(),entry,out),"empty loop falls back");
            set(129,{1,0x30000000,0x512,0});entry.branchPending=true;
            t.IsFalse(rumble_vu::buildQuadPacket(data.data(),entry,out),"pending branch stays interpreted");
        });

        if (const char *enabled=std::getenv("PS2_VU_REFERENCE_PIPE"); enabled && std::strcmp(enabled,"1")==0)
        tc.Run("streamed interpreter boundaries match captured reference", [](TestCase &t)
        {
#ifdef _WIN32
            _setmode(_fileno(stdin),_O_BINARY);
#endif
            uint32_t count=0;std::cin.read(reinterpret_cast<char *>(&count),4);
            t.IsTrue(bool(std::cin)&&count>0&&count<=256,"bounded reference count");
            if (!std::cin||!count||count>256) return;
            Vu1Fixture fx;t.IsTrue(fx.initialize(),"reference fixture");
            std::cin.read(reinterpret_cast<char *>(fx.code),16384);
            VU1Interpreter vu;double milliseconds=0,candidateMilliseconds=0;
            const char *candidateFlag=std::getenv("PS2_VU_REFLECT_CANDIDATE");
            const char *litFlag=std::getenv("PS2_VU_LIT_CANDIDATE");
            const bool compareLit=litFlag && std::strcmp(litFlag,"1")==0;
            const char *reflectLitFlag=std::getenv("PS2_VU_REFLECT_LIT_CANDIDATE");
            const bool compareReflectLit=reflectLitFlag && std::strcmp(reflectLitFlag,"1")==0;
            const char *dualBasisFlag=std::getenv("PS2_VU_DUAL_BASIS_CANDIDATE");
            const bool compareDualBasis=dualBasisFlag && std::strcmp(dualBasisFlag,"1")==0;
            const char *quadFlag=std::getenv("PS2_VU_QUAD_CANDIDATE");
            const bool compareQuad=quadFlag && std::strcmp(quadFlag,"1")==0;
            const char *polygonFlag=std::getenv("PS2_VU_POLYGON_CANDIDATE");
            const bool comparePolygon=polygonFlag && std::strcmp(polygonFlag,"1")==0;
            const char *polygonBoundaryFlag=std::getenv("PS2_VU_POLYGON_BOUNDARY_CANDIDATE");
            const bool comparePolygonBoundary=polygonBoundaryFlag && std::strcmp(polygonBoundaryFlag,"1")==0;
            const char *clipSplitFlag=std::getenv("PS2_VU_CLIP_SPLIT_CANDIDATE");
            const bool compareClipSplit=clipSplitFlag && std::strcmp(clipSplitFlag,"1")==0;
            const bool compareCandidate=comparePolygonBoundary || compareQuad || compareDualBasis || compareReflectLit || compareLit || (candidateFlag && std::strcmp(candidateFlag,"1")==0);
            for (uint32_t i=0;i<count;++i)
            {
                VU1State entry{},expected{};std::array<uint8_t,16384> data{};
                std::cin.read(reinterpret_cast<char *>(&entry),sizeof(entry));
                std::cin.read(reinterpret_cast<char *>(fx.data),16384);
                std::cin.read(reinterpret_cast<char *>(&expected),sizeof(expected));
                std::cin.read(reinterpret_cast<char *>(data.data()),data.size());
                t.IsTrue(bool(std::cin),"complete captured reference");if (!std::cin) return;
                rumble_vu::ClipTransfers transferReference;
                uint32_t referencePackets=0;
                if (compareClipSplit)
                {
                    auto &transfers=transferReference;
                    rumble_vu::ClipTransfers actualTransfers;
                    std::cin.read(reinterpret_cast<char *>(&transfers.count),4);
                    if (!std::cin || !transfers.count || transfers.count>transfers.kicks.size())
                    {t.Fail("bounded clipping transfer count");return;}
                    for (unsigned kick=0;kick<transfers.count;++kick)
                    {
                        auto &item=transfers.kicks[kick];
                        std::cin.read(reinterpret_cast<char *>(&item.cycle),12);
                        if (!std::cin || !item.qwords || item.start>=1024 || item.qwords>1024-item.start ||
                            item.qwords>(transfers.bytes.size()-transfers.size)/16)
                        {t.Fail("bounded clipping transfer payload");return;}
                        item.offset=transfers.size;
                        std::cin.read(reinterpret_cast<char *>(transfers.bytes.data()+item.offset),item.qwords*16);
                        transfers.size+=item.qwords*16;
                    }
                    if (!std::cin) {t.Fail("complete clipping transfer payload");return;}
                    for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
                    {
                        const int previous=std::fegetround();std::fesetround(mode);
                        rumble_vu::ClipPacket candidate;
                        const auto start=std::chrono::steady_clock::now();
                        const bool accepted=rumble_vu::buildClipPacket(fx.data,entry,candidate,false,&actualTransfers);
                        candidateMilliseconds+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
                        t.Equals(std::fegetround(),mode,"full clip restores host rounding");std::fesetround(previous);
                        t.IsTrue(accepted,"full clipping candidate accepts reference");
                        if (!accepted) {std::cout<<"clip rejection boundary="<<i<<'\n';continue;}
                        const auto stateEqual=std::memcmp(&candidate.state,&expected,sizeof(expected))==0;
                        const auto dataEqual=candidate.data==data;
                        const auto packetsEqual=actualTransfers.count==transfers.count && actualTransfers.size==transfers.size &&
                            std::memcmp(actualTransfers.kicks.data(),transfers.kicks.data(),transfers.count*sizeof(transfers.kicks[0]))==0 &&
                            std::memcmp(actualTransfers.bytes.data(),transfers.bytes.data(),transfers.size)==0;
                        t.IsTrue(stateEqual,"full clip complete state and cycles");
                        t.IsTrue(dataEqual,"full clip complete scratch memory");
                        t.IsTrue(packetsEqual,"full clip every owned packet and issue cycle");
                        if (!stateEqual || !dataEqual || !packetsEqual)
                            std::cout<<"clip mismatch boundary="<<i<<" state="<<stateEqual<<" data="<<dataEqual<<" packets="<<packetsEqual<<'\n';
                        VU1Interpreter applied;std::array<uint8_t,16384> appliedData{};
                        std::memcpy(appliedData.data(),fx.data,appliedData.size());
                        uint32_t appliedPackets=0;
                        fx.mem.setGifPacketCallback([&](const uint8_t *bytes,uint32_t size) {
                            if (appliedPackets>=transfers.count) {t.Fail("unexpected applied clipping packet");return;}
                            const auto &kick=transfers.kicks[appliedPackets++];
                            t.IsTrue(size==kick.qwords*16 && std::memcmp(bytes,transfers.bytes.data()+kick.offset,size)==0,
                                     "native application submits every exact packet");
                            t.Equals(applied.state().cycles,entry.cycles+kick.cycle+2*kick.qwords-1,
                                     "native application submits at exact completion cycle");
                        });
                        VU1ArithmeticTestAccess::applyClip(applied,entry,candidate,actualTransfers,fx.code,appliedData.data(),fx.gs,fx.mem);
                        fx.mem.setGifPacketCallback({});
                        t.Equals(appliedPackets,transfers.count,"native application submits every packet once");
                        t.IsTrue(appliedData==data && std::memcmp(&applied.state(),&expected,sizeof(expected))==0,
                                 "native application preserves final state and scratch data");
                    }
                    fx.mem.setGifPacketCallback([&](const uint8_t *bytes,uint32_t size) {
                        if (referencePackets>=transferReference.count) {t.Fail("unexpected reference clipping packet");return;}
                        const auto &kick=transferReference.kicks[referencePackets++];
                        t.IsTrue(size==kick.qwords*16 && std::memcmp(bytes,transferReference.bytes.data()+kick.offset,size)==0,
                                 "reference submits every exact intermediate packet");
                        t.Equals(vu.state().cycles,entry.cycles+kick.cycle+2*kick.qwords-1,
                                 "reference submits at predicted completion cycle");
                    });
                }
                if (comparePolygon)
                {
                    const uint32_t count=uint32_t(entry.vi[11]), source=uint32_t(entry.vi[13]), destination=uint32_t(entry.vi[12]);
                    const bool domain=entry.pc==0x1c68 && count>0 && count<=8 && source<=1024-count*3 &&
                        destination<=1000 && (destination+24<=source || source+count*3<=destination) &&
                        expected.vi[11]>=0 && expected.vi[11]<=8;
                    t.IsTrue(domain,"polygon reference uses disjoint bounded scratch buffers");
                    if (domain)
                    {
                        rumble_vu::Polygon input, output;input.count=count;
                        std::memcpy(input.vertices.data(),fx.data+source*16,count*sizeof(rumble_vu::PolygonVertex));
                        std::array<rumble_vu::PolygonVector,4> matrix;
                        rumble_vu::PolygonVector normal,point;
                        std::memcpy(matrix.data(),entry.vf[9],sizeof(matrix));
                        std::memcpy(normal.data(),entry.vf[20],sizeof(normal));
                        std::memcpy(point.data(),entry.vf[21],sizeof(point));
                        for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
                        {
                            const int previous=std::fegetround();std::fesetround(mode);
                            const bool accepted=rumble_vu::buildClippedPolygon(input,matrix,uint32_t(entry.vi[9]),normal,point,output);
                            t.Equals(std::fegetround(),mode,"polygon restores host rounding");std::fesetround(previous);
                            t.IsTrue(accepted,"polygon candidate accepts reference input");
                            if (accepted)
                            {
                                t.Equals(output.count,uint32_t(expected.vi[11]),"polygon output count");
                                t.IsTrue(std::memcmp(output.vertices.data(),data.data()+destination*16,
                                    output.count*sizeof(rumble_vu::PolygonVertex))==0,"complete polygon attributes match interpreter");
                            }
                        }
                    }
                }
                if (compareCandidate) {
                    rumble_vu::ClipPacket candidate;
                    const auto candidateStart=std::chrono::steady_clock::now();
                    const bool accepted=comparePolygonBoundary ? rumble_vu::buildPolygonBoundary(fx.data,entry,candidate) :
                        compareQuad ? rumble_vu::buildQuadPacket(fx.data,entry,candidate) :
                        compareDualBasis ? rumble_vu::buildDualBasisPacket(fx.data,entry,candidate) :
                        compareReflectLit ? rumble_vu::buildReflectLitPacket(fx.data,entry,candidate) :
                        compareLit ? rumble_vu::buildLitPacket(fx.data,entry,candidate) :
                        rumble_vu::buildReflectPacket(fx.data,entry,candidate);
                    candidateMilliseconds+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-candidateStart).count();
                    t.IsTrue(accepted,"native candidate accepts reference input");
                    if (!accepted) std::cout<<"candidate rejected boundary "<<i<<'\n';
                    else {
                        const auto differences=[&](const void *left,const void *right,size_t bytes,const char *kind) {
                            uint32_t count=0;
                            for (size_t offset=0;offset<bytes;offset+=4) {
                                uint32_t a,b;std::memcpy(&a,static_cast<const uint8_t *>(left)+offset,4);
                                std::memcpy(&b,static_cast<const uint8_t *>(right)+offset,4);
                                if (a!=b && count++<8) std::cout<<"boundary "<<i<<' '<<kind<<" word="<<offset/4<<" candidate="<<std::hex<<a<<" expected="<<b<<std::dec<<'\n';
                            }
                            return count==0;
                        };
                        t.IsTrue(differences(&candidate.state,&expected,sizeof(expected),"state"),"complete candidate state");
                        t.IsTrue(differences(candidate.data.data(),data.data(),data.size(),"data"),"complete candidate memory");
                        if (comparePolygonBoundary)
                        {
                            for (int mode:{FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
                            {
                                const int previous=std::fegetround();std::fesetround(mode);
                                const bool acceptedAgain=rumble_vu::buildPolygonBoundary(fx.data,entry,candidate);
                                t.Equals(std::fegetround(),mode,"polygon boundary restores rounding");std::fesetround(previous);
                                t.IsTrue(acceptedAgain,"polygon boundary rounding variant accepted");
                                t.IsTrue(differences(&candidate.state,&expected,sizeof(expected),"state"),"polygon complete state across rounding modes");
                                t.IsTrue(differences(candidate.data.data(),data.data(),data.size(),"data"),"polygon memory across rounding modes");
                            }
                        }
                    }
                }
                const auto start=std::chrono::steady_clock::now();
                VU1ArithmeticTestAccess::replayIdle(vu,entry,fx.code,fx.data,fx.gs,fx.mem);
                if (compareClipSplit)
                {
                    fx.mem.setGifPacketCallback({});
                    t.Equals(referencePackets,transferReference.count,"reference submits every packet once");
                }
                milliseconds+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
                t.IsTrue(std::memcmp(&expected,&vu.state(),sizeof(expected))==0,"captured complete exit state");
                t.IsTrue(std::memcmp(data.data(),fx.data,data.size())==0,"captured complete exit data");
            }
            std::cout<<"Interpreter reference comparisons="<<count<<" interpreter_with_GIF_ms="<<milliseconds<<" candidate_ms="<<candidateMilliseconds<<'\n';
        });
        tc.Run("polygon candidate clips attributes and rejects invalid domains", [](TestCase &t)
        {
            using namespace rumble_vu;
            const auto raw=[](float x) {return std::bit_cast<uint32_t>(x);};
            std::array<PolygonVector,4> matrix{};
            for (unsigned i=0;i<4;++i) matrix[i][i]=raw(1);
            PolygonVector normal{raw(1),0,0,0},point{raw(1),0,0,0};
            Polygon input,output;input.count=3;
            for (unsigned i=0;i<3;++i)
            {
                input.vertices[i][0]={raw(float(i*8)),raw(float(i*4)),0,raw(128)};
                input.vertices[i][1]={raw(float(i)),0,raw(1),raw(1)};
                input.vertices[i][2]={raw(i==1 ? 2.0f : 0.0f),raw(float(i)),0,raw(1)};
            }
            const auto original=input;
            for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
            {
                const int previous=std::fegetround();std::fesetround(mode);
                t.IsTrue(buildClippedPolygon(input,matrix,0x41,normal,point,output),"crossing triangle accepted");
                t.Equals(std::fegetround(),mode,"caller rounding restored");std::fesetround(previous);
                t.Equals(output.count,4u,"one outside vertex produces a quad");
                t.IsTrue(output.vertices[0]==input.vertices[0] && output.vertices[3]==input.vertices[2],"inside vertices retained");
                t.Equals(output.vertices[1][2][0],raw(1),"entering intersection on plane");
                t.Equals(output.vertices[2][2][0],raw(1),"leaving intersection on plane");
                t.Equals(output.vertices[1][0][0],raw(4),"colour interpolated");
                t.Equals(output.vertices[2][1][0],raw(1.5f),"texture coordinate interpolated");
            }
            t.IsTrue(input.vertices==original.vertices,"input remains untouched");
            for (unsigned i=0;i<input.count;++i) input.vertices[i][2][0]=raw(2);
            t.IsTrue(buildClippedPolygon(input,matrix,0x41,normal,point,output),"outside polygon accepted");
            t.Equals(output.count,0u,"outside polygon empty");
            input=original;input.count=9;
            t.IsFalse(buildClippedPolygon(input,matrix,0x41,normal,point,output),"oversized polygon rejected before reads");
            input=original;
            t.IsFalse(buildClippedPolygon(input,matrix,0x40,normal,point,output),"unknown plane rejected");
            normal={};
            t.IsFalse(buildClippedPolygon(input,matrix,0x41,normal,point,output),"zero intersection divisor rejected");
            normal[0]=raw(1);input.vertices[0][2][0]=0x7fc00000;
            t.IsFalse(buildClippedPolygon(input,matrix,0x41,normal,point,output),"NaN position rejected");
        });
        tc.Run("B38 native candidate preserves pass selection and exact simple projection", [](TestCase &t)
        {
            std::array<uint8_t,16384> data{};VU1State entry{};
            entry.pc=0xb38;entry.top=128;entry.cycles=1000;
            entry.vf[0][3]=entry.vf[1][0]=entry.vf[2][1]=entry.vf[3][2]=entry.vf[4][3]=1;
            entry.vf[5][0]=entry.vf[6][1]=entry.vf[7][2]=entry.vf[8][3]=1;
            entry.vf[9][0]=entry.vf[10][1]=entry.vf[11][2]=1;
            entry.vf[15][0]=entry.vf[15][1]=0.5f;entry.vf[16][2]=2;entry.vf[16][3]=1;
            const auto put=[&](unsigned quad,unsigned lane,uint32_t value) {std::memcpy(data.data()+quad*16+lane*4,&value,4);};
            put(128,0,1);put(129,0,0x8002);put(129,1,0x30000000);put(129,2,0x512);
            put(130,3,0x3f800000);put(131,3,0x3f800000);
            put(132,2,0x3f800000);put(133,2,0x3f800000);
            const auto original=data;const int saved=std::fegetround();
            for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
                for (int pass:{0,1}) {
                    std::fesetround(mode);entry.vi[9]=pass;rumble_vu::ClipPacket output;
                    t.IsTrue(rumble_vu::buildReflectPacket(data.data(),entry,output),"bounded B38 projection accepted");
                    t.Equals(std::fegetround(),mode,"B38 restores caller rounding");
                    t.Equals(output.state.vi[9],pass,"B38 preserves the selected rendering pass");
                    t.Equals(output.kickCycles,109u,"simple B38 issue timing");t.Equals(output.totalCycles,122u,"simple B38 transfer drain");
                    t.Equals(output.state.cycles,uint64_t(1122),"B38 guest timing preserved");
                    const auto word=[&](unsigned quad,unsigned lane) {uint32_t value;std::memcpy(&value,output.data.data()+quad*16+lane*4,4);return value;};
                    t.Equals(word(353,0),0x3f000000u,"reflection U at texture center");
                    t.Equals(word(353,1),0x3f000000u,"reflection V at texture center");
                    t.Equals(word(353,2),0x3f800000u,"reciprocal homogeneous W");
                    t.Equals(word(355,0),0u,"screen X");t.Equals(word(355,1),0u,"screen Y");
                    t.Equals(word(355,3),0x8000u,"strip-start control");
                    t.IsTrue(data==original,"B38 candidate never mutates its input");
                }
            std::fesetround(saved);entry.vi[9]=2;rumble_vu::ClipPacket rejected;
            t.IsFalse(rumble_vu::buildReflectPacket(data.data(),entry,rejected),"unverified pass selection falls back");
        });
        tc.Run("B38 reflection arithmetic preserves correction branches and full packets", [](TestCase &t)
        {
            std::array<uint8_t,16384> data{}, benchmarkData{};
            VU1State entry{}, benchmarkEntry{};
            entry.pc=0xb38;entry.top=128;entry.cycles=1000;entry.vf[0][3]=1;
            const auto put=[&](unsigned q,unsigned c,uint32_t v) {std::memcpy(data.data()+q*16+c*4,&v,4);};
            uint32_t seed=0xb381618;
            const auto small=[&]() {seed=seed*1664525u+1013904223u;return float(int(seed%257)-128)/64.0f;};
            const int saved=std::fegetround();unsigned accepted=0,corrected=0,uncorrected=0;
            for(int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD}) {
                std::fesetround(mode);
                for(unsigned trial=0;trial<128;++trial) {
                    data={};entry.vi[9]=trial&1;entry.status=trial<<6;
                    for(unsigned r=1;r<=16;++r) for(unsigned c=0;c<4;++c) entry.vf[r][c]=small();
                    entry.vf[1][3]=entry.vf[2][3]=entry.vf[3][3]=0;entry.vf[4][3]=1;
                    entry.vf[16][2]=20;entry.vf[16][3]=1;
                    entry.vf[15][0]=entry.vf[15][1]=.5f;
                    constexpr uint32_t edge[]={0,0x80000000,0x2f800000,0xaf800000,0x4f800000,0xcf800000,
                        0x2f7fffff,0x4f800001,0x00800000,1,0x7f800000,0x7fc00001,
                        0x3f800001,0xbf800001,0x3f7fffff,0xbf7fffff};
                    if(trial<64) entry.vf[trial<32?1:9][trial%3]=std::bit_cast<float>(edge[trial%16]);
                    const unsigned count=trial%3==0?2:72,groups=trial%6==0?3:1;
                    put(128,0,groups);
                    for(unsigned group=0;group<groups;++group) {
                        const unsigned header=129+group*(1+2*count);
                        put(header,0,(group+1==groups?0x8000:0)|count);put(header,1,0x30000000);put(header,2,0x512);
                        for(unsigned i=0;i<2*count;++i) for(unsigned c=0;c<4;++c)
                            put(header+1+i,c,std::bit_cast<uint32_t>(small()));
                    }
                    if(trial==127) {benchmarkData=data;benchmarkEntry=entry;}
                    rumble_vu::ClipPacket original,fast;
                    const bool ok=rumble_vu::buildReflectPacket(data.data(),entry,original,true);
                    t.Equals(rumble_vu::buildReflectPacket(data.data(),entry,fast),ok,"same acceptance");
                    if(ok) {
                        ++accepted;
                        const unsigned base=8+39*groups+31*count*groups;
                        if(original.kickCycles>base) ++corrected; else ++uncorrected;
                        t.IsTrue(original.data==fast.data,"entire packet memory");
                        t.IsTrue(std::memcmp(&original.state,&fast.state,sizeof(VU1State))==0,"all registers flags ACC and cycles");
                        t.Equals(original.kickCycles,fast.kickCycles,"correction issue timing");
                        t.Equals(original.totalCycles,fast.totalCycles,"drain timing");
                        t.Equals(original.packetStart,fast.packetStart,"packet start");
                        t.Equals(original.packetQwords,fast.packetQwords,"packet extent");
                    }
                    t.Equals(std::fegetround(),mode,"rounding restored");
                }
            }
            std::fesetround(saved);
            t.IsTrue(accepted>200 && corrected>50 && uncorrected>5,"both reflection correction branches exercised");
            if(const char *bench=std::getenv("PS2_RUMBLE_REFLECT_BENCH");bench&&std::strcmp(bench,"1")==0)
                for(bool reference:{true,false,false,true}) {
                    rumble_vu::ClipPacket out;unsigned successes=0;
                    const auto start=std::chrono::steady_clock::now();
                    for(unsigned i=0;i<3000;++i) successes+=rumble_vu::buildReflectPacket(benchmarkData.data(),benchmarkEntry,out,reference);
                    const auto us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
                    t.Equals(successes,3000u,"crowded reflection accepted");
                    std::cout<<"B38 reference="<<reference<<" calls=3000 us="<<us<<'\n';
                }
        });
        tc.Run("DB0 native dual basis projection preserves clipping timing and packets", [](TestCase &t)
        {
            std::array<uint8_t,16384> data{}; VU1State entry{};
            entry.pc=0xdb0; entry.top=128; entry.cycles=1000;
            entry.vf[0][3]=entry.vf[1][0]=entry.vf[2][1]=entry.vf[3][2]=entry.vf[4][3]=1;
            entry.vf[5][0]=entry.vf[6][1]=entry.vf[7][2]=entry.vf[8][3]=entry.vf[23][3]=1;
            entry.vi[3]=7; entry.p=0.25f; entry.i=2; entry.r=0x3f812345;
            const auto put=[&](unsigned q,unsigned lane,uint32_t value) {std::memcpy(data.data()+q*16+lane*4,&value,4);};
            const auto row=[&](unsigned q,std::array<float,4> value) {std::memcpy(data.data()+q*16,value.data(),16);};
            row(128,{0,0,0,1}); row(129,{1,0,0,0}); row(130,{0,1,0,0}); row(131,{1,2,0,0});
            for (unsigned c=0;c<4;++c) {put(132,c,10+c);put(133,c,20+c);}
            put(134,0,0x8002);put(134,1,0x20000000);put(134,2,0x41);
            row(135,{.25f,.5f,0,0});row(136,{.5f,.25f,0,0});row(137,{.125f,.125f,0,0});
            const int saved=std::fegetround();
            for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
                for (unsigned control=0;control<4;++control)
                    for (bool clipped:{false,true}) {
                        std::fesetround(mode);entry.vf[8][0]=clipped ? 1000.0f : 0.0f;
                        for (unsigned q:{135u,136u,137u}) put(q,3,control);
                        const auto original=data;const auto originalEntry=entry;
                        rumble_vu::ClipPacket out;
                        t.IsTrue(rumble_vu::buildDualBasisPacket(data.data(),entry,out),"DB0 simple packet accepted");
                        const bool force=clipped || (control&2);
                        const uint32_t scale=(control&1) ? 1 : 2;
                        const auto word=[&](unsigned q,unsigned lane) {
                            uint32_t value;std::memcpy(&value,out.data.data()+q*16+lane*4,4);return value;
                        };
                        for (unsigned c=0;c<4;++c) {
                            t.Equals(word(353,c),((control&1) ? 10u : 20u)+c,"DB0 selected first payload");
                            t.Equals(word(355,c),word(353,c),"DB0 selected second payload");
                        }
                        t.Equals(word(354,0),4u*scale,"DB0 first screen X");
                        t.Equals(word(354,1),8u*scale,"DB0 first screen Y");
                        t.Equals(word(356,0),8u*scale,"DB0 second screen X");
                        t.Equals(word(356,1),4u*scale,"DB0 second screen Y");
                        t.Equals(word(354,3),force ? 0x8000u : 16u,"DB0 first strip control");
                        t.Equals(word(356,3),force ? 0x8000u : 16u,"DB0 second strip control");
                        t.Equals(out.kickCycles,force ? 81u : 77u,"DB0 branch dependent issue timing");
                        t.Equals(out.totalCycles,force ? 90u : 86u,"DB0 transfer drain timing");
                        t.Equals(out.kickPc,force ? 0xf08u : 0xf28u,"DB0 correct kick instruction");
                        t.Equals(out.state.cycles,uint64_t(force ? 1090 : 1086),"DB0 guest cycles");
                        t.Equals(out.packetStart,352u,"DB0 output address");t.Equals(out.packetQwords,5u,"DB0 packet extent");
                        t.Equals(out.state.pc,0xdb0u,"DB0 exit PC");t.Equals(out.state.branchTarget,0xdb0u,"DB0 E branch");
                        t.Equals(out.state.clip,clipped ? 65u : 0u,"DB0 reset then shifted clip history");
                        t.Equals(out.state.mac,2u,"DB0 final MAC");t.Equals(out.state.status,65u,"DB0 final status");
                        t.Equals(out.state.vi[6],138,"DB0 lookahead cursor");t.Equals(out.state.vi[3],7,"DB0 unrelated integer preserved");
                        t.Equals(out.state.p,entry.p,"DB0 P unchanged");t.Equals(out.state.i,entry.i,"DB0 I unchanged");
                        t.Equals(out.state.r,entry.r,"DB0 random register unchanged");
                        t.Equals(std::fegetround(),mode,"DB0 restores host rounding");
                        t.IsTrue(data==original && std::memcmp(&entry,&originalEntry,sizeof(entry))==0,"DB0 leaves input unchanged");
                    }
            std::fesetround(saved);rumble_vu::ClipPacket rejected;
            entry.vf[4][3]=0;
            t.IsFalse(rumble_vu::buildDualBasisPacket(data.data(),entry,rejected),"DB0 zero projection divisor falls back");
            entry.vf[4][3]=1;put(134,0,0x80ff);
            t.IsFalse(rumble_vu::buildDualBasisPacket(data.data(),entry,rejected),"DB0 overlapping layout falls back");
        });
        tc.Run("840 native reflection lighting preserves complete simple boundary", [](TestCase &t)
        {
            std::array<uint8_t,16384> data{}; VU1State entry{};
            entry.pc=0x840; entry.top=128; entry.cycles=1000;
            entry.vf[0][3]=entry.vf[1][0]=entry.vf[2][1]=entry.vf[3][2]=entry.vf[4][3]=1;
            entry.vf[5][0]=entry.vf[6][1]=entry.vf[7][2]=entry.vf[8][3]=1;
            entry.vf[9][0]=entry.vf[10][1]=entry.vf[11][2]=1;
            entry.vf[12][2]=2; entry.vf[12][3]=1; entry.vi[9]=7;
            for (unsigned c=0;c<4;++c) { entry.vf[16][c]=float((c+1)*10); entry.vf[21][c]=1; }
            const auto put=[&](unsigned quad,unsigned lane,uint32_t value) {
                std::memcpy(data.data()+quad*16+lane*4,&value,4);
            };
            put(128,0,1); put(129,0,0x8002); put(129,1,0x30000000); put(129,2,0x512);
            for (unsigned q:{130u,131u}) put(q,2,0x3f800000);
            for (unsigned q:{132u,133u}) put(q,3,0x3f800000);
            for (unsigned q:{134u,135u}) {
                put(q,0,0x3f000000); put(q,1,0x3e800000); put(q,2,0x3f800000);
            }
            const auto original=data; const int saved=std::fegetround();
            for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
                for (int clipMask:{0,1}) {
                    std::fesetround(mode); entry.vi[8]=clipMask;
                    const auto originalEntry=entry;
                    rumble_vu::ClipPacket output;
                    t.IsTrue(rumble_vu::buildReflectLitPacket(data.data(),entry,output),"bounded reflection lighting accepted");
                    t.Equals(std::fegetround(),mode,"840 restores caller rounding");
                    t.Equals(output.kickCycles,141u,"840 GIF issue time");
                    t.Equals(output.totalCycles,154u,"840 transfer drain time");
                    t.Equals(output.state.cycles,uint64_t(1154),"840 guest cycles preserved");
                    t.Equals(output.state.vi[8],clipMask,"840 tail branch retains clip selection");
                    t.Equals(output.state.vi[9],7,"840 unrelated pass register preserved");
                    t.Equals(output.packetStart,352u,"840 packet output address");
                    t.Equals(output.packetQwords,7u,"840 packet extent");
                    const auto word=[&](unsigned q,unsigned lane) {
                        uint32_t value; std::memcpy(&value,output.data.data()+q*16+lane*4,4); return value;
                    };
                    for (unsigned q:{353u,356u}) {
                        t.Equals(word(q,0),0x3f000000u,"840 perspective U");
                        t.Equals(word(q,1),0x3e800000u,"840 perspective V");
                        t.Equals(word(q,2),0x3f800000u,"840 perspective Q");
                        for (unsigned lane=0;lane<4;++lane)
                            t.Equals(word(q+1,lane),(lane+1)*10u,"840 exact lit color");
                        t.Equals(word(q+2,3),0xffff8000u,"840 signed strip control");
                    }
                    t.Equals(std::bit_cast<uint32_t>(output.state.acc[3]),0x3f800000u,"840 MADDA preserves accumulator W");
                    t.Equals(std::bit_cast<uint32_t>(output.state.vf[23][3]),0x3f800000u,"840 final normal W");
                    t.Equals(std::bit_cast<uint32_t>(output.state.p),1063220355u,"840 final EFU lookahead");
                    t.Equals(output.state.mac,32u,"840 final MAC");
                    t.Equals(output.state.status,194u,"840 sticky flags");
                    t.Equals(output.state.pc,0x840u,"840 exit PC");
                    t.Equals(output.state.branchTarget,0x830u,"840 final branch target");
                    t.IsTrue(data==original && std::memcmp(&entry,&originalEntry,sizeof(entry))==0,"840 input remains unchanged");
                }
            std::fesetround(saved);
            rumble_vu::ClipPacket rejected;
            entry.vf[12][2]=0;
            t.IsFalse(rumble_vu::buildReflectLitPacket(data.data(),entry,rejected),"zero initial length uses interpreter");
            entry.vf[12][2]=2; put(129,0,0x807f);
            t.IsFalse(rumble_vu::buildReflectLitPacket(data.data(),entry,rejected),"overlapping input/output uses interpreter");
        });
        tc.Run("400 native lighting preserves colors projection controls and caller rounding", [](TestCase &t)
        {
            std::array<uint8_t,16384> data{}; VU1State entry{};
            entry.pc=0x400; entry.top=128; entry.cycles=1000;
            entry.vf[0][3]=entry.vf[1][0]=entry.vf[2][1]=entry.vf[3][2]=entry.vf[4][3]=1;
            entry.vf[9][0]=entry.vf[10][1]=entry.vf[11][2]=1;
            for (unsigned c=0;c<4;++c) { entry.vf[16][c]=float((c+1)*10); entry.vf[21][c]=1; }
            const auto put=[&](unsigned quad,unsigned lane,uint32_t value) {std::memcpy(data.data()+quad*16+lane*4,&value,4);};
            put(128,0,1); put(129,0,0x8002); put(129,1,0x30000000); put(129,2,0x512);
            put(130,2,0x3f800000); put(131,2,0x3f800001); // Separate strip-control bits.
            put(132,2,0x3f800000); put(132,3,0x3f800000);
            put(133,0,0x3f800000); put(133,2,0x40000000); put(133,3,0x3f800000);
            for (unsigned q=134;q<=135;++q) {
                put(q,0,0x3e800000); put(q,1,0x3f000000); put(q,2,0x3f800000); put(q,3,0x3f800000);
            }
            const auto original=data; const int saved=std::fegetround();
            for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD}) {
                std::fesetround(mode); rumble_vu::ClipPacket output;
                t.IsTrue(rumble_vu::buildLitPacket(data.data(),entry,output),"bounded lighting packet accepted");
                t.Equals(std::fegetround(),mode,"lighting restores caller rounding");
                t.Equals(output.kickCycles,63u,"lighting issue timing");
                t.Equals(output.totalCycles,76u,"lighting transfer drain");
                t.Equals(output.state.cycles,uint64_t(1076),"lighting guest timing");
                const auto word=[&](unsigned quad,unsigned lane) {uint32_t value;std::memcpy(&value,output.data.data()+quad*16+lane*4,4);return value;};
                for (unsigned c=0;c<4;++c) t.Equals(word(354,c),(c+1)*10u,"constant vertex lighting");
                t.Equals(word(353,0),0x3e800000u,"perspective texture U");
                t.Equals(word(353,1),0x3f000000u,"perspective texture V");
                t.Equals(word(355,2),16u,"first projected Z");
                t.Equals(word(358,0),16u,"second projected X");
                t.Equals(word(358,2),32u,"second projected Z");
                t.Equals(word(355,3),0xffffffffu,"strip start sign extension");
                t.Equals(word(358,3),0u,"strip continuation");
                t.IsTrue(data==original,"lighting candidate never mutates its input");
            }
            std::fesetround(saved); entry.vf[4][3]=0; rumble_vu::ClipPacket rejected;
            t.IsFalse(rumble_vu::buildLitPacket(data.data(),entry,rejected),"zero projection divisor falls back");
        });
        for (uint32_t lightingPc : {0x400u, 0x840u})
        tc.Run(lightingPc == 0x400u ? "400 bounded lighting matches full arithmetic on crowded packets" :
            "840 bounded lighting matches full arithmetic on crowded packets", [lightingPc](TestCase &t)
        {
            std::array<uint8_t,16384> data{}; VU1State entry{};
            entry.pc=lightingPc; entry.top=128; entry.cycles=1000; entry.vf[0][3]=1;
            entry.vf[5][0]=entry.vf[6][1]=entry.vf[7][2]=entry.vf[8][3]=1;
            entry.vf[12][2]=20; entry.vf[12][3]=1;
            const auto build=[&](const uint8_t *input,const VU1State &state,rumble_vu::ClipPacket &out,bool reference=false) {
                return lightingPc==0x400 ? rumble_vu::buildLitPacket(input,state,out,reference) :
                    rumble_vu::buildReflectLitPacket(input,state,out,reference);
            };
            const auto put=[&](unsigned q,unsigned lane,uint32_t v) { std::memcpy(data.data()+q*16+lane*4,&v,4); };
            uint32_t seed=0x4001618;
            const auto random=[&]() { seed=seed*1664525u+1013904223u; return seed; };
            const auto small=[&]() { return float(int(random()%257)-128)/32.0f; };
            std::array<uint8_t,16384> benchmarkData{}; VU1State benchmarkEntry{};
            const int saved=std::fegetround(); unsigned accepted=0;
            for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD}) {
                std::fesetround(mode);
                for (unsigned trial=0;trial<160;++trial) {
                    data={}; entry.vi[8]=trial&1;
                    for(unsigned reg:{1u,2u,3u,4u,9u,10u,11u,13u,14u,15u,16u,21u})
                        for(unsigned c=0;c<4;++c) entry.vf[reg][c]=small();
                    entry.vf[1][3]=entry.vf[2][3]=entry.vf[3][3]=0; entry.vf[4][3]=1;
                    // Boundary operands, cancellation, signed zeros, and paths
                    // outside the fast domain still use the original arithmetic.
                    constexpr uint32_t edge[]={0,0x80000000,0x2f800000,0xaf800000,0x4f800000,0xcf800000,
                        0x2f7fffff,0x4f800001,0x00800000,1,0x7f800000,0x7fc00001,
                        0x3f800001,0xbf800001,0x3f7fffff,0xbf7fffff};
                    if(trial<64) entry.vf[9][0]=std::bit_cast<float>(edge[trial%16]);
                    // Exercise cached matrices, including normalized signed
                    // subnormals, exceptional inputs, and bounded endpoints.
                    if(trial>=96 && trial<144) {
                        const unsigned reg=trial<112?1:trial<128?13:16;
                        for(unsigned c=0;c<3;++c)
                            entry.vf[reg][c]=std::bit_cast<float>(edge[(trial+c)%16]);
                    }
                    // Reflection's clip-space transform has its own matrix.
                    // Vary all lanes rather than validating only identity rows.
                    if(lightingPc==0x840) {
                        for(unsigned reg=5;reg<=8;++reg)
                            for(unsigned c=0;c<4;++c)
                                entry.vf[reg][c]=trial>=144 ? float(int((trial+reg*7+c*3)%17)-8)/16.0f : float(c==reg-5);
                        if(trial>=64 && trial<80)
                            entry.vf[trial&1?5:8][trial%4]=std::bit_cast<float>(edge[trial%16]);
                    }
                    if(trial>=144) {
                        entry.vf[1][3]=0.03125f;
                        entry.vf[2][3]=-0.03125f;
                        entry.vf[3][3]=0.03125f;
                        entry.vf[4][3]=2.0f;
                    }
                    const unsigned count=trial%3==0?2:72;
                    // Distinct group lookaheads ensure only the last group's
                    // last FMAC supplies final MAC/current flags.
                    const unsigned groups=trial%6==0?3:1;
                    put(128,0,groups);
                    for(unsigned group=0;group<groups;++group) {
                        const unsigned header=129+group*(1+3*count);
                        put(header,0,(group+1==groups?0x8000:0)|count);
                        put(header,1,0x30000000);put(header,2,0x512);
                        for(unsigned i=0;i<count;++i) for(unsigned c=0;c<4;++c) {
                            put(header+1+i,c,std::bit_cast<uint32_t>(small()));
                            put(header+1+count+i,c,std::bit_cast<uint32_t>(small()));
                            put(header+1+2*count+i,c,std::bit_cast<uint32_t>(small()));
                        }
                    }
                    if(trial==95) { benchmarkData=data; benchmarkEntry=entry; }
                    rumble_vu::ClipPacket expected,actual;
                    const bool reference=build(data.data(),entry,expected,true);
                    const bool fast=build(data.data(),entry,actual);
                    t.Equals(fast,reference,"identical acceptance/fallback");
                    if(reference) {
                        ++accepted;
                        t.IsTrue(expected.data==actual.data,"all 16 KiB of packet memory match");
                        t.IsTrue(std::memcmp(&expected.state,&actual.state,sizeof(VU1State))==0,"all VU registers flags and timing match");
                        t.Equals(actual.kickCycles,expected.kickCycles,"kick timing");
                        t.Equals(actual.totalCycles,expected.totalCycles,"drain timing");
                        t.Equals(actual.packetStart,expected.packetStart,"packet start");
                        t.Equals(actual.packetQwords,expected.packetQwords,"packet extent");
                    }
                    t.Equals(std::fegetround(),mode,"caller rounding restored");
                }
            }
            std::fesetround(saved); t.IsTrue(accepted>200,"exercise hundreds of accepted packets");
            if(const char *bench=std::getenv("PS2_RUMBLE_LIT_BENCH");bench&&std::strcmp(bench,"1")==0) {
                for(unsigned size:{2u,8u,24u,72u}) {
                    std::array<uint8_t,16384> packet{};
                    std::memcpy(packet.data(),benchmarkData.data(),130*16);
                    const uint32_t tag=0x8000|size;
                    std::memcpy(packet.data()+129*16,&tag,4);
                    for(unsigned stream=0;stream<3;++stream)
                        std::memcpy(packet.data()+(130+size*stream)*16,benchmarkData.data()+(130+72*stream)*16,size*16);
                for(bool reference:{true,false,false,true}) {
                    rumble_vu::ClipPacket out; unsigned successes=0;
                    const auto start=std::chrono::steady_clock::now();
                    for(unsigned i=0;i<3000;++i) successes+=build(packet.data(),benchmarkEntry,out,reference);
                    const auto us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
                    t.Equals(successes,3000u,"benchmark crowded lighting accepted");
                    std::cout<<std::hex<<lightingPc<<std::dec<<" lighting vertices="<<size<<" reference="<<reference<<" calls=3000 us="<<us<<'\n';
                }
                }
            }
        });
        tc.Run("clip dataflow preserves input and complete bounded packet state", [](TestCase &t)
        {
            std::array<uint8_t,16384> data{};
            VU1State entry{};
            entry.pc=0x1618; entry.top=128; entry.cycles=1000;
            entry.vf[0][3]=entry.vf[1][0]=entry.vf[2][1]=entry.vf[3][2]=1;
            entry.vf[4][3]=entry.vf[8][3]=entry.vf[12][3]=1;
            const auto put=[&](unsigned quad,unsigned lane,uint32_t value) { std::memcpy(data.data()+quad*16+lane*4,&value,4); };
            put(128,0,1); put(129,0,0x8002); put(129,1,0x30000000); put(129,2,0x512);
            for (unsigned i=0;i<2;++i)
            {
                put(130+i,0,std::bit_cast<uint32_t>(1.0f));
                put(130+i,1,std::bit_cast<uint32_t>(2.0f));
                put(130+i,2,std::bit_cast<uint32_t>(3.0f));
            }
            const auto original=data;
            rumble_vu::ClipPacket output;
            const int saved=std::fegetround();
            for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
            {
                std::fesetround(mode);
                t.IsTrue(rumble_vu::buildClipPacket(data.data(),entry,output),"supported direct geometry packet");
                t.Equals(std::fegetround(),mode,"candidate restores caller rounding");
                const auto word=[&](unsigned quad,unsigned lane) { uint32_t value;std::memcpy(&value,output.data.data()+quad*16+lane*4,4);return value; };
                t.Equals(word(355,0),16u,"projected X"); t.Equals(word(355,1),32u,"projected Y");
                t.Equals(word(355,2),48u,"projected Z"); t.Equals(word(355,3),0x8000u,"disabled vertex control");
                t.Equals(output.packetStart,352u,"output bank"); t.Equals(output.packetQwords,7u,"packet extent");
                t.Equals(output.kickCycles,57u,"dependency issue timing"); t.Equals(output.totalCycles,70u,"transfer drain timing");
                t.Equals(output.state.cycles,uint64_t(1070),"guest cycle accounting");
                t.Equals(output.state.pc,0x1618u,"resume PC");
                t.IsTrue(data==original,"source memory is unchanged");
                auto matrixEntry=entry;
                matrixEntry.vf[9][0]=std::bit_cast<float>(0x7fc01234u);
                t.IsTrue(rumble_vu::buildClipPacket(data.data(),matrixEntry,output),"unused exceptional matrix is not prepared");
                for (unsigned first : {1u,5u})
                {
                    matrixEntry=entry;
                    matrixEntry.vf[first][0]=std::bit_cast<float>(0x7fc01234u);
                    t.IsFalse(rumble_vu::buildClipPacket(data.data(),matrixEntry,output),"used exceptional matrix stays interpreted");
                    t.Equals(std::fegetround(),mode,"matrix rejection restores caller rounding");
                }
                auto flagData=original;
                const float finalLookahead[] = {-2.0f, 0.0f, 3.0f, -0.0f};
                std::memcpy(flagData.data()+133*16,finalLookahead,sizeof(finalLookahead));
                t.IsTrue(rumble_vu::buildClipPacket(flagData.data(),entry,output),"final lookahead flag case accepted");
                t.Equals(output.state.mac,0x85u,"final move supplies MAC sign and zero lanes");
                t.Equals(output.state.status&0x3fu,3u,"final move supplies current status; intermediate sticky retained");
                for (float coefficient : {0x1p-32f, -0x1p-32f, 0x1p32f, -0x1p32f})
                {
                    auto boundedEntry=entry;
                    auto boundedData=original;
                    boundedEntry.vf[1][0]=coefficient;
                    boundedEntry.vf[4][0]=coefficient<0 ? 1.0f : -1.0f;
                    const float coordinate=1.0f/std::abs(coefficient);
                    for (unsigned vertex=0;vertex<2;++vertex)
                        std::memcpy(boundedData.data()+(130+vertex)*16,&coordinate,4);
                    t.IsTrue(rumble_vu::buildClipPacket(boundedData.data(),boundedEntry,output),"bounded transform endpoints with exact cancellation accepted");
                    uint32_t projectedX=1;
                    std::memcpy(&projectedX,output.data.data()+355*16,4);
                    t.Equals(projectedX,0u,"bounded product and translation cancel before projection");
                    t.Equals(std::fegetround(),mode,"bounded path restores caller rounding");
                    t.Equals(output.totalCycles,70u,"bounded path retains guest instruction timing");
                }
                // A normal input multiplied by 0.5 can underflow inside MADD.
                // The native domain deliberately rejects that intermediate;
                // already-subnormal operands instead normalize to signed zero.
                auto edgeEntry=entry;
                edgeEntry.vf[1][0]=0.5f;
                for (uint32_t sign : {0u,0x80000000u})
                {
                    auto edgeData=original;
                    uint32_t coordinate=sign|0x00800000u;
                    std::memcpy(edgeData.data()+130*16,&coordinate,4);
                    t.IsFalse(rumble_vu::buildClipPacket(edgeData.data(),edgeEntry,output),"intermediate MADD underflow stays interpreted");
                    t.Equals(std::fegetround(),mode,"rejection restores caller rounding");
                    coordinate=sign|1u;
                    std::memcpy(edgeData.data()+130*16,&coordinate,4);
                    t.IsTrue(rumble_vu::buildClipPacket(edgeData.data(),edgeEntry,output),"subnormal operand normalizes before arithmetic");
                    t.Equals(std::fegetround(),mode,"subnormal case restores caller rounding");
                }
            }
            std::fesetround(saved);
            entry.top=1024;
            t.IsFalse(rumble_vu::buildClipPacket(data.data(),entry,output),"invalid input bank rejected");
        });
        tc.Run("clip saturated sticky flags preserve reference arithmetic", [](TestCase &t)
        {
            std::array<uint8_t,16384> data{};
            VU1State entry{};
            entry.pc=0x1618; entry.top=128;
            entry.vf[0][3]=entry.vf[4][3]=entry.vf[8][3]=1;
            const auto put=[&](unsigned quad,unsigned lane,uint32_t value) { std::memcpy(data.data()+quad*16+lane*4,&value,4); };
            put(128,0,1); put(129,0,0x8002); put(129,1,0x30000000); put(129,2,0x512);
            uint32_t seed=0x315fae71,accepted=0;
            const auto value=[&]() {
                seed=seed*1664525u+1013904223u;
                if ((seed&15u)==0) return std::bit_cast<float>(seed&0x80000000u);
                return std::bit_cast<float>((seed&0x807fffffu)|((96u+((seed>>24)%64u))<<23));
            };
            const int saved=std::fegetround();
            for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
            {
                std::fesetround(mode);
                for (unsigned sample=0;sample<512;++sample)
                {
                    for (unsigned first:{1u,5u})
                        for (unsigned axis=0;axis<4;++axis)
                            for (unsigned lane=0;lane<3;++lane) entry.vf[first+axis][lane]=value();
                    for (unsigned vertex=0;vertex<4;++vertex)
                        for (unsigned lane=0;lane<3;++lane) put(130+vertex,lane,std::bit_cast<uint32_t>(value()));
                    // Include exact cancellation after sticky has accumulated,
                    // and an out-of-bounds matrix to exercise the old fallback.
                    if (sample%8==0) { entry.vf[1][0]=1;entry.vf[2][0]=entry.vf[3][0]=0;entry.vf[4][0]=-1;put(131,0,0x3f800000); }
                    if (sample%8==1) entry.vf[1][0]=0x1p-33f;
                    // Vary perspective Q across the bounded MUL endpoints and
                    // outside them. The clipping matrix stays unchanged, so
                    // this stresses projection/texture arithmetic independently.
                    constexpr float projectionW[]={0x1p-33f,0x1p-32f,0x1p-31f,0.75f,1.0f,0x1p31f,0x1p32f,0x1p33f};
                    entry.vf[4][3]=projectionW[sample%8];
                    // Texture MUL uses xyz only. Exercise signed zero, both
                    // proven-domain endpoints and values outside that domain
                    // while comparing every scratch byte and architectural flag.
                    constexpr float texture[]={0.0f,-0.0f,0x1p-33f,-0x1p-32f,
                                               0x1p-31f,-0x1p31f,0x1p32f,-0x1p33f};
                    for (unsigned lane=0;lane<3;++lane)
                        put(132,lane,std::bit_cast<uint32_t>(texture[(sample+lane)%8]));
                    rumble_vu::ClipPacket expected{},actual{};
                    const bool a=rumble_vu::buildClipPacket(data.data(),entry,expected,true);
                    const bool b=rumble_vu::buildClipPacket(data.data(),entry,actual);
                    t.Equals(a,b,"same acceptance as original flag calculation");
                    if (a && b)
                    {
                        ++accepted;
                        t.IsTrue(expected.data==actual.data,"all packet and scratch bytes preserved");
                        t.IsTrue(std::memcmp(&expected.state,&actual.state,sizeof(entry))==0,"complete architectural state preserved");
                        t.Equals(expected.kickCycles,actual.kickCycles,"same submission cycle");
                        t.Equals(expected.totalCycles,actual.totalCycles,"same final cycle");
                        t.Equals(expected.packetQwords,actual.packetQwords,"same packet extent");
                    }
                    t.Equals(std::fegetround(),mode,"caller rounding restored");
                }
            }
            std::fesetround(saved);
            t.IsTrue(accepted>=1500,"comparison covers accepted packets, not only rejection");
            if (const char *bench=std::getenv("PS2_RUMBLE_CLIP_FLAGS_BENCH");bench && std::strcmp(bench,"1")==0)
            {
                // A full-sized geometry group, with all matrices in the proven
                // domain, makes the transform cost visible above setup cost.
                data.fill(0); entry={};entry.pc=0x1618;entry.top=128;entry.vf[0][3]=1;
                for (unsigned first:{1u,5u})
                {
                    entry.vf[first][0]=0.5f;entry.vf[first+1][1]=0.75f;entry.vf[first+2][2]=0.25f;
                    entry.vf[first+3][0]=-0.25f;entry.vf[first+3][3]=1;
                }
                put(128,0,1);put(129,0,0x8040);put(129,1,0x30000000);put(129,2,0x512);
                for (unsigned vertex=0;vertex<64;++vertex)
                    for (unsigned lane=0;lane<3;++lane) put(130+vertex,lane,std::bit_cast<uint32_t>(float(lane+1)));
                uint64_t checksum=0;
                for (unsigned pass=0;pass<2;++pass)
                    for (bool reference:{true,false})
                    {
                        const auto start=std::chrono::steady_clock::now();
                        rumble_vu::ClipPacket packet;
                        for (unsigned i=0;i<20000;++i)
                        {
                            t.IsTrue(rumble_vu::buildClipPacket(data.data(),entry,packet,reference),"benchmark accepted");
                            checksum+=packet.state.status+packet.packetQwords;
                        }
                        const auto us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
                        std::cout<<"clip flags "<<(reference?"reference":"saturated")<<" us="<<us<<" checksum="<<checksum<<'\n';
                    }
            }
        });
        tc.Run("clip final move flags survive multiple groups and exceptional lookahead", [](TestCase &t)
        {
            std::array<uint8_t,16384> data{};
            VU1State entry{};
            entry.pc=0x1618; entry.top=128; entry.status=0xfc0;
            entry.vf[0][3]=entry.vf[4][3]=entry.vf[8][3]=1;
            const auto put=[&](unsigned quad,unsigned lane,uint32_t value) { std::memcpy(data.data()+quad*16+lane*4,&value,4); };
            put(128,0,2);
            for (unsigned header:{129u,136u})
            {
                put(header,0,header==136 ? 0x8002u : 2u);
                put(header,1,0x30000000);put(header,2,0x512);
                put(header+1,0,0x3f800000);put(header+2,1,0xbf800000);
            }
            constexpr uint32_t edges[]={0u,0x80000000u,1u,0x80000001u,0x00800000u,
                0x80800000u,0x3f800000u,0xbf800000u,0x7f7fffffu,0xff7fffffu,0x7f800000u,0x7fc01234u};
            const int saved=std::fegetround();
            unsigned accepted=0,rejected=0;
            for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
                for (uint32_t bits:edges)
                {
                    // Last lookahead is the final texture row of group two.
                    // Only its move determines final current and MAC flags.
                    put(140,0,bits);put(140,1,0xbf800000);put(140,2,0);put(140,3,0x80000000);
                    const auto original=data;
                    std::fesetround(mode);
                    rumble_vu::ClipPacket reference{},candidate{};
                    const bool a=rumble_vu::buildClipPacket(data.data(),entry,reference,true);
                    const bool b=rumble_vu::buildClipPacket(data.data(),entry,candidate);
                    t.Equals(a,b,"same acceptance for final lookahead edge");
                    if (a && b)
                    {
                        ++accepted;
                        t.IsTrue(reference.data==candidate.data,"both groups and scratch bytes preserved");
                        t.IsTrue(std::memcmp(&reference.state,&candidate.state,sizeof(entry))==0,"all final flags and registers preserved");
                        t.Equals(reference.totalCycles,candidate.totalCycles,"same final cycles");
                        t.Equals(reference.kickCycles,candidate.kickCycles,"same kick cycles");
                        t.Equals(reference.packetQwords,candidate.packetQwords,"same output extent");
                    }
                    else ++rejected;
                    t.IsTrue(data==original,"source data remains unchanged");
                    t.Equals(std::fegetround(),mode,"caller rounding restored on acceptance or rejection");
                }
            std::fesetround(saved);
            t.Equals(accepted,40u,"finite cases accepted in all rounding modes");
            t.Equals(rejected,8u,"exceptional live texture X stays guarded");
            for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
                for (uint32_t bits:{0x7f800000u,0x7fc01234u,0xff800000u,0xffffffffu})
                {
                    // Texture W is passed through as packed data; unlike X,
                    // it is not a live operand of the STQ multiply. Both the
                    // penultimate and final ADD-to-zero lookaheads read it.
                    put(139,3,bits);put(140,0,0x3f800000u);put(140,3,bits);
                    const auto original=data;
                    for (bool referenceFlags:{false,true})
                    {
                        std::fesetround(mode);
                        rumble_vu::ClipPacket candidate{};
                        t.IsTrue(rumble_vu::buildClipPacket(data.data(),entry,candidate,referenceFlags),
                            "packed lookahead W has a native implementation");
                        t.Equals(std::bit_cast<uint32_t>(candidate.state.vf[22][3]),bits,"lookahead load retains raw W");
                        t.Equals(std::bit_cast<uint32_t>(candidate.state.vf[23][3]),
                            (bits&0x80000000u)|0x7f7fffffu,"lookahead ADD follows runtime normalization");
                        t.Equals(candidate.state.mac&0x10u,(bits>>31)*0x10u,"final W sign flag");
                        t.Equals(candidate.state.mac&0x1101u,0u,"W zero/underflow/overflow flags clear");
                        t.Equals(std::fegetround(),mode,"lookahead normalization restores caller rounding");
                        t.IsTrue(data==original,"lookahead normalization leaves input unchanged");
                    }
                }
            std::fesetround(saved);
        });
        // Private code/input is streamed in memory; no game fixtures on disk.
        if (const char *enabled=std::getenv("PS2_VU_PACKET_PIPE_TEST"); enabled && std::strcmp(enabled,"1")==0)
        tc.Run("packet group chains match reference state and application", [](TestCase &t)
        {
#ifdef _WIN32
            _setmode(_fileno(stdin),_O_BINARY);
#endif
            uint32_t count=0;std::cin.read(reinterpret_cast<char *>(&count),4);
            if (!std::cin || !count || count>256) {t.Fail("bounded packet case count");return;}
            Vu1Fixture fx;t.IsTrue(fx.initialize(),"packet chain fixture");
            std::cin.read(reinterpret_cast<char *>(fx.code),16384);
            for (uint32_t i=0;i<count;++i)
            {
                VU1State entry{};std::array<uint8_t,16384> input{};
                std::cin.read(reinterpret_cast<char *>(&entry),sizeof(entry));
                std::cin.read(reinterpret_cast<char *>(input.data()),input.size());
                if (!std::cin) {t.Fail("complete packet chain input");return;}
                std::array<uint8_t,16384> referenceData=input;
                VU1Interpreter reference;
                std::vector<uint8_t> referencePacket;uint64_t referenceCycle=0;unsigned referenceCount=0;
                fx.mem.setGifPacketCallback([&](const uint8_t *bytes,uint32_t size) {
                    ++referenceCount;referencePacket.assign(bytes,bytes+size);referenceCycle=reference.state().cycles;
                });
                VU1ArithmeticTestAccess::replayIdle(reference,entry,fx.code,referenceData.data(),fx.gs,fx.mem);
                fx.mem.setGifPacketCallback({});
                t.Equals(referenceCount,1u,"reference submits one complete group chain");
                for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
                {
                    const int previous=std::fegetround();std::fesetround(mode);
                    rumble_vu::Packet packet;
                    const bool built=rumble_vu::buildPacket(input.data(),entry.top,entry,packet);
                    const bool accepted=built && rumble_vu::validateTransfer(packet,entry.top);
                    t.Equals(std::fegetround(),mode,"packet builder restores caller rounding");std::fesetround(previous);
                    t.IsTrue(accepted,"group chain accepted");if (!accepted) continue;
                    auto actualData=input;VU1Interpreter actual;unsigned emitted=0;
                    fx.mem.setGifPacketCallback([&](const uint8_t *bytes,uint32_t size) {
                        ++emitted;
                        t.IsTrue(size==referencePacket.size() && std::memcmp(bytes,referencePacket.data(),size)==0,"all group/prefix packet bytes");
                        t.Equals(actual.state().cycles,referenceCycle,"group chain completion cycle");
                    });
                    VU1ArithmeticTestAccess::applyPacket(actual,entry,packet,fx.code,actualData.data(),fx.gs,fx.mem);
                    fx.mem.setGifPacketCallback({});
                    t.Equals(emitted,referenceCount,"group chain emitted once");
                    const bool stateEqual=std::memcmp(&actual.state(),&reference.state(),sizeof(entry))==0;
                    const bool memoryEqual=actualData==referenceData;
                    t.IsTrue(stateEqual,"complete native group state and timing");t.IsTrue(memoryEqual,"complete native group memory");
                    if (!stateEqual || !memoryEqual) {
                        std::cout<<"group case="<<i<<" groups="<<packet.groups<<" state="<<stateEqual<<" memory="<<memoryEqual<<'\n';
                        const auto *a=reinterpret_cast<const uint32_t *>(&actual.state());const auto *b=reinterpret_cast<const uint32_t *>(&reference.state());
                        for(unsigned j=0;j<sizeof(entry)/4;++j) if(a[j]!=b[j]) std::cout<<" word="<<j<<" native="<<a[j]<<" reference="<<b[j]<<'\n';
                    }
                }
            }
            std::cout<<"Validated group-chain records="<<count<<'\n';
        });
        // Optional private research input comes through a pipe, never a game
        // fixture or dump in the repository. Normal tests contain no game code.
        if (const char *enabled=std::getenv("PS2_VU_CLIP_PIPE_TEST"); enabled && std::strcmp(enabled,"1")==0)
        tc.Run("clip dataflow streamed boundaries match interpreter", [](TestCase &t)
        {
#ifdef _WIN32
            _setmode(_fileno(stdin),_O_BINARY);
#endif
            uint32_t count=0;
            std::cin.read(reinterpret_cast<char *>(&count),4);
            t.IsTrue(bool(std::cin)&&count>0&&count<=256,"bounded record count");
            if (!std::cin || !count || count>256) return;
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(),"stream comparison fixture");
            std::cin.read(reinterpret_cast<char *>(fx.code),16384);
            VU1Interpreter reference;
            rumble_vu::ClipPacket candidate;
            double nativeMs=0,referenceMs=0;
            for (uint32_t index=0;index<count;++index)
            {
                VU1State entry{};
                std::cin.read(reinterpret_cast<char *>(&entry),sizeof(entry));
                std::cin.read(reinterpret_cast<char *>(fx.data),16384);
                t.IsTrue(bool(std::cin),"complete boundary record"); if (!std::cin) return;
                auto start=std::chrono::steady_clock::now();
                const bool accepted=rumble_vu::buildClipPacket(fx.data,entry,candidate);
                nativeMs+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
                t.IsTrue(accepted,"captured boundary accepted"); if (!accepted) continue;
                start=std::chrono::steady_clock::now();
                VU1ArithmeticTestAccess::replayIdle(reference,entry,fx.code,fx.data,fx.gs,fx.mem);
                referenceMs+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
                const bool sameState=std::memcmp(&candidate.state,&reference.state(),sizeof(entry))==0;
                const bool sameData=std::memcmp(candidate.data.data(),fx.data,16384)==0;
                if (!sameState || !sameData) std::cout<<"boundary "<<index<<" state="<<sameState<<" data="<<sameData<<'\n';
                t.IsTrue(sameState,"full register/control/cycle state");t.IsTrue(sameData,"complete VU data memory");
            }
            std::cout<<"Clip boundary comparisons="<<count<<" native_ms="<<nativeMs<<" interpreter_with_GIF_ms="<<referenceMs<<'\n';
        });
        tc.Run("combined FMAC matches reference across opcodes masks and exceptional operands", [](TestCase &t)
        {
            const int savedRounding = std::fegetround();
            uint32_t random = 0x734192abu;
            const auto next = [&]() { random ^= random << 13; random ^= random >> 17; random ^= random << 5; return random; };
            constexpr std::array<uint32_t, 16> edge = {0, 0x80000000u, 1, 0x80000001u,
                0x007fffffu, 0x807fffffu, 0x00800000u, 0x80800000u,
                0x3f000000u, 0xbf000000u, 0x3f800000u, 0xbf800000u,
                0x7f7fffffu, 0xff7fffffu, 0x7f800000u, 0x7fc01234u};
            VU1Interpreter vu;
            bool equal = true;
            for (int rounding : {FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD})
            {
                std::fesetround(rounding);
                for (uint32_t trial = 0; trial < 48 && equal; ++trial)
                {
                    const auto value = [&]() { return std::bit_cast<float>(trial < edge.size() ? edge[next() % edge.size()] : next()); };
                    for (auto &reg : vu.state().vf) for (float &lane : reg) lane = value();
                    for (float &lane : vu.state().acc) lane = value();
                    vu.state().q = value(); vu.state().i = value();
                    const std::array<float, 4> raw = {value(), value(), value(), value()};
                    for (uint32_t special = 0; special < 2 && equal; ++special)
                        for (uint32_t op = 0; op < 48 && equal; ++op)
                            for (uint32_t mask = 0; mask < 16 && equal; ++mask)
                            {
                                const uint32_t operation = special ? (0x3cu | (op & 3u) | ((op & 0x7cu) << 4)) : op;
                                const uint32_t instruction = (mask << 21) | (2u << 16) | (1u << 11) |
                                    (special ? 0u : 3u << 6) | operation;
                                equal = VU1ArithmeticTestAccess::equivalent(vu, instruction, raw);
                                if (equal) equal = VU1ArithmeticTestAccess::executionEquivalent(vu, instruction);
                                // VF0 and both source/destination aliases, including broadcast writes.
                                if (!special)
                                    for (uint32_t alias = 0; alias < 3 && equal; ++alias)
                                        equal = VU1ArithmeticTestAccess::executionEquivalent(vu,
                                            (instruction & ~(31u << 6)) | (alias << 6));
                                if (!equal) std::cout << "FMAC mismatch rounding=" << rounding << " trial=" << trial
                                    << " special=" << special << " op=" << op << " mask=" << mask << '\n';
                            }
                }
            }
            std::fesetround(savedRounding);
            t.IsTrue(equal, "combined normalization must preserve every result bit, lane flag and product sticky flag");
        });

        tc.Run("native packet candidate preserves rounding and never changes source", [](TestCase &t)
        {
            std::array<uint8_t, 16384> data{};
            const auto put = [&](uint32_t index, uint32_t value) { std::memcpy(data.data() + index * 4, &value, 4); };
            put(0, 1); put(4, 2); // One group, two vertices.
            for (uint32_t j = 0; j < 2; ++j)
            {
                put((2+j)*4, std::bit_cast<uint32_t>(1.0f+j));
                put((2+j)*4+1, std::bit_cast<uint32_t>(2.0f+j));
                put((2+j)*4+2, std::bit_cast<uint32_t>(-3.0f-static_cast<float>(j)));
                put((4+j)*4, std::bit_cast<uint32_t>(1.0f));
                put((4+j)*4+1, 1); // Subnormal operand normalizes to zero.
                put((4+j)*4+3, 0x7fc00001); // Unused W is not an operand.
                put((6+j)*4, 0x80); put((6+j)*4+2, j);
            }
            const auto original = data;
            float matrix[20] = {0,0,0,1, 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,3};
            VU1State entry{};
            std::memcpy(entry.vf, matrix, sizeof(matrix));
            entry.vf[27][3] = std::bit_cast<float>(0x7fc00002u);
            entry.vf[19][0] = std::bit_cast<float>(0x80000000u);
            entry.vi[7] = 123;
            entry.status = 0x830; // Sticky D plus current D/I: only sticky survives.
            entry.p = 7; entry.i = -2; entry.r = 0x3f800123; entry.clip = 0x12345;
            const auto originalEntry = entry;
            rumble_vu::Packet out;
            const int previous = std::fegetround();
            for (int mode : {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO})
            {
                std::fesetround(mode);
                std::feclearexcept(FE_ALL_EXCEPT);
                std::feraiseexcept(FE_DIVBYZERO);
                t.IsTrue(rumble_vu::buildPacket(data.data(), 0, entry, out), "supported packet should be modeled");
                t.Equals(std::fegetround(), mode, "candidate restores caller rounding");
                t.Equals(std::fetestexcept(FE_ALL_EXCEPT), FE_DIVBYZERO, "candidate preserves caller exception flags");
                t.Equals(out.words[225*4], 0x3eaaaaaau, "one-third uses toward-zero binary32");
                t.Equals(out.words[225*4+1], 0u, "subnormal texture operand becomes zero");
                t.Equals(out.words[227*4], 5u, "projected x truncates after scaling");
                t.Equals(out.words[227*4+2], static_cast<uint32_t>(-15), "negative coordinate preserves separate Q round");
                t.Equals(out.words[227*4+3], 0xffff8000u, "zero control bit emits signed 8000");
                t.Equals(out.words[230*4+3], 0x7fffu, "set control bit emits 7fff");
                t.Equals(out.compared[225*4+3], static_cast<uint8_t>(1), "texture W is compared");
                t.Equals(out.words[225*4+3], 0x7fc00002u, "texture W preserves raw entry VF27.W, not texture input W");
                t.Equals(out.vi[9], 227, "loop-end register uses signed minus four");
                t.Equals(out.vi[7], 123, "unwritten integer register is preserved");
                t.Equals(out.vf[19*4], 0x80000000u, "unwritten vector bits are preserved");
                t.Equals(out.vf[24*4], out.words[230*4], "final coordinate register contains last vertex");
                t.Equals(out.vf[30*4+3], 0x7fc00001u, "last texture register copies unused W bitwise");
                VU1State actual{};
                std::memcpy(actual.vf, out.vf.data(), sizeof(actual.vf));
                std::memcpy(actual.vi, out.vi.data(), sizeof(actual.vi));
                std::memcpy(actual.acc, out.scalar.data(), sizeof(actual.acc));
                actual.q = std::bit_cast<float>(out.scalar[4]);
                actual.p = std::bit_cast<float>(out.scalar[5]);
                actual.i = std::bit_cast<float>(out.scalar[6]);
                actual.r = out.scalar[7]; actual.mac = out.scalar[8];
                actual.clip = out.scalar[9]; actual.status = out.scalar[10];
                t.Equals(out.scalar[4], 0x3eaaaaaau, "Q uses last real vertex rather than lookahead");
                t.Equals(out.scalar[8], 6u, "final texture Y/Z zero flags select MAC lanes");
                t.Equals(out.scalar[10], 0x8c1u, "sticky flags accumulate and current D/I clear");
                t.Equals(out.scalar[9], entry.clip, "clip history is preserved");
                t.Equals(out.vf[28*4+3], 0x7fc00001u, "lookahead load keeps raw W");
                t.Equals(out.vf[29*4+3], 0x7f7fffffu, "lookahead ADD normalizes special W operand");
                t.Equals(rumble_vu::firstRegisterMismatch(out, actual), 155u, "expected registers match");
                actual.status ^= 0x40;
                t.Equals(rumble_vu::firstRegisterMismatch(out, actual), 154u, "lost sticky flag is detected");
                actual.status ^= 0x40;
                actual.vi[9]++;
                t.Equals(rumble_vu::firstRegisterMismatch(out, actual), 137u, "wrong loop end is detected");
                actual.vi[9]--;
                actual.vf[27][3] = 0;
                t.Equals(rumble_vu::firstRegisterMismatch(out, actual), 111u, "lost raw texture W is detected");
                t.IsTrue(std::memcmp(&entry, &originalEntry, sizeof(entry)) == 0, "entry state is never modified");
                t.IsTrue(data == original, "candidate cannot alter source memory");
            }
            uint32_t random = 0x14281618;
            const auto next = [&]() { random ^= random << 13; random ^= random >> 17; random ^= random << 5; return random; };
            const auto value = [&]() {
                const uint32_t raw = next();
                if (!(raw & 7)) return std::bit_cast<float>(raw & 0x80000000u);
                return std::bit_cast<float>((raw & 0x807fffffu) | ((93u + next() % 69u) << 23));
            };
            bool equivalent = true;
            rumble_vu::Packet reference, optimized;
            for (int mode : {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO})
            {
                std::fesetround(mode);
                for (unsigned trial = 0; trial < 512 && equivalent; ++trial)
                {
                    auto input = original;
                    auto state = originalEntry;
                    for (unsigned reg = 1; reg < 5; ++reg)
                        for (unsigned lane = 0; lane < 3; ++lane) state.vf[reg][lane] = value();
                    for (unsigned vertex = 0; vertex < 2; ++vertex)
                        for (unsigned lane = 0; lane < 3; ++lane)
                        {
                            const float coordinate = value();
                            std::memcpy(input.data() + (2 + vertex) * 16 + lane * 4, &coordinate, 4);
                        }
                    if (!(trial % 8))
                    {
                        // Exact cancellation at both fast-path exponent limits.
                        const float coefficient = (trial & 8) ? 0x1p32f : -0x1p-32f;
                        const float coordinate = 1.0f / coefficient;
                        state.vf[1][0] = coefficient; state.vf[2][0] = state.vf[3][0] = 0;
                        state.vf[4][0] = -1;
                        for (unsigned vertex = 0; vertex < 2; ++vertex)
                            std::memcpy(input.data() + (2 + vertex) * 16, &coordinate, 4);
                    }
                    const bool accepted = rumble_vu::buildPacket(input.data(), 0, state, optimized);
                    const bool referenceAccepted = rumble_vu::buildPacket(input.data(), 0, state, reference, true);
                    equivalent &= accepted == referenceAccepted && std::fegetround() == mode;
                    if (accepted && referenceAccepted)
                    {
                        equivalent &= optimized.compared == reference.compared && optimized.vf == reference.vf &&
                            optimized.vi == reference.vi && optimized.scalar == reference.scalar;
                        for (unsigned word = 0; word < optimized.words.size(); ++word)
                            if (optimized.compared[word]) equivalent &= optimized.words[word] == reference.words[word];
                    }
                }
            }
            t.IsTrue(equivalent, "bounded matrix path matches reference packet/register/flag bits, including signed zero, cancellation and fallback inputs");
            // Live geometry commonly fills almost the entire 224-qword input
            // bank. Check and benchmark that shape, not just two vertices.
            auto crowded=original;
            crowded.fill(0);
            const uint32_t header[]={1,0,0,0,0x8048,0x30000000,0x512,0};
            std::memcpy(crowded.data(),header,sizeof(header));
            for (unsigned vertex=0;vertex<72;++vertex)
                for (unsigned stream=0;stream<3;++stream)
                    std::memcpy(crowded.data()+(2+72*stream+vertex)*16,original.data()+(2+2*stream+vertex%2)*16,16);
            for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
            {
                std::fesetround(mode);
                rumble_vu::Packet reference,actual;
                t.IsTrue(rumble_vu::buildPacket(crowded.data(),0,originalEntry,reference,true),"full-bank reference accepted");
                t.IsTrue(rumble_vu::buildPacket(crowded.data(),0,originalEntry,actual),"full-bank candidate accepted");
                bool same=actual.compared==reference.compared && actual.vf==reference.vf && actual.vi==reference.vi && actual.scalar==reference.scalar;
                for (unsigned word=0;word<actual.words.size();++word)
                    if (actual.compared[word]) same &= actual.words[word]==reference.words[word];
                t.IsTrue(same,"full-bank packets and architectural state match reference");
                t.Equals(std::fegetround(),mode,"full-bank case restores caller rounding");
            }
            // Exercise all four transform lanes with nonconstant perspective W,
            // signed zeros, adjacent-to-one products and both bounded endpoints.
            // W stays >=1, so these must execute, not merely agree on rejection.
            constexpr uint32_t transformEdges[]={0u,0x80000000u,0x3f800000u,0xbf800000u,
                0x3f800001u,0xbf800001u,0x3f7fffffu,0xbf7fffffu,
                0x2f800000u,0xaf800000u,0x4f800000u,0xcf800000u};
            for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
                for (unsigned pattern=0;pattern<12;++pattern)
                {
                    auto input=crowded;
                    auto state=originalEntry;
                    for (unsigned reg=1;reg<=4;++reg)
                        for (unsigned lane=0;lane<3;++lane)
                            state.vf[reg][lane]=std::bit_cast<float>(transformEdges[(pattern+reg*3+lane)%12]);
                    for (unsigned reg=1;reg<=3;++reg) state.vf[reg][3]=0x1p-32f;
                    state.vf[4][3]=4;
                    for (unsigned vertex=0;vertex<72;++vertex)
                        for (unsigned lane=0;lane<3;++lane)
                        {
                            const uint32_t raw=transformEdges[(vertex*3+lane+pattern)%12];
                            std::memcpy(input.data()+(2+vertex)*16+lane*4,&raw,4);
                        }
                    std::fesetround(mode);
                    std::feclearexcept(FE_ALL_EXCEPT);
                    std::feraiseexcept(FE_INVALID|FE_DIVBYZERO);
                    const int exceptions=std::fetestexcept(FE_ALL_EXCEPT);
                    rumble_vu::Packet full,fast;
                    t.IsTrue(rumble_vu::buildPacket(input.data(),0,state,full,true),"four-lane reference accepts edge packet");
                    t.IsTrue(rumble_vu::buildPacket(input.data(),0,state,fast),"four-lane candidate accepts edge packet");
                    bool same=full.compared==fast.compared && full.vf==fast.vf && full.vi==fast.vi && full.scalar==fast.scalar;
                    for (unsigned word=0;word<full.words.size();++word)
                        if(full.compared[word]) same &= full.words[word]==fast.words[word];
                    t.IsTrue(same,"four-lane arithmetic preserves full packet, ACC and flags");
                    t.Equals(std::fegetround(),mode,"four-lane arithmetic restores caller rounding");
                    t.Equals(std::fetestexcept(FE_ALL_EXCEPT),exceptions,"four-lane arithmetic restores caller exceptions");
                }
            std::feclearexcept(FE_ALL_EXCEPT);
            // Packed W is outside live XYZ/STQ arithmetic but participates
            // in the ADD-copy flag pipeline. Cover intermediate-only signs,
            // signed zero, subnormals and exponent255 across a full bank.
            constexpr uint32_t copyWords[]={0u,0x80000000u,1u,0x80000001u,
                0x3f800000u,0xbf800000u,0x7f800000u,0xffffffffu};
            for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
                for (unsigned pattern=0;pattern<8;++pattern)
                {
                    auto input=crowded;
                    for (unsigned vertex=0;vertex<74;++vertex)
                    {
                        const uint32_t value=copyWords[(vertex+pattern)%8];
                        std::memcpy(input.data()+(2+vertex)*16+12,&value,4);
                    }
                    std::fesetround(mode);
                    rumble_vu::Packet full,fast;
                    t.IsTrue(rumble_vu::buildPacket(input.data(),0,originalEntry,full,true),"full copy path accepts packed W");
                    t.IsTrue(rumble_vu::buildPacket(input.data(),0,originalEntry,fast),"saturated copy path accepts packed W");
                    bool same=fast.compared==full.compared && fast.vf==full.vf && fast.vi==full.vi && fast.scalar==full.scalar;
                    for (unsigned word=0;word<fast.words.size();++word)
                        if (fast.compared[word]) same &= fast.words[word]==full.words[word];
                    t.IsTrue(same,"copy elision preserves packet/register/sticky/current flags");
                    t.Equals(std::fegetround(),mode,"copy elision restores rounding mode");
                }
            // Earlier vertices underflow with a negative result; the final
            // texture varies independently. Current/MAC must come only from
            // the last vertex, while intermediate underflow remains sticky.
            constexpr uint32_t finalTextures[]={0u,0x80000000u,0x3f800000u,0xbf800000u,
                0x00800000u,0x80800000u,1u,0x80000001u};
            for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
                for (uint32_t last:finalTextures)
                {
                    auto input=crowded;
                    for (unsigned vertex=0;vertex<72;++vertex)
                        for (unsigned lane=0;lane<3;++lane)
                        {
                            const uint32_t value=vertex==71 ? last : 0x80800000u;
                            std::memcpy(input.data()+(74+vertex)*16+lane*4,&value,4);
                        }
                    std::fesetround(mode);
                    rumble_vu::Packet full,fast;
                    t.IsTrue(rumble_vu::buildPacket(input.data(),0,originalEntry,full,true),"intermediate flags reference accepted");
                    t.IsTrue(rumble_vu::buildPacket(input.data(),0,originalEntry,fast),"intermediate flags candidate accepted");
                    bool same=full.compared==fast.compared && full.vf==fast.vf && full.vi==fast.vi && full.scalar==fast.scalar;
                    for (unsigned word=0;word<full.words.size();++word)
                        if(full.compared[word]) same &= full.words[word]==fast.words[word];
                    t.IsTrue(same,"last-vertex flag elision preserves full packet and state");
                    t.IsTrue((fast.scalar[10] & (4u<<6))!=0,"earlier underflow remains sticky");
                    t.Equals(fast.scalar[8]&0x1111u,0u,"inactive W MAC flags remain clear");
                    if(last==0x3f800000u)
                        t.Equals(fast.scalar[8],0u,"earlier negative underflow cannot leak into final positive MAC");
                    t.Equals(std::fegetround(),mode,"flag elision restores caller rounding");
                }
            // Projection bounds must include all four geometry lanes and
            // three texture lanes. Test both signs of Q, signed zero, exact
            // bounds and values immediately outside the texture interval.
            constexpr uint32_t projectionEdges[]={0u,0x80000000u,0x2f800000u,0xaf800000u,
                0x4f800000u,0xcf800000u,0x2f7fffffu,0xaf7fffffu,
                0x4f800001u,0xcf800001u,0x3f800001u,0xbf800001u};
            for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD})
                for (float w:{0x1p-33f,0x1p-32f,1.0f,0x1p32f,0x1p33f,
                              -0x1p-33f,-0x1p-32f,-1.0f,-0x1p32f,-0x1p33f})
                    for (unsigned pattern=0;pattern<12;++pattern)
                    {
                        auto input=crowded;
                        auto state=originalEntry;
                        state.vf[4][3]=w;
                        for (unsigned vertex=0;vertex<72;++vertex)
                            for (unsigned lane=0;lane<3;++lane)
                            {
                                const uint32_t raw=projectionEdges[(vertex+lane+pattern)%12];
                                std::memcpy(input.data()+(74+vertex)*16+lane*4,&raw,4);
                            }
                        std::fesetround(mode);
                        std::feclearexcept(FE_ALL_EXCEPT);
                        std::feraiseexcept(FE_INVALID|FE_DIVBYZERO);
                        const int exceptions=std::fetestexcept(FE_ALL_EXCEPT);
                        rumble_vu::Packet full,fast;
                        t.IsTrue(rumble_vu::buildPacket(input.data(),0,state,full,true),"projection reference accepts bounds");
                        t.IsTrue(rumble_vu::buildPacket(input.data(),0,state,fast),"projection candidate accepts bounds");
                        bool same=full.compared==fast.compared && full.vf==fast.vf && full.vi==fast.vi && full.scalar==fast.scalar;
                        for (unsigned word=0;word<full.words.size();++word)
                            if(full.compared[word]) same &= full.words[word]==fast.words[word];
                        t.IsTrue(same,"bounded projection preserves packet, registers and final/sticky flags");
                        t.Equals(std::fegetround(),mode,"projection restores caller rounding");
                        t.Equals(std::fetestexcept(FE_ALL_EXCEPT),exceptions,"projection restores caller exceptions");
                    }
            if (const char *bench = std::getenv("PS2_RUMBLE_PACKET_BENCH"); bench && std::strcmp(bench, "1") == 0)
            {
                for (bool slow : {true, false, true, false})
                {
                    const auto start = std::chrono::steady_clock::now();
                    for (unsigned i = 0; i < 20000; ++i)
                        rumble_vu::buildPacket(crowded.data(), 0, originalEntry, out, slow);
                    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
                    std::cout << "\npacket transform vertices=72 reference=" << slow << " us/20000=" << elapsed << '\n';
                }
            }
            std::feclearexcept(FE_ALL_EXCEPT);
            std::fesetround(previous);
            t.IsFalse(rumble_vu::buildPacket(data.data(), 1023, entry, out), "wrapping output rejected");
            entry.vf[4][3] = 0;
            t.IsFalse(rumble_vu::buildPacket(data.data(), 0, entry, out), "zero divisor rejected");
            entry.vf[4][3] = 3; put(4, 1);
            t.IsFalse(rumble_vu::buildPacket(data.data(), 0, entry, out), "degenerate group rejected");
        });

        tc.Run("native packet transfer rejects incomplete or early-EOP chains", [](TestCase &t)
        {
            rumble_vu::Packet packet;
            packet.groups = 1; packet.vertices = 2; packet.packetQwords = 7;
            for (uint32_t i = 224 * 4; i < 231 * 4; ++i) packet.compared[i] = 1;
            packet.words[224 * 4] = 0x8002; // EOP, two loops, three packed registers.
            packet.words[224 * 4 + 1] = 0x30000000;
            t.IsTrue(rumble_vu::validateTransfer(packet, 0), "complete packed packet accepted");
            t.Equals(packet.kickCycles, 54u, "instruction/dependency issue offset");
            t.Equals(packet.totalCycles, 67u, "transfer contributes two cycles per qword with issue credit");
            packet.words[224 * 4] = 0x8006;
            packet.words[224 * 4 + 1] = 0x3c000000;
            t.IsFalse(rumble_vu::validateTransfer(packet, 0), "reserved GIF format must fall back");
            packet.words[224 * 4 + 1] = 0x38000000;
            t.IsTrue(rumble_vu::validateTransfer(packet, 0), "bounded IMAGE transfer has the same extent");
            packet.words[224 * 4 + 1] = 0x30000000;
            packet.words[224 * 4] = 0x8001;
            t.IsFalse(rumble_vu::validateTransfer(packet, 0), "early EOP must fall back");
            packet.words[224 * 4] = 2;
            t.IsFalse(rumble_vu::validateTransfer(packet, 0), "missing EOP must fall back");
            packet.words[224 * 4] = 0x8003;
            t.IsFalse(rumble_vu::validateTransfer(packet, 0), "payload beyond candidate must fall back");
            packet.words[224 * 4] = 0x8002; packet.compared[230 * 4] = 0;
            t.IsFalse(rumble_vu::validateTransfer(packet, 0), "unmodeled word must fall back");
            packet.compared[230 * 4] = 1;
            t.IsFalse(rumble_vu::validateTransfer(packet, 900), "wrapping transfer must fall back");
        });

        tc.Run("repeated mixed upper instructions retain arithmetic and integer bits", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");
            const uint32_t upper[8] = {
                makeVuUpper(0x28u, 0xFu, 2u, 1u, 8u),  // ADD = 3.5
                makeVuUpper(0x2Au, 0xFu, 2u, 1u, 9u),  // MUL = 3
                makeVuUpper(0x29u, 0xFu, 2u, 1u, 10u), // MADD = 7
                makeVuUpper(0x2Bu, 0xFu, 2u, 1u, 11u), // MAX = 2
                makeVuUpperSpecial(0x15u, 0xFu, 12u, 1u), // FTOI4 = integer 24
                makeVuUpperSpecial(0x10u, 0xFu, 13u, 14u), // ITOF0 = float 3
                kVuUpperNop, kVuUpperNop};
            for (uint32_t pc = 0; pc < PS2_VU1_CODE_SIZE; pc += 8u)
                writeVuInstructionPair(fx.code, pc, makeVuIaddiu(1u, 1u, 1), upper[(pc / 8u) % 8u]);
            VU1Interpreter vu;
            for (uint32_t lane = 0; lane < 4u; ++lane)
            {
                vu.state().vf[1][lane] = 1.5f;
                vu.state().vf[2][lane] = 2.0f;
                vu.state().acc[lane] = 4.0f;
                const uint32_t integer = 3u;
                std::memcpy(&vu.state().vf[14][lane], &integer, sizeof(integer));
            }
            // Fixed, synthetic workload: wraps code and pipeline slots repeatedly.
            // Its filtered test can also be timed without shipping any game data.
            constexpr uint32_t cycles = 262144u;
            const auto benchmarkStart = std::chrono::steady_clock::now();
            vu.execute(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE,
                       fx.gs, &fx.mem, 0u, 0u, 0u, cycles);
            std::cout << "VU mixed workload ms=" << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - benchmarkStart).count() << '\n';
            t.Equals(vu.state().cycles, static_cast<uint64_t>(cycles), "instruction timing must remain unchanged");
            t.Equals(vu.state().vi[1], 0, "lower instructions paired with NOP must execute and wrap at 16 bits");
            t.Equals(vu.state().pc, 0u, "the complete code stream should wrap exactly");
            for (uint32_t lane = 0; lane < 4u; ++lane)
            {
                t.Equals(vu.state().vf[8][lane], 3.5f, "ADD must retain its result");
                t.Equals(vu.state().vf[9][lane], 3.0f, "MUL must retain its result");
                t.Equals(vu.state().vf[10][lane], 7.0f, "MADD must retain its accumulator operand");
                t.Equals(vu.state().vf[11][lane], 2.0f, "MAX must retain its result");
                uint32_t integer = 0;
                std::memcpy(&integer, &vu.state().vf[12][lane], sizeof(integer));
                t.Equals(integer, 24u, "FTOI must retain integer destination bits");
                t.Equals(vu.state().vf[13][lane], 3.0f, "ITOF must read raw integer source bits");
                t.Equals(vu.state().acc[lane], 4.0f, "non-accumulator destinations must preserve ACC");
            }
        });

        tc.Run("pipeline slot reuse preserves single-cycle resume and restart", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");
            const float input[4] = {5, 6, 7, 8};
            writeVuQword(fx.data, 0u, input);
            for (uint32_t pair = 0; pair < 128u; ++pair)
            {
                uint32_t lower = 0u;
                switch (pair % 4u)
                {
                case 0: lower = makeVuIaddiu(1u, 1u, 1); break;
                case 1: lower = makeVuLq(0xFu, 4u, 0u, 0); break;
                case 2: lower = makeVuSq(0xFu, 1u, 0u, static_cast<int16_t>(pair)); break;
                default: break;
                }
                writeVuInstructionPair(fx.code, pair * 8u, lower,
                    makeVuUpper(0x28u, 0xFu, 2u, 1u, static_cast<uint8_t>(8u + pair % 8u)));
            }
            for (uint32_t pair = 128u; pair < 132u; ++pair)
                writeVuInstructionPair(fx.code, pair * 8u, 0u, kVuUpperNop);

            VU1Interpreter continuous;
            VU1Interpreter sliced;
            for (VU1Interpreter *vu : {&continuous, &sliced})
                for (uint32_t lane = 0; lane < 4u; ++lane)
                {
                    vu->state().vf[1][lane] = -1.0f;
                    vu->state().vf[2][lane] = -2.0f;
                }
            continuous.execute(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE,
                               fx.gs, &fx.mem, 0u, 0u, 0u, 132u);
            std::memset(fx.data + 16u, 0, PS2_VU1_DATA_SIZE - 16u);
            sliced.execute(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE,
                           fx.gs, &fx.mem, 0u, 0u, 0u, 1u);
            for (uint32_t cycle = 1; cycle < 132u; ++cycle)
                sliced.resume(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE,
                              fx.gs, &fx.mem, 0u, 0u, 1u);
            t.Equals(sliced.state().cycles, continuous.state().cycles, "yielding must preserve the VU clock");
            t.Equals(sliced.state().pc, continuous.state().pc, "yielding must preserve instruction progress");
            t.Equals(sliced.state().vi[1], 32, "every integer update must commit once");
            t.Equals(sliced.state().mac, 0xF0u, "all final FMAC lanes are negative");
            t.Equals(sliced.state().status, continuous.state().status, "flag slot reuse must preserve sticky state");
            for (uint32_t reg = 8; reg < 16u; ++reg)
                for (uint32_t lane = 0; lane < 4u; ++lane)
                    t.Equals(sliced.state().vf[reg][lane], -3.0f, "reused vector slots must commit all lanes");
            for (uint32_t pair = 2; pair < 128u; pair += 4u)
            {
                float stored[4]{};
                readVuQword(fx.data, pair, stored);
                for (float value : stored)
                    t.Equals(value, -1.0f, "store slots must remain reusable across budget boundaries");
            }
            for (uint32_t lane = 0; lane < 4u; ++lane)
                t.Equals(sliced.state().vf[4][lane], input[lane], "load writeback must survive resume");

            sliced.reset();
            sliced.state().vf[1][0] = -9.0f;
            sliced.execute(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE,
                           fx.gs, &fx.mem, 0u, 0u, 0u, 1u);
            // A new MSCAL discards the pending FMAC destination and flags.
            sliced.execute(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE,
                           fx.gs, &fx.mem, 128u * 8u, 0u, 0u, 4u);
            t.Equals(sliced.state().vf[8][0], 0.0f, "restart must discard pending vector slots");
            t.Equals(sliced.state().mac, 0u, "restart must discard pending flag slots");
        });

        tc.Run("upper ADD applies the destination mask", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(fx.code, 0u, 0u, makeVuUpper(0x28u, 0xAu, 2u, 1u, 3u)); // ADD.xz vf3, vf1, vf2

            VU1Interpreter vu1;
            vu1.state().vf[1][0] = 1.0f;
            vu1.state().vf[1][1] = 2.0f;
            vu1.state().vf[1][2] = 3.0f;
            vu1.state().vf[1][3] = 4.0f;
            vu1.state().vf[2][0] = 10.0f;
            vu1.state().vf[2][1] = 20.0f;
            vu1.state().vf[2][2] = 30.0f;
            vu1.state().vf[2][3] = 40.0f;
            vu1.state().vf[3][0] = -1.0f;
            vu1.state().vf[3][1] = -2.0f;
            vu1.state().vf[3][2] = -3.0f;
            vu1.state().vf[3][3] = -4.0f;

            vu1.execute(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem, 0u, 0u, 0u, 1u);

            t.Equals(vu1.state().vf[3][0], -1.0f,
                     "FMAC destination must remain hidden before its four-cycle writeback");
            vu1.resume(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE,
                       fx.gs, &fx.mem, 0u, 0u, 3u);
            t.Equals(vu1.state().vf[3][0], 11.0f, "ADD.x should write x");
            t.Equals(vu1.state().vf[3][1], -2.0f, "ADD.xz should preserve y");
            t.Equals(vu1.state().vf[3][2], 33.0f, "ADD.xz should write z");
            t.Equals(vu1.state().vf[3][3], -4.0f, "ADD.xz should preserve w");
        });

        tc.Run("LOI commits the lower immediate after the upper instruction", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            const float newI = 7.0f;
            uint32_t lowerImmediate = 0u;
            std::memcpy(&lowerImmediate, &newI, sizeof(newI));
            const uint32_t upperAddiWithIBit = makeVuUpper(0x22u, 0xFu, 0u, 1u, 2u) | 0x80000000u; // ADDi.xyzw vf2, vf1
            writeVuInstructionPair(fx.code, 0u, lowerImmediate, upperAddiWithIBit);

            VU1Interpreter vu1;
            vu1.state().i = 2.0f;
            vu1.state().vf[1][0] = 1.0f;
            vu1.state().vf[1][1] = 2.0f;
            vu1.state().vf[1][2] = 3.0f;
            vu1.state().vf[1][3] = 4.0f;

            vu1.execute(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem, 0u, 0u, 0u, 1u);

            t.Equals(vu1.state().vf[2][0], 0.0f,
                     "ADDi result should remain in the FMAC pipeline");
            t.Equals(vu1.state().i, 7.0f,
                     "LOI should become visible after the upper from the same pair");
            vu1.resume(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE,
                       fx.gs, &fx.mem, 0u, 0u, 3u);
            t.Equals(vu1.state().vf[2][0], 3.0f, "ADDi should use old I for x");
            t.Equals(vu1.state().vf[2][1], 4.0f, "ADDi should use old I for y");
            t.Equals(vu1.state().vf[2][2], 5.0f, "ADDi should use old I for z");
            t.Equals(vu1.state().vf[2][3], 6.0f, "ADDi should use old I for w");
            t.Equals(vu1.state().i, 7.0f, "LOI should commit lower immediate into I after upper execution");
        });

        tc.Run("ITOF converts the raw signed integer bits without float normalization", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(
                fx.code, 0u, 0u,
                makeVuUpperSpecial(0x10u, 0xFu, 2u, 1u));

            VU1Interpreter vu1;
            const int32_t raw[4] = {1, -16, 4096, -32768};
            std::memcpy(vu1.state().vf[1], raw, sizeof(raw));
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 4u);

            t.Equals(vu1.state().vf[2][0], 1.0f,
                     "ITOF0 must not flush an integer bit pattern that resembles a denormal");
            t.Equals(vu1.state().vf[2][1], -16.0f,
                     "ITOF0 must preserve negative integer bit patterns");
            t.Equals(vu1.state().vf[2][2], 4096.0f,
                     "ITOF0 should convert positive fixed-point source bits");
            t.Equals(vu1.state().vf[2][3], -32768.0f,
                     "ITOF0 should convert negative fixed-point source bits");
        });

        tc.Run("MTIR decodes fsf as a component selector", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            for (uint32_t component = 0; component < 4u; ++component)
            {
                writeVuInstructionPair(
                    fx.code, component * 8u,
                    makeVuLowerSpecial(0x3Cu, 1u,
                                       static_cast<uint8_t>(component + 2u),
                                       0u,
                                       static_cast<uint8_t>(component)),
                    kVuUpperNop);
            }

            VU1Interpreter vu1;
            const uint32_t raw[4] = {0x00001111u, 0x00002222u, 0x00003333u, 0x00004444u};
            std::memcpy(vu1.state().vf[1], raw, sizeof(raw));
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 4u);

            t.Equals(vu1.state().vi[2], 0x1111,
                     "MTIR fsf=x should read VF.x");
            t.Equals(vu1.state().vi[3], 0x2222,
                     "MTIR fsf=y should read VF.y");
            t.Equals(vu1.state().vi[4], 0x3333,
                     "MTIR fsf=z should read VF.z");
            t.Equals(vu1.state().vi[5], 0x4444,
                     "MTIR fsf=w should read VF.w");
        });

        tc.Run("LQ and SQ use VI qword addressing and destination masks", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            const float sourceQw[4] = {10.0f, 20.0f, 30.0f, 40.0f};
            const float destQw[4] = {-1.0f, -2.0f, -3.0f, -4.0f};
            writeVuQword(fx.data, 3u, sourceQw);
            writeVuQword(fx.data, 5u, destQw);
            writeVuInstructionPair(fx.code, 0u, makeVuLq(0x5u, 4u, 1u, 1), kVuUpperNop); // LQ.yw vf4, 1(vi1)
            writeVuInstructionPair(fx.code, 8u, makeVuSq(0xAu, 4u, 2u, 1), kVuUpperNop); // SQ.xz vf4, 1(vi2)

            VU1Interpreter vu1;
            vu1.state().vi[1] = 2;
            vu1.state().vi[2] = 4;
            vu1.state().vf[4][0] = 100.0f;
            vu1.state().vf[4][1] = 200.0f;
            vu1.state().vf[4][2] = 300.0f;
            vu1.state().vf[4][3] = 400.0f;

            vu1.execute(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem, 0u, 0u, 0u, 3u);

            t.Equals(vu1.state().vf[4][1], 200.0f,
                     "LQ result should remain hidden before its fourth cycle");
            vu1.resume(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE,
                       fx.gs, &fx.mem, 0u, 0u, 1u);
            t.Equals(vu1.state().vf[4][0], 100.0f, "LQ.yw should preserve x");
            t.Equals(vu1.state().vf[4][1], 20.0f, "LQ.yw should load y");
            t.Equals(vu1.state().vf[4][2], 300.0f, "LQ.yw should preserve z");
            t.Equals(vu1.state().vf[4][3], 40.0f, "LQ.yw should load w");

            float stored[4] = {};
            readVuQword(fx.data, 5u, stored);
            t.Equals(stored[0], 100.0f, "SQ.xz should store x");
            t.Equals(stored[1], -2.0f, "SQ.xz should preserve y");
            t.Equals(stored[2], 300.0f, "SQ.xz should store z");
            t.Equals(stored[3], -4.0f, "SQ.xz should preserve w");
            t.Equals(vu1.state().cycles, static_cast<uint64_t>(4u),
                     "disjoint LQ/SQ lanes should issue without delaying LQ writeback");
        });

        tc.Run("integer lower ops keep VI0 hardwired to zero", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(fx.code, 0u, makeVuIaddiu(2u, 1u, 5), kVuUpperNop);      // IADDIU vi2, vi1, 5
            writeVuInstructionPair(fx.code, 8u, makeVuIaddiu(0u, 2u, 7), kVuUpperNop);      // IADDIU vi0, vi2, 7
            writeVuInstructionPair(fx.code, 16u, makeVuLowerDirect(0x30u, 2u, 1u, 3u), kVuUpperNop); // IADD vi3, vi2, vi1

            VU1Interpreter vu1;
            vu1.state().vi[0] = 99;
            vu1.state().vi[1] = 10;

            vu1.execute(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem, 0u, 0u, 0u, 3u);

            t.Equals(vu1.state().vi[2], 15, "IADDIU should add signed immediate to VI source");
            t.Equals(vu1.state().vi[3], 25, "IADD should add VI source registers");
            t.Equals(vu1.state().vi[0], 0, "VI0 should remain hardwired to zero");
        });

        tc.Run("XTOP and XITOP expose VIF TOP values to VI registers", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(fx.code, 0u, makeVuLowerSpecial(0x68u, 0u, 2u), kVuUpperNop); // XTOP vi2
            writeVuInstructionPair(fx.code, 8u, makeVuLowerSpecial(0x69u, 0u, 3u), kVuUpperNop); // XITOP vi3

            VU1Interpreter vu1;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem, 0u, 0x123u, 0x2ABu, 2u);

            t.Equals(vu1.state().vi[2], 0x123, "XTOP should move TOP into the target VI register");
            t.Equals(vu1.state().vi[3], 0x2AB, "XITOP should move ITOP into the target VI register");
        });

        tc.Run("lower branch commits after one delay-slot instruction", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(fx.code, 0u, makeVuBranch(2), kVuUpperNop);              // target pc = 24
            writeVuInstructionPair(fx.code, 8u, makeVuIaddiu(1u, 0u, 1), kVuUpperNop);      // delay slot
            writeVuInstructionPair(fx.code, 16u, makeVuIaddiu(2u, 0u, 99), kVuUpperNop);    // skipped
            writeVuInstructionPair(fx.code, 24u, makeVuIaddiu(3u, 0u, 7), kVuUpperNop);     // branch target

            VU1Interpreter vu1;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem, 0u, 0u, 0u, 3u);

            t.Equals(vu1.state().vi[1], 1, "branch delay slot should execute");
            t.Equals(vu1.state().vi[2], 0, "instruction between delay slot and target should be skipped");
            t.Equals(vu1.state().vi[3], 7, "branch target should execute after the delay slot");
        });

        tc.Run("lower side sees old VF value when upper writes the same register", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(fx.code,
                                   0u,
                                   makeVuSq(0xFu, 1u, 1u, 0),                 // SQ.xyzw vf1, 0(vi1)
                                   makeVuUpper(0x28u, 0xFu, 3u, 2u, 1u));     // ADD.xyzw vf1, vf2, vf3

            VU1Interpreter vu1;
            vu1.state().vi[1] = 6;
            vu1.state().vf[1][0] = 1.0f;
            vu1.state().vf[1][1] = 2.0f;
            vu1.state().vf[1][2] = 3.0f;
            vu1.state().vf[1][3] = 4.0f;
            vu1.state().vf[2][0] = 10.0f;
            vu1.state().vf[2][1] = 20.0f;
            vu1.state().vf[2][2] = 30.0f;
            vu1.state().vf[2][3] = 40.0f;
            vu1.state().vf[3][0] = 100.0f;
            vu1.state().vf[3][1] = 200.0f;
            vu1.state().vf[3][2] = 300.0f;
            vu1.state().vf[3][3] = 400.0f;

            vu1.execute(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem, 0u, 0u, 0u, 2u);

            float stored[4] = {};
            readVuQword(fx.data, 6u, stored);
            t.Equals(stored[0], 1.0f, "SQ should observe old VF value for x");
            t.Equals(stored[1], 2.0f, "SQ should observe old VF value for y");
            t.Equals(stored[2], 3.0f, "SQ should observe old VF value for z");
            t.Equals(stored[3], 4.0f, "SQ should observe old VF value for w");
            vu1.resume(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE,
                       fx.gs, &fx.mem, 0u, 0u, 2u);
            t.Equals(vu1.state().vf[1][0], 110.0f, "upper ADD should write x after lower read");
            t.Equals(vu1.state().vf[1][1], 220.0f, "upper ADD should write y after lower read");
            t.Equals(vu1.state().vf[1][2], 330.0f, "upper ADD should write z after lower read");
            t.Equals(vu1.state().vf[1][3], 440.0f, "upper ADD should write w after lower read");
        });

        tc.Run("upper suppresses only the colliding lower VF write", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            const float loaded[4] = {90.0f, 91.0f, 92.0f, 93.0f};
            writeVuQword(fx.data, 5u, loaded);
            writeVuInstructionPair(
                fx.code,
                0u,
                makeVuLowerSpecial(0x34u, 1u, 1u, 0u, 0xFu),
                makeVuUpper(0x28u, 0x8u, 3u, 2u, 1u));

            VU1Interpreter vu1;
            vu1.state().vi[1] = 5;
            vu1.state().vf[1][0] = 1.0f;
            vu1.state().vf[1][1] = 2.0f;
            vu1.state().vf[1][2] = 3.0f;
            vu1.state().vf[1][3] = 4.0f;
            vu1.state().vf[2][0] = 10.0f;
            vu1.state().vf[3][0] = 100.0f;

            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 1u);

            t.Equals(vu1.state().vf[1][0], 1.0f,
                     "upper write should remain pending until the FMAC writeback cycle");
            t.Equals(vu1.state().vi[1], 6,
                     "LQI post-increment should commit after one cycle");
            vu1.resume(fx.code, PS2_VU1_CODE_SIZE,
                       fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                       0u, 0u, 3u);
            t.Equals(vu1.state().vf[1][0], 110.0f,
                     "upper x should be written");
            t.Equals(vu1.state().vf[1][1], 2.0f,
                     "discarded lower must not leak y into the upper result");
            t.Equals(vu1.state().vf[1][2], 3.0f,
                     "discarded lower must not leak z into the upper result");
            t.Equals(vu1.state().vf[1][3], 4.0f,
                      "discarded lower must not leak w into the upper result");
            t.Equals(vu1.state().vi[1], 6,
                     "LQI post-increment must survive suppression of its colliding VF write");
        });

        tc.Run("upper and lower both read the pre-pair VF state", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(
                fx.code, 0u,
                makeVuLowerSpecial(0x30u, 1u, 2u, 0u, 0x8u),
                makeVuUpper(0x28u, 0x8u, 3u, 2u, 1u));

            VU1Interpreter vu1;
            vu1.state().vf[1][0] = 10.0f;
            vu1.state().vf[2][0] = 20.0f;
            vu1.state().vf[3][0] = 1.0f;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 1u);

            vu1.resume(fx.code, PS2_VU1_CODE_SIZE,
                       fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                       0u, 0u, 3u);
            t.Equals(vu1.state().vf[1][0], 21.0f,
                     "upper must read vf2 before lower MOVE overwrites it");
            t.Equals(vu1.state().vf[2][0], 10.0f,
                     "lower must read vf1 before upper ADD overwrites it");
        });

        tc.Run("FMAC dependency stalls only the lanes that are read", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(
                fx.code, 0u, 0u,
                makeVuUpper(0x28u, 0x8u, 2u, 1u, 3u));
            writeVuInstructionPair(
                fx.code, 8u, 0u,
                makeVuUpper(0x28u, 0x8u, 2u, 3u, 4u));

            VU1Interpreter vu1;
            vu1.state().vf[1][0] = 1.0f;
            vu1.state().vf[2][0] = 2.0f;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 5u);

            t.Equals(vu1.state().vf[4][0], 0.0f,
                     "the dependent result should remain pending until its own writeback");
            vu1.resume(fx.code, PS2_VU1_CODE_SIZE,
                       fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                       0u, 0u, 3u);
            t.Equals(vu1.state().vf[4][0], 5.0f,
                     "dependent ADD should consume the completed x lane");
            t.Equals(vu1.state().cycles, static_cast<uint64_t>(8u),
                     "dependency stall and the dependent FMAC writeback must both consume cycles");
        });

        tc.Run("VU0 half-space products classify both halves of a quad", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "fixture should initialize");
            // Synthetic clockwise square in XZ. Each edge computes
            // (B.x-A.x)*(P.z-A.z) - (B.z-A.z)*(P.x-A.x).
            const float vertices[4][4] = {
                {0, 0, 0, 1}, {0, 0, 4, 1},
                {4, 0, 4, 1}, {4, 0, 0, 1}};
            const uint8_t edges[6][2] = {{0,1},{1,3},{3,0},{1,2},{2,3},{3,1}};
            uint32_t pc = 0u;
            for (uint8_t edge = 0; edge < 6; ++edge)
            {
                const uint8_t a = edges[edge][0] + 1u;
                const uint8_t b = edges[edge][1] + 1u;
                writeVuInstructionPair(fx.code, pc, 0u, makeVuUpper(0x2Cu, 0xAu, a, b, 6u));
                pc += 8u;
                writeVuInstructionPair(fx.code, pc, 0u, makeVuUpper(0x2Cu, 0xAu, a, 5u, 7u));
                pc += 8u;
                writeVuInstructionPair(fx.code, pc, 0u, makeVuUpperSpecial(0x1Au, 0x8u, 7u, 6u)
                    | (edge == 5u ? 0x40000000u : 0u));
                pc += 8u;
                writeVuInstructionPair(fx.code, pc, 0u, makeVuUpper(0x0Eu, 0x8u, 6u, 7u, 8u + edge));
                pc += 8u;
            }
            const float points[3][2] = {{1,1}, {3,3}, {5,3}};
            for (uint32_t sample = 0; sample < 3; ++sample)
            {
                VU1Interpreter vu(VU1Interpreter::Unit::VU0);
                for (uint8_t vertex = 0; vertex < 4; ++vertex)
                    std::memcpy(vu.state().vf[vertex + 1u], vertices[vertex], sizeof(vertices[vertex]));
                vu.state().vf[5][0] = points[sample][0];
                vu.state().vf[5][2] = points[sample][1];
                vu.execute(fx.code, PS2_VU0_CODE_SIZE, fx.data, PS2_VU0_DATA_SIZE,
                           fx.gs, &fx.mem, 0u, 0u, 0u, 256u);
                for (uint8_t edge = 0; edge < 6; ++edge)
                {
                    const float *a = vertices[edges[edge][0]];
                    const float *b = vertices[edges[edge][1]];
                    const float expected = (b[0]-a[0])*(points[sample][1]-a[2])
                                         - (b[2]-a[2])*(points[sample][0]-a[0]);
                    t.Equals(vu.state().vf[8u + edge][0], expected,
                             "each half-space must match the scalar geometry including the E delay slot");
                }
                const bool first = vu.state().vf[8][0] <= 0 && vu.state().vf[9][0] <= 0 && vu.state().vf[10][0] <= 0;
                const bool second = vu.state().vf[11][0] <= 0 && vu.state().vf[12][0] <= 0 && vu.state().vf[13][0] <= 0;
                t.Equals(first, sample == 0u, "first triangle containment");
                t.Equals(second, sample == 1u, "second triangle containment");
            }
        });

        tc.Run("ACC forwarding feeds the next upper instruction without a dependency stall", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(
                fx.code, 0u, 0u,
                makeVuUpperSpecial(0x28u, 0x8u, 2u, 1u)); // ADDA.x acc, vf1, vf2
            writeVuInstructionPair(
                fx.code, 8u, 0u,
                makeVuUpper(0x29u, 0x8u, 4u, 3u, 5u)); // MADD.x vf5, vf3, vf4

            VU1Interpreter vu1;
            vu1.state().vf[1][0] = 1.0f;
            vu1.state().vf[2][0] = 10.0f;
            vu1.state().vf[3][0] = 2.0f;
            vu1.state().vf[4][0] = 3.0f;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 5u);

            t.Equals(vu1.state().acc[0], 11.0f,
                     "ADDA should forward ACC to the following upper instruction");
            t.Equals(vu1.state().vf[5][0], 17.0f,
                     "MADD should consume the forwarded ACC value without stalling");
            t.Equals(vu1.state().cycles, static_cast<uint64_t>(5u),
                     "ACC forwarding must not introduce a four-cycle dependency stall");
        });

        tc.Run("ILW result becomes visible after four cycles before IALU consumes it", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            const uint32_t source[4] = {0x1234u, 0u, 0u, 0u};
            std::memcpy(fx.data + 2u * 16u, source, sizeof(source));
            writeVuInstructionPair(
                fx.code, 0u, makeVuIlw(0x8u, 2u, 1u, 0), kVuUpperNop);
            writeVuInstructionPair(
                fx.code, 8u, makeVuIaddiu(3u, 2u, 1), kVuUpperNop);

            VU1Interpreter vu1;
            vu1.state().vi[1] = 2;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 5u);

            t.Equals(vu1.state().vi[2], 0x1234,
                     "ILW should commit the selected word after four cycles");
            t.Equals(vu1.state().vi[3], 0x1235,
                     "IADDIU should wait for and consume the ILW result");
            t.Equals(vu1.state().cycles, static_cast<uint64_t>(5u),
                     "ILW-to-IALU dependency should account for all stalled cycles");
        });

        tc.Run("DIV and SQRT update the Q register from selected vector components", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(fx.code, 0u, makeVuDiv(1u, 2u, 1u, 2u), kVuUpperNop);              // Q = vf1.y / vf2.z
            writeVuInstructionPair(fx.code, 8u, makeVuLowerSpecial(0x3Bu, 0u), kVuUpperNop);          // WAITQ
            writeVuInstructionPair(fx.code, 16u, makeVuSqrt(3u, 3u), kVuUpperNop);                    // Q = sqrt(abs(vf3.w))
            writeVuInstructionPair(fx.code, 24u, makeVuLowerSpecial(0x3Bu, 0u), kVuUpperNop);         // WAITQ

            VU1Interpreter vu1;
            vu1.state().vf[1][1] = 18.0f;
            vu1.state().vf[2][2] = 3.0f;
            vu1.state().vf[3][3] = 25.0f;

            vu1.execute(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem, 0u, 0u, 0u, 8u);
            t.Equals(vu1.state().q, 6.0f, "WAITQ should expose DIV after its seven-cycle latency");
            t.Equals(vu1.state().cycles, static_cast<uint64_t>(8u),
                     "maxCycles should count FDIV stalls as elapsed VU cycles");

            vu1.resume(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem, 0u, 0u, 8u);
            t.Equals(vu1.state().q, 5.0f, "WAITQ should expose SQRT after its seven-cycle latency");
        });

        tc.Run("FDIV resource serializes back-to-back scalar operations", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(
                fx.code, 0u,
                makeVuDiv(1u, 2u, 0u, 0u),
                kVuUpperNop); // Q = vf1.x / vf2.x
            writeVuInstructionPair(
                fx.code, 8u,
                makeVuSqrt(3u, 0u),
                kVuUpperNop); // Must wait for the shared FDIV unit.
            writeVuInstructionPair(
                fx.code, 16u,
                makeVuLowerSpecial(0x3Bu, 0u),
                kVuUpperNop); // WAITQ

            VU1Interpreter vu1;
            vu1.state().vf[1][0] = 18.0f;
            vu1.state().vf[2][0] = 3.0f;
            vu1.state().vf[3][0] = 25.0f;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 15u);

            t.Equals(vu1.state().q, 5.0f,
                     "the second FDIV operation should commit the final Q value");
            t.Equals(vu1.state().cycles, static_cast<uint64_t>(15u),
                     "back-to-back FDIV operations should include the resource stall");
        });

        tc.Run("FDIV commits current and sticky divide-invalid status", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(
                fx.code, 0u, makeVuDiv(1u, 2u, 0u, 0u),
                kVuUpperNop);
            writeVuInstructionPair(
                fx.code, 8u, makeVuLowerSpecial(0x3Bu, 0u),
                kVuUpperNop);

            VU1Interpreter vu1;
            vu1.state().vf[1][0] = 0.0f;
            vu1.state().vf[2][0] = 0.0f;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 8u);
            t.Equals(vu1.state().status, 0x410u,
                     "zero divided by zero should set current and sticky I");

            vu1.reset();
            vu1.state().vf[1][0] = 1.0f;
            vu1.state().vf[2][0] = 0.0f;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 8u);
            t.Equals(vu1.state().status, 0x820u,
                     "a nonzero numerator divided by zero should set current and sticky D");
        });

        tc.Run("EFU WAITP and RNG execute with architectural latency and state", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(
                fx.code, 0u,
                makeVuLowerSpecial(0x70u, 1u),
                kVuUpperNop); // ESADD P, vf1
            writeVuInstructionPair(
                fx.code, 8u,
                makeVuLowerSpecial(0x7Bu, 0u),
                kVuUpperNop); // WAITP
            writeVuInstructionPair(
                fx.code, 16u,
                makeVuLowerSpecial(0x42u, 2u, 0u, 0u, 0x8u),
                kVuUpperNop); // RINIT R, vf2.x
            writeVuInstructionPair(
                fx.code, 24u,
                makeVuLowerSpecial(0x40u, 0u, 3u, 0u, 0x8u),
                kVuUpperNop); // RNEXT.x vf3

            VU1Interpreter vu1;
            vu1.state().vf[1][0] = 1.0f;
            vu1.state().vf[1][1] = 2.0f;
            vu1.state().vf[1][2] = 3.0f;
            vu1.state().vf[2][0] = 1.5f;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 14u);

            t.Equals(vu1.state().p, 14.0f,
                     "WAITP should expose ESADD after eleven cycles");
            t.Equals(vu1.state().vf[3][0], 0.0f,
                     "RNEXT vector result should respect FMAC writeback latency");
            vu1.resume(fx.code, PS2_VU1_CODE_SIZE,
                       fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                       0u, 0u, 3u);
            t.IsTrue(vu1.state().vf[3][0] >= 1.0f &&
                         vu1.state().vf[3][0] < 2.0f &&
                         vu1.state().vf[3][0] != 1.5f,
                      "RNEXT should advance the 23-bit R LFSR and write a 1.x value");
        });

        tc.Run("EFU resource observes throughput separately from P visibility", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(
                fx.code, 0u,
                makeVuLowerSpecial(0x70u, 1u),
                kVuUpperNop); // ESADD: result at cycle 11, resource free at 10.
            writeVuInstructionPair(
                fx.code, 8u,
                makeVuLowerSpecial(0x72u, 1u),
                kVuUpperNop); // ELENG: must issue at cycle 10.
            writeVuInstructionPair(
                fx.code, 16u,
                makeVuLowerSpecial(0x7Bu, 0u),
                kVuUpperNop); // WAITP waits for ELENG at cycle 28.

            VU1Interpreter vu1;
            vu1.state().vf[1][0] = 1.0f;
            vu1.state().vf[1][1] = 2.0f;
            vu1.state().vf[1][2] = 3.0f;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 29u);

            t.IsTrue(vu1.state().p > 3.7f && vu1.state().p < 3.8f,
                     "WAITP should expose the second EFU result");
            t.Equals(vu1.state().cycles, static_cast<uint64_t>(29u),
                     "EFU scheduling should use opcode throughput and result latency");
        });

        tc.Run("all EFU opcodes produce P at their architectural latency", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            struct EfuCase
            {
                uint8_t opcode;
                uint32_t latency;
            };
            constexpr EfuCase cases[] = {
                {0x70u, 11u}, {0x71u, 18u}, {0x72u, 18u}, {0x73u, 24u},
                {0x74u, 54u}, {0x75u, 54u}, {0x76u, 12u}, {0x77u, 18u},
                {0x78u, 12u}, {0x79u, 29u}, {0x7Au, 12u}, {0x7Cu, 54u},
                {0x7Du, 44u}};

            for (const EfuCase &efu : cases)
            {
                std::memset(fx.code, 0, PS2_VU1_CODE_SIZE);
                writeVuInstructionPair(
                    fx.code, 0u,
                    makeVuLowerSpecial(efu.opcode, 1u, 0u, 0u, 0u),
                    kVuUpperNop);
                writeVuInstructionPair(
                    fx.code, 8u,
                    makeVuLowerSpecial(0x7Bu, 0u),
                    kVuUpperNop);

                VU1Interpreter vu1;
                vu1.state().vf[1][0] = 0.25f;
                vu1.state().vf[1][1] = 0.5f;
                vu1.state().vf[1][2] = 0.75f;
                vu1.state().vf[1][3] = 1.0f;
                vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                            fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                            0u, 0u, 0u, efu.latency + 1u);

                t.Equals(vu1.state().cycles,
                         static_cast<uint64_t>(efu.latency + 1u),
                         "WAITP should count every EFU stall as an elapsed VU cycle");
                t.IsTrue(std::isfinite(vu1.state().p),
                         "architected EFU opcode should commit a finite P result");
            }
        });

        tc.Run("E and enabled D/T stop with their architectural delay rules", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(
                fx.code, 0u, 0u,
                kVuUpperNop | 0x40000000u);
            writeVuInstructionPair(
                fx.code, 8u, makeVuIaddiu(1u, 0u, 7),
                kVuUpperNop);
            writeVuInstructionPair(
                fx.code, 16u, makeVuIaddiu(2u, 0u, 9),
                kVuUpperNop);

            VU1Interpreter vu1;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 32u);
            t.Equals(vu1.state().vi[1], 7,
                     "E should execute exactly one sequential delay slot");
            t.Equals(vu1.state().vi[2], 0,
                     "E should stop before the instruction after its delay slot");

            vu1.reset();
            writeTrackedVuInstructionPair(
                fx, 0u, makeVuIaddiu(1u, 0u, 3),
                kVuUpperNop | 0x08000000u);
            writeTrackedVuInstructionPair(
                fx, 8u, makeVuIaddiu(2u, 0u, 5),
                kVuUpperNop);
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 2u);
            t.Equals(vu1.state().vi[2], 5,
                     "T must be ignored while TE is disabled");

            vu1.reset();
            vu1.state().tBitEnabled = true;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 32u);
            t.Equals(vu1.state().vi[1], 3,
                     "T instruction itself should complete");
            t.Equals(vu1.state().vi[2], 0,
                     "enabled T should stop without an ordinary delay slot");
            t.IsTrue(vu1.state().stoppedByT,
                     "the stop reason should identify T");

            vu1.reset();
            vu1.state().dBitEnabled = true;
            writeTrackedVuInstructionPair(
                fx, 0u, makeVuIaddiu(1u, 0u, 4),
                kVuUpperNop | 0x10000000u);
            writeTrackedVuInstructionPair(
                fx, 8u, makeVuIaddiu(2u, 0u, 6),
                kVuUpperNop);
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 32u);
            t.Equals(vu1.state().vi[1], 4,
                     "D instruction itself should complete");
            t.Equals(vu1.state().vi[2], 0,
                     "enabled D should stop without an ordinary delay slot");
            t.IsTrue(vu1.state().stoppedByD,
                     "the stop reason should identify D");

            vu1.resume(fx.code, PS2_VU1_CODE_SIZE,
                       fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                       0u, 0u, 1u);
            t.Equals(vu1.state().vi[2], 6,
                     "MSCNT-style resume should continue at the stopped TPC");
            t.IsTrue(!vu1.state().stoppedByD && !vu1.state().stoppedByT,
                     "resuming should clear the previous D/T stop reason");

            vu1.reset();
            vu1.state().tBitEnabled = true;
            writeTrackedVuInstructionPair(
                fx, 0u, makeVuBranch(1),
                kVuUpperNop | 0x08000000u);
            writeTrackedVuInstructionPair(
                fx, 8u, makeVuIaddiu(2u, 0u, 11),
                kVuUpperNop);
            writeTrackedVuInstructionPair(
                fx, 16u, makeVuIaddiu(3u, 0u, 13),
                kVuUpperNop);
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 32u);
            t.Equals(vu1.state().vi[2], 11,
                     "T on a branch should still execute its branch delay slot");
            t.Equals(vu1.state().vi[3], 0,
                     "T on a branch should stop before executing the branch target");
            t.Equals(vu1.state().pc, 16u,
                     "the stopped TPC should be the branch destination");
        });

        tc.Run("conditional branch sees the previous VI value for one instruction", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(
                fx.code, 0u, makeVuIaddiu(1u, 0u, 1),
                kVuUpperNop);
            writeVuInstructionPair(
                fx.code, 8u, makeVuIbne(1u, 0u, 2),
                kVuUpperNop);
            writeVuInstructionPair(
                fx.code, 16u, makeVuIaddiu(2u, 0u, 2),
                kVuUpperNop);
            writeVuInstructionPair(
                fx.code, 24u, makeVuIaddiu(3u, 0u, 3),
                kVuUpperNop);
            writeVuInstructionPair(
                fx.code, 32u, makeVuIaddiu(4u, 0u, 4),
                kVuUpperNop);

            VU1Interpreter vu1;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 4u);

            t.Equals(vu1.state().vi[2], 2,
                     "the instruction after a conditional branch remains its delay slot");
            t.Equals(vu1.state().vi[3], 3,
                     "an immediately following branch should see the pre-write VI value");

            vu1.reset();
            writeTrackedVuInstructionPair(fx, 8u, 0u, kVuUpperNop);
            writeTrackedVuInstructionPair(
                fx, 16u, makeVuIbne(1u, 0u, 2),
                kVuUpperNop);
            writeTrackedVuInstructionPair(
                fx, 40u, makeVuIaddiu(5u, 0u, 5),
                kVuUpperNop);
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 5u);
            t.Equals(vu1.state().vi[3], 3,
                     "taken branch should still execute its delay slot");
            t.Equals(vu1.state().vi[4], 0,
                     "after one intervening instruction the branch should observe and branch on the new VI value");
            t.Equals(vu1.state().vi[5], 5,
                     "taken branch should arrive at its target after the delay slot");

            vu1.reset();
            writeTrackedVuInstructionPair(
                fx, 0u, makeVuIaddiu(1u, 0u, 1),
                makeVuUpper(0x28u, 0x8u, 2u, 1u, 3u));
            writeTrackedVuInstructionPair(
                fx, 8u, makeVuIbne(1u, 0u, 2),
                makeVuUpper(0x28u, 0x8u, 0u, 3u, 4u));
            writeTrackedVuInstructionPair(
                fx, 16u, makeVuIaddiu(2u, 0u, 2),
                kVuUpperNop);
            writeTrackedVuInstructionPair(
                fx, 24u, makeVuIaddiu(3u, 0u, 3),
                kVuUpperNop);
            writeTrackedVuInstructionPair(
                fx, 32u, makeVuIaddiu(4u, 0u, 4),
                kVuUpperNop);
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 7u);
            t.Equals(vu1.state().vi[2], 2,
                     "a stalled conditional branch should retain its delay slot");
            t.Equals(vu1.state().vi[3], 3,
                     "the VI bypass must survive VF hazard stalls before the next pair issues");
            t.Equals(vu1.state().vi[4], 0,
                     "elapsed stall cycles must not expire the one-instruction VI bypass");
        });

        tc.Run("flag checks are visible to an immediately following branch", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(
                fx.code, 0u,
                makeVuFlagImmediate(0x16u, 1u, 0x001u),
                kVuUpperNop);
            writeVuInstructionPair(
                fx.code, 8u, makeVuIbne(1u, 0u, 2),
                kVuUpperNop);
            writeVuInstructionPair(
                fx.code, 16u, makeVuIaddiu(2u, 0u, 2),
                kVuUpperNop);
            writeVuInstructionPair(
                fx.code, 24u, makeVuIaddiu(3u, 0u, 3),
                kVuUpperNop);
            writeVuInstructionPair(
                fx.code, 32u, makeVuIaddiu(4u, 0u, 4),
                kVuUpperNop);

            VU1Interpreter vu1;
            vu1.state().status = 0x001u;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 4u);

            t.Equals(vu1.state().vi[1], 1,
                     "FSAND should publish its result after one cycle");
            t.Equals(vu1.state().vi[2], 2,
                     "the taken branch should still execute its delay slot");
            t.Equals(vu1.state().vi[3], 0,
                     "the immediately following branch must consume the flag-check result");
            t.Equals(vu1.state().vi[4], 4,
                     "the flag-driven branch should arrive at its target");
        });

        tc.Run("JR shares the one-instruction VI branch visibility rule", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(
                fx.code, 0u, makeVuIaddiu(1u, 0u, 2),
                kVuUpperNop);
            writeVuInstructionPair(
                fx.code, 8u, makeVuJr(1u),
                kVuUpperNop);
            writeVuInstructionPair(
                fx.code, 16u, makeVuIaddiu(2u, 0u, 2),
                kVuUpperNop);
            writeVuInstructionPair(
                fx.code, 24u, makeVuIaddiu(3u, 0u, 3),
                kVuUpperNop);
            writeVuInstructionPair(
                fx.code, 32u, makeVuIaddiu(4u, 0u, 4),
                kVuUpperNop);

            VU1Interpreter vu1;
            vu1.state().vi[1] = 4;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 4u);

            t.Equals(vu1.state().vi[1], 2,
                     "the pending IALU write should still commit normally");
            t.Equals(vu1.state().vi[2], 2,
                     "JR should execute exactly one delay-slot pair");
            t.Equals(vu1.state().vi[3], 0,
                     "JR should skip the sequential instruction after its delay slot");
            t.Equals(vu1.state().vi[4], 4,
                     "JR immediately after a VI write should branch using the previous VI value");
        });

        tc.Run("MPG upload invalidates cached VU1 decode before MSCAL", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            VU1Interpreter vu1;
            fx.mem.setVu1MscalCallback([&](uint32_t startPC, uint32_t top, uint32_t itop)
            {
                vu1.execute(fx.code,
                            PS2_VU1_CODE_SIZE,
                            fx.data,
                            PS2_VU1_DATA_SIZE,
                            fx.gs,
                            &fx.mem,
                            startPC,
                            top,
                            itop,
                            1u);
            });

            uploadVu1Mpg(fx.mem, 0u, makeVuIaddiu(1u, 0u, 1), kVuUpperNop);
            const uint32_t firstMscal = makeVifCmd(0x14u, 0u, 0u);
            fx.mem.processVIF1Data(reinterpret_cast<const uint8_t *>(&firstMscal), sizeof(firstMscal));
            t.Equals(vu1.state().vi[1], 1, "first MSCAL should execute the first uploaded program");

            uploadVu1Mpg(fx.mem, 0u, makeVuIaddiu(1u, 0u, 2), kVuUpperNop);
            const uint32_t secondMscal = makeVifCmd(0x14u, 0u, 0u);
            fx.mem.processVIF1Data(reinterpret_cast<const uint8_t *>(&secondMscal), sizeof(secondMscal));
            t.Equals(vu1.state().vi[1], 2, "second MSCAL should see the MPG-updated instruction");
        });

        tc.Run("direct VU1 code writes invalidate cached decode", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            VU1Interpreter vu1;
            fx.mem.write64(PS2_VU1_CODE_BASE, packVuInstructionPair(makeVuIaddiu(1u, 0u, 1), kVuUpperNop));
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem, 0u, 0u, 0u, 1u);
            t.Equals(vu1.state().vi[1], 1, "first execution should use the original direct write");

            fx.mem.write64(PS2_VU1_CODE_BASE, packVuInstructionPair(makeVuIaddiu(1u, 0u, 2), kVuUpperNop));
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE, fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem, 0u, 0u, 0u, 1u);
            t.Equals(vu1.state().vi[1], 2, "second execution should rebuild decode after the direct write");
        });

        tc.Run("XGKICK sends a VU memory GIF packet through PATH1", [](TestCase &t)
        {
            PS2Memory mem;
            t.IsTrue(mem.initialize(), "PS2Memory initialize should succeed");

            std::vector<std::vector<uint8_t>> captured;
            mem.setGifPacketCallback([&](const uint8_t *data, uint32_t sizeBytes)
            {
                captured.emplace_back(data, data + sizeBytes);
            });

            std::vector<uint8_t> vram(PS2_GS_VRAM_SIZE, 0u);
            GS gs;
            gs.init(vram.data(), static_cast<uint32_t>(vram.size()), nullptr);

            uint8_t *vuCode = mem.getVU1Code();
            uint8_t *vuData = mem.getVU1Data();
            std::memset(vuCode, 0, PS2_VU1_CODE_SIZE);
            std::memset(vuData, 0, PS2_VU1_DATA_SIZE);

            constexpr uint32_t kLastQw = (PS2_VU1_DATA_SIZE / 16u) - 1u;
            const uint32_t tagOffset = kLastQw * 16u;

            const uint64_t imageTag = makeGifTag(1u, GIF_FMT_IMAGE, 0u, true);
            std::memcpy(vuData + tagOffset, &imageTag, sizeof(imageTag));

            for (uint32_t i = 0; i < 16u; ++i)
            {
                vuData[i] = static_cast<uint8_t>(0xC0u + i);
            }

            const uint32_t lower = makeVuLowerSpecial(0x6Cu, 1u);
            std::memcpy(vuCode + 0u, &lower, sizeof(lower));
            const uint32_t upper = 0u;
            std::memcpy(vuCode + 4u, &upper, sizeof(upper));

            VU1Interpreter vu1;
            vu1.state().vi[1] = static_cast<int32_t>(kLastQw);
            vu1.execute(vuCode,
                        PS2_VU1_CODE_SIZE,
                        vuData,
                        PS2_VU1_DATA_SIZE,
                        gs,
                        &mem,
                        0u,
                        0u,
                        0u,
                        3u);

            t.Equals(captured.size(), static_cast<size_t>(1u), "XGKICK should emit one wrapped GIF packet");
            if (!captured.empty())
            {
                t.Equals(captured[0].size(), static_cast<size_t>(32u), "wrapped packet should include tag plus one qword payload");
                bool payloadOk = true;
                for (uint32_t i = 0; i < 16u; ++i)
                {
                    if (captured[0].size() < 32u || captured[0][16u + i] != static_cast<uint8_t>(0xC0u + i))
                    {
                        payloadOk = false;
                        break;
                    }
                }
                t.IsTrue(payloadOk, "wrapped payload should be copied from start of VU1 memory");
            }
        });

        tc.Run("XGKICK reuses staging storage without leaking an earlier longer packet", [](TestCase &t)
        {
            PS2Memory mem;
            t.IsTrue(mem.initialize(), "initialize memory");
            std::vector<uint8_t> vram(PS2_GS_VRAM_SIZE, 0u);
            GS gs;
            gs.init(vram.data(), static_cast<uint32_t>(vram.size()), nullptr);
            auto *code = mem.getVU1Code();
            auto *data = mem.getVU1Data();
            const uint32_t kick = makeVuLowerSpecial(0x6cu, 1u);
            std::memcpy(code, &kick, 4);
            std::memcpy(code + 4, &kVuUpperNop, 4);
            VU1Interpreter vu;
            constexpr uint32_t start = PS2_VU1_DATA_SIZE - 16;
            uint32_t iteration = 0, loops = 0, received = 0;
            bool matches = true;
            mem.setGifPacketCallback([&](const uint8_t *packet, uint32_t size)
            {
                ++received;
                matches &= size == 16u * (loops + 1u);
                uint64_t tag = 0;
                if (size >= 16) std::memcpy(&tag, packet, 8);
                matches &= tag == makeGifTag(loops, GIF_FMT_IMAGE, 0, true);
                for (uint32_t i = 16; i < size; ++i)
                    matches &= packet[i] == static_cast<uint8_t>(iteration + i * 13u);
            });
            const auto begin = std::chrono::steady_clock::now();
            for (; iteration < 2048; ++iteration)
            {
                loops = iteration % 3 == 0 ? 16 : iteration % 3;
                const uint64_t tag = makeGifTag(loops, GIF_FMT_IMAGE, 0, true);
                std::memset(data + start, 0, 16);
                std::memcpy(data + start, &tag, 8);
                for (uint32_t i = 16; i < 16 * (loops + 1); ++i)
                    data[(start + i) % PS2_VU1_DATA_SIZE] = static_cast<uint8_t>(iteration + i * 13u);
                vu.state().vi[1] = start / 16;
                vu.execute(code, PS2_VU1_CODE_SIZE, data, PS2_VU1_DATA_SIZE,
                           gs, &mem, 0, 0, 0, 2 * (loops + 1));
                matches &= received == iteration + 1;
            }
            std::cout << "XGKICK reuse workload ms=" << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() << '\n';
            t.IsTrue(matches, "every wrapped packet contains only its own tag and payload");
            t.Equals(received, 2048u, "each restarted VU program submits exactly one packet");
            // The public execute API also accepts smaller synthetic memories.
            // Exercise a tag that wraps within its first qword, not only
            // between qwords at the normal 16-KiB boundary.
            std::array<uint8_t, 16> expected{};
            const uint64_t emptyTag = makeGifTag(0, GIF_FMT_IMAGE, 0, true);
            std::memcpy(expected.data(), &emptyTag, 8);
            uint32_t wrappedCount = 0;
            bool wrappedMatches = true;
            mem.setGifPacketCallback([&](const uint8_t *packet, uint32_t size)
            {
                ++wrappedCount;
                wrappedMatches &= size == expected.size() &&
                    std::memcmp(packet, expected.data(), expected.size()) == 0;
            });
            for (uint32_t size : {17u, 31u, 33u, 47u, 63u, 255u})
            {
                std::vector<uint8_t> small(size, 0xa5);
                const uint32_t address = (size - 1) / 16;
                for (uint32_t i = 0; i < expected.size(); ++i)
                    small[(address * 16 + i) % size] = expected[i];
                vu.state().vi[1] = address;
                vu.execute(code, PS2_VU1_CODE_SIZE, small.data(), size, gs, &mem, 0, 0, 0, 2);
            }
            t.IsTrue(wrappedMatches, "byte-exact tag copying across a partial-qword memory boundary");
            t.Equals(wrappedCount, 6u, "every wrapped tag is submitted exactly once");
        });

        tc.Run("XGKICK idle-cycle grouping preserves transfer boundaries and pending stores", [](TestCase &t)
        {
            PS2Memory memory;
            t.IsTrue(memory.initialize(), "initialize memory");
            std::vector<uint8_t> vram(PS2_GS_VRAM_SIZE);
            GS gs; gs.init(vram.data(), static_cast<uint32_t>(vram.size()), nullptr);
            bool equal = true;
            for (uint32_t format : {0u, 1u, 2u})
                for (uint32_t loops : {9u, 192u, 1023u})
                for (bool store : {false, true})
                    for (uint32_t source : {0u, 1023u})
                    {
                        std::array<uint8_t, 16384> input{};
                        const uint64_t empty = makeGifTag(0, GIF_FMT_IMAGE, 0, false);
                        const uint64_t tag = makeGifTag(loops, format, 3, true);
                        const uint32_t payload = format == 0 ? loops * 3 : format == 1 ? (loops * 3 + 1) / 2 : loops;
                        for (uint32_t i = 32; i < (payload + 2) * 16; ++i)
                            input[(source * 16 + i) % input.size()] = static_cast<uint8_t>(i * 13);
                        const auto putTag = [&](unsigned offset, uint64_t value) {
                            for (unsigned byte = 0; byte < 8; ++byte)
                                input[(source * 16 + offset + byte) % input.size()] = uint8_t(value >> (byte * 8));
                        };
                        putTag(0, empty); putTag(16, tag);
                        auto referenceData = input, groupedData = input;
                        VU1Interpreter reference, grouped;
                        using Event = std::pair<uint64_t, std::vector<uint8_t>>;
                        std::vector<Event> expected, actual;
                        VU1ArithmeticTestAccess::beginTransfer(reference, referenceData.data(), referenceData.size(), gs, memory, source, store);
                        VU1ArithmeticTestAccess::beginTransfer(grouped, groupedData.data(), groupedData.size(), gs, memory, source, store);
                        for (uint64_t offset : {0ull, 1ull, 2ull, 3ull, 7ull, 31ull, 100ull, 333ull, 4095ull, 8192ull})
                        {
                            memory.setGifPacketCallback([&](const uint8_t *data, uint32_t size) {
                                expected.emplace_back(reference.state().cycles, std::vector<uint8_t>(data, data + size));
                            });
                            VU1ArithmeticTestAccess::advanceTransfer(reference, 37 + offset, true);
                            memory.setGifPacketCallback([&](const uint8_t *data, uint32_t size) {
                                actual.emplace_back(grouped.state().cycles, std::vector<uint8_t>(data, data + size));
                            });
                            VU1ArithmeticTestAccess::advanceTransfer(grouped, 37 + offset, false);
                            equal &= VU1ArithmeticTestAccess::transferEqual(reference, grouped) &&
                                referenceData == groupedData && expected == actual;
                        }
                        equal &= actual.size() == 1 && actual[0].first == 37 + 2 * (payload + 2) - 1 &&
                            actual[0].second.size() == (payload + 2) * 16;
                    }
            t.IsTrue(equal, "partial budgets, tag chaining, formats, wrapping, pending stores and exact callback cycle match original stepping");
            if (const char *bench = std::getenv("PS2_VU_TRANSFER_BENCH"); bench && std::strcmp(bench, "1") == 0)
            {
                std::array<uint8_t, 16384> data{};
                const uint64_t tag = makeGifTag(192, GIF_FMT_IMAGE, 0, true);
                std::memcpy(data.data(), &tag, sizeof(tag));
                VU1Interpreter vu;
                uint64_t received = 0;
                memory.setGifPacketCallback([&](const uint8_t *, uint32_t size) { received += size; });
                for (bool reference : {true, false, true, false})
                {
                    const auto start = std::chrono::steady_clock::now();
                    for (unsigned i = 0; i < 20000; ++i)
                    {
                        VU1ArithmeticTestAccess::beginTransfer(vu, data.data(), data.size(), gs, memory, 0, false);
                        VU1ArithmeticTestAccess::advanceTransfer(vu, 37 + 385, reference);
                    }
                    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
                    std::cout << "\ntransfer reference=" << reference << " us/20000=" << elapsed << '\n';
                }
                t.Equals(received, uint64_t(4) * 20000 * 193 * 16, "benchmark transfers retain all bytes");
            }
        });

        tc.Run("XGKICK observes stores committed before a future PATH1 qword", [](TestCase &t)
        {
            PS2Memory mem;
            t.IsTrue(mem.initialize(), "PS2Memory initialize should succeed");

            std::vector<std::vector<uint8_t>> captured;
            mem.setGifPacketCallback([&](const uint8_t *packet, uint32_t sizeBytes)
            {
                captured.emplace_back(packet, packet + sizeBytes);
            });

            std::vector<uint8_t> vram(PS2_GS_VRAM_SIZE, 0u);
            GS gs;
            gs.init(vram.data(), static_cast<uint32_t>(vram.size()), nullptr);

            uint8_t *code = mem.getVU1Code();
            uint8_t *data = mem.getVU1Data();
            std::memset(code, 0, PS2_VU1_CODE_SIZE);
            std::memset(data, 0xFF, PS2_VU1_DATA_SIZE);

            const uint64_t imageTag = makeGifTag(1u, GIF_FMT_IMAGE, 0u, true);
            std::memset(data, 0, 16u);
            std::memcpy(data, &imageTag, sizeof(imageTag));
            writeVuInstructionPair(
                code, 0u,
                makeVuLowerSpecial(0x6Cu, 1u),
                kVuUpperNop);
            writeVuInstructionPair(
                code, 8u,
                makeVuSq(0xFu, 4u, 2u, 0),
                kVuUpperNop);
            writeVuInstructionPair(code, 16u, 0u, kVuUpperNop);

            VU1Interpreter vu1;
            vu1.state().vi[1] = 0;
            vu1.state().vi[2] = 1;
            const float replacement[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            std::memcpy(vu1.state().vf[4], replacement, sizeof(replacement));
            vu1.execute(code, PS2_VU1_CODE_SIZE,
                        data, PS2_VU1_DATA_SIZE, gs, &mem,
                        0u, 0u, 0u, 3u);

            t.Equals(captured.size(), static_cast<size_t>(1u),
                     "PATH1 should finish after consuming the updated payload");
            if (!captured.empty())
            {
                t.IsTrue(captured[0].size() >= 32u &&
                             std::memcmp(captured[0].data() + 16u,
                                         replacement,
                                         sizeof(replacement)) == 0,
                         "XGKICK must read each qword in its transfer cycle");
            }
        });

        tc.Run("a second XGKICK stalls until the active PATH1 transfer completes", [](TestCase &t)
        {
            PS2Memory mem;
            t.IsTrue(mem.initialize(), "PS2Memory initialize should succeed");

            std::vector<std::vector<uint8_t>> captured;
            mem.setGifPacketCallback([&](const uint8_t *packet, uint32_t sizeBytes)
            {
                captured.emplace_back(packet, packet + sizeBytes);
            });

            std::vector<uint8_t> vram(PS2_GS_VRAM_SIZE, 0u);
            GS gs;
            gs.init(vram.data(), static_cast<uint32_t>(vram.size()), nullptr);
            uint8_t *code = mem.getVU1Code();
            uint8_t *data = mem.getVU1Data();
            std::memset(code, 0, PS2_VU1_CODE_SIZE);
            std::memset(data, 0, PS2_VU1_DATA_SIZE);

            const uint64_t imageTag = makeGifTag(1u, GIF_FMT_IMAGE, 0u, true);
            std::memcpy(data + 0u, &imageTag, sizeof(imageTag));
            std::memcpy(data + 32u, &imageTag, sizeof(imageTag));
            std::memset(data + 16u, 0x11, 16u);
            std::memset(data + 48u, 0x22, 16u);
            writeVuInstructionPair(
                code, 0u,
                makeVuLowerSpecial(0x6Cu, 1u),
                kVuUpperNop);
            writeVuInstructionPair(
                code, 8u,
                makeVuLowerSpecial(0x6Cu, 2u),
                kVuUpperNop);
            writeVuInstructionPair(code, 16u, 0u, kVuUpperNop);
            writeVuInstructionPair(code, 24u, 0u, kVuUpperNop);

            VU1Interpreter vu1;
            vu1.state().vi[1] = 0;
            vu1.state().vi[2] = 2;
            vu1.execute(code, PS2_VU1_CODE_SIZE,
                        data, PS2_VU1_DATA_SIZE, gs, &mem,
                        0u, 0u, 0u, 6u);

            t.Equals(captured.size(), static_cast<size_t>(2u),
                     "both PATH1 transfers should complete in issue order");
            if (captured.size() == 2u)
            {
                t.IsTrue(captured[0].size() >= 32u && captured[0][16u] == 0x11u,
                         "the first XGKICK payload should be delivered first");
                t.IsTrue(captured[1].size() >= 32u && captured[1][16u] == 0x22u,
                         "the stalled XGKICK should retain its own source address");
            }
            t.Equals(vu1.state().cycles, static_cast<uint64_t>(6u),
                     "XGKICK resource stalls should consume VU cycles");
        });

        tc.Run("synthetic Code Veronica text packet preserves black-frame PATH1 data", [](TestCase &t)
        {
            PS2Memory mem;
            t.IsTrue(mem.initialize(), "PS2Memory initialize should succeed");

            std::vector<std::vector<uint8_t>> captured;
            mem.setGifPacketCallback([&](const uint8_t *data, uint32_t sizeBytes)
            {
                captured.emplace_back(data, data + sizeBytes);
            });

            std::vector<uint8_t> vram(PS2_GS_VRAM_SIZE, 0u);
            GS gs;
            gs.init(vram.data(), static_cast<uint32_t>(vram.size()), nullptr);

            uint8_t *code = mem.getVU1Code();
            uint8_t *data = mem.getVU1Data();
            std::memset(code, 0, PS2_VU1_CODE_SIZE);
            std::memset(data, 0, PS2_VU1_DATA_SIZE);

            const uint64_t imageTag = makeGifTag(1u, GIF_FMT_IMAGE, 0u, true);
            std::memcpy(data, &imageTag, sizeof(imageTag));
            writeVuInstructionPair(
                code, 0u, 0u,
                makeVuUpper(0x28u, 0xFu, 3u, 2u, 4u));
            writeVuInstructionPair(
                code, 8u,
                makeVuSq(0xFu, 4u, 2u, 0),
                kVuUpperNop);
            writeVuInstructionPair(
                code, 16u,
                makeVuLowerSpecial(0x6Cu, 1u),
                kVuUpperNop);

            VU1Interpreter vu1;
            vu1.state().vi[1] = 0;
            vu1.state().vi[2] = 1;
            const float a[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            const float b[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            std::memcpy(vu1.state().vf[2], a, sizeof(a));
            std::memcpy(vu1.state().vf[3], b, sizeof(b));

            vu1.execute(code, PS2_VU1_CODE_SIZE,
                        data, PS2_VU1_DATA_SIZE, gs, &mem,
                        0u, 0u, 0u, 10u);

            t.Equals(captured.size(), static_cast<size_t>(1u),
                     "the synthetic scene should emit exactly one PATH1 packet");
            if (!captured.empty())
            {
                const float expected[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                t.Equals(captured[0].size(), static_cast<size_t>(32u),
                         "text regression packet should contain one image qword");
                t.IsTrue(captured[0].size() >= 32u &&
                             std::memcmp(captured[0].data() + 16u,
                                         expected,
                                         sizeof(expected)) == 0,
                         "PATH1 must observe the post-FMAC store, not stale blue/magenta data");
            }
        });

        tc.Run("MSCAL can start a VU1 XGKICK program and update GS VRAM", [](TestCase &t)
        {
            PS2Memory mem;
            t.IsTrue(mem.initialize(), "PS2Memory initialize should succeed");

            GS gs;
            gs.init(mem.getGSVRAM(), static_cast<uint32_t>(PS2_GS_VRAM_SIZE), &mem.gs());
            GifArbiter arbiter([&](const uint8_t *data, uint32_t sizeBytes)
            {
                gs.processGIFPacket(data, sizeBytes);
            });
            mem.setGifArbiter(&arbiter);

            const uint64_t bitblt =
                (static_cast<uint64_t>(0u) << 0) |
                (static_cast<uint64_t>(1u) << 16) |
                (static_cast<uint64_t>(0u) << 24) |
                (static_cast<uint64_t>(0u) << 32) |
                (static_cast<uint64_t>(1u) << 48) |
                (static_cast<uint64_t>(0u) << 56);
            gs.writeRegister(GS_REG_BITBLTBUF, bitblt);
            gs.writeRegister(GS_REG_TRXPOS, 0ull);
            gs.writeRegister(GS_REG_TRXREG, (4ull << 0) | (1ull << 32));
            gs.writeRegister(GS_REG_TRXDIR, 0ull);

            uint8_t *vuCode = mem.getVU1Code();
            uint8_t *vuData = mem.getVU1Data();
            std::memset(vuCode, 0, PS2_VU1_CODE_SIZE);
            std::memset(vuData, 0, PS2_VU1_DATA_SIZE);

            const uint32_t lower = makeVuLowerSpecial(0x6Cu, 0u);
            std::memcpy(vuCode + 0u, &lower, sizeof(lower));
            const uint32_t upper = 0u;
            std::memcpy(vuCode + 4u, &upper, sizeof(upper));

            const uint64_t gifTag = makeGifTag(1u, GIF_FMT_IMAGE, 0u, true);
            std::memcpy(vuData + 0u, &gifTag, sizeof(gifTag));
            const uint64_t tagHi = 0u;
            std::memcpy(vuData + 8u, &tagHi, sizeof(tagHi));
            for (uint32_t i = 0; i < 16u; ++i)
            {
                vuData[16u + i] = static_cast<uint8_t>(0x90u + i);
            }

            VU1Interpreter vu1;
            mem.setVu1MscalCallback([&](uint32_t startPC, uint32_t top, uint32_t itop)
            {
                vu1.execute(vuCode,
                            PS2_VU1_CODE_SIZE,
                            vuData,
                            PS2_VU1_DATA_SIZE,
                            gs,
                            &mem,
                            startPC,
                            top,
                            itop,
                            3u);
            });

            const uint32_t mscalCmd = makeVifCmd(0x14u, 0u, 0u);
            mem.processVIF1Data(reinterpret_cast<const uint8_t *>(&mscalCmd), sizeof(mscalCmd));

            const uint8_t *vramOut = mem.getGSVRAM();
            bool imageOk = true;
            for (uint32_t x = 0; x < 4u && imageOk; ++x)
            {
                const uint32_t off = GSPSMCT32::addrPSMCT32(0u, 1u, x, 0u);
                for (uint32_t c = 0; c < 4u; ++c)
                {
                    if (vramOut[off + c] != static_cast<uint8_t>(0x90u + x * 4u + c))
                    {
                        imageOk = false;
                        break;
                    }
                }
            }
            t.IsTrue(imageOk, "MSCAL-triggered XGKICK should route PATH1 packet into GS VRAM");
        });

        tc.Run("standalone VU1 code honors the nullable PS2Memory API", [](TestCase &t)
        {
            std::vector<uint8_t> code(8u, 0u);
            std::vector<uint8_t> data(16u, 0u);
            std::vector<uint8_t> vram(PS2_GS_VRAM_SIZE, 0u);
            GS gs;
            gs.init(vram.data(), static_cast<uint32_t>(vram.size()), nullptr);

            VU1Interpreter vu1;
            vu1.execute(code.data(), static_cast<uint32_t>(code.size()),
                        data.data(), static_cast<uint32_t>(data.size()),
                        gs, nullptr, 0u, 0u, 0u, 1u);

            t.Equals(vu1.state().pc, 0u,
                     "external code should execute and wrap without dereferencing a null memory tracker");
        });

        tc.Run("VU1 status-immediate ops decode IMM12 and their target VI", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(fx.code, 0u,
                                   makeVuFlagImmediate(0x14u, 5u, 0x812u),
                                   kVuUpperNop);
            writeVuInstructionPair(fx.code, 8u,
                                   makeVuFlagImmediate(0x16u, 6u, 0x810u),
                                   kVuUpperNop);
            writeVuInstructionPair(fx.code, 16u,
                                   makeVuFlagImmediate(0x17u, 7u, 0x040u),
                                   kVuUpperNop);

            VU1Interpreter vu1;
            vu1.state().status = 0x812u;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 3u);

            t.Equals(vu1.state().vi[5], 1,
                     "FSEQ should compare all 12 immediate bits and write IT");
            t.Equals(vu1.state().vi[6], 0x810,
                     "FSAND should return the masked 12-bit status in IT");
            t.Equals(vu1.state().vi[7], 0x852,
                     "FSOR should return the 12-bit OR value rather than a boolean");
            t.Equals(vu1.state().vi[1], 0,
                     "status-immediate ops should not hardcode VI1");
        });

        tc.Run("VU1 FSSET enters the four-cycle flag pipeline", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(fx.code, 0u,
                                   makeVuFlagImmediate(0x15u, 0u, 0xA80u),
                                   kVuUpperNop);

            VU1Interpreter vu1;
            vu1.state().status = 0x015u;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 3u);
            t.Equals(vu1.state().status, 0x015u,
                     "FSSET should not be visible before four cycles elapse");

            vu1.resume(fx.code, PS2_VU1_CODE_SIZE,
                       fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                       0u, 0u, 1u);
            t.Equals(vu1.state().status, 0xA95u,
                     "FSSET should replace sticky bits while preserving current and D/I bits");
        });

        tc.Run("VU1 has one flag pipeline and FSSET wins a same-pair conflict", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(fx.code, 0u,
                                   makeVuFlagImmediate(0x15u, 0u, 0xA80u),
                                   makeVuUpper(0x28u, 0xAu, 2u, 1u, 3u));
            for (uint32_t pc = 8u; pc <= 32u; pc += 8u)
                writeVuInstructionPair(fx.code, pc, 0u, kVuUpperNop);

            VU1Interpreter vu1;
            vu1.state().vf[1][0] = 1.0f;
            vu1.state().vf[1][2] = -3.0f;
            vu1.state().vf[2][0] = -1.0f;
            vu1.state().vf[2][2] = 1.0f;

            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 5u);

            t.Equals(vu1.state().mac, 0x28u,
                     "same-pair FSSET should suppress only STATUS, not the upper MAC result");
            t.Equals(vu1.state().status, 0xA80u,
                     "the single runtime pipeline should commit FSSET sticky bits");
        });

        tc.Run("VU1 FMAC flags respect destination lanes and become visible after four cycles", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(fx.code, 0u, 0u,
                                   makeVuUpper(0x28u, 0xAu, 2u, 1u, 3u));
            writeVuInstructionPair(fx.code, 8u,
                                   makeVuFlagRegister(0x18u, 6u, 7u),
                                   kVuUpperNop);
            writeVuInstructionPair(fx.code, 16u,
                                   0u,
                                   kVuUpperNop);
            writeVuInstructionPair(fx.code, 24u,
                                   0u,
                                   kVuUpperNop);
            writeVuInstructionPair(fx.code, 32u,
                                   makeVuFlagRegister(0x1Au, 4u, 5u),
                                   kVuUpperNop);

            VU1Interpreter vu1;
            vu1.state().vf[1][0] = 1.0f;
            vu1.state().vf[1][2] = -3.0f;
            vu1.state().vf[2][0] = -1.0f;
            vu1.state().vf[2][2] = 1.0f;
            vu1.state().vi[5] = 0xFFFF;
            vu1.state().vi[7] = 0;

            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 3u);

            t.Equals(vu1.state().mac, 0u,
                     "FMAC flags should remain hidden before four cycles elapse");
            t.Equals(vu1.state().vi[6], 1,
                     "FMEQ before the commit cycle should observe the old MAC flags");

            vu1.resume(fx.code, PS2_VU1_CODE_SIZE,
                       fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                       0u, 0u, 2u);

            t.Equals(vu1.state().mac, 0x28u,
                     "ADD.xz should report zero on x and sign on z only");
            t.Equals(vu1.state().status, 0xC3u,
                     "FMAC commit should update current Z/S and accumulate their sticky bits");
            t.Equals(vu1.state().vi[4], 0x28,
                      "FMAND on the commit cycle should observe the new MAC flags");
        });

        tc.Run("VU1 CLIP and FCGET share the four-cycle flag timeline", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(
                fx.code, 0u, 0u,
                makeVuUpperSpecial(0x1Fu, 0u, 2u, 1u));
            writeVuInstructionPair(
                fx.code, 8u,
                makeVuFlagRegister(0x1Cu, 3u, 0u),
                kVuUpperNop);
            writeVuInstructionPair(fx.code, 16u, 0u, kVuUpperNop);
            writeVuInstructionPair(fx.code, 24u, 0u, kVuUpperNop);
            writeVuInstructionPair(
                fx.code, 32u,
                makeVuFlagRegister(0x1Cu, 4u, 0u),
                kVuUpperNop);

            VU1Interpreter vu1;
            vu1.state().vf[1][0] = 2.0f;
            vu1.state().vf[2][3] = 1.0f;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 5u);

            t.Equals(vu1.state().vi[3], 0,
                     "FCGET before cycle four should observe the previous CLIP value");
            t.Equals(vu1.state().vi[4], 1,
                     "FCGET on cycle four should observe the committed +X CLIP bit");
            t.Equals(vu1.state().clip, 1u,
                     "CLIP should shift and commit the six new comparison bits");
        });

        tc.Run("VU1 FMAC normalizes overflow and underflow before writing results", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(fx.code, 0u, 0u,
                                   makeVuUpper(0x2Au, 0xFu, 2u, 1u, 3u));

            VU1Interpreter vu1;
            vu1.state().vf[1][0] = std::numeric_limits<float>::max();
            vu1.state().vf[1][1] = std::numeric_limits<float>::min();
            vu1.state().vf[1][2] = -2.0f;
            vu1.state().vf[1][3] = 0.0f;
            vu1.state().vf[2][0] = 2.0f;
            vu1.state().vf[2][1] = 0.5f;
            vu1.state().vf[2][2] = 1.0f;
            vu1.state().vf[2][3] = 1.0f;

            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 5u);

            t.Equals(vu1.state().mac, 0x8425u,
                     "MUL should report x overflow, y underflow+zero, z sign and w zero");
            t.Equals(vu1.state().status, 0x3CFu,
                     "current and sticky status should summarize Z/S/U/O");
            t.Equals(vu1.state().vf[3][0], std::numeric_limits<float>::max(),
                     "overflow should clamp to the largest finite VU value");
            t.Equals(vu1.state().vf[3][1], 0.0f,
                     "underflow should flush to signed zero before writeback");
        });

        tc.Run("FMAC product contributes Z/S/U/O sticky flags", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(
                fx.code, 0u, 0u,
                makeVuUpper(0x29u, 0x8u, 2u, 1u, 3u)); // MADD.x

            VU1Interpreter vu1;
            vu1.state().acc[0] = 1.0f;
            vu1.state().vf[1][0] = std::numeric_limits<float>::min();
            vu1.state().vf[2][0] = 0.5f;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 5u);

            t.Equals(vu1.state().vf[3][0], 1.0f,
                     "the accumulated FMAC result should remain normal");
            t.Equals(vu1.state().mac, 0u,
                     "MAC flags should describe the final accumulated value");
            t.Equals(vu1.state().status, 0x140u,
                     "the underflowing product should set sticky Z and U");
        });

        tc.Run("reserved opcodes stop before executing or corrupting state", [](TestCase &t)
        {
            Vu1Fixture fx;
            t.IsTrue(fx.initialize(), "VU1 fixture should initialize");

            writeVuInstructionPair(fx.code, 0u, 0u, 0x30u);
            writeVuInstructionPair(
                fx.code, 8u, makeVuIaddiu(1u, 0u, 7),
                kVuUpperNop);

            VU1Interpreter vu1;
            vu1.execute(fx.code, PS2_VU1_CODE_SIZE,
                        fx.data, PS2_VU1_DATA_SIZE, fx.gs, &fx.mem,
                        0u, 0u, 0u, 8u);

            t.Equals(vu1.state().cycles, static_cast<uint64_t>(0u),
                     "reserved opcode should stop before consuming its issue cycle");
            t.Equals(vu1.state().pc, 0u,
                     "reserved opcode should retain the diagnostic PC");
            t.Equals(vu1.state().vi[1], 0,
                     "instruction following a reserved opcode must not execute");
        });
    });
}
