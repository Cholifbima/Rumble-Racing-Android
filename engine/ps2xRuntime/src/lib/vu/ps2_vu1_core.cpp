#include "runtime/ps2_vu1.h"
#include "runtime/gs/ps2_gif_arbiter.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ps2_memory.h"
#include "ps2_vu1_detail.h"
namespace rumble_vu { void printMatches(); }
#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#define RR_VU_SSE 1
#elif defined(USE_SSE2NEON)
#include "sse2neon.h"
#define RR_VU_SSE 1
#endif

// local speed-up (2026-12): VF, VI and ACC results are written when their
// instruction issues. Every reader stalls on m_vfReady/m_viReady/m_accReady, so
// the earlier write cannot be observed. Former members keep the class layout:
// m_nextWriteSequence = cycle at which the last register write completes,
// m_flagSlots = entries in the flag FIFO, m_vfSlots = its first entry.
#include "rumble_vu_native.h"

#include <algorithm>
#include <bit>
#include <atomic>
#include <chrono>
#include <cfenv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <ps2_log.h>

// Optional debugger-readable aggregate, bounded by the two microcode memories.
// Contains no instructions or game data. Counts completed execute/resume calls,
// not sampled PCs. Host time includes GIF submission and renderer backpressure.
namespace ps2_vu_diagnostics
{
    struct RunProfileRow
    {
        std::atomic<uint64_t> executeCalls{0}, resumeCalls{0};
        std::atomic<uint64_t> guestCycles{0}, hostNanoseconds{0};
        std::atomic<uint64_t> lastExitPc{0};
    };
    std::array<RunProfileRow, 4096> runProfile;
    struct NativeStageRow
    {
        std::atomic<uint64_t> pcPlusOne{0}, prepareCalls{0}, prepareNanoseconds{0};
        std::atomic<uint64_t> applyCalls{0}, applyNanoseconds{0};
    };
    // Opt-in aggregate only: 640 bytes, no packets or per-call history.
    std::array<NativeStageRow, 16> nativeStages;
    std::atomic<uint64_t> nativeStageOverflow{0};
    // Reversible debugger A/B switch. Both paths implement the same arithmetic;
    // changing this does not alter guest state, clock rate or instruction timing.
    // 0: merged execution, 1: original execution/flags, 2: previous combined flags.
    std::atomic<uint32_t> fmacReferenceMode{0};
}

namespace
{
    class ProfileNativeStages
    {
        using Clock = std::chrono::steady_clock;
        ps2_vu_diagnostics::NativeStageRow *row = nullptr;
        Clock::time_point start;
        bool applying = false;
        void finish()
        {
            if (!row) return;
            const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
            (applying ? row->applyNanoseconds : row->prepareNanoseconds).fetch_add(ns, std::memory_order_relaxed);
            (applying ? row->applyCalls : row->prepareCalls).fetch_add(1, std::memory_order_relaxed);
        }
    public:
        explicit ProfileNativeStages(uint32_t pc)
        {
            static const bool enabled = [] {
                const char *value = std::getenv("PS2_VU_STAGE_PROFILE");
                return value && std::strcmp(value, "1") == 0;
            }();
            if (!enabled) return;
            const uint64_t key = uint64_t(pc) + 1;
            for (auto &candidate : ps2_vu_diagnostics::nativeStages)
            {
                uint64_t found = candidate.pcPlusOne.load(std::memory_order_relaxed);
                if (!found && candidate.pcPlusOne.compare_exchange_strong(found, key)) found = key;
                if (found == key)
                {
                    row = &candidate;
                    start = Clock::now();
                    return;
                }
            }
            ++ps2_vu_diagnostics::nativeStageOverflow;
        }
        void beginApplication()
        {
            if (!row) return;
            finish();
            applying = true;
            start = Clock::now();
        }
        ~ProfileNativeStages() { finish(); }
    };

    class ProfileVuRun
    {
        using Clock = std::chrono::steady_clock;
        ps2_vu_diagnostics::RunProfileRow *row = nullptr;
        Clock::time_point start;
        uint64_t initialCycle = 0;
        const uint64_t &cycle;
        const VU1State &state;
        bool resumed;
    public:
        ProfileVuRun(VU1Interpreter::Unit unit, bool isResume,
                     const uint64_t &currentCycle, const VU1State &currentState)
            : cycle(currentCycle), state(currentState), resumed(isResume)
        {
            static const bool enabled = [] {
                const char *value = std::getenv("PS2_VU_PROFILE");
                return value && std::strcmp(value, "1") == 0;
            }();
            if (!enabled || (state.pc & 7u) || state.pc >= 16384u)
                return;
            const uint32_t index = (unit == VU1Interpreter::Unit::VU1 ? 2048u : 0u) + state.pc / 8u;
            row = &ps2_vu_diagnostics::runProfile[index];
            initialCycle = cycle;
            start = Clock::now();
        }
        ~ProfileVuRun()
        {
            if (!row) return;
            const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
            row->guestCycles.fetch_add(cycle - initialCycle, std::memory_order_relaxed);
            row->hostNanoseconds.fetch_add(static_cast<uint64_t>(elapsed), std::memory_order_relaxed);
            row->lastExitPc.store(state.pc, std::memory_order_relaxed);
            (resumed ? row->resumeCalls : row->executeCalls).fetch_add(1, std::memory_order_relaxed);
            static std::atomic<uint64_t> lastDump{0};
            const uint64_t now = std::chrono::duration_cast<std::chrono::seconds>(Clock::now().time_since_epoch()).count();
            if (now / 5 != lastDump.exchange(now / 5))
            {
                for (size_t i = 0; i < ps2_vu_diagnostics::runProfile.size(); ++i)
                {
                    auto &r = ps2_vu_diagnostics::runProfile[i];
                    const uint64_t ns = r.hostNanoseconds.exchange(0);
                    if (ns > 20000000u)
                        std::fprintf(stderr, "%c[vuprof] pc %zx exec %llu resume %llu cycles %llu ms %llu exit %llx%c", 10, i % 2048 * 8,
                            (unsigned long long)r.executeCalls.exchange(0), (unsigned long long)r.resumeCalls.exchange(0),
                            (unsigned long long)r.guestCycles.exchange(0), (unsigned long long)(ns / 1000000), (unsigned long long)r.lastExitPc.load(), 10);
                }
                rumble_vu::printMatches();
                for (auto &r : ps2_vu_diagnostics::nativeStages)
                    if (r.pcPlusOne.load())
                        std::fprintf(stderr, "[vunative] pc %llx prepare %llu ms %llu apply %llu ms %llu%c", (unsigned long long)r.pcPlusOne.load() - 1,
                            (unsigned long long)r.prepareCalls.exchange(0), (unsigned long long)(r.prepareNanoseconds.exchange(0) / 1000000),
                            (unsigned long long)r.applyCalls.exchange(0), (unsigned long long)(r.applyNanoseconds.exchange(0) / 1000000), 10);
            }
        }
    };

    template<class T, size_t N>
    T *claimPipelineSlot(std::array<T, N> &entries, uint32_t &occupied)
    {
        static_assert(N < 32);
        const uint32_t available = ~occupied & ((1u << N) - 1u);
        if (!available) return nullptr;
        const uint32_t index = std::countr_zero(available);
        occupied |= 1u << index;
        return &entries[index];
    }

    void resetXgkickTransfer(auto &transfer)
    {
        // Only copiedBytes/totalBytes are ever consumed. Each transferred
        // qword overwrites its staging bytes before parsing or submission.
        // Keep the buffer allocation; clearing 64 KiB for every kick is waste.
        transfer.sourceAddress = transfer.totalBytes = transfer.copiedBytes = 0;
        transfer.currentTagEnd = transfer.cycleCredit = 0;
        transfer.issueCycle = 0;
        transfer.active = transfer.currentTagEop = false;
    }

    bool traceVuTransfers()
    {
        static const bool enabled = [] {
            const char *value = std::getenv("PS2_VU_TRANSFER_TRACE");
            return value && std::strcmp(value, "1") == 0;
        }();
        return enabled;
    }
    // Optional bounded provenance for VU1 data stores, independent of game addresses.
    // No frame capture or file export; only the first transfer failures are logged.
    struct VuStoreTrace
    {
        std::array<uint32_t, 4> pc{}, value{};
        std::array<uint64_t, 4> cycle{};
    };
    struct VuTransferTrace
    {
        const void *owner = nullptr;
        std::array<VuStoreTrace, 1024> stores{};
        VuStoreTrace header;
        uint32_t issuePc = 0;
        uint64_t issueLo = 0, issueHi = 0;
    };
    thread_local VuTransferTrace vuTransferTrace;

    constexpr uint8_t laneForComponent(uint32_t component)
    {
        return static_cast<uint8_t>(1u << (3u - component));
    }
}

constexpr void VU1Interpreter::addVfRead(InstructionUsage &usage, uint8_t reg, uint8_t lanes)
{
    if (lanes == 0u)
        return;
    for (uint32_t index = 0; index < usage.vfReadCount; ++index)
    {
        if (usage.vfRead[index].reg == reg)
        {
            usage.vfRead[index].lanes |= lanes;
            return;
        }
    }
    if (usage.vfReadCount < usage.vfRead.size())
        usage.vfRead[usage.vfReadCount++] = {reg, lanes};
}

constexpr void VU1Interpreter::addVfWrite(InstructionUsage &usage, uint8_t reg, uint8_t lanes)
{
    if (reg == 0u || lanes == 0u)
        return;
    if (usage.vfWrite.reg == 0u)
        usage.vfWrite = {reg, lanes};
    else if (usage.vfWrite.reg == reg)
        usage.vfWrite.lanes |= lanes;
}

uint8_t VU1Interpreter::vfReadLanes(const InstructionUsage &usage, uint8_t reg)
{
    for (uint32_t index = 0; index < usage.vfReadCount; ++index)
    {
        if (usage.vfRead[index].reg == reg)
            return usage.vfRead[index].lanes;
    }
    return 0u;
}

VU1Interpreter::VU1Interpreter(Unit unit)
    : m_unit(unit)
{
    reset();
}

void VU1Interpreter::resetScheduler()
{
    // Slot masks track every valid entry. Drained queues already have no
    // readable payload; reclaiming a slot initializes it before use. Avoid
    // clearing inactive storage on every microprogram entry, but still cancel
    // all pending writes on reset. Readiness/sequence scoreboards reset below.
    if (m_flagSlots) m_flagPipeline = {};
    m_fdiv = {};
    if (m_efuSlots) m_efu = {};
    if (m_storeSlots) m_storePipeline = {};
    m_flagSlots = m_efuSlots = m_storeSlots = 0;
    m_vfSlots = 0;
    resetXgkickTransfer(m_xgkick);
    // local: scoreboard cycles that already passed cannot stall anything.
    if (m_nextWriteSequence > m_cycle || m_cycle == 0)
    {
        m_vfReady = {};
        m_viReady = {};
        m_accReady = {};
    }
    m_nativeRegistersReady = true;
    m_nextWriteSequence = 0;
    m_efuResourceReady = 0;
    m_workingClip = m_state.clip;
    m_viBranchBackupValue = 0;
    m_viBranchBackupReg = 0;
    m_viBranchBackupValid = false;
    m_stopRequested = false;
    m_pendingHaltD = false;
    m_pendingHaltT = false;
}

void VU1Interpreter::reset()
{
    std::memset(&m_state, 0, sizeof(m_state));
    m_state.vf[0][3] = 1.0f;
    m_state.q = 1.0f;
    m_state.r = 0x3F800000u;
    m_cycle = 0;
    resetScheduler();
}

float VU1Interpreter::normalizeResult(float value, uint32_t &laneFlags) const
{
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32_t sign = bits & 0x80000000u;
    const uint32_t magnitude = bits & 0x7FFFFFFFu;
    const uint32_t exponent = (bits >> 23) & 0xFFu;

    laneFlags = sign != 0u ? 0x2u : 0u;
    if (magnitude == 0u)
    {
        laneFlags |= 0x1u;
    }
    else if (exponent == 0u)
    {
        laneFlags |= 0x5u;
        bits = sign;
    }
    else if (exponent == 0xFFu)
    {
        laneFlags |= 0x8u;
        bits = sign | 0x7F7FFFFFu;
    }

    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

uint32_t VU1Interpreter::microAddressMask() const
{
    return m_unit == Unit::VU1 ? 0x3FFFu : 0x0FFFu;
}

int32_t VU1Interpreter::readBranchVi(uint8_t reg) const
{
    if (reg == 0u)
        return 0;
    if (m_viBranchBackupValid &&
        m_viBranchBackupReg == reg)
    {
        return m_viBranchBackupValue;
    }
    return m_state.vi[reg];
}

void VU1Interpreter::recordViWriteForBranch(uint8_t reg, int32_t oldValue)
{
    if (reg == 0u)
        return;
    m_viBranchBackupValue = oldValue;
    m_viBranchBackupReg = reg;
    m_viBranchBackupValid = true;
}

void VU1Interpreter::applyDest(float *dst, const float *result, uint8_t dest)
{
    if (dest & 0x8u)
        dst[0] = result[0];
    if (dest & 0x4u)
        dst[1] = result[1];
    if (dest & 0x2u)
        dst[2] = result[2];
    if (dest & 0x1u)
        dst[3] = result[3];
}

void VU1Interpreter::applyDestAcc(const float *result, uint8_t dest)
{
    applyDest(m_state.acc, result, dest);
}

void VU1Interpreter::normalizeFmacResult(float *result, uint8_t dest,
                                         uint8_t laneFlags[4])
{
    for (uint32_t component = 0; component < 4u; ++component)
    {
        laneFlags[component] = 0u;
        if ((dest & laneForComponent(component)) == 0u)
            continue;

        double exactResult = 0.0L;
        if (calculateFmacExactResult(component, exactResult))
        {
            laneFlags[component] = normalizeFmacExactResult(result[component], exactResult);
            continue;
        }

        uint32_t flags = 0u;
        result[component] = normalizeResult(result[component], flags);
        laneFlags[component] = static_cast<uint8_t>(flags);
    }
}

bool VU1Interpreter::calculateFmacExactResult(uint32_t component,
                                               double &result) const
{
    const uint32_t upper = m_currentUpperInstruction;
    const uint8_t op = static_cast<uint8_t>(upper & 0x3Fu);
    const uint8_t special = op >= 0x3Cu
                                ? static_cast<uint8_t>((upper & 3u) | ((upper >> 4) & 0x7Cu))
                                : 0xFFu;
    const uint8_t fs = FS(upper);
    const uint8_t ft = FT(upper);

    const auto operand = [this](float value)
    {
        return static_cast<double>(normalizeOperand(value));
    };
    const auto vs = [&](uint32_t lane)
    {
        return operand(m_state.vf[fs][lane]);
    };
    const auto vt = [&](uint32_t lane)
    {
        return operand(m_state.vf[ft][lane]);
    };
    const auto acc = [&](uint32_t lane)
    {
        return operand(m_state.acc[lane]);
    };

    // Normalize scalar operands only in instructions that actually read them.

    if (op < 0x3Cu)
    {
        if (op <= 0x03u)
            result = vs(component) + vt(op & 3u);
        else if (op <= 0x07u)
            result = vs(component) - vt(op & 3u);
        else if (op <= 0x0Bu)
            result = acc(component) + vs(component) * vt(op & 3u);
        else if (op <= 0x0Fu)
            result = acc(component) - vs(component) * vt(op & 3u);
        else if (op >= 0x18u && op <= 0x1Bu)
            result = vs(component) * vt(op & 3u);
        else
        {
            switch (op)
            {
            case 0x1Cu:
                result = vs(component) * operand(m_state.q);
                break;
            case 0x1Eu:
                result = vs(component) * operand(m_state.i);
                break;
            case 0x20u:
                result = vs(component) + operand(m_state.q);
                break;
            case 0x21u:
                result = acc(component) + vs(component) * operand(m_state.q);
                break;
            case 0x22u:
                result = vs(component) + operand(m_state.i);
                break;
            case 0x23u:
                result = acc(component) + vs(component) * operand(m_state.i);
                break;
            case 0x24u:
                result = vs(component) - operand(m_state.q);
                break;
            case 0x25u:
                result = acc(component) - vs(component) * operand(m_state.q);
                break;
            case 0x26u:
                result = vs(component) - operand(m_state.i);
                break;
            case 0x27u:
                result = acc(component) - vs(component) * operand(m_state.i);
                break;
            case 0x28u:
                result = vs(component) + vt(component);
                break;
            case 0x29u:
                result = acc(component) + vs(component) * vt(component);
                break;
            case 0x2Au:
                result = vs(component) * vt(component);
                break;
            case 0x2Cu:
                result = vs(component) - vt(component);
                break;
            case 0x2Du:
                result = acc(component) - vs(component) * vt(component);
                break;
            case 0x2Eu:
            {
                static constexpr uint8_t left[4] = {1u, 2u, 0u, 3u};
                static constexpr uint8_t right[4] = {2u, 0u, 1u, 3u};
                result = component == 3u
                             ? 0.0L
                             : acc(component) - vs(left[component]) * vt(right[component]);
                break;
            }
            default:
                return false;
            }
        }
        return true;
    }

    if (special <= 0x03u)
        result = vs(component) + vt(special & 3u);
    else if (special <= 0x07u)
        result = vs(component) - vt(special & 3u);
    else if (special <= 0x0Bu)
        result = acc(component) + vs(component) * vt(special & 3u);
    else if (special <= 0x0Fu)
        result = acc(component) - vs(component) * vt(special & 3u);
    else if (special >= 0x18u && special <= 0x1Bu)
        result = vs(component) * vt(special & 3u);
    else
    {
        switch (special)
        {
        case 0x1Cu:
            result = vs(component) * operand(m_state.q);
            break;
        case 0x1Eu:
            result = vs(component) * operand(m_state.i);
            break;
        case 0x20u:
            result = vs(component) + operand(m_state.q);
            break;
        case 0x21u:
            result = acc(component) + vs(component) * operand(m_state.q);
            break;
        case 0x22u:
            result = vs(component) + operand(m_state.i);
            break;
        case 0x23u:
            result = acc(component) + vs(component) * operand(m_state.i);
            break;
        case 0x24u:
            result = vs(component) - operand(m_state.q);
            break;
        case 0x25u:
            result = acc(component) - vs(component) * operand(m_state.q);
            break;
        case 0x26u:
            result = vs(component) - operand(m_state.i);
            break;
        case 0x27u:
            result = acc(component) - vs(component) * operand(m_state.i);
            break;
        case 0x28u:
            result = vs(component) + vt(component);
            break;
        case 0x29u:
            result = acc(component) + vs(component) * vt(component);
            break;
        case 0x2Au:
            result = vs(component) * vt(component);
            break;
        case 0x2Cu:
            result = vs(component) - vt(component);
            break;
        case 0x2Du:
            result = acc(component) - vs(component) * vt(component);
            break;
        case 0x2Eu:
        {
            static constexpr uint8_t left[4] = {1u, 2u, 0u, 3u};
            static constexpr uint8_t right[4] = {2u, 0u, 1u, 3u};
            result = component == 3u
                         ? 0.0L
                         : vs(left[component]) * vt(right[component]);
            break;
        }
        default:
            return false;
        }
    }
    return true;
}

uint8_t VU1Interpreter::normalizeFmacExactResult(float &value,
                                                  double exactResult) const
{
    if constexpr (sizeof(double) == sizeof(uint64_t) &&
        std::numeric_limits<double>::is_iec559 && std::numeric_limits<double>::digits == 53)
    {
        uint64_t raw;
        std::memcpy(&raw, &exactResult, sizeof(raw));
        const uint64_t magnitude = raw & UINT64_C(0x7fffffffffffffff);
        const uint8_t sign = uint8_t(raw >> 62) & 2u;
        uint32_t bits = uint32_t(raw >> 32) & 0x80000000u;
        constexpr uint64_t minimum = std::bit_cast<uint64_t>(double(std::numeric_limits<float>::min()));
        constexpr uint64_t maximum = std::bit_cast<uint64_t>(double(std::numeric_limits<float>::max()));
        uint8_t flags = sign;
        if (!magnitude) flags |= 1u;
        else if (magnitude < minimum) flags |= 5u;
        else if (magnitude > maximum && magnitude <= UINT64_C(0x7ff0000000000000))
        {
            flags |= 8u;
            bits |= 0x7f7fffffu;
        }
        else return flags; // Normal result or NaN: leave the computed value intact.
        std::memcpy(&value, &bits, sizeof(value));
        return flags;
    }
    // Preserve extended precision on platforms whose double is wider.
    const bool negative = std::signbit(exactResult);
    const double magnitude = std::fabs(exactResult);
    const double maximum = static_cast<double>(std::numeric_limits<float>::max());
    const double minimum = static_cast<double>(std::numeric_limits<float>::min());
    uint8_t flags = negative ? 0x2u : 0u;

    uint32_t bits = negative ? 0x80000000u : 0u;
    if (magnitude == 0.0L)
    {
        flags |= 0x1u;
        std::memcpy(&value, &bits, sizeof(value));
    }
    else if (magnitude > maximum)
    {
        flags |= 0x8u;
        bits |= 0x7F7FFFFFu;
        std::memcpy(&value, &bits, sizeof(value));
    }
    else if (magnitude < minimum)
    {
        flags |= 0x5u;
        std::memcpy(&value, &bits, sizeof(value));
    }

    return flags;
}

uint32_t VU1Interpreter::calculateFmacProductSticky(uint8_t dest) const
{
    uint32_t extraSticky = 0u;
    const uint32_t upper = m_currentUpperInstruction;
    const uint8_t op = static_cast<uint8_t>(upper & 0x3Fu);
    const uint8_t special = op >= 0x3Cu ? static_cast<uint8_t>((upper & 3u) | ((upper >> 4) & 0x7Cu)) : 0xFFu;
    const bool productSum =
        (op >= 0x08u && op <= 0x0Fu) ||
        op == 0x21u || op == 0x23u || op == 0x25u || op == 0x27u ||
        op == 0x29u || op == 0x2Du || op == 0x2Eu ||
        (special >= 0x08u && special <= 0x0Fu) ||
        special == 0x21u || special == 0x23u || special == 0x25u ||
        special == 0x27u || special == 0x29u || special == 0x2Du;
    if (!productSum)
        return 0u;

    const uint8_t fs = FS(upper);
    const uint8_t ft = FT(upper);
    for (uint32_t component = 0; component < 4u; ++component)
    {
        if ((dest & laneForComponent(component)) == 0u)
            continue;
        static constexpr uint8_t crossLeft[4] = {1u, 2u, 0u, 3u};
        static constexpr uint8_t crossRight[4] = {2u, 0u, 1u, 3u};
        const uint8_t leftComponent = op == 0x2Eu ? crossLeft[component] : static_cast<uint8_t>(component);
        const float left = normalizeOperand(m_state.vf[fs][leftComponent]);
        float right = 0.0f;
        if ((op >= 0x08u && op <= 0x0Fu) || (special >= 0x08u && special <= 0x0Fu))
        {
            right = normalizeOperand(m_state.vf[ft][(op >= 0x08u && op <= 0x0Fu ? op : special) & 3u]);
        }
        else if (op == 0x21u || op == 0x25u || special == 0x21u || special == 0x25u)
        {
            right = normalizeOperand(m_state.q);
        }
        else if (op == 0x23u || op == 0x27u || special == 0x23u || special == 0x27u)
        {
            right = normalizeOperand(m_state.i);
        }
        else if (op == 0x2Eu)
        {
            right = normalizeOperand(m_state.vf[ft][crossRight[component]]);
        }
        else
        {
            right = normalizeOperand(m_state.vf[ft][component]);
        }

        float product = left * right;
        const double exactProduct = static_cast<double>(left) * static_cast<double>(right);
        const uint8_t productFlags = normalizeFmacExactResult(product, exactProduct);
        // Product-sum instructions report Z/S/U/O from the add/subtract result
        // as current flags, while every product condition accumulates into the
        // corresponding sticky flag.
        extraSticky |= productFlags & 0xFu;
    }
    return extraSticky;
}

void VU1Interpreter::updateFmacFlags(const uint8_t laneFlags[4], uint8_t dest,
                                     uint32_t extraSticky)
{
    if (dest == 0u)
        return;

    uint32_t mac = 0u;
    uint32_t status = 0u;
    for (uint32_t component = 0; component < 4u; ++component)
    {
        const uint8_t lane = laneForComponent(component);
        if ((dest & lane) == 0u)
            continue;

        const uint32_t flags = laneFlags[component];
        if ((flags & 0x1u) != 0u)
            mac |= lane;
        if ((flags & 0x2u) != 0u)
            mac |= static_cast<uint32_t>(lane) << 4;
        if ((flags & 0x4u) != 0u)
            mac |= static_cast<uint32_t>(lane) << 8;
        if ((flags & 0x8u) != 0u)
            mac |= static_cast<uint32_t>(lane) << 12;
        status |= flags;
    }

    if (m_flagSlots == kMaxFlagEntries)
    {
        reportReservedInstruction(true, 0xFFFFFFFFu);
        return;
    }
    FlagPipelineEntry *entry = &m_flagPipeline[(m_vfSlots + m_flagSlots++) % kMaxFlagEntries];
    *entry = {};
    entry->valid = true;
    entry->issueCycle = m_cycle;
    entry->readyCycle = m_cycle + kFmacLatency;
    entry->mac = mac;
    entry->status = status;
    entry->extraSticky = extraSticky;
    entry->writesMac = true;
    entry->writesStatus = true;
}

uint32_t VU1Interpreter::normalizeFmacCombined(float *result, uint8_t dest, uint8_t laneFlags[4])
{
    const uint32_t upper = m_currentUpperInstruction;
    const uint8_t op = upper & 0x3fu;
    const uint8_t arithmetic = op >= 0x3cu ? (upper & 3u) | ((upper >> 4) & 0x7cu) : op;
    // Broadcast FMAC and MULq dominate the retail matrix/projection loops.
    // Decode once, normalize the shared right operand once, and reuse each
    // exact product for both accumulated-result flags and product sticky flags.
    if (!((arithmetic <= 0x0fu) || (arithmetic >= 0x18u && arithmetic <= 0x1cu)))
    {
        normalizeFmacResult(result, dest, laneFlags);
        return calculateFmacProductSticky(dest);
    }
    const auto *left = m_state.vf[FS(upper)];
    const double right = normalizeOperand(arithmetic == 0x1cu
        ? m_state.q : m_state.vf[FT(upper)][arithmetic & 3u]);
    const auto lanes = [&]<unsigned Mode>()
    {
        uint32_t sticky = 0;
        for (uint32_t component = 0; component < 4; ++component)
        {
            laneFlags[component] = 0;
            if (!(dest & laneForComponent(component))) continue;
            const double a = normalizeOperand(left[component]);
            double exact;
            if constexpr (Mode == 0) exact = a + right;
            else if constexpr (Mode == 1) exact = a - right;
            else
            {
                const double product = a * right;
                if constexpr (Mode == 2) exact = product;
                else
                {
                    const double acc = normalizeOperand(m_state.acc[component]);
                    if constexpr (Mode == 3) exact = acc + product;
                    else exact = acc - product;
                    // Only the flags are used; no redundant float multiply.
                    float unused = 0;
                    sticky |= normalizeFmacExactResult(unused, product);
                }
            }
            laneFlags[component] = normalizeFmacExactResult(result[component], exact);
        }
        return sticky;
    };
    if (arithmetic <= 3) return lanes.template operator()<0>();
    if (arithmetic <= 7) return lanes.template operator()<1>();
    if (arithmetic <= 11) return lanes.template operator()<3>();
    if (arithmetic <= 15) return lanes.template operator()<4>();
    return lanes.template operator()<2>();
}

bool VU1Interpreter::executeFmacCombined(uint32_t instruction)
{
    if (ps2_vu_diagnostics::fmacReferenceMode.load(std::memory_order_relaxed)) return false;
    const uint8_t op = instruction & 0x3fu;
    const bool accumulator = op >= 0x3cu;
    const uint8_t arithmetic = accumulator ? (instruction & 3u) | ((instruction >> 4) & 0x7cu) : op;
    // Cross products, conversions, CLIP and non-FMAC instructions retain their
    // original paths. Shared arithmetic normalizes operands only once for both
    // the rounded register result and the exact-result pipeline flags.
    unsigned mode;
    if (arithmetic <= 3) mode = 0; // add
    else if (arithmetic <= 7) mode = 1; // subtract
    else if (arithmetic <= 11) mode = 3; // multiply-add
    else if (arithmetic <= 15) mode = 4; // multiply-subtract
    else if ((arithmetic >= 0x18 && arithmetic <= 0x1c) || arithmetic == 0x1e || arithmetic == 0x2a) mode = 2;
    else if (arithmetic >= 0x20 && arithmetic <= 0x27)
        mode = (arithmetic & 1) ? ((arithmetic & 4) ? 4 : 3) : ((arithmetic & 4) ? 1 : 0);
    else if (arithmetic == 0x28) mode = 0;
    else if (arithmetic == 0x29) mode = 3;
    else if (arithmetic == 0x2c) mode = 1;
    else if (arithmetic == 0x2d) mode = 4;
    else return false;

    const uint8_t dest = DEST(instruction);
    if (!dest) return true;
    const float *left = m_state.vf[FS(instruction)];
    const float *right = m_state.vf[FT(instruction)];
    const bool vector = arithmetic >= 0x28;
    const float scalar = vector ? 0.0f : normalizeOperand(arithmetic < 0x1c
        ? right[arithmetic & 3] : ((arithmetic & 2) ? m_state.i : m_state.q));
#ifdef RR_VU_SSE
    // local: four lanes at once. Any selected lane whose flags could differ from
    // plain sign/zero (near underflow or overflow, cancellation) takes the exact
    // scalar code below, so register and flag results are unchanged.
    {
        const __m128i signBit = _mm_set1_epi32(int(0x80000000u)), expMask = _mm_set1_epi32(0x7f800000);
        const auto normalize = [&](__m128 value) {
            const __m128i bits = _mm_castps_si128(value), exponent = _mm_and_si128(bits, expMask);
            const __m128i zero = _mm_cmpeq_epi32(exponent, _mm_setzero_si128());
            const __m128i high = _mm_cmpeq_epi32(exponent, expMask);
            const __m128i sign = _mm_and_si128(bits, signBit);
            const __m128i flushed = _mm_blendv_epi8(bits, sign, zero);
            return _mm_castsi128_ps(_mm_blendv_epi8(flushed, _mm_or_si128(sign, _mm_set1_epi32(0x7f7fffff)), high));
        };
        // Exponent within [2, 253]: safely normal in both float and exact form.
        const auto safe = [&](__m128 value) {
            const __m128i exponent = _mm_and_si128(_mm_castps_si128(value), expMask);
            return _mm_and_si128(_mm_cmpgt_epi32(exponent, _mm_set1_epi32(0x00800000)),
                                 _mm_cmplt_epi32(exponent, _mm_set1_epi32(0x7f000000)));
        };
        const auto isZero = [](__m128 value) { return _mm_cmpeq_epi32(_mm_slli_epi32(_mm_castps_si128(value), 1), _mm_setzero_si128()); };
        alignas(16) static constexpr uint32_t laneMasks[16][4] = {
#define RR_LANES(m) {(m) & 8 ? ~0u : 0u, (m) & 4 ? ~0u : 0u, (m) & 2 ? ~0u : 0u, (m) & 1 ? ~0u : 0u}
            RR_LANES(0), RR_LANES(1), RR_LANES(2), RR_LANES(3), RR_LANES(4), RR_LANES(5), RR_LANES(6), RR_LANES(7),
            RR_LANES(8), RR_LANES(9), RR_LANES(10), RR_LANES(11), RR_LANES(12), RR_LANES(13), RR_LANES(14), RR_LANES(15)};
#undef RR_LANES
        static constexpr uint8_t reversed[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
        const __m128 a = normalize(_mm_loadu_ps(left));
        const __m128 b = vector ? normalize(_mm_loadu_ps(right)) : _mm_set1_ps(scalar);
        __m128 value;
        __m128i exactZero, extraSafe = _mm_set1_epi32(-1);
        uint32_t productSign = 0, productZero = 0;
        if (mode == 0) { value = _mm_add_ps(a, b); exactZero = _mm_castps_si128(_mm_cmpeq_ps(a, _mm_xor_ps(b, _mm_castsi128_ps(signBit)))); }
        else if (mode == 1) { value = _mm_sub_ps(a, b); exactZero = _mm_castps_si128(_mm_cmpeq_ps(a, b)); }
        else
        {
            const __m128 product = _mm_mul_ps(a, b);
            exactZero = _mm_or_si128(isZero(a), isZero(b));
            value = product;
            if (mode != 2)
            {
                const __m128 acc = normalize(_mm_loadu_ps(m_state.acc));
                extraSafe = _mm_or_si128(exactZero, safe(product));
                productSign = uint32_t(_mm_movemask_ps(product));
                productZero = uint32_t(_mm_movemask_ps(_mm_castsi128_ps(exactZero)));
                value = mode == 3 ? _mm_add_ps(acc, product) : _mm_sub_ps(acc, product);
                exactZero = _mm_and_si128(exactZero, isZero(acc));
            }
        }
        const __m128i good = _mm_and_si128(extraSafe, _mm_or_si128(safe(value), _mm_and_si128(exactZero, isZero(value))));
        const uint32_t selected = reversed[dest];
        if ((uint32_t(_mm_movemask_ps(_mm_castsi128_ps(good))) & selected) == selected)
        {
            const uint32_t signs = uint32_t(_mm_movemask_ps(value)) & selected;
            const uint32_t zeros = uint32_t(_mm_movemask_ps(_mm_castsi128_ps(exactZero))) & selected;
            if (m_flagSlots == kMaxFlagEntries)
                reportReservedInstruction(true, 0xFFFFFFFFu);
            else
            {
                FlagPipelineEntry &entry = m_flagPipeline[(m_vfSlots + m_flagSlots++) % kMaxFlagEntries];
                entry.valid = true;
                entry.issueCycle = m_cycle;
                entry.readyCycle = m_cycle + kFmacLatency;
                entry.mac = reversed[zeros] | uint32_t(reversed[signs]) << 4;
                entry.status = (zeros ? 1u : 0u) | (signs ? 2u : 0u);
                entry.extraSticky = ((productZero & selected) ? 1u : 0u) | ((productSign & selected) ? 2u : 0u);
                entry.clip = 0;
                entry.writesMac = entry.writesStatus = true;
                entry.writesSticky = entry.writesClip = false;
            }
            float *target = accumulator ? m_state.acc : m_state.vf[FD(instruction)];
            const __m128 mask = _mm_load_ps(reinterpret_cast<const float *>(laneMasks[dest]));
            if (accumulator || FD(instruction) != 0u)
                _mm_storeu_ps(target, _mm_blendv_ps(_mm_loadu_ps(target), value, mask));
            return true;
        }
    }
#endif
    float result[4]{};
    uint8_t flags[4]{};
    uint32_t sticky = 0;
    const auto lanes = [&]<unsigned Mode>()
    {
        for (uint32_t component = 0; component < 4; ++component)
        {
            if (!(dest & laneForComponent(component))) continue;
            const float a = normalizeOperand(left[component]);
            const float b = vector ? normalizeOperand(right[component]) : scalar;
            const double wideA = a, wideB = b;
            double exact;
            if constexpr (Mode == 0) { result[component] = a + b; exact = wideA + wideB; }
            else if constexpr (Mode == 1) { result[component] = a - b; exact = wideA - wideB; }
            else
            {
                const double product = wideA * wideB;
                if constexpr (Mode == 2) { result[component] = a * b; exact = product; }
                else
                {
                    const float acc = normalizeOperand(m_state.acc[component]);
                    // Preserve the separately rounded binary32 multiply on
                    // compilers/architectures that otherwise contract to FMA.
                    const volatile float roundedProduct = a * b;
                    if constexpr (Mode == 3) { result[component] = acc + roundedProduct; exact = static_cast<double>(acc) + product; }
                    else { result[component] = acc - roundedProduct; exact = static_cast<double>(acc) - product; }
                    float unused = 0;
                    sticky |= normalizeFmacExactResult(unused, product);
                }
            }
            flags[component] = normalizeFmacExactResult(result[component], exact);
        }
    };
    switch (mode)
    {
    case 0: lanes.template operator()<0>(); break;
    case 1: lanes.template operator()<1>(); break;
    case 2: lanes.template operator()<2>(); break;
    case 3: lanes.template operator()<3>(); break;
    case 4: lanes.template operator()<4>(); break;
    }
    updateFmacFlags(flags, dest, sticky);
    // Delay all writes until source reads finish, including aliased VF inputs.
    if (accumulator) applyDestAcc(result, dest);
    else applyDest(m_state.vf[FD(instruction)], result, dest);
    return true;
}

void VU1Interpreter::applyFmacDest(float *dst, float *result, uint8_t dest)
{
    uint8_t laneFlags[4]{};
    uint32_t sticky;
    if (ps2_vu_diagnostics::fmacReferenceMode.load(std::memory_order_relaxed) == 1u)
    {
        normalizeFmacResult(result, dest, laneFlags);
        sticky = calculateFmacProductSticky(dest);
    }
    else sticky = normalizeFmacCombined(result, dest, laneFlags);
    updateFmacFlags(laneFlags, dest, sticky);
    applyDest(dst, result, dest);
}

void VU1Interpreter::applyFmacDestAcc(float *result, uint8_t dest)
{
    uint8_t laneFlags[4]{};
    uint32_t sticky;
    if (ps2_vu_diagnostics::fmacReferenceMode.load(std::memory_order_relaxed) == 1u)
    {
        normalizeFmacResult(result, dest, laneFlags);
        sticky = calculateFmacProductSticky(dest);
    }
    else sticky = normalizeFmacCombined(result, dest, laneFlags);
    updateFmacFlags(laneFlags, dest, sticky);
    applyDestAcc(result, dest);
}

void VU1Interpreter::queueFsset(uint16_t immediate)
{
    for (FlagPipelineEntry &entry : m_flagPipeline)
    {
        if (entry.valid && entry.issueCycle == m_cycle)
            entry.writesStatus = false;
    }

    if (m_flagSlots < kMaxFlagEntries)
    {
        FlagPipelineEntry &entry = m_flagPipeline[(m_vfSlots + m_flagSlots++) % kMaxFlagEntries];
        {
            entry = {};
            entry.valid = true;
            entry.issueCycle = m_cycle;
            entry.readyCycle = m_cycle + kFmacLatency;
            entry.status = static_cast<uint32_t>(immediate) & 0xFC0u;
            entry.writesSticky = true;
            return;
        }
    }
    reportReservedInstruction(false, 0xFFFFFFFEu);
}

void VU1Interpreter::queueClip(uint32_t clip)
{
    m_workingClip = ((m_workingClip << 6) | (clip & 0x3Fu)) & 0xFFFFFFu;
    if (m_flagSlots < kMaxFlagEntries)
    {
        FlagPipelineEntry &entry = m_flagPipeline[(m_vfSlots + m_flagSlots++) % kMaxFlagEntries];
        {
            entry = {};
            entry.valid = true;
            entry.issueCycle = m_cycle;
            entry.readyCycle = m_cycle + kFmacLatency;
            entry.clip = m_workingClip;
            entry.writesClip = true;
            return;
        }
    }
    reportReservedInstruction(true, 0xFFFFFFFDu);
}

void VU1Interpreter::queueFcset(uint32_t clip)
{
    m_workingClip = clip & 0xFFFFFFu;
    for (FlagPipelineEntry &entry : m_flagPipeline)
    {
        if (entry.valid && entry.issueCycle == m_cycle)
            entry.writesClip = false;
    }
    if (m_flagSlots < kMaxFlagEntries)
    {
        FlagPipelineEntry &entry = m_flagPipeline[(m_vfSlots + m_flagSlots++) % kMaxFlagEntries];
        {
            entry = {};
            entry.valid = true;
            entry.issueCycle = m_cycle;
            entry.readyCycle = m_cycle + kFmacLatency;
            entry.clip = m_workingClip;
            entry.writesClip = true;
            return;
        }
    }
    reportReservedInstruction(false, 0xFFFFFFFAu);
}

void VU1Interpreter::queueQ(float value, uint32_t latency, uint32_t statusDi)
{
    uint32_t ignoredFlags = 0u;
    value = normalizeResult(value, ignoredFlags);
    m_fdiv.valid = true;
    m_fdiv.readyCycle = m_cycle + latency;
    m_fdiv.value = value;
    m_fdiv.statusDi = statusDi & 0x30u;
}

void VU1Interpreter::queueP(float value, uint32_t latency)
{
    uint32_t ignoredFlags = 0u;
    value = normalizeResult(value, ignoredFlags);
    for (ScalarPipelineEntry &entry : m_efu)
    {
        if (!entry.valid)
        {
            entry.valid = true;
            m_efuSlots |= 1u << static_cast<uint32_t>(&entry - m_efu.data());
            entry.readyCycle = m_cycle + latency;
            entry.value = value;
            // EFU throughput is one cycle shorter than result visibility.
            m_efuResourceReady = m_cycle + (latency > 0u ? latency - 1u : 0u);
            return;
        }
    }
    reportReservedInstruction(false, 0xFFFFFFF9u);
}

void VU1Interpreter::queueStore(uint32_t address, const uint32_t words[4], uint8_t laneMask)
{
    // local: a store is visible at the next cycle boundary, before PATH1 and any
    // later pair look at VU memory; nothing reads memory earlier in this cycle.
    if (!(m_unit == Unit::VU1 && traceVuTransfers()))
    {
        if (!m_activeVuData || address + 16u > m_activeVuDataSize) return;
        if (laneMask == 0xFu) { std::memcpy(m_activeVuData + address, words, 16u); return; }
        for (uint32_t component = 0; component < 4u; ++component)
            if ((laneMask & laneForComponent(component)) != 0u)
                std::memcpy(m_activeVuData + address + component * 4u, words + component, 4u);
        return;
    }
    for (PendingStore &store : m_storePipeline)
    {
        if (!store.valid)
        {
            store.valid = true;
            m_storeSlots |= 1u << static_cast<uint32_t>(&store - m_storePipeline.data());
            store.readyCycle = m_cycle + 1u;
            store.address = address;
            store.laneMask = laneMask;
            std::copy(words, words + 4, store.words.begin());
            if (m_unit == Unit::VU1 && traceVuTransfers() && address / 16u < vuTransferTrace.stores.size())
            {
                if (vuTransferTrace.owner != this)
                {
                    vuTransferTrace = {};
                    vuTransferTrace.owner = this;
                }
                auto &trace = vuTransferTrace.stores[address / 16u];
                for (unsigned lane = 0; lane < 4u; ++lane)
                    if (laneMask & laneForComponent(lane))
                    {
                        trace.pc[lane] = m_state.pc;
                        trace.value[lane] = words[lane];
                        trace.cycle[lane] = m_cycle;
                    }
            }
            return;
        }
    }
    reportReservedInstruction(false, 0xFFFFFFFCu);
}

void VU1Interpreter::commitReadyPipelines()
{
    while (m_flagSlots != 0u)
    {
        FlagPipelineEntry &entry = m_flagPipeline[m_vfSlots];
        if (entry.readyCycle > m_cycle)
            break;

        if (entry.writesMac)
            m_state.mac = entry.mac;
        if (entry.writesStatus)
        {
            const uint32_t current = entry.status & 0xFu;
            m_state.status = (m_state.status & 0xFF0u) | current | ((current | entry.extraSticky) << 6);
        }
        if (entry.writesSticky)
        {
            m_state.status = (m_state.status & 0x03Fu) | (entry.status & 0xFC0u);
        }
        if (entry.writesClip)
            m_state.clip = entry.clip;
        entry.valid = false;
        m_vfSlots = (m_vfSlots + 1u) % kMaxFlagEntries;
        --m_flagSlots;
    }

    if (m_fdiv.valid && m_fdiv.readyCycle <= m_cycle)
    {
        m_state.q = m_fdiv.value;
        const uint32_t currentDi = m_fdiv.statusDi & 0x30u;
        m_state.status = (m_state.status & 0xFCFu) | currentDi | (currentDi << 6);
        m_fdiv = {};
    }

    for (uint32_t slots = m_efuSlots; slots != 0u; slots &= slots - 1u)
    {
        const uint32_t index = std::countr_zero(slots);
        ScalarPipelineEntry &entry = m_efu[index];
        if (entry.readyCycle <= m_cycle)
        {
            m_state.p = entry.value;
            entry = {};
            m_efuSlots &= ~(1u << index);
        }
    }

    for (uint32_t slots = m_storeSlots; slots != 0u; slots &= slots - 1u)
    {
        const uint32_t index = std::countr_zero(slots);
        PendingStore &store = m_storePipeline[index];
        if (store.readyCycle > m_cycle)
            continue;
        if (m_activeVuData && store.address + 16u <= m_activeVuDataSize)
        {
            uint32_t oldWords[4]{};
            std::memcpy(oldWords, m_activeVuData + store.address, sizeof(oldWords));
            for (uint32_t component = 0; component < 4u; ++component)
            {
                if ((store.laneMask & laneForComponent(component)) != 0u)
                    oldWords[component] = store.words[component];
            }
            std::memcpy(m_activeVuData + store.address, oldWords, sizeof(oldWords));
        }
        store = {};
        m_storeSlots &= ~(1u << index);
    }
}

void VU1Interpreter::progressXgkick(uint32_t elapsedCycles)
{
    if (!m_xgkick.active || !m_activeVuData || m_activeVuDataSize == 0u)
        return;

    const auto failTransfer = [&](const char *reason, uint64_t tagLo = 0, uint64_t tagHi = 0)
    {
        // These are transfer failures, not reserved VU instructions. Preserve
        // a bounded record at the failure before a later kick replaces it.
        static thread_local unsigned reports = 0;
        if (reports < 8u)
        {
            ++reports;
            uint64_t headLo = 0, headHi = 0;
            std::memcpy(&headLo, m_xgkick.packet.data(), 8);
            std::memcpy(&headHi, m_xgkick.packet.data() + 8u, 8);
            RUNTIME_ERROR("[VU1 XGKICK failure] reason=" << reason
                << " cycle=" << m_cycle << " issue=" << m_xgkick.issueCycle
                << " pc=0x" << std::hex << m_state.pc
                << " source=0x" << m_xgkick.sourceAddress
                << " copied=0x" << m_xgkick.copiedBytes
                << " tag=0x" << tagLo << ':' << tagHi
                << " first=0x" << headLo << ':' << headHi << std::dec << '\n');
            if (traceVuTransfers() && vuTransferTrace.owner == this)
            {
                const auto &header = vuTransferTrace.header;
                RUNTIME_ERROR("[VU1 XGKICK provenance] issue_pc=0x" << std::hex << vuTransferTrace.issuePc
                    << " issue_tag=0x" << vuTransferTrace.issueLo << ':' << vuTransferTrace.issueHi
                    << " last_store_pcs=" << header.pc[0] << ':' << header.pc[1] << ':' << header.pc[2] << ':' << header.pc[3]
                    << " store_values=" << header.value[0] << ':' << header.value[1] << ':' << header.value[2] << ':' << header.value[3]
                    << std::dec << " store_cycles=" << header.cycle[0] << ':' << header.cycle[1] << ':' << header.cycle[2] << ':' << header.cycle[3] << '\n');
                // Inspect the copied bytes, not live VU memory that later work
                // may overwrite. A zero-loop tag alone is not malformed.
                const uint32_t available = std::min<uint32_t>(m_xgkick.copiedBytes, XgkickPipeline::kBufferSize);
                for (uint32_t offset = 0; offset + 16u <= std::min(available, 128u); offset += 16u)
                {
                    uint64_t lo = 0, hi = 0;
                    std::memcpy(&lo, m_xgkick.packet.data() + offset, 8);
                    std::memcpy(&hi, m_xgkick.packet.data() + offset + 8u, 8);
                    RUNTIME_ERROR("[VU1 XGKICK prefix] offset=0x" << std::hex << offset
                        << " words=0x" << lo << ':' << hi << std::dec << '\n');
                }
                uint32_t offset = 0;
                for (unsigned index = 0; index < 16u && offset + 16u <= available; ++index)
                {
                    uint64_t lo = 0, hi = 0;
                    std::memcpy(&lo, m_xgkick.packet.data() + offset, 8);
                    std::memcpy(&hi, m_xgkick.packet.data() + offset + 8u, 8);
                    const uint32_t loops = lo & 0x7fffu;
                    const uint32_t format = (lo >> 58u) & 3u;
                    const uint32_t regs = ((lo >> 60u) & 15u) ? ((lo >> 60u) & 15u) : 16u;
                    const uint32_t payload = format == 0u ? loops * regs * 16u :
                        format == 1u ? ((loops * regs + 1u) & ~1u) * 8u : loops * 16u;
                    RUNTIME_ERROR("[VU1 XGKICK tag] offset=0x" << std::hex << offset
                        << " words=0x" << lo << ':' << hi << std::dec
                        << " loops=" << loops << " format=" << format << " regs=" << regs << '\n');
                    if ((lo & 0x8000u) || format == 3u || payload > available - offset - 16u) break;
                    offset += 16u + payload;
                }
            }
        }
        m_stopRequested = true;
        m_xgkick.active = false;
    };

    m_xgkick.cycleCredit += elapsedCycles;
    while (m_xgkick.active && m_xgkick.cycleCredit >= 2u)
    {
        m_xgkick.cycleCredit -= 2u;
        if (m_xgkick.copiedBytes > XgkickPipeline::kBufferSize - 16u)
        {
            failTransfer("packet-capacity");
            return;
        }

        const uint32_t qwordOffset = m_xgkick.copiedBytes;
        // advanceTo supplies multiple cycles only after every pending write
        // has retired. Copy that stable payload in a span, but never consume
        // the next tag here: its length and EOP must be decoded separately.
        const uint32_t extraQwords = m_xgkick.cycleCredit >= 2u && m_xgkick.currentTagEnd != 0u
            ? std::min({m_xgkick.cycleCredit / 2u,
                (m_xgkick.currentTagEnd - qwordOffset) / 16u - 1u,
                (XgkickPipeline::kBufferSize - qwordOffset) / 16u - 1u}) : 0u;
        const uint32_t copyBytes = (1u + extraQwords) * 16u;
        m_xgkick.cycleCredit -= extraQwords * 2u;
        uint32_t source = (m_xgkick.sourceAddress + qwordOffset) % m_activeVuDataSize;
        if (copyBytes == 16u && m_activeVuDataSize - source >= 16u)
        {
            // Keep ordinary one-cycle stepping on its fixed-size inline copy.
            std::memcpy(m_xgkick.packet.data() + qwordOffset, m_activeVuData + source, 16u);
        }
        else if (m_activeVuDataSize - source >= copyBytes)
        {
            std::memcpy(m_xgkick.packet.data() + qwordOffset, m_activeVuData + source, copyBytes);
        }
        else
        {
            // Preserve byte wrapping for nonstandard small test buffers too.
            uint32_t copied = 0;
            while (copied < copyBytes)
            {
                const uint32_t count = std::min(copyBytes - copied, m_activeVuDataSize - source);
                std::memcpy(m_xgkick.packet.data() + qwordOffset + copied, m_activeVuData + source, count);
                copied += count;
                source = 0;
            }
        }
        m_xgkick.copiedBytes += copyBytes;

        if (m_xgkick.currentTagEnd == 0u)
        {
            uint64_t tagLo = 0;
            std::memcpy(&tagLo, m_xgkick.packet.data() + qwordOffset, sizeof(tagLo));
            const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
            const uint32_t format = static_cast<uint32_t>((tagLo >> 58) & 0x3u);
            uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
            if (nreg == 0u)
                nreg = 16u;

            uint64_t tagBytes = 16u;
            if (format == 0u)
                tagBytes += static_cast<uint64_t>(nloop) * nreg * 16u;
            else if (format == 1u)
                tagBytes += ((static_cast<uint64_t>(nloop) * nreg + 1u) & ~1ull) * 8u;
            else if (format == 2u)
                tagBytes += static_cast<uint64_t>(nloop) * 16u;
            else
            {
                uint64_t tagHi = 0;
                std::memcpy(&tagHi, m_xgkick.packet.data() + qwordOffset + 8u, 8);
                failTransfer("unsupported-tag-format", tagLo, tagHi);
                return;
            }

            if (tagBytes > XgkickPipeline::kBufferSize - qwordOffset)
            {
                uint64_t tagHi = 0;
                std::memcpy(&tagHi, m_xgkick.packet.data() + qwordOffset + 8u, 8);
                failTransfer("tag-exceeds-capacity", tagLo, tagHi);
                return;
            }
            m_xgkick.currentTagEnd = qwordOffset + static_cast<uint32_t>(tagBytes);
            m_xgkick.currentTagEop = ((tagLo >> 15) & 1u) != 0u;
            if (m_xgkick.currentTagEop)
                m_xgkick.totalBytes = m_xgkick.currentTagEnd;
        }

        if (m_xgkick.copiedBytes >= m_xgkick.currentTagEnd)
        {
            if (m_xgkick.currentTagEop)
                finishXgkick();
            else
            {
                // The next transferred qword is another GIFtag.
                m_xgkick.currentTagEnd = 0u;
                m_xgkick.currentTagEop = false;
            }
        }
    }
}

static bool staticShadowRun();

void VU1Interpreter::finishXgkick()
{
    if (!m_xgkick.active)
        return;

    if (staticShadowRun()) { m_xgkick.active = false; return; } // repeat for comparison only
    if (m_activeMemory)
        m_activeMemory->submitGifPacket(GifPathId::Path1, m_xgkick.packet.data(), m_xgkick.totalBytes);
    else if (m_activeGs)
        m_activeGs->processGIFPacket(m_xgkick.packet.data(), m_xgkick.totalBytes);
    m_xgkick.active = false;
}

// Length of a complete GIF packet, or 0 when it does not end inside `limit` bytes.
static uint32_t gifPacketBytes(const uint8_t *p, uint32_t limit)
{
    for (uint32_t at = 0; at + 16 <= limit;)
    {
        uint64_t tag; std::memcpy(&tag, p + at, 8);
        const uint32_t loops = uint32_t(tag & 0x7fff), format = uint32_t(tag >> 58) & 3, regs = uint32_t(tag >> 60) ? uint32_t(tag >> 60) : 16;
        if (format == 3) return 0;
        at += 16 + (format == 0 ? loops * regs * 16 : format == 1 ? ((loops * regs + 1) & ~1u) * 8 : loops * 16);
        if (at > limit) return 0;
        if (tag & 0x8000) return at;
    }
    return 0;
}

void VU1Interpreter::applyNativePacket(const rumble_vu::Packet &packet,uint8_t *code,uint8_t *data,
                                      uint32_t size,GS &gs,PS2Memory *memory)
{
    const uint64_t endCycle = m_cycle + packet.totalCycles;
    m_activeVuData = data; m_activeVuDataSize = size;
    m_activeGs = &gs; m_activeMemory = memory;
    // With idle entry pipelines, this interval has no stores or
    // earlier GIF transfer to retire. The new packet is complete
    // before XGKICK; retain the existing transfer/arbiter path.
    const uint32_t first = m_state.top + 224;
    std::memcpy(data + first * 16, packet.words.data() + first * 4, packet.packetQwords * 16);
    rumble_vu::applyRegisters(packet, m_state);
    // local: nothing else runs until the transfer is over, so hand the packet over at once.
    const uint32_t whole = memory && !m_xgkick.active ? gifPacketBytes(data + first * 16, packet.packetQwords * 16) : 0;
    if (whole)
    {
        memory->submitGifPacket(GifPathId::Path1, data + first * 16, whole);
        m_cycle = m_state.cycles = endCycle;
    }
    else
    {
        m_cycle += packet.kickCycles;
        m_state.cycles = m_cycle;
        m_state.pc = 0x15e0;
        startXgkick(first);
    }
    m_state.pc = 0x1428;
    m_state.branchTarget = 0x1418; m_state.branchDelay = 0;
    m_viBranchBackupValid = false;
    std::memcpy(&m_currentUpperInstruction, code + 0x1424, 4);
    advanceTo(endCycle);
}

void VU1Interpreter::applyNativeClip(const rumble_vu::ClipPacket &packet, const rumble_vu::ClipTransfers *transfers,
                                    uint8_t *code, uint8_t *data, uint32_t size, GS &gs, PS2Memory *memory)
{
    const uint32_t entryPc=m_state.pc;
    const uint64_t begin=m_cycle,end=begin+packet.totalCycles;
    m_activeVuData=data;m_activeVuDataSize=size;m_activeGs=&gs;m_activeMemory=memory;
    // local: VU memory already holds the outcome. Only several kicks reuse a buffer
    // and need the final contents put back; a single kick sends the final bytes.
    const bool reuses = transfers && transfers->count > 1;
    static thread_local std::array<uint8_t, 16384> finalData;
    bool direct = memory && !m_xgkick.active;
    if (direct && !transfers) direct = packet.packetStart < 1024 && gifPacketBytes(data + packet.packetStart * 16, (1024 - packet.packetStart) * 16) != 0;
    if (direct && transfers)
    {
        direct = transfers->count && transfers->count <= transfers->kicks.size() && transfers->size <= transfers->bytes.size();
        for (uint32_t i = 0; direct && i < transfers->count; ++i)
        {
            const auto &kick = transfers->kicks[i];
            direct = kick.offset <= transfers->size && kick.qwords * 16 <= transfers->size - kick.offset &&
                gifPacketBytes(transfers->bytes.data() + kick.offset, kick.qwords * 16) != 0;
        }
    }
    if (direct)
    {
        // local: VU memory already holds the outcome; send the finished packets in order.
        m_state = packet.state; m_workingClip = m_state.clip;
        if (transfers)
            for (uint32_t i = 0; i < transfers->count; ++i)
            {
                const uint8_t *from = transfers->bytes.data() + transfers->kicks[i].offset;
                memory->submitGifPacket(GifPathId::Path1, from, gifPacketBytes(from, transfers->kicks[i].qwords * 16));
            }
        else
        {
            const uint8_t *from = data + packet.packetStart * 16;
            memory->submitGifPacket(GifPathId::Path1, from, gifPacketBytes(from, (1024 - packet.packetStart) * 16));
        }
        m_cycle = m_state.cycles = end;
        m_state.pc = entryPc; m_viBranchBackupValid = false;
        std::memcpy(&m_currentUpperInstruction, code + entryPc - 4, 4);
        return;
    }
    if (reuses) std::memcpy(finalData.data(), data, finalData.size());
    m_state=packet.state;m_workingClip=m_state.clip;
    if (transfers)
    {
        if (!transfers->count || transfers->count>transfers->kicks.size())
            throw std::logic_error("Invalid native clipping transfer count");
        for (uint32_t i=0;i<transfers->count;++i)
        {
            const auto &kick=transfers->kicks[i];
            if (kick.start>=1024 || !kick.qwords || kick.qwords>1024-kick.start ||
                kick.offset>transfers->size || kick.qwords*16>transfers->size-kick.offset ||
                transfers->size>transfers->bytes.size() || begin+kick.cycle<m_cycle ||
                uint64_t(kick.cycle)+2*kick.qwords-1>packet.totalCycles)
                throw std::logic_error("Invalid native clipping transfer boundary");
            advanceTo(begin+kick.cycle);
            if (m_xgkick.active) throw std::logic_error("Overlapping native clipping transfers");
            std::memcpy(data+kick.start*16,transfers->bytes.data()+kick.offset,kick.qwords*16);
            m_state.pc=i+1==transfers->count ? 0x17f0 : (kick.start==69 || kick.start==94) ? 0x1c38 : 0x1c28;
            startXgkick(kick.start);
        }
    }
    else
    {
        advanceTo(begin+packet.kickCycles);
        m_state.pc=(entryPc==0xdb0 || entryPc==0x24c0 || entryPc==0x20) ? packet.kickPc : entryPc==0x840 ? 0xad0 :
            entryPc==0x400 ? 0x588 : entryPc==0xb38 ? 0xd68 : 0x17f0;
        startXgkick(packet.packetStart);
    }
    m_state.pc=entryPc;m_viBranchBackupValid=false;
    std::memcpy(&m_currentUpperInstruction,code+entryPc-4,4);
    advanceTo(end);
    // Intermediate packets can overwrite a buffer whose later scratch state
    // differs. Restore final VU memory only after PATH1 consumed every byte.
    if (reuses) std::memcpy(data,finalData.data(),finalData.size());
}

void VU1Interpreter::startXgkick(uint32_t qwordAddress)
{
    if (m_unit != Unit::VU1 || !m_activeVuData || m_activeVuDataSize < 16u)
        return;

    const uint32_t sourceAddress = (qwordAddress * 16u) % m_activeVuDataSize;
    resetXgkickTransfer(m_xgkick);
    m_xgkick.active = true;
    m_xgkick.sourceAddress = sourceAddress;
    m_xgkick.cycleCredit = 1u; // XGKICK's issue cycle counts toward PATH1.
    m_xgkick.issueCycle = m_cycle;
    if (traceVuTransfers())
    {
        if (vuTransferTrace.owner != this)
        {
            vuTransferTrace = {};
            vuTransferTrace.owner = this;
        }
        vuTransferTrace.issuePc = m_state.pc;
        vuTransferTrace.header = sourceAddress / 16u < vuTransferTrace.stores.size()
            ? vuTransferTrace.stores[sourceAddress / 16u] : VuStoreTrace{};
        std::memcpy(&vuTransferTrace.issueLo, m_activeVuData + sourceAddress, 8);
        std::memcpy(&vuTransferTrace.issueHi, m_activeVuData + sourceAddress + 8u, 8);
    }
}

void VU1Interpreter::advanceOneCycle()
{
    ++m_cycle;
    m_state.cycles = m_cycle;
    // LSU commits become visible at the cycle boundary before PATH1 consumes
    // its next qword from VU memory.
    commitReadyPipelines();
    progressXgkick();
}

void VU1Interpreter::advanceTo(uint64_t targetCycle)
{
    while (m_cycle < targetCycle)
    {
        // No VU instruction executes inside this interval. Once all scheduled
        // results/stores have retired, VU memory is stable until the next GIF
        // tag boundary. Group only those idle cycles; submission still occurs
        // at the exact final qword's cycle, before advancing further.
        if (m_fdiv.valid || (m_flagSlots | m_efuSlots | m_storeSlots) != 0u)
        {
            advanceOneCycle();
            continue;
        }
        if (!m_xgkick.active)
        {
            m_cycle = targetCycle;
            m_state.cycles = m_cycle;
            return;
        }
        const uint32_t qwords = m_xgkick.currentTagEnd
            ? (m_xgkick.currentTagEnd - m_xgkick.copiedBytes) / 16u : 1u;
        const uint32_t untilBoundary = qwords * 2u - m_xgkick.cycleCredit;
        const uint32_t elapsed = static_cast<uint32_t>(std::min<uint64_t>(targetCycle - m_cycle, untilBoundary));
        m_cycle += elapsed;
        m_state.cycles = m_cycle;
        progressXgkick(elapsed);
    }
}

bool VU1Interpreter::pipelinesPending() const
{
    return m_fdiv.valid || m_xgkick.active ||
           m_nextWriteSequence > m_cycle ||
           (m_flagSlots | m_efuSlots | m_storeSlots) != 0u;
}

bool VU1Interpreter::nativeRegistersReady()
{
    if (m_nativeRegistersReady || m_nextWriteSequence <= m_cycle) return m_nativeRegistersReady = true;
    for (const auto &reg : m_vfReady)
        for (uint64_t cycle : reg) if (cycle > m_cycle) return false;
    for (uint64_t cycle : m_viReady) if (cycle > m_cycle) return false;
    for (uint64_t cycle : m_accReady) if (cycle > m_cycle) return false;
    // Native application only advances the clock and does not write these
    // scoreboards. run() invalidates before markPairWrites can change them.
    m_nativeRegistersReady = true;
    return true;
}

void VU1Interpreter::flushPipelines()
{
    while (pipelinesPending())
        advanceOneCycle();
}

uint64_t VU1Interpreter::calculatePairReadyCycle(const DecodedInstructionPair &decoded) const
{
    uint64_t ready = m_cycle;
    if (m_nextWriteSequence > m_cycle)
    {
        const auto usageReady = [&](const InstructionUsage &usage) {
            for (uint32_t index = 0; index < usage.vfReadCount; ++index)
            {
                const VfAccess &access = usage.vfRead[index];
                const auto &cycles = m_vfReady[access.reg];
                if (access.lanes & 8u) ready = std::max(ready, cycles[0]);
                if (access.lanes & 4u) ready = std::max(ready, cycles[1]);
                if (access.lanes & 2u) ready = std::max(ready, cycles[2]);
                if (access.lanes & 1u) ready = std::max(ready, cycles[3]);
            }
            for (uint32_t regs = usage.viRead & 0xFFFEu; regs != 0u; regs &= regs - 1u)
                ready = std::max(ready, m_viReady[std::countr_zero(regs)]);
        };
        // ACC is forwarded: its result is always ready for the next pair.
        static_assert(kAccForwardLatency == 1u);
        usageReady(decoded.upperUsage);
        usageReady(decoded.lowerUsage);
    }
    const InstructionUsage &lower = decoded.lowerUsage;
    if (m_fdiv.valid && (lower.pipeline == PipelineFdiv || lower.waitQ))
        ready = std::max(ready, m_fdiv.readyCycle);
    if (lower.pipeline == PipelineEfu)
        ready = std::max(ready, m_efuResourceReady);
    if (lower.waitP && m_efuSlots != 0u)
        for (const ScalarPipelineEntry &entry : m_efu)
            if (entry.valid)
                ready = std::max(ready, entry.readyCycle);
    if (lower.pipeline == PipelineXgkick && m_xgkick.active)
        ready = std::max(ready, m_cycle + 1u);
    return ready;
}

void VU1Interpreter::markPairWrites(const DecodedInstructionPair &decoded)
{
    const VfAccess lowerWrite = decoded.lowerUsage.vfWrite;
    if (lowerWrite.reg != 0u &&
        decoded.suppressedLowerVf != lowerWrite.reg)
    {
        const uint32_t latency = decoded.lowerUsage.vfLatency != 0u
                                     ? decoded.lowerUsage.vfLatency
                                     : decoded.lowerUsage.latency;
        const uint64_t done = m_cycle + latency;
        m_nextWriteSequence = std::max(m_nextWriteSequence, done);
        auto &cycles = m_vfReady[lowerWrite.reg];
        if (lowerWrite.lanes & 8u) cycles[0] = done;
        if (lowerWrite.lanes & 4u) cycles[1] = done;
        if (lowerWrite.lanes & 2u) cycles[2] = done;
        if (lowerWrite.lanes & 1u) cycles[3] = done;
    }

    const VfAccess upperWrite = decoded.upperUsage.vfWrite;
    if (upperWrite.reg != 0u)
    {
        const uint32_t latency = decoded.upperUsage.vfLatency != 0u
                                     ? decoded.upperUsage.vfLatency
                                     : decoded.upperUsage.latency;
        const uint64_t done = m_cycle + latency;
        m_nextWriteSequence = std::max(m_nextWriteSequence, done);
        auto &cycles = m_vfReady[upperWrite.reg];
        if (upperWrite.lanes & 8u) cycles[0] = done;
        if (upperWrite.lanes & 4u) cycles[1] = done;
        if (upperWrite.lanes & 2u) cycles[2] = done;
        if (upperWrite.lanes & 1u) cycles[3] = done;
    }

    for (uint32_t regs = decoded.lowerUsage.viWrite & 0xFFFEu; regs != 0u; regs &= regs - 1u)
    {
        const uint32_t reg = std::countr_zero(regs);
        m_viReady[reg] = m_cycle + (decoded.lowerUsage.viLatency != 0u ? decoded.lowerUsage.viLatency : decoded.lowerUsage.latency);
        m_nextWriteSequence = std::max(m_nextWriteSequence, m_viReady[reg]);
    }
    if (decoded.upperUsage.accWrite != 0u)
        m_nextWriteSequence = std::max(m_nextWriteSequence, m_cycle + kAccForwardLatency);
}

constexpr VU1Interpreter::InstructionUsage VU1Interpreter::upperUsage(uint32_t upper)
{
    InstructionUsage usage;
    usage.pipeline = PipelineFmac;
    usage.latency = kFmacLatency;

    const uint8_t op = static_cast<uint8_t>(upper & 0x3Fu);
    const uint8_t dest = DEST(upper);
    const uint8_t fs = FS(upper);
    const uint8_t ft = FT(upper);
    const uint8_t fd = FD(upper);

    if (op <= 0x2Fu)
    {
        addVfRead(usage, fs, dest);
        addVfWrite(usage, fd, dest);
        if (op <= 0x1Bu)
            addVfRead(usage, ft, laneForComponent(op & 3u));
        else if (op >= 0x28u)
            addVfRead(usage, ft, op == 0x2Eu ? 0xEu : dest);
        if (op == 0x08u || op == 0x09u || op == 0x0Au || op == 0x0Bu ||
            op == 0x0Cu || op == 0x0Du || op == 0x0Eu || op == 0x0Fu ||
            op == 0x21u || op == 0x23u || op == 0x25u || op == 0x27u ||
            op == 0x29u || op == 0x2Du || op == 0x2Eu)
        {
            usage.accRead = dest;
        }
        return usage;
    }

    if (op >= 0x3Cu)
    {
        const uint8_t special = static_cast<uint8_t>((upper & 3u) | ((upper >> 4) & 0x7Cu));
        const bool writesAcc =
            special <= 0x0Fu ||
            (special >= 0x18u && special <= 0x1Cu) ||
            special == 0x1Eu ||
            (special >= 0x20u && special <= 0x2Au) ||
            (special >= 0x2Cu && special <= 0x2Eu);
        if (writesAcc)
        {
            addVfRead(usage, fs, dest);
            if (special <= 0x1Bu)
                addVfRead(usage, ft, laneForComponent(special & 3u));
            else if ((special >= 0x28u && special <= 0x2Eu))
                addVfRead(usage, ft, special == 0x2Eu ? 0xEu : dest);
            usage.accWrite = dest;
            if ((special >= 0x08u && special <= 0x0Fu) ||
                special == 0x21u || special == 0x23u || special == 0x25u ||
                special == 0x27u || special == 0x29u || special == 0x2Du)
            {
                usage.accRead = dest;
            }
        }
        else if (special >= 0x10u && special <= 0x17u)
        {
            addVfRead(usage, fs, dest);
            addVfWrite(usage, ft, dest);
        }
        else if (special == 0x1Du)
        {
            addVfRead(usage, fs, dest);
            addVfWrite(usage, ft, dest);
        }
        else if (special == 0x1Fu)
        {
            addVfRead(usage, fs, 0xEu);
            addVfRead(usage, ft, 0x1u);
            usage.writesClip = true;
        }
        else if (special != 0x2Fu && special != 0x30u)
        {
            usage.reserved = true;
        }
        return usage;
    }

    usage.reserved = true;
    return usage;
}

constexpr VU1Interpreter::InstructionUsage VU1Interpreter::lowerUsage(uint32_t lower, Unit unit)
{
    InstructionUsage usage;
    if (lower == 0u || lower == 0x8000033Cu)
        return usage;

    const uint8_t opHi = static_cast<uint8_t>((lower >> 25) & 0x7Fu);
    const uint8_t vfT = FT(lower);
    const uint8_t vfS = FS(lower);
    const uint8_t viT = VIT(lower);
    const uint8_t viS = VIS(lower);
    const uint8_t viD = VID(lower);
    const uint8_t dest = DEST(lower);
    auto readVi = [&](uint8_t reg)
    {
        if (reg != 0u)
            usage.viRead |= static_cast<uint16_t>(1u << reg);
    };
    auto writeVi = [&](uint8_t reg)
    {
        if (reg != 0u)
            usage.viWrite |= static_cast<uint16_t>(1u << reg);
    };

    switch (opHi)
    {
    case 0x00:
        usage.pipeline = PipelineLsu;
        usage.latency = 4u;
        readVi(viS);
        addVfWrite(usage, vfT, dest);
        return usage;
    case 0x01:
        usage.pipeline = PipelineLsu;
        usage.latency = 1u;
        readVi(viT);
        addVfRead(usage, vfS, dest);
        return usage;
    case 0x04:
        usage.pipeline = PipelineLsu;
        usage.latency = 4u;
        readVi(viS);
        writeVi(viT);
        return usage;
    case 0x05:
        usage.pipeline = PipelineLsu;
        usage.latency = 1u;
        readVi(viS);
        readVi(viT);
        return usage;
    case 0x08:
    case 0x09:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.delaysNextBranchRead = true;
        readVi(viS);
        writeVi(viT);
        return usage;
    case 0x10:
    case 0x12:
    case 0x13:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.readsClip = true;
        writeVi(1u);
        return usage;
    case 0x11:
        usage.pipeline = PipelineFmac;
        usage.latency = kFmacLatency;
        usage.writesClip = true;
        return usage;
    case 0x14:
    case 0x16:
    case 0x17:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        writeVi(viT);
        return usage;
    case 0x15:
        usage.pipeline = PipelineFmac;
        usage.latency = kFmacLatency;
        return usage;
    case 0x18:
    case 0x1A:
    case 0x1B:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        readVi(viS);
        writeVi(viT);
        return usage;
    case 0x1C:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.readsClip = true;
        writeVi(viT);
        return usage;
    case 0x20:
        usage.pipeline = PipelineBranch;
        return usage;
    case 0x21:
        usage.pipeline = PipelineBranch;
        usage.latency = 1u;
        writeVi(viT);
        return usage;
    case 0x24:
        usage.pipeline = PipelineBranch;
        readVi(viS);
        return usage;
    case 0x25:
        usage.pipeline = PipelineBranch;
        usage.latency = 1u;
        readVi(viS);
        writeVi(viT);
        return usage;
    case 0x28:
    case 0x29:
        usage.pipeline = PipelineBranch;
        readVi(viS);
        readVi(viT);
        return usage;
    case 0x2C:
    case 0x2D:
    case 0x2E:
    case 0x2F:
        usage.pipeline = PipelineBranch;
        readVi(viS);
        return usage;
    case 0x40:
        break;
    default:
        usage.reserved = true;
        return usage;
    }

    const uint8_t direct = static_cast<uint8_t>(lower & 0x3Fu);
    if (direct == 0x30u || direct == 0x31u || direct == 0x34u || direct == 0x35u)
    {
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.delaysNextBranchRead = true;
        readVi(viS);
        readVi(viT);
        writeVi(viD);
        return usage;
    }
    if (direct == 0x32u)
    {
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.delaysNextBranchRead = true;
        readVi(viS);
        writeVi(viT);
        return usage;
    }
    if (direct < 0x3Cu)
    {
        usage.reserved = true;
        return usage;
    }

    const uint8_t special = static_cast<uint8_t>((lower & 3u) | ((lower >> 4) & 0x7Cu));
    switch (special)
    {
    case 0x30:
    case 0x31:
        usage.pipeline = PipelineFmac;
        usage.latency = 4u;
        addVfRead(usage, vfS, special == 0x31u ? 0xFu : dest);
        addVfWrite(usage, vfT, dest);
        break;
    case 0x34:
    case 0x36:
        usage.pipeline = PipelineLsu;
        usage.latency = 4u;
        usage.viLatency = 1u;
        usage.delaysNextBranchRead = true;
        readVi(viS);
        writeVi(viS);
        addVfWrite(usage, vfT, dest);
        break;
    case 0x35:
    case 0x37:
        usage.pipeline = PipelineLsu;
        usage.latency = 1u;
        usage.delaysNextBranchRead = true;
        readVi(viT);
        writeVi(viT);
        addVfRead(usage, vfS, dest);
        break;
    case 0x38:
        usage.pipeline = PipelineFdiv;
        usage.latency = 7u;
        addVfRead(usage, vfS, laneForComponent((lower >> 21) & 3u));
        addVfRead(usage, vfT, laneForComponent((lower >> 23) & 3u));
        break;
    case 0x39:
        usage.pipeline = PipelineFdiv;
        usage.latency = 7u;
        addVfRead(usage, vfT, laneForComponent((lower >> 23) & 3u));
        break;
    case 0x3A:
        usage.pipeline = PipelineFdiv;
        usage.latency = 13u;
        addVfRead(usage, vfS, laneForComponent((lower >> 21) & 3u));
        addVfRead(usage, vfT, laneForComponent((lower >> 23) & 3u));
        break;
    case 0x3B:
        usage.pipeline = PipelineFdiv;
        usage.waitQ = true;
        break;
    case 0x3C:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.delaysNextBranchRead = true;
        addVfRead(usage, vfS, laneForComponent((lower >> 21) & 3u));
        writeVi(viT);
        break;
    case 0x3D:
        usage.pipeline = PipelineFmac;
        usage.latency = 4u;
        readVi(viS);
        addVfWrite(usage, vfT, dest);
        break;
    case 0x3E:
        usage.pipeline = PipelineLsu;
        usage.latency = 4u;
        readVi(viS);
        writeVi(viT);
        break;
    case 0x3F:
        usage.pipeline = PipelineLsu;
        usage.latency = 1u;
        readVi(viS);
        readVi(viT);
        break;
    case 0x40:
    case 0x41:
        usage.pipeline = PipelineFmac;
        usage.latency = 4u;
        addVfWrite(usage, vfT, dest);
        break;
    case 0x42:
    case 0x43:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        addVfRead(usage, vfS, laneForComponent((lower >> 21) & 3u));
        break;
    case 0x64:
        if (unit == Unit::VU0)
        {
            usage.reserved = true;
            break;
        }
        usage.pipeline = PipelineFmac;
        usage.latency = 4u;
        addVfWrite(usage, vfT, dest);
        break;
    case 0x68:
    case 0x69:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        writeVi(viT);
        break;
    case 0x6C:
        if (unit == Unit::VU0)
        {
            usage.reserved = true;
            break;
        }
        usage.pipeline = PipelineXgkick;
        usage.latency = 2u;
        readVi(viS);
        break;
    case 0x70:
    case 0x71:
    case 0x72:
    case 0x73:
    case 0x74:
    case 0x75:
    case 0x76:
    case 0x77:
    case 0x78:
    case 0x79:
    case 0x7A:
    case 0x7C:
    case 0x7D:
        if (unit == Unit::VU0)
        {
            usage.reserved = true;
            break;
        }
        usage.pipeline = PipelineEfu;
        switch (special)
        {
        case 0x70:
            usage.latency = 11u;
            break;
        case 0x71:
        case 0x72:
        case 0x77:
            usage.latency = 18u;
            break;
        case 0x73:
            usage.latency = 24u;
            break;
        case 0x74:
        case 0x75:
        case 0x7C:
            usage.latency = 54u;
            break;
        case 0x76:
        case 0x78:
        case 0x7A:
            usage.latency = 12u;
            break;
        case 0x79:
            usage.latency = 29u;
            break;
        case 0x7D:
            usage.latency = 44u;
            break;
        default:
            break;
        }
        if (special >= 0x70u && special <= 0x73u)
            addVfRead(usage, vfS, 0xEu);
        else if (special == 0x74u)
            addVfRead(usage, vfS, 0xCu);
        else if (special == 0x75u)
            addVfRead(usage, vfS, 0xAu);
        else if (special == 0x76u)
            addVfRead(usage, vfS, 0xFu);
        else
            addVfRead(usage, vfS, laneForComponent((lower >> 21) & 3u));
        break;
    case 0x7B:
        if (unit == Unit::VU0)
        {
            usage.reserved = true;
            break;
        }
        usage.pipeline = PipelineEfu;
        usage.waitP = true;
        break;
    default:
        usage.reserved = true;
        break;
    }
    return usage;
}

VU1Interpreter::DecodedInstructionPair VU1Interpreter::decodeInstructionPair(const uint8_t *vuCode, uint32_t pc) const
{
    DecodedInstructionPair decoded;
    std::memcpy(&decoded.lower, vuCode + pc, sizeof(decoded.lower));
    std::memcpy(&decoded.upper, vuCode + pc + sizeof(decoded.lower), sizeof(decoded.upper));
    decoded.iBit = (decoded.upper & 0x80000000u) != 0u;
    decoded.eBit = (decoded.upper & 0x40000000u) != 0u;
    decoded.mBit = (decoded.upper & 0x20000000u) != 0u;
    decoded.dBit = (decoded.upper & 0x10000000u) != 0u;
    decoded.tBit = (decoded.upper & 0x08000000u) != 0u;
    decoded.upperUsage = upperUsage(decoded.upper);
    if (!decoded.iBit)
        decoded.lowerUsage = lowerUsage(decoded.lower, m_unit);

    const uint8_t upperWriteReg = decoded.upperUsage.vfWrite.reg;
    if (upperWriteReg != 0u && (vfReadLanes(decoded.lowerUsage, upperWriteReg) != 0u || decoded.lowerUsage.vfWrite.reg == upperWriteReg))
    {
        decoded.upperVfShadowReg = upperWriteReg;
        if (decoded.lowerUsage.vfWrite.reg == upperWriteReg)
            decoded.suppressedLowerVf = upperWriteReg;
    }
    return decoded;
}

void VU1Interpreter::rebuildDecodedCodeCache(const uint8_t *vuCode, uint32_t codeSize,
                                             const PS2Memory *memory, uint64_t generation)
{
    const uint32_t pairCount = std::min<uint32_t>(codeSize / 8u, kMaxDecodedPairs);
    for (uint32_t i = 0; i < pairCount; ++i)
        m_decodedCodeCache[i] = decodeInstructionPair(vuCode, i * 8u);

    // local: PS2_VU_DUMP=FOLDER writes each distinct microcode image once (input of tools/vugen.py).
    static const char *dump = std::getenv("PS2_VU_DUMP");
    if (dump)
    {
        uint64_t h = 1469598103934665603ull;
        for (uint32_t i = 0; i < codeSize; ++i) h = (h ^ vuCode[i]) * 1099511628211ull;
        char name[512];
        std::snprintf(name, sizeof(name), "%s/vu%d-%016llx.bin", dump, m_unit == Unit::VU1 ? 1 : 0, (unsigned long long)h);
        if (!std::filesystem::exists(name))
            if (FILE *f = std::fopen(name, "wb")) { std::fwrite(vuCode, 1, codeSize, f); std::fclose(f); }
    }

    m_cachedVuCode = vuCode;
    m_cachedMemory = memory;
    m_cachedCodeSize = codeSize;
    m_cachedCodeGeneration = generation;
    m_decodedCodeCacheValid = true;
}

VU1Interpreter::DecodedInstructionPair VU1Interpreter::getDecodedInstructionPairForPc(
    const uint8_t *vuCode, uint32_t codeSize, PS2Memory *memory, uint32_t pc)
{
    if ((pc & 7u) != 0u)
        return decodeInstructionPair(vuCode, pc);

    const bool trackedVu1Code = memory != nullptr &&
                                ((m_unit == Unit::VU1 && vuCode == memory->getVU1Code()) ||
                                 (m_unit == Unit::VU0 && vuCode == memory->getVU0Code()));
    if (!trackedVu1Code)
        return decodeInstructionPair(vuCode, pc);

    const uint64_t generation = m_unit == Unit::VU1 ? memory->getVU1CodeGeneration() : memory->getVU0CodeGeneration();
    if (!m_decodedCodeCacheValid ||
        m_cachedVuCode != vuCode ||
        m_cachedMemory != memory ||
        m_cachedCodeSize != codeSize ||
        m_cachedCodeGeneration != generation)
    {
        rebuildDecodedCodeCache(vuCode, codeSize, memory, generation);
    }
    const uint32_t pairIndex = pc / 8u;
    if (pairIndex >= kMaxDecodedPairs)
        return decodeInstructionPair(vuCode, pc);
    return m_decodedCodeCache[pairIndex];
}

void VU1Interpreter::reportReservedInstruction(bool upper, uint32_t instruction)
{
    RUNTIME_ERROR(
        "[VU" << (m_unit == Unit::VU1 ? "1" : "0")
              << " reserved " << (upper ? "upper" : "lower")
              << "] cycle=" << m_cycle
              << " pc=0x" << std::hex << m_state.pc
              << " instruction=0x" << instruction
              << std::dec << '\n');
    m_stopRequested = true;
}

#include "rumble_vu1.inl"
#ifdef RUMBLE_VU1_STATIC
static bool staticShadowRun() { return staticShadow; }
#else
static bool staticShadowRun() { return false; }
#endif

void VU1Interpreter::execute(uint8_t *vuCode, uint32_t codeSize,
                             uint8_t *vuData, uint32_t dataSize,
                             GS &gs, PS2Memory *memory,
                             uint32_t startPC, uint32_t top, uint32_t itop,
                             uint32_t maxCycles)
{
    resetScheduler();
    m_state.pc = startPC & microAddressMask();
    m_state.ebit = false;
    m_state.haltAfterDelaySlot = false;
    m_state.stoppedByD = false;
    m_state.stoppedByT = false;
    m_state.top = top;
    m_state.itop = itop;
    m_state.branchPending = false;
    m_state.branchTarget = 0;
    m_state.branchDelay = 0;
    m_state.vf[0][0] = 0.0f;
    m_state.vf[0][1] = 0.0f;
    m_state.vf[0][2] = 0.0f;
    m_state.vf[0][3] = 1.0f;
    ProfileVuRun profile(m_unit, false, m_cycle, m_state);
    run(vuCode, codeSize, vuData, dataSize, gs, memory, maxCycles);
}

void VU1Interpreter::resume(uint8_t *vuCode, uint32_t codeSize,
                            uint8_t *vuData, uint32_t dataSize,
                            GS &gs, PS2Memory *memory,
                            uint32_t top, uint32_t itop, uint32_t maxCycles)
{
    m_state.top = top;
    m_state.itop = itop;
    m_state.stoppedByD = false;
    m_state.stoppedByT = false;
    const bool compare = m_unit == Unit::VU1 &&
        rumble_vu::beginComparison(m_state, vuCode, codeSize, vuData, dataSize, memory);
    const bool clipSample = m_unit == Unit::VU1 &&
        rumble_vu::beginClipSample(m_state, vuCode, codeSize, vuData, dataSize, memory,
                                  !pipelinesPending() && m_state.cycles == m_cycle, maxCycles);
    bool compareClip = false;
    {
        ProfileVuRun profile(m_unit, true, m_cycle, m_state);
        if (!compare && !clipSample && m_unit == Unit::VU1 &&
            ((m_state.pc == 0x1428 && rumble_vu::nativeReady()) || rumble_vu::clipNativeEnabled(m_state.pc)) &&
            !traceVuTransfers() && !pipelinesPending() && !m_stopRequested &&
            !m_pendingHaltD && !m_pendingHaltT && !m_state.ebit && !m_state.haltAfterDelaySlot &&
            !m_state.branchPending && !m_state.dBitEnabled && !m_state.tBitEnabled &&
            m_state.cycles == m_cycle && m_efuResourceReady <= m_cycle)
        {
            ProfileNativeStages nativeProfile(m_state.pc);
            const bool ready = nativeRegistersReady();
            const auto *clipPacket = ready && (m_state.pc == 0x1618 || m_state.pc == 0xb38 || m_state.pc == 0x400 || m_state.pc == 0x840 || m_state.pc == 0xdb0 || m_state.pc == 0x24c0 || m_state.pc == 0x20) ?
                rumble_vu::prepareClipNative(m_state, vuCode, codeSize, vuData, dataSize, memory, maxCycles, compareClip) : nullptr;
            const int clipPreviousRounding = clipPacket ? std::fegetround() : -1;
            if (clipPacket && !compareClip && !clipSample && clipPreviousRounding != -1 &&
                std::fesetround(FE_TOWARDZERO) == 0)
            {
                struct RestoreClipRounding { int mode; ~RestoreClipRounding() { std::fesetround(mode); } } restore{clipPreviousRounding};
                const uint32_t entryPc = m_state.pc;
                nativeProfile.beginApplication();
                applyNativeClip(*clipPacket,rumble_vu::preparedClipTransfers(),vuCode,vuData,dataSize,gs,memory);
                rumble_vu::recordClipNativeExecution(clipPacket->totalCycles, entryPc);
                return;
            }
            if (clipPacket && !compareClip) rumble_vu::undoClip(); // not applied after all
            const auto *packet = ready && m_state.pc == 0x1428 ? rumble_vu::prepareNative(m_state, vuCode, codeSize, vuData, dataSize, memory, maxCycles) : nullptr;
            const int previous = packet ? std::fegetround() : -1;
            if (packet && previous != -1 && std::fesetround(FE_TOWARDZERO) == 0)
            {
                struct RestoreRounding { int mode; ~RestoreRounding() { std::fesetround(mode); } } restore{previous};
                nativeProfile.beginApplication();
                applyNativePacket(*packet,vuCode,vuData,dataSize,gs,memory);
                rumble_vu::recordNativeExecution(packet->totalCycles);
                return;
            }
        }
        run(vuCode, codeSize, vuData, dataSize, gs, memory, maxCycles);
    }
    if (compare) rumble_vu::endComparison(m_state, vuData);
    if (compareClip)
        rumble_vu::endClipComparison(m_state, vuData, !pipelinesPending() && m_state.cycles == m_cycle);
    // Rejection-only sampling may begin inside prepareClipNative after the
    // normal entry sampling check. endClipSample checks its state owner.
    rumble_vu::endClipSample(m_state, vuData, !pipelinesPending() && m_state.cycles == m_cycle);
}

void VU1Interpreter::run(uint8_t *vuCode, uint32_t codeSize,
                         uint8_t *vuData, uint32_t dataSize,
                         GS &gs, PS2Memory *memory, uint32_t maxCycles)
{
    m_nativeRegistersReady = false;
    m_activeVuData = vuData;
    m_activeVuDataSize = dataSize;
    m_activeGs = &gs;
    m_activeMemory = memory;

    const int previousRoundingMode = std::fegetround();
    const bool useVuRounding = std::fesetround(FE_TOWARDZERO) == 0;
    const uint64_t budgetEnd = m_cycle + maxCycles;
    bool programEnded = false;
    // Micro code cannot change while the program runs; validate the cache once.
    if (m_state.pc + 8u <= codeSize)
        (void)getDecodedInstructionPairForPc(vuCode, codeSize, memory, m_state.pc);
    // advanceOneCycle commits each cycle boundary, including across resume.
    // execute starts with empty pipelines, so a second scan here is redundant.
#ifdef RUMBLE_VU1_STATIC
    const bool compiled = dataSize == 16384u && !m_state.dBitEnabled && !m_state.tBitEnabled && !traceVuTransfers() && staticKnown(vuCode, codeSize, memory);
    uint8_t *shadowData = nullptr;
    const uint32_t entryPc = m_state.pc;
    VU1Interpreter *shadow = compiled ? beginStaticCheck(vuCode, codeSize, vuData, dataSize, gs, memory, maxCycles, shadowData) : nullptr;
    std::fesetround(FE_TOWARDZERO); // the check restored the caller's mode
#endif
    while (m_cycle < budgetEnd && !m_stopRequested)
    {
        if (m_state.pc + 8u > codeSize)
            break;
#ifdef RUMBLE_VU1_STATIC
        if (compiled && staticMap.has(m_state.pc) && !m_state.branchPending && !m_state.ebit && !m_state.haltAfterDelaySlot)
        {
            const uint64_t begun = m_cycle;
            runStatic(vuData, dataSize, gs, memory, budgetEnd);
            if (m_cycle != begun) { m_state.branchDelay = 0; continue; } // branches were resolved inside
        }
#endif

        const DecodedInstructionPair &decoded = m_decodedCodeCache[m_state.pc / 8u];
        if (decoded.upperUsage.reserved || decoded.lowerUsage.reserved)
        {
            reportReservedInstruction(decoded.upperUsage.reserved, decoded.upperUsage.reserved ? decoded.upper : decoded.lower);
            break;
        }

        uint64_t readyCycle = calculatePairReadyCycle(decoded);
        while (readyCycle > m_cycle)
        {
            if (readyCycle >= budgetEnd)
            {
                advanceTo(budgetEnd);
                break;
            }
            advanceTo(readyCycle);
            readyCycle = calculatePairReadyCycle(decoded);
        }
        if (m_cycle >= budgetEnd)
            break;

        uint8_t writtenVi = 0u;
        int32_t oldVi = 0;
        const uint32_t viWrites = decoded.lowerUsage.viWrite & 0xFFFEu;
        if (viWrites != 0u)
        {
            writtenVi = static_cast<uint8_t>(std::countr_zero(viWrites));
            oldVi = m_state.vi[writtenVi];
        }

        if (decoded.iBit)
        {
            execUpper(decoded.upper);
            float immediate = 0.0f;
            std::memcpy(&immediate, &decoded.lower, sizeof(immediate));
            m_state.i = normalizeOperand(immediate);
        }
        else if (decoded.upperVfShadowReg != 0u)
        {
            float oldVf[4]{};
            float upperVf[4]{};
            std::memcpy(oldVf,
                        m_state.vf[decoded.upperVfShadowReg],
                        sizeof(oldVf));
            execUpper(decoded.upper);
            std::memcpy(upperVf,
                        m_state.vf[decoded.upperVfShadowReg],
                        sizeof(upperVf));
            std::memcpy(m_state.vf[decoded.upperVfShadowReg],
                        oldVf,
                        sizeof(oldVf));
            execLower(decoded.lower, vuData, dataSize, gs, memory, decoded.upper);
            std::memcpy(m_state.vf[decoded.upperVfShadowReg],
                        upperVf,
                        sizeof(upperVf));
        }
        else
        {
            execUpper(decoded.upper);
            execLower(decoded.lower, vuData, dataSize, gs, memory, decoded.upper);
        }

        m_viBranchBackupValid = false;

        if (writtenVi != 0u)
            m_state.vi[writtenVi] = static_cast<int16_t>(m_state.vi[writtenVi]);

        markPairWrites(decoded);
        if (writtenVi != 0u && decoded.lowerUsage.delaysNextBranchRead)
            recordViWriteForBranch(writtenVi, oldVi);

        m_state.vf[0][0] = 0.0f;
        m_state.vf[0][1] = 0.0f;
        m_state.vf[0][2] = 0.0f;
        m_state.vf[0][3] = 1.0f;
        m_state.vi[0] = 0;

        uint32_t nextPc = m_state.pc + 8u;
        if (nextPc >= codeSize)
            nextPc = 0u;
        m_state.pc = nextPc;

        if (m_state.branchPending)
        {
            if (m_state.branchDelay == 0u)
            {
                m_state.pc = m_state.branchTarget & microAddressMask();
                m_state.branchPending = false;
            }
            else
            {
                --m_state.branchDelay;
            }
        }

        const bool dHalt = decoded.dBit && m_state.dBitEnabled;
        const bool tHalt = decoded.tBit && m_state.tBitEnabled;
        const bool haltBit = dHalt || tHalt;
        const bool haltBranch = haltBit && decoded.lowerUsage.pipeline == PipelineBranch;

        if (m_state.haltAfterDelaySlot)
        {
            m_state.stoppedByD = m_pendingHaltD;
            m_state.stoppedByT = m_pendingHaltT;
            programEnded = true;
        }
        else if (m_state.ebit)
            programEnded = true;
        else if (haltBit && !haltBranch)
        {
            m_state.stoppedByD = dHalt;
            m_state.stoppedByT = tHalt;
            programEnded = true;
        }
        else if (decoded.eBit)
            m_state.ebit = true;
        else if (haltBranch)
        {
            m_state.haltAfterDelaySlot = true;
            m_pendingHaltD = dHalt;
            m_pendingHaltT = tHalt;
        }

        advanceOneCycle();
        if (programEnded)
            break;
    }

    if (programEnded)
    {
        flushPipelines();
        m_state.ebit = false;
        m_state.haltAfterDelaySlot = false;
        m_pendingHaltD = false;
        m_pendingHaltT = false;
    }
    m_state.cycles = m_cycle;
#ifdef RUMBLE_VU1_STATIC
    if (shadow) endStaticCheck(*shadow, shadowData, vuData, entryPc);
#endif
    if (useVuRounding && previousRoundingMode != -1)
        std::fesetround(previousRoundingMode);
}
