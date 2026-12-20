#include <map>
// Opt-in retail development autopilot. Executes the owned game's recompiled AI;
// contains no decompiled implementation, routes, or game assets.
#include "game_overrides.h"
#include "rr_touch.h"
#include "rr_save.h"
#include "rr_lang.h"
#include "rr_hud.h"
#include "rr_lag.h"
#include "rumble_net.h"
#include "runtime/graphics_thread.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"
#include <cmath>
#include <array>
#include <deque>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <utility>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <set>
#include <sstream>
#include <locale>
void rumbleWatch(uint8_t *ram, uint32_t at); // rumble_watch.inl (PC)
void rumbleShot(const char *path); // ps2_runtime.cpp: a test, the next frame shown to a PNG

void gsTexLog(uint32_t clock, uint32_t step); // gs_frontend.cpp, a test log
namespace rumble_pickup_diagnostics
{
    // Fixed history, no images/files or retained game records. External readers
    // require the same even stamp before and after reading a slot.
    struct Sample
    {
        std::atomic<uint64_t> stamp{0}, nanoseconds{0};
        std::atomic<uint32_t> clock{0}, records{0}, groups{0}, viewport{0};
    };
    std::array<Sample, 64> samples{};
    std::atomic<uint64_t> published{0}, invalid{0};
}

namespace rumble_object_diagnostics
{
    struct Entry
    {
        std::atomic<uint64_t> stamp{0}, calls{0}, completed{0}, interrupted{0};
        std::atomic<uint64_t> completedNanoseconds{0}, maximumNanoseconds{0};
        std::atomic<uint32_t> model{0}, object{0};
        std::atomic<uint64_t> submittedTags{0}, submittedBytes{0};
        std::atomic<uint64_t> vuCompleted{0}, vuInterrupted{0}, vuNanoseconds{0}, vuMaximumNanoseconds{0};
    };
    // Single EE writer, bounded table; no allocations, samples, images or files.
    std::array<Entry, 512> entries{};
    std::atomic<uint64_t> overflow{0};
    std::atomic<uint64_t> emittedTags{0}, matchedTags{0}, unownedTags{0}, mismatchedTags{0}, tagEvictions{0};
    std::atomic<uint64_t> unownedVuCompleted{0}, unownedVuInterrupted{0}, unownedVuNanoseconds{0};
}

namespace rumble_producer_diagnostics
{
    struct Entry
    {
        std::atomic<uint64_t> stamp{0}, tags{0}, bytes{0}, completed{0}, interrupted{0}, nanoseconds{0}, maximum{0};
        std::atomic<uint32_t> pc{0}, exampleSource{0};
        std::atomic<uint32_t> node{0}, model{0};
    };
    std::array<Entry, 512> entries{};
    std::atomic<uint64_t> overflow{0}, emitted{0}, matched{0};
}

ps2_game_overrides::DevelopmentProducerTiming ps2_game_overrides::developmentProducerTiming(uint32_t pc, uint32_t node)
{
    DevelopmentProducerTiming total{};
    for (const auto &entry : rumble_producer_diagnostics::entries)
        for (unsigned attempt = 0; attempt < 3; ++attempt)
        {
            const auto stamp = entry.stamp.load(std::memory_order_acquire);
            if (stamp & 1) continue;
            if (entry.pc.load(std::memory_order_relaxed) != pc) break;
            if (node && entry.node.load(std::memory_order_relaxed) != node) break;
            const DevelopmentProducerTiming result{entry.tags.load(), entry.bytes.load(), entry.completed.load(),
                entry.interrupted.load(), entry.nanoseconds.load(), entry.maximum.load(), entry.exampleSource.load()};
            if (stamp == entry.stamp.load(std::memory_order_acquire))
            {
                total.submittedTags += result.submittedTags; total.submittedBytes += result.submittedBytes;
                total.completed += result.completed; total.interrupted += result.interrupted;
                total.nanoseconds += result.nanoseconds;
                if (result.maximumNanoseconds > total.maximumNanoseconds) total.maximumNanoseconds = result.maximumNanoseconds;
                total.exampleSource = result.exampleSource;
                break;
            }
        }
    return total;
}

ps2_game_overrides::DevelopmentObjectTiming ps2_game_overrides::developmentObjectTiming(uint32_t model, uint32_t object)
{
    DevelopmentObjectTiming total{};
    for (const auto &entry : rumble_object_diagnostics::entries)
        for (unsigned attempt = 0; attempt < 3; ++attempt)
        {
            const auto stamp = entry.stamp.load(std::memory_order_acquire);
            if (stamp & 1) continue;
            if (entry.model.load(std::memory_order_relaxed) != model) break;
            if (object && entry.object.load(std::memory_order_relaxed) != object) break;
            const DevelopmentObjectTiming result{entry.calls.load(), entry.completed.load(), entry.interrupted.load(),
                entry.completedNanoseconds.load(), entry.maximumNanoseconds.load(),
                entry.submittedTags.load(), entry.submittedBytes.load(), entry.vuCompleted.load(),
                entry.vuInterrupted.load(), entry.vuNanoseconds.load(), entry.vuMaximumNanoseconds.load()};
            if (stamp == entry.stamp.load(std::memory_order_acquire))
            {
                total.calls += result.calls; total.completed += result.completed;
                total.interrupted += result.interrupted;
                total.submittedTags += result.submittedTags; total.submittedBytes += result.submittedBytes;
                total.vuCompleted += result.vuCompleted; total.vuInterrupted += result.vuInterrupted;
                total.vuNanoseconds += result.vuNanoseconds;
                if (result.vuMaximumNanoseconds > total.vuMaximumNanoseconds)
                    total.vuMaximumNanoseconds = result.vuMaximumNanoseconds;
                total.completedNanoseconds += result.completedNanoseconds;
                if (result.maximumNanoseconds > total.maximumNanoseconds)
                    total.maximumNanoseconds = result.maximumNanoseconds;
                break;
            }
        }
    return total;
}

namespace
{
    constexpr uint32_t kInitPlayer = 0x17a680, kInput = 0x173f60;
    constexpr uint32_t kBasic = 0x175790, kAllocate = 0x120e60;
    constexpr uint32_t kAiHead = 0x1f2868, kDifficultyScale = 0x22873c;
    PS2Runtime *pickupRuntime = nullptr;
    PS2Runtime::RecompiledFunction pickupRender = nullptr;
    PS2Runtime *objectTimingRuntime = nullptr;
    PS2Runtime::RecompiledFunction objectRender = nullptr;
    PS2Runtime::RecompiledFunction addObjectData = nullptr, clearObjectList = nullptr;
    PS2Runtime::RecompiledFunction copyObjectData = nullptr;
    struct ProducerScope { R5900Context *context = nullptr; uint32_t pc = 0; };
    thread_local ProducerScope currentProducer{};
    constexpr uint64_t kProducerCookie = UINT64_C(0x8000000000000000);
    uint32_t diagnosticCallSite(const uint8_t *ram, uint32_t returnPc, uint32_t target)
    {
        if (!ram || returnPc < 0x100008 || returnPc > PS2_RAM_SIZE || (returnPc & 3)) return 0;
        uint32_t instruction;
        std::memcpy(&instruction, ram + returnPc - 8, 4);
        const bool jal = (instruction >> 26) == 3 && ((instruction & 0x3ffffffu) << 2) == target;
        const bool jalr = (instruction & 0xfc1fffffu) == 0x0000f809u; // JALR ra,rs
        return jal || jalr ? returnPc - 8 : 0;
    }
    rumble_producer_diagnostics::Entry *producerEntry(uint32_t pc, uint32_t node, uint32_t model)
    {
        using namespace rumble_producer_diagnostics;
        for (size_t probe = 0; probe < entries.size(); ++probe)
        {
            auto &entry = entries[(((pc >> 2) ^ (node >> 4) ^ (model >> 4)) + probe) % entries.size()];
            const auto key = entry.pc.load(std::memory_order_relaxed);
            if (!key || (key == pc && entry.node.load(std::memory_order_relaxed) == node &&
                         entry.model.load(std::memory_order_relaxed) == model)) return &entry;
        }
        ++overflow;
        return nullptr;
    }
    void observeCopiedObjectData(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (runtime != objectTimingRuntime || !copyObjectData)
            throw std::runtime_error("Rumble copied data observer owner changed");
        struct Restore
        {
            ProducerScope previous = currentProducer;
            ~Restore() { currentProducer = previous; }
        } restore;
        currentProducer = {ctx, ctx->pc == 0x12c340 ? diagnosticCallSite(ram, getRegU32(ctx, 31), 0x12c340) : 0};
        copyObjectData(ram, ctx, runtime);
    }
    struct ObjectScope
    {
        R5900Context *context = nullptr;
        uint32_t object = 0, model = 0;
    };
    thread_local ObjectScope currentObject{};
    struct ScopedObject
    {
        ObjectScope previous;
        explicit ScopedObject(ObjectScope next) : previous(currentObject) { currentObject = next; }
        ~ScopedObject() { currentObject = previous; }
    };
    struct ObjectTag
    {
        uint32_t address = 0, buffer = 0, object = 0, model = 0;
        uint64_t tag = 0, tagData = 0;
        uint32_t producerPc = 0, dataSource = 0;
        uint32_t producerNode = 0, producerModel = 0;
    };
    // One EE writer. Bounded direct map: collisions discard attribution and
    // are counted, never attributed to whichever object last used the slot.
    std::array<ObjectTag, 4096> objectTags{};

    uint64_t observeSubmittedObjectTag(void *owner, uint32_t channel, uint32_t address,
                                   uint64_t tag, uint64_t tagData, uint32_t bytes) noexcept
    {
        if (owner != objectTimingRuntime || channel != 0x10009000u || ((tag >> 28) & 7u) != 3u) return 0;
        using namespace rumble_object_diagnostics;
        const auto &source = objectTags[(address >> 5) % objectTags.size()];
        if (source.address != address || (!source.object && !source.producerPc)) { ++unownedTags; return 0; }
        if (source.tag != tag || source.tagData != tagData || bytes != (tag & 0xffffu) * 16u)
        { ++mismatchedTags; return 0; }
        if (!source.object)
        {
            if (auto *entry = producerEntry(source.producerPc, source.producerNode, source.producerModel))
            {
                entry->stamp.fetch_add(1, std::memory_order_acq_rel);
                entry->pc.store(source.producerPc, std::memory_order_relaxed);
                entry->node.store(source.producerNode, std::memory_order_relaxed);
                entry->model.store(source.producerModel, std::memory_order_relaxed);
                entry->exampleSource.store(source.dataSource, std::memory_order_relaxed);
                ++entry->tags; entry->bytes.fetch_add(bytes, std::memory_order_relaxed);
                entry->stamp.fetch_add(1, std::memory_order_release);
                ++rumble_producer_diagnostics::matched;
                // Table keys never move/reuse until observer generation changes.
                // Queued commands retain the exact mesh even if registers or
                // guest node contents subsequently change.
                return kProducerCookie | uint64_t(entry - rumble_producer_diagnostics::entries.data());
            }
            return 0;
        }
        for (size_t probe = 0; probe < entries.size(); ++probe)
        {
            auto &entry = entries[(((source.model >> 4) ^ (source.object >> 4)) + probe) % entries.size()];
            if (entry.model.load(std::memory_order_relaxed) &&
                (entry.model.load(std::memory_order_relaxed) != source.model ||
                 entry.object.load(std::memory_order_relaxed) != source.object)) continue;
            entry.stamp.fetch_add(1, std::memory_order_acq_rel);
            entry.model.store(source.model, std::memory_order_relaxed);
            entry.object.store(source.object, std::memory_order_relaxed);
            ++entry.submittedTags;
            entry.submittedBytes.fetch_add(bytes, std::memory_order_relaxed);
            entry.stamp.fetch_add(1, std::memory_order_release);
            ++matchedTags;
            return (uint64_t(source.object) << 32) | source.model;
        }
        ++overflow;
        return 0;
    }

    void observeObjectExecution(void *owner, uint64_t cookie, uint32_t, uint64_t ns, bool completed) noexcept
    {
        if (owner != objectTimingRuntime) return;
        using namespace rumble_object_diagnostics;
        if (!cookie)
        {
            if (completed) { ++unownedVuCompleted; unownedVuNanoseconds.fetch_add(ns, std::memory_order_relaxed); }
            else ++unownedVuInterrupted;
            return;
        }
        if (cookie & kProducerCookie)
        {
            const uint64_t index = cookie & ~kProducerCookie;
            if (index < rumble_producer_diagnostics::entries.size())
            {
                auto *entry = &rumble_producer_diagnostics::entries[size_t(index)];
                if (!entry->pc.load(std::memory_order_relaxed)) return;
                entry->stamp.fetch_add(1, std::memory_order_acq_rel);
                if (completed)
                {
                    ++entry->completed; entry->nanoseconds.fetch_add(ns, std::memory_order_relaxed);
                    if (ns > entry->maximum.load(std::memory_order_relaxed)) entry->maximum.store(ns, std::memory_order_relaxed);
                }
                else ++entry->interrupted;
                entry->stamp.fetch_add(1, std::memory_order_release);
            }
            return;
        }
        const uint32_t object = static_cast<uint32_t>(cookie >> 32), model = static_cast<uint32_t>(cookie);
        for (size_t probe = 0; probe < entries.size(); ++probe)
        {
            auto &entry = entries[(((model >> 4) ^ (object >> 4)) + probe) % entries.size()];
            if (entry.model.load(std::memory_order_relaxed) &&
                (entry.model.load(std::memory_order_relaxed) != model ||
                 entry.object.load(std::memory_order_relaxed) != object)) continue;
            entry.stamp.fetch_add(1, std::memory_order_acq_rel);
            entry.model.store(model, std::memory_order_relaxed); entry.object.store(object, std::memory_order_relaxed);
            if (completed)
            {
                ++entry.vuCompleted;
                entry.vuNanoseconds.fetch_add(ns, std::memory_order_relaxed);
                if (ns > entry.vuMaximumNanoseconds.load(std::memory_order_relaxed))
                    entry.vuMaximumNanoseconds.store(ns, std::memory_order_relaxed);
            }
            else ++entry.vuInterrupted;
            entry.stamp.fetch_add(1, std::memory_order_release);
            return;
        }
        ++overflow;
    }

    void observeObjectData(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (runtime != objectTimingRuntime || !addObjectData)
            throw std::runtime_error("Rumble object data observer owner changed");
        uint32_t list = 0, buffer = 0, address = 0;
        const auto read = [&](uint32_t at, uint32_t &out)
        {
            if (!ram || at > PS2_RAM_SIZE - 4) return false;
            std::memcpy(&out, ram + at, 4); return true;
        };
        const uint32_t gp = getRegU32(ctx, 28), data = getRegU32(ctx, 4), qwc = getRegU32(ctx, 5);
        const bool found = ctx->pc == 0x12c290 && gp >= 0x7c3c &&
            read(gp - 0x7c3c, list) && list <= PS2_RAM_SIZE - 12 &&
            read(list + 8, buffer) && buffer <= PS2_RAM_SIZE - 0x2b148 &&
            read(buffer + 0x2b144, address) && address >= buffer &&
            address <= buffer + 0x2b130 && !(address & 15);
        ObjectTag *slot = found ? &objectTags[(address >> 5) % objectTags.size()] : nullptr;
        if (slot)
        {
            if (slot->address && slot->address != address) ++rumble_object_diagnostics::tagEvictions;
            *slot = {}; // Also invalidate unowned writes and failed original calls.
        }
        const auto returnPc = getRegU32(ctx, 31);
        const uint32_t producerPc = currentProducer.context == ctx && currentProducer.pc
            ? currentProducer.pc : diagnosticCallSite(ram, returnPc, 0x12c290);
        uint32_t producerNode = 0, producerModel = 0;
        // Verified retail dataflow: scenery 161AB4 uses s3, track 16F944 s5.
        // Both submit [node+28], with qwc=[ [node+10]+4 ] >> 2.
        // A node identifies a mesh record, not a car/scene object instance.
        const unsigned nodeRegister = producerPc == 0x161ab4 ? 19 : producerPc == 0x16f944 ? 21 : 0;
        if (nodeRegister)
        {
            const uint32_t node = getRegU32(ctx, nodeRegister);
            uint32_t model = 0, source = 0, words = 0;
            if (node >= 0x100000 && node <= PS2_RAM_SIZE - 0x2c && !(node & 3) &&
                read(node + 0x10, model) && model >= 0x100000 && model <= PS2_RAM_SIZE - 0x60 &&
                read(node + 0x28, source) && source == data && read(model + 4, words) &&
                !(words & 3) && (words >> 2) == qwc)
            { producerNode = node; producerModel = model; }
        }
        addObjectData(ram, ctx, runtime);
        if (!slot || ctx->pc != returnPc ||
            qwc > 0xffff || data >= PS2_RAM_SIZE || (data & 15) || qwc * 16u > PS2_RAM_SIZE - data) return;
        uint64_t tag = 0, tagData = 0;
        std::memcpy(&tag, ram + address, 8); std::memcpy(&tagData, ram + address + 8, 8);
        if (tag != ((uint64_t(data) << 32) | 0x30000000u | qwc) || tagData) return;
        const bool objectKnown = currentObject.context == ctx && currentObject.object;
        if (!objectKnown && !producerPc) return;
        *slot = {address, buffer, objectKnown ? currentObject.object : 0, objectKnown ? currentObject.model : 0,
                 tag, tagData, producerPc, data, producerNode, producerModel};
        if (objectKnown) ++rumble_object_diagnostics::emittedTags;
        else ++rumble_producer_diagnostics::emitted;
    }

    void observeObjectListClear(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (runtime != objectTimingRuntime || !clearObjectList)
            throw std::runtime_error("Rumble object list observer owner changed");
        if (ctx->pc == 0x12c470)
            for (auto &tag : objectTags)
                if (tag.buffer == getRegU32(ctx, 4)) tag = {};
        clearObjectList(ram, ctx, runtime);
    }

    void observeObjectConstruction(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (runtime != objectTimingRuntime || !objectRender)
            throw std::runtime_error("Rumble object timing owner changed");
        const uint32_t object = getRegU32(ctx, 4);
        uint32_t model = 0;
        if (ram && ctx->pc == 0x168580 && ram[0x1f21e4] == 4 &&
            object >= 0x100000 && object <= PS2_RAM_SIZE - 0x74)
            std::memcpy(&model, ram + object + 0x70, 4);
        if (!model || model >= PS2_RAM_SIZE)
        {
            ScopedObject scope({});
            objectRender(ram, ctx, runtime);
            return;
        }
        const auto returnPc = getRegU32(ctx, 31);
        ScopedObject scope({ctx, object, model});
        const auto begin = std::chrono::steady_clock::now();
        auto publish = [&](bool complete)
        {
            const auto elapsed = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - begin).count());
            using namespace rumble_object_diagnostics;
            for (size_t probe = 0; probe < entries.size(); ++probe)
            {
                auto &entry = entries[(((model >> 4) ^ (object >> 4)) + probe) % entries.size()];
                if (entry.model.load(std::memory_order_relaxed) &&
                    (entry.model.load(std::memory_order_relaxed) != model ||
                     entry.object.load(std::memory_order_relaxed) != object)) continue;
                entry.stamp.fetch_add(1, std::memory_order_acq_rel);
                entry.model.store(model, std::memory_order_relaxed);
                entry.object.store(object, std::memory_order_relaxed);
                ++entry.calls;
                if (complete)
                {
                    ++entry.completed;
                    entry.completedNanoseconds.fetch_add(elapsed, std::memory_order_relaxed);
                    const auto maximum = entry.maximumNanoseconds.load(std::memory_order_relaxed);
                    if (elapsed > maximum) entry.maximumNanoseconds.store(elapsed, std::memory_order_relaxed);
                }
                else ++entry.interrupted;
                entry.stamp.fetch_add(1, std::memory_order_release);
                return;
            }
            ++overflow;
        };
        try { objectRender(ram, ctx, runtime); }
        catch (...) { publish(false); throw; }
        // Checkpoints can unwind the original before completion. Do not report
        // that partial host call as a complete object's construction time.
        publish(ctx->pc == returnPc);
    }

    void applyObjectTiming(PS2Runtime &runtime)
    {
        const char *enabled = std::getenv("PS2_RUMBLE_OBJECT_PROFILE");
        if (!enabled || std::strcmp(enabled, "1") != 0 || !runtime.hasFunction(0x168580)) return;
        if (runtime.lookupFunction(0x168580) == observeObjectConstruction) return;
        objectTimingRuntime = &runtime;
        objectRender = runtime.lookupFunction(0x168580);
        for (auto &entry : rumble_object_diagnostics::entries)
        {
            entry.stamp.store(0); entry.model.store(0); entry.object.store(0); entry.calls.store(0);
            entry.completed.store(0); entry.interrupted.store(0);
            entry.completedNanoseconds.store(0); entry.maximumNanoseconds.store(0);
            entry.submittedTags.store(0); entry.submittedBytes.store(0);
            entry.vuCompleted.store(0); entry.vuInterrupted.store(0);
            entry.vuNanoseconds.store(0); entry.vuMaximumNanoseconds.store(0);
        }
        rumble_object_diagnostics::overflow.store(0);
        rumble_object_diagnostics::emittedTags.store(0); rumble_object_diagnostics::matchedTags.store(0);
        rumble_object_diagnostics::unownedTags.store(0); rumble_object_diagnostics::mismatchedTags.store(0);
        rumble_object_diagnostics::tagEvictions.store(0);
        rumble_object_diagnostics::unownedVuCompleted.store(0);
        rumble_object_diagnostics::unownedVuInterrupted.store(0);
        rumble_object_diagnostics::unownedVuNanoseconds.store(0);
        objectTags.fill({});
        for (auto &entry : rumble_producer_diagnostics::entries)
        {
            entry.stamp.store(0); entry.pc.store(0); entry.exampleSource.store(0);
            entry.node.store(0); entry.model.store(0);
            entry.tags.store(0); entry.bytes.store(0); entry.completed.store(0);
            entry.interrupted.store(0); entry.nanoseconds.store(0); entry.maximum.store(0);
        }
        rumble_producer_diagnostics::overflow.store(0);
        rumble_producer_diagnostics::emitted.store(0); rumble_producer_diagnostics::matched.store(0);
        if (runtime.hasFunction(0x12c290) && runtime.hasFunction(0x12c470))
        {
            addObjectData = runtime.lookupFunction(0x12c290);
            clearObjectList = runtime.lookupFunction(0x12c470);
            runtime.replaceFunction(0x12c290, observeObjectData);
            runtime.replaceFunction(0x12c470, observeObjectListClear);
            runtime.memory().setDmaTagObserver(observeSubmittedObjectTag, &runtime, observeObjectExecution);
            if (runtime.hasFunction(0x12c340))
            {
                copyObjectData = runtime.lookupFunction(0x12c340);
                runtime.replaceFunction(0x12c340, observeCopiedObjectData);
            }
        }
        runtime.replaceFunction(0x168580, observeObjectConstruction);
        RUNTIME_LOG("[Rumble object profile] 512 object/model totals; CPU display-list construction only, not deferred rendering");
    }

    void observePickups(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (runtime != pickupRuntime || !pickupRender)
            throw std::runtime_error("Rumble pickup observer owner changed");
        // Resuming the original function must not create another observation.
        if (ram && ctx->pc == 0x1b6c70 && ram[0x1f21e4] == 4)
        {
            uint32_t queue = 0, count = 0;
            std::memcpy(&queue, ram + 0x1f4a90, 4);
            if (queue >= 0x100000 && queue <= PS2_RAM_SIZE - 0x1e04)
            {
                std::memcpy(&count, ram + queue + 0x1e00, 4);
                const auto groups = count <= 160
                    ? ps2_game_overrides::countDevelopmentPickupGroups(ram + queue, count * 48)
                    : UINT32_MAX;
                if (groups != UINT32_MAX)
                {
                    using namespace rumble_pickup_diagnostics;
                    const auto sequence = published.load(std::memory_order_relaxed) + 1;
                    auto &sample = samples[(sequence - 1) % samples.size()];
                    sample.stamp.store(sequence * 2 - 1, std::memory_order_release);
                    uint32_t clock = 0; std::memcpy(&clock, ram + 0x1f22b8, 4);
                    sample.clock.store(clock, std::memory_order_relaxed);
                    sample.records.store(count, std::memory_order_relaxed);
                    sample.groups.store(groups, std::memory_order_relaxed);
                    sample.viewport.store(getRegU32(ctx, 4), std::memory_order_relaxed);
                    sample.nanoseconds.store(std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count(), std::memory_order_relaxed);
                    sample.stamp.store(sequence * 2, std::memory_order_release);
                    published.store(sequence, std::memory_order_release);
                }
                else ++rumble_pickup_diagnostics::invalid;
            }
            else if (queue) ++rumble_pickup_diagnostics::invalid;
        }
        // Preserve original execution, arguments, memory and scheduler yields.
        pickupRender(ram, ctx, runtime);
    }

    void applyPickupObserver(PS2Runtime &runtime)
    {
        const char *enabled = std::getenv("PS2_RUMBLE_PICKUP_PROFILE");
        if (!enabled || std::strcmp(enabled, "1") != 0) return;
        if (runtime.lookupFunction(0x1b6c70) == observePickups) return;
        if (const auto original = runtime.lookupFunction(0x1b6c70))
        {
            pickupRuntime = &runtime; pickupRender = original;
            rumble_pickup_diagnostics::published.store(0);
            rumble_pickup_diagnostics::invalid.store(0);
            for (auto &sample : rumble_pickup_diagnostics::samples) sample.stamp.store(0);
            runtime.replaceFunction(0x1b6c70, observePickups);
            RUNTIME_LOG("[Rumble pickup profile] enabled: 64 in-memory records; original rendering preserved");
        }
    }
    struct Work;
    struct State
    {
        PS2Runtime *runtime = nullptr;
        PS2Runtime::RecompiledFunction init = nullptr, input = nullptr, basic = nullptr, allocate = nullptr;
        Work *work = nullptr;
        uint32_t car = 0, player = 0, ai = 0;
        bool initializingPlayer = false, initializingAi = false, originalInput = false, ready = false;
        bool extendedAllocation = false, reusedAiAllocation = false;
        bool steerOnly = false; // auto steer: only the AI's steering, never its gas or power-ups; failures fall back, never throw
        uint64_t decisions = 0;
    };
    // The development runner owns one runtime per process. A new application
    // replaces this bounded state; handlers reject a different runtime owner.
    std::shared_ptr<State> active;

    struct UpgradeState
    {
        PS2Runtime *runtime;
        PS2Runtime::RecompiledFunction prepare;
        bool calling = false;
    };
    std::shared_ptr<UpgradeState> upgrades;

    uint32_t checked(uint32_t at, size_t size)
    {
        if (!at || at >= PS2_RAM_SIZE || size > PS2_RAM_SIZE - at)
            throw std::runtime_error("Rumble dev AI: invalid guest range");
        return at;
    }
    uint32_t word(uint8_t *ram, uint32_t at)
    {
        uint32_t value; std::memcpy(&value, ram + checked(at, 4), 4); return value;
    }
    void put(uint8_t *ram, uint32_t at, uint32_t value)
    {
        std::memcpy(ram + checked(at, 4), &value, 4);
    }

    struct SpotState
    {
        PS2Runtime *runtime = nullptr;
        PS2Runtime::RecompiledFunction input = nullptr, placement = nullptr;
        ps2_game_overrides::DevelopmentRaceSpot spot;
        ps2_game_overrides::DevelopmentRaceSpotGate gate;
        uint32_t body = 0;
        bool resetting = false, placed = false;
    };
    std::shared_ptr<SpotState> benchmarkSpot;

    void spotPlacement(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        auto s = benchmarkSpot;
        if (!s || s->runtime != runtime) throw std::runtime_error("Rumble benchmark owner changed");
        // Only replace the position-query call inside this requested player's
        // original Vehicle_Reset. Every other reset/query retains game behavior.
        if (!s->resetting || ctx->pc != 0x153360 || getRegU32(ctx, 31) != 0x13621c ||
            getRegU32(ctx, 4) != s->body + 0xd0 || getRegU32(ctx, 5) != s->body + 0xd0 ||
            getRegU32(ctx, 6) != s->body + 0xa0)
        { s->placement(ram, ctx, runtime); return; }
        auto matrix = s->spot.matrix;
        matrix[13] -= .625f; // Original reset immediately adds its recovery lift.
        std::memcpy(ram + checked(s->body + 0xa0, sizeof(matrix)), matrix.data(), sizeof(matrix));
        s->placed = true;
        ctx->pc = getRegU32(ctx, 31);
    }

    void spotInput(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        auto s = benchmarkSpot;
        if (!s || s->runtime != runtime) throw std::runtime_error("Rumble benchmark owner changed");
        const auto car = getRegU32(ctx, 4);
        if (ctx->pc != kInput || s->resetting || car != word(ram, 0x1f22a0) || ram[0x1f21e4] != 4)
        { s->input(ram, ctx, runtime); return; }
        checked(car, 0x160);
        const auto config = word(ram, 0x1f21c0);
        checked(config, 0x30);
        const auto track = uint32_t(ram[0x2288b0]) * 2 + ram[0x2288b1];
        const bool eligible = track == s->spot.track && word(ram, 0x1f21d0) == 1 &&
            !word(ram, config + 0x28) && !word(ram, config + 0x2c) && !word(ram, car + 0x10c);
        if (!s->gate.update(word(ram, 0x1f22b8), eligible))
        { s->input(ram, ctx, runtime); return; }
        const auto vehicle = checked(word(ram, car + 0xec), 0xb04);
        s->body = checked(word(ram, vehicle + 12), 0x180);
        s->resetting = true; s->placed = false;
        // Resume the interrupted input with its original argument registers.
        // Scheduler-owned guest stack avoids external writes racing physics.
        ctx->pc = kInput;
        runtime->eeScheduler().bindMainContextForSyscall(*ctx, ram);
        GuestInvocation call{};
        call.kind = GuestInvocationKind::HleCall; call.tag = kInput;
        call.context = *ctx; call.context.pc = 0x1361f0;
        SET_GPR_U32(&call.context, 4, vehicle);
        SET_GPR_U32(&call.context, 29, 0); SET_GPR_U32(&call.context, 31, 0);
        call.onComplete = [s, ram](const R5900Context &, R5900Context &resume) {
            s->resetting = false;
            if (!s->placed) throw std::runtime_error("Rumble benchmark reset missed placement hook");
            resume.pc = kInput;
            RUNTIME_LOG("[Rumble benchmark] teleported track=" << s->spot.track << " clock=" << word(ram, 0x1f22b8)
                << " position=" << s->spot.matrix[12] << "," << s->spot.matrix[13] << "," << s->spot.matrix[14]);
        };
        runtime->eeScheduler().invokeCurrent(std::move(call));
    }

    void applyBenchmarkSpot(PS2Runtime &runtime)
    {
        const char *setting = std::getenv("PS2_RUMBLE_DEV_TELEPORT");
        if (!setting || !*setting) return;
        if (benchmarkSpot && benchmarkSpot->runtime == &runtime) return;
        auto s = std::make_shared<SpotState>();
        if (!ps2_game_overrides::parseDevelopmentRaceSpot(setting, s->spot))
            throw std::runtime_error("Rumble benchmark: invalid track/pose setting");
        for (auto at : {kInput, 0x1361f0u, 0x153360u})
            if (!runtime.hasFunction(at)) throw std::runtime_error("Rumble benchmark: required function missing");
        s->runtime = &runtime; s->input = runtime.lookupFunction(kInput); s->placement = runtime.lookupFunction(0x153360);
        benchmarkSpot = s;
        runtime.replaceFunction(kInput, spotInput); runtime.replaceFunction(0x153360, spotPlacement);
        RUNTIME_LOG("[Rumble benchmark] enabled for track=" << s->spot.track << "; GO + 3 game seconds; one reset per race");
    }

    struct DirectRace
    {
        PS2Runtime *runtime = nullptr;
        PS2Runtime::RecompiledFunction cycle = nullptr;
        PS2Runtime::RecompiledFunction notice = nullptr;
        uint32_t driver = 0, track = 0, level = 0;
        bool started = false, fromMenu = false; // fromMenu: an online race asked for in the menus (not at a start)
    };
    std::shared_ptr<DirectRace> directRace;
    void directRaceNotice(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        auto s = directRace;
        if (!s || s->runtime != runtime) throw std::runtime_error("Rumble direct race owner changed");
        // Startup callback167C20 returns0 for Continue, but keeps polling while
        // the card operation owns the waiting-message pointer. Its caller then
        // performs the original cleanup167860; never bypass an in-flight read.
        const auto message = word(ram, 0x1f2080), waiting = word(ram, 0x1f2058);
        if (!s->started && ctx->pc == 0x167c20 && message && message != waiting)
        {
            SET_GPR_U32(ctx, 2, 0); ctx->pc = getRegU32(ctx, 31);
            RUNTIME_LOG("[Rumble direct race] startup notice Continue; original cleanup retained");
            return;
        }
        s->notice(ram, ctx, runtime);
    }
    void directRaceIntro(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        // Presentation-only FE_PresentIntro; all module/asset initialization
        // around the call still executes. Installed only for explicit dev race.
        ctx->pc = getRegU32(ctx, 31);
    }
    void directRaceCycle(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        auto s = directRace;
        if (!s || s->runtime != runtime) throw std::runtime_error("Rumble direct race owner changed");
        // PS2_TEST_AGAIN=2 (a test, with PS2_RUMBLE_DEV_FINISH): out of the race through the results, and the next track from the menus.
        static const bool onwards = [] { const char *v = std::getenv("PS2_TEST_AGAIN"); return v && *v == '2'; }(); static int idle = 0; static bool next_ = false;
        if (s->started && onwards && ctx->pc == 0x183c10)
        {
            idle = word(ram, 0x1f21e4) == 4 && word(ram, 0x1f28fc) ? idle + 1 : 0; static uint32_t seen = 0; const uint32_t f = word(ram, 0x1f28fc) & 0x1ffffff; uint16_t m = 0; if (f) std::memcpy(&m, ram + f, 2);
            if (m != seen) { std::fprintf(stderr, "[again] menu %u phase %u%c", m, word(ram, 0x1f21e4), 10); seen = m; }
            if (m != 0 && m != 1974 && m != 2000 && idle > 150) { idle = 0; next_ = true; s->started = false; s->track = (s->track + 5) % 15; std::fprintf(stderr, "[again] next track %u%c", unsigned(s->track), 10); }
        }
        if (s->started || ctx->pc != 0x183c10) { s->cycle(ram, ctx, runtime); return; }
        const auto fe = checked(word(ram, 0x1f28fc), 0x1040);
        const auto config = checked(word(ram, 0x1f21c0), 0x38);
        uint16_t menu, next;
        std::memcpy(&menu, ram + fe, 2); std::memcpy(&next, ram + fe + 4, 2);
        // FE_PrepData queues menu100; the first cycle has not applied that
        // transition yet. Its phase4 marker confirms all preparation finished.
        if (!next_ && !s->fromMenu && (word(ram, 0x1f21e4) != 4 || (menu != 100 && next != 100)))
            throw std::runtime_error("Rumble direct race requires initialized frontend");
        // Verified single-player Single Race fields consumed by FE_PrepareRace.
        // No unlock records, file data or memory-card saves are changed.
        ram[0x22871a] = 1; ram[0x22871b] = 0; ram[0x228722] = 0;
        ram[0x228886] = ram[0x228887] = ram[0x228888] = 0;
        ram[0x228875] = 0; ram[0x228876] = 1; // Forgiving, power-ups active.
        if (const char *v = std::getenv("PS2_TEST_DIFFICULTY")) ram[0x228875] = uint8_t(std::clamp(std::atoi(v), 0, 2)); // tests: 0 Forgiving, 1 Intense, 2 No Mercy
        ram[0x228891] = 8; ram[0x228892] = 3; ram[0x228893] = 0;
        // a grid given (online, PS2_TEST_GRID): its first byte says how many race (2 players + the room's computer cars)
        if (const char *g = std::getenv("PS2_TEST_GRID"); g && std::strlen(g) == 128) { const char c[3] = {g[0], g[1], 0}; ram[0x228891] = uint8_t(std::clamp<unsigned long>(std::strtoul(c, nullptr, 16), 1, 8)); }
        if (const char *v = std::getenv("PS2_NET_LAPS")) ram[0x228892] = uint8_t(std::clamp(std::atoi(v), 1, 9)); // online: the room's laps
        if (const char *v = std::getenv("PS2_TEST_LAPS")) ram[0x228892] = uint8_t(std::clamp(std::atoi(v), 1, 9)); // tests: laps
        ram[0x2288b0] = uint8_t(s->track / 2); ram[0x2288b1] = uint8_t(s->track % 2);
        ram[fe + 0xa1b] = ram[fe + 0xa1c] = 0; ram[fe + 0xa1d] = 7;
        put(ram, config + 0x28, 0); put(ram, config + 0x2c, 0);
        // The ordinary car selector supplies controller/driver/class/order.
        // PrepareRace owns opponent choice, sorting, model IDs and asset paths.
        for (unsigned i = 0; i < 8; ++i)
        {
            auto *entry = ram + 0x1f2171 + i * 8;
            entry[0] = i ? 255 : 0; entry[1] = i ? 0 : uint8_t(s->driver);
            entry[2] = uint8_t(s->level); entry[3] = i ? 100 : 0;
            std::memcpy(ram + fe + 0x462 + i * 8, entry, 4);
        }
        s->started = true;
        ctx->pc = 0x183c10;
        runtime->eeScheduler().bindMainContextForSyscall(*ctx, ram);
        GuestInvocation call{};
        call.kind = GuestInvocationKind::HleCall; call.tag = 0x183c10;
        call.context = *ctx; call.context.pc = 0x1877d0;
        SET_GPR_U32(&call.context, 4, 0);
        SET_GPR_U32(&call.context, 29, 0); SET_GPR_U32(&call.context, 31, 0);
        call.onComplete = [s, ram, fe](const R5900Context &, R5900Context &resume) {
            // Enter the original loading handoff (FE event1974). FE_Cycle
            // clears result slots, stops music and requests the real loader.
            const uint16_t event = 1974, previous = 100, pending = 0xffff, zero = 0;
            std::memcpy(ram + fe, &event, 2); std::memcpy(ram + fe + 2, &previous, 2);
            std::memcpy(ram + fe + 4, &pending, 2); ram[fe + 6] = 1; ram[fe + 7] = 0;
            std::memcpy(ram + 0x1f29f4, &zero, 2);
            resume.pc = 0x183c10;
            RUNTIME_LOG("[Rumble direct race] prepared driver=" << s->driver << " track=" << s->track
                << " class=" << s->level << "; original loading handoff; no menu input");
        };
        runtime->eeScheduler().invokeCurrent(std::move(call));
    }
    void applyDirectRace(PS2Runtime &runtime, bool fromMenu = false)
    {
        const char *value = std::getenv("PS2_RUMBLE_DEV_RACE");
        if (!value || !*value) return;
        if (directRace && directRace->runtime == &runtime && !fromMenu) return;
        if (directRace && directRace->runtime == &runtime) // again, from the menus: the same functions stay in place
        {
            std::istringstream input(value); input.imbue(std::locale::classic()); auto &s = *directRace;
            if (!(input >> s.driver >> s.track >> s.level) || s.driver >= 36 || s.track >= 15 || s.level >= 3) return;
            s.started = false; s.fromMenu = true; RUNTIME_LOG("[Rumble direct race] again from the menus: driver=" << s.driver << " track=" << s.track); return;
        }
        auto s = std::make_shared<DirectRace>(); s->fromMenu = fromMenu;
        std::istringstream input(value); input.imbue(std::locale::classic());
        if (!(input >> s->driver >> s->track >> s->level) || s->driver >= 36 || s->track >= 15 || s->level >= 3)
            throw std::runtime_error("Rumble direct race: invalid car/track/class");
        input >> std::ws;
        if (!input.eof()) throw std::runtime_error("Rumble direct race: trailing setting data");
        for (auto at : {0x183c10u, 0x1877d0u, 0x183750u, 0x167c20u})
            if (!runtime.hasFunction(at)) throw std::runtime_error("Rumble direct race: required function missing");
        s->runtime = &runtime; s->cycle = runtime.lookupFunction(0x183c10); directRace = s;
        s->notice = runtime.lookupFunction(0x167c20);
        runtime.replaceFunction(0x183c10, directRaceCycle); runtime.replaceFunction(0x183750, directRaceIntro);
        runtime.replaceFunction(0x167c20, directRaceNotice);
        RUNTIME_LOG("[Rumble direct race] armed driver=" << s->driver << " track=" << s->track);
    }

    // PS2_RUMBLE_DEV_SKILLS="together" | "mixed": from 5 s after GO every car casts
    // a power-up every 3 s (the same one, or a different one per car). 17F790 is the
    // retail per-driver power-up update (driver, ticks, use mask); +134 is the held
    // power-up and +124 its time left. Zero time makes computer drivers use it at once.
    struct Skills { PS2Runtime *runtime; PS2Runtime::RecompiledFunction update; bool mixed, hold = false; std::array<uint32_t, 8> step{}; uint32_t logged = 0; };
    std::shared_ptr<Skills> skills;
    void skillUpdate(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static constexpr uint8_t kinds[] = {0, 1, 2, 3, 5, 6, 7, 8, 9, 10, 11}; // 4 = the random box
        auto s = skills;
        const uint32_t clock = word(ram, 0x1f22b8), car = getRegU32(ctx, 4);
        if (s->hold) // "hold": the player always has one to use, the five that can be thrown both ways first
        {
            static constexpr uint8_t order[] = {0, 2, 3, 5, 7, 1, 6, 8, 9, 10, 11, 4};
            if (ctx->pc == 0x17f790 && clock >= 4800 && car == word(ram, 0x1f22a0) && ram[checked(car, 0x180) + 0x134] == 0xff)
            {
                const uint8_t kind = order[s->logged++ % std::size(order)];
                ram[car + 0x134] = kind; put(ram, car + 0x124, 36000); put(ram, car + 0x12c, 0);
                RUNTIME_LOG("[Rumble skills] held kind=" << unsigned(kind) << std::endl);
            }
        }
        else if (clock < 9600) s->step.fill(0), s->logged = 0;
        else if (ctx->pc == 0x17f790 && car >= 0x100000 && car < 0x2000000 - 0x180)
        {
            const uint32_t step = (clock - 9600) / 3600 + 1;
            for (unsigned i = 0; i < 8; ++i)
            {
                if (word(ram, 0x1f2280 + i * 4) != car || s->step[i] == step) continue;
                s->step[i] = step;
                const auto kind = kinds[(step - 1 + (s->mixed ? i : 0)) % std::size(kinds)];
                ram[car + 0x134] = kind; put(ram, car + 0x124, 0); put(ram, car + 0x12c, 0);
                SET_GPR_U32(ctx, 6, getRegU32(ctx, 6) | 1);
                if (s->logged != step) { s->logged = step; RUNTIME_LOG("[Rumble skills] clock=" << clock << " kind=" << unsigned(kind)); }
            }
        }
        s->update(ram, ctx, runtime);
    }
    // Fun cheats, on the player's racer only, through the game's own power-ups (17F790 runs for every racer every frame).
    // Kinds 0-11 in the order of the icons (65.. in the loading hints): 0 Bad Gas, 1 Big Hit, 2 Freeze, 3 Bomb, 4 Joker (the random
    // box), 5 Landslide, 6 Nitro, 7 Oil Slick, 8 Invincible, 9 Shockwave, 10 Super Traction, 11 Twister.
    PS2Runtime::RecompiledFunction cheatNext;
    // A power-up kept going: when it is not in the racer's active list (+136 count, +138 8 bytes each: kind, then time at +4),
    // it is put in slot 1 and used through the game's own path (use bit 0 of a2), then slot 1 gets back what it held.
    bool isActive(uint8_t *ram, uint32_t car, uint8_t kind)
    {
        const uint8_t n = std::min<uint8_t>(ram[car + 0x136], 4);
        for (uint8_t i = 0; i < n; ++i) if (ram[car + 0x138 + i * 8] == kind) return true;
        return false;
    }
    // The game's replay runs the race again from its recorded pad and steps, so what reaches the race past the pad (the cheats, the
    // Nitro button, the power-up list, a swiped throw) must come back at the same clock, or the replay drives off another way
    // (report #356; PC, PS2_TEST_REPLAY: equal to the last bit without these, apart from the first power-up with them).
    // Written while racing, read while the replay runs. Game thread only.
    // The race clock (1F22B8) does not tell the moment, and up to 1.0.7 it did (#1090, replays that drive into the walls): a frame with a
    // step over 20 runs the race in two or three pieces (onRaceUpdate), all with the same clock, and the second piece's "no Nitro" hid the
    // first one's tap, so below 60 FPS the replay lost Nitros. So the updates are counted from where the game begins to record or to play
    // (1C8520), and so is the time. A pause does no harm: the game puts the clock back (165CE8). PS2_TEST_REPLAY_OLD=1: as it was.
    struct Extra
    {
        struct At { uint64_t when; uint64_t v; };
        std::vector<At> inputs, throws; size_t next = 0;
        uint64_t count = 0, when = 0; uint32_t time = 0; bool known = false; // updates and time (1/1200 s) of this race; known: from its very start
        std::array<uint32_t, 5> scatters{}; unsigned scatter = 0; // scatterUpdate's
        bool tap = false, use = false; // this update; a Nitro or a listed one asked for in it
        uint32_t on = 0; bool slot = false, shown = false;            // the cheats, the Nitro slot (or a test), the slot shown
        uint32_t turn = 0; int refused = 0, listRefused = 0, tick = 0, fireTick = 0, pickTick = 0; // cheatUpdate's own, from nothing in every race
    } extra;
    // set at a start (PS2_FIXED_STEP=1), or by an online race from the menus (armOnline) and off again after it
    std::atomic<int> fixedOn{-1};
    bool fixedSteps() { int v = fixedOn.load(); if (v < 0) { const char *e = std::getenv("PS2_FIXED_STEP"); v = e && *e == '1'; fixedOn = v; } return v != 0; } // rumble_touch.inl
    bool replaying(uint8_t *ram)
    {
        const uint32_t config = word(ram, 0x1f21c0);
        return config >= 0x100000 && config < 0x1fff000 && word(ram, config + 0x2c);
    }
    // At the start of every update of the player's racer: the race's inputs as they are now, or in a replay as they were.
    void extraInputs(uint8_t *ram, uint32_t forced)
    {
        static const bool old = std::getenv("PS2_TEST_REPLAY_OLD") != nullptr;
        const bool replay = replaying(ram); extra.time += word(ram, 0x1f22b4); ++extra.count;
        if (old || !extra.known) extra.time = word(ram, 0x1f22b8);
        extra.when = old || !extra.known ? extra.time : extra.count;
        if (extra.time < 3600) // a new race, or its replay: nothing kept
        {
            rr_touch::nitros = 0; rr_touch::nitroTaps = 0; rr_touch::kept = 0; rr_touch::keptUse = 0;
            extra.turn = 0; extra.refused = extra.listRefused = extra.tick = extra.fireTick = extra.pickTick = 0; extra.next = 0;
            if (!replay) { extra.inputs.clear(); extra.throws.clear(); }
        }
        // PS2_TEST_REPLAY_RAM=ticks (a test): the whole RAM at that time, of the race (ram0.bin) and of its first replay (ram1.bin), to compare.
        if (static const uint32_t at = [] { const char *e = std::getenv("PS2_TEST_REPLAY_RAM"); return e ? uint32_t(std::atoi(e)) : 0u; }(); at && extra.time >= at)
            if (static bool done[2]{}; !done[replay])
                if (done[replay] = true; std::FILE *f = std::fopen(replay ? "ram1.bin" : "ram0.bin", "wb")) { std::fwrite(ram, 1, 0x2000000, f); std::fclose(f); std::fprintf(stderr, "[rec] ram of the %s at %u, update %llu\n", replay ? "replay" : "race", extra.time, static_cast<unsigned long long>(extra.count)); }
        uint64_t v = rr_touch::online.load() ? 0 : uint64_t(rr_touch::cheats.load() | forced) & 0xffff; // online: no cheats at all
        if (rr_touch::nitroSlot.load()) v |= 1u << 16;
        v |= uint64_t(std::clamp(rr_touch::nitroTaps.load(), 0, 255)) << 24 | uint64_t(std::clamp(rr_touch::keptUse.load(), 0, 255)) << 32;
        if (!replay) { if ((extra.inputs.empty() || extra.inputs.back().v != v) && extra.inputs.size() < 200000) extra.inputs.push_back({extra.when, v}); }
        else
        {
            while (extra.next < extra.inputs.size() && extra.inputs[extra.next].when <= extra.when) ++extra.next;
            v = extra.next ? extra.inputs[extra.next - 1].v : 0;
            rr_touch::nitroTaps = int(v >> 24 & 255); rr_touch::keptUse = int(v >> 32 & 255);
        }
        extra.tap = v >> 24 & 255; extra.use = v >> 32 & 255; // what was written down: a tap that comes in from here on waits for the next update
        extra.on = uint32_t(v & 0xffff); extra.shown = v >> 16 & 1; extra.slot = extra.shown || forced;
    }
    // 1C7C80 gives a replay its next frame: the pad into the player's, the step as the answer (below 0: over). The race of a phone at 24
    // FPS has steps of 50, and its replay showed 24 pictures a second as well, 1.2 times too fast, however much faster the phone draws a
    // replay (the owner's phone, 2026-12-14). The race runs such a step in pieces of at most 20 anyway (onRaceUpdate), so here they are
    // dealt out over the pictures: as many for each as the real time since the last one asks for. The pieces see the pad, the clock and
    // the count they saw in the race, so it stays the same race. PS2_REPLAY_SMOOTH=0: a picture for each recorded step.
    struct Smooth
    {
        std::array<uint32_t, 6> piece{}; uint32_t parts = 0, next = 0; // of the recorded step
        uint32_t first = 0, count = 0;                                // this picture's, for onRaceUpdate; 0: not one of these
        std::array<std::array<uint8_t, 0x14>, 2> pad{};
        double owed = 0; std::chrono::steady_clock::time_point last{};
    } smooth;
    PS2Runtime::RecompiledFunction replayPlay;
    void onReplayPlay(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const bool off = [] { const char *v = std::getenv("PS2_REPLAY_SMOOTH"), *w = std::getenv("PS2_RACE_SPLIT"); return (v && *v == '0') || (w && *w == '0'); }();
        const uint32_t r = word(ram, 0x1f4d30) & 0x1ffffff;
        if (ctx->pc != 0x1c7c80 || off || r < 0x100000 || r >= 0x1f00000) { replayPlay(ram, ctx, runtime); return; }
        auto &s = smooth; s.count = 0;
        const auto now = std::chrono::steady_clock::now(); double real = std::chrono::duration<double>(now - s.last).count() * 1200; s.last = now;
        if (real > 300) real = 20, s.owed = 0; // the first one, or a pause
        s.owed = std::clamp(s.owed + real, -40.0, 120.0);
        const uint32_t players = std::min<uint32_t>(ram[r], 2);
        const auto padOf = [&](uint32_t i) { const uint32_t car = word(ram, 0x1f22a0 + i * 4) & 0x1ffffff; const uint32_t p = car >= 0x100000 && car < 0x1fff000 ? word(ram, car + 0x158) & 0x1ffffff : 0; return p >= 0x100000 && p < 0x1fff000 ? p : 0; };
        if (s.next >= s.parts)
        {
            const uint32_t back = getRegU32(ctx, 31);
            { const EeScheduler::Whole whole(runtime->eeScheduler()); replayPlay(ram, ctx, runtime); }
            const int32_t step = int32_t(getRegU32(ctx, 2)); s.parts = s.next = 0; ctx->pc = back;
            if (step <= 20 || step > 120) { s.owed = step > 0 ? std::clamp(s.owed - step, -40.0, 40.0) : 0; return; }
            s.parts = uint32_t(step + 19) / 20; for (uint32_t i = 0; i < s.parts; ++i) s.piece[i] = step / s.parts + (i < step % s.parts ? 1u : 0u); // as onRaceUpdate
            for (uint32_t i = 0; i < players; ++i) if (const uint32_t p = padOf(i)) std::memcpy(s.pad[i].data(), ram + p, 0x14);
        }
        else
        {
            for (uint32_t i = 0; i < players; ++i) if (const uint32_t p = padOf(i)) // the pad as it was for the first piece; Start (the pause) is the player's own
            {
                const uint32_t live = word(ram, p + 0xc) & 0x800, before = word(ram, p + 0x10) & 0x800; uint32_t v;
                std::memcpy(ram + p + 3, s.pad[i].data() + 3, 5);
                std::memcpy(&v, s.pad[i].data() + 0xc, 4); put(ram, p + 0xc, (v & ~0x800u) | live); std::memcpy(&v, s.pad[i].data() + 0x10, 4); put(ram, p + 0x10, (v & ~0x800u) | before);
            }
            ctx->pc = getRegU32(ctx, 31);
        }
        s.first = s.next; uint32_t sum = s.piece[s.next++]; s.count = 1;
        while (s.next < s.parts && s.owed - sum > s.piece[s.next] * 0.5) { sum += s.piece[s.next++]; ++s.count; }
        if (const double early = sum - s.owed; early > 8) // a screen faster than 60: not before its time
        {
            std::this_thread::sleep_for(std::chrono::duration<double>((early - 4) / 1200));
            const auto then = std::chrono::steady_clock::now(); s.owed += std::chrono::duration<double>(then - s.last).count() * 1200; s.last = then;
        }
        s.owed = std::clamp(s.owed - sum, -40.0, 60.0);
        put(ram, 0x1f22b4, 120); // 1650D4 waits by the guest's clock until the step has passed: it has
        SET_GPR_U32(ctx, 2, sum);
    }
    // 1C8520 (a0 the seed of the random numbers) sets the recording to its beginning, for a race, its replay and a replay started again.
    PS2Runtime::RecompiledFunction replayBegin, replayKeep;
    void onReplayBegin(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == 0x1c8520) { extra.count = 0; extra.time = 0; extra.known = true; extra.scatters.fill(0); extra.scatter = 0; smooth = {}; }
        replayBegin(ram, ctx, runtime);
    }
    // 1C80A0 (a0 the step) writes a frame down. The steps are kept as runs of the same one, 3 bytes each, 10238 at the most: plenty at the
    // PS2's even pace, 4 to 5 minutes on a phone where every frame takes another step; then the replay stopped in the middle of the race
    // ("Replay stopped due to race duration!"). With one player the second one's part of the buffer (7F828 bytes at word 1F4D30) lies
    // unused behind the steps, room for 92000. The place is counted from +20: told nearer for the call while there is room.
    void onReplayKeep(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t r = word(ram, 0x1f4d30) & 0x1ffffff;
        if (ctx->pc == 0x1c80a0 && fixedSteps() && !getRegU32(ctx, 4)) { ctx->pc = getRegU32(ctx, 31); return; } // a picture without a step
        if (ctx->pc == 0x1c80a0 && r >= 0x100000 && r < 0x1f00000 && ram[r] == 1)
            if (const uint32_t base = word(ram, r + 0x20), at = word(ram, r + 0x24); at > base + 30000 && (at & 0x1ffffff) < r + 0x7f828 - 16)
            {
                put(ram, r + 0x20, at - 3000);
                { const EeScheduler::Whole whole(runtime->eeScheduler()); replayKeep(ram, ctx, runtime); }
                put(ram, r + 0x20, base); return;
            }
        replayKeep(ram, ctx, runtime);
    }
    // The power-up list (Endless Power-Ups): kept past the two slots, oldest first (rr_touch::kept). Game thread only.
    void keepPowerUp(uint8_t kind)
    {
        if (kind == 6 && extra.shown) { rr_touch::nitros = std::min(rr_touch::nitros.load() + 1, 9); return; }
        const uint64_t v = rr_touch::kept.load(); const int n = rr_touch::keptCount(v);
        if (n < 15 && kind <= 11) rr_touch::kept = (v & ~uint64_t(15)) | (uint64_t(kind) << (4 + 4 * n)) | uint64_t(n + 1);
    }
    uint8_t takePowerUp(int i) // 0xff: none there
    {
        const uint64_t v = rr_touch::kept.load(); const int n = rr_touch::keptCount(v);
        if (i < 0 || i >= n) return 0xff;
        const uint8_t kind = rr_touch::keptAt(v, i);
        const uint64_t below = (v >> 4) & ((uint64_t(1) << (4 * i)) - 1), above = i + 1 < n ? (v >> (8 + 4 * i)) << (4 + 4 * i) : 0; // (a shift of 64 is not defined)
        rr_touch::kept = (below << 4) | above | uint64_t(n - 1);
        return kind;
    }
    // 180C00 (a0 the orb, a1 the racer it hit) gives its power-up through 180A60, which takes only an empty slot: with both slots
    // full the orb gives nothing. With Endless Power-Ups the player's slot 2 is shown empty for the call; what lands there goes to
    // the list and slot 2 gets back its own.
    PS2Runtime::RecompiledFunction orbNext;
    void orbUpdate(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const bool forced = std::getenv("PS2_TEST_CHEAT") != nullptr;
        const uint32_t car = getRegU32(ctx, 5) & 0x1ffffff;
        if (!(extra.on & rr_touch::cPowerUps) || car < 0x100000 || car >= 0x2000000 - 0x180 || car != (word(ram, 0x1f22a0) & 0x1ffffff) ||
            ram[car + 0x134] == 0xff || ram[car + 0x135] == 0xff) { orbNext(ram, ctx, runtime); return; }
        const uint8_t had = ram[car + 0x135]; const uint32_t hadTime = word(ram, car + 0x128), hadHold = word(ram, car + 0x130);
        ram[car + 0x135] = 0xff;
        { const EeScheduler::Whole whole(runtime->eeScheduler()); orbNext(ram, ctx, runtime); }
        const uint8_t got = ram[car + 0x135];
        ram[car + 0x135] = had; put(ram, car + 0x128, hadTime); put(ram, car + 0x130, hadHold);
        if (got != 0xff) { keepPowerUp(got); if (forced) std::fprintf(stderr, "[cheat] orb kept kind %d, list %d\n", got, rr_touch::keptCount(rr_touch::kept.load())); }
    }
    // The HUD's power-up icons must be as many as the racer's slots hold: see iconGuard below. PS2_ICON_GUARD=7 (a test): as in 1.0.7.
    int iconFire = -1; // the kind cheatUpdate uses past the slots, while the game runs it
    bool iconOld() { static const bool old = [] { const char *v = std::getenv("PS2_ICON_GUARD"); return v && (*v == '7' || *v == '0'); }(); return old; }
    uint32_t iconHud(uint8_t *ram, R5900Context *ctx, uint32_t player) { return (word(ram, getRegU32(ctx, 28) - 0x2820) + player * 0xd20 + 0x640) & 0x1ffffff; }
    void gameCall(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime, uint32_t at, uint32_t a0, uint32_t a1) // a function of the game's, between two of its own steps
    {
        const R5900Context own = *ctx; const EeScheduler::Whole whole(runtime->eeScheduler());
        SET_GPR_U32(ctx, 4, a0); SET_GPR_U32(ctx, 5, a1); ctx->f[12] = 1.0f; ctx->pc = at;
        runtime->lookupFunction(at)(ram, ctx, runtime); *ctx = own;
    }
    void cheatUpdate(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const uint32_t forced = [] { const char *v = std::getenv("PS2_TEST_CHEAT"); return v ? uint32_t(std::strtoul(v, nullptr, 0)) : 0u; }();
        const uint32_t car = getRegU32(ctx, 4) & 0x1ffffff;
        if (car >= 0x100000 && car == (word(ram, 0x1f22a0) & 0x1ffffff)) extraInputs(ram, forced);
        const uint32_t on = extra.on; const bool slot = extra.slot; // the Nitro slot of the touch controls
        if ((!on && !slot) || car < 0x100000 || car >= 0x2000000 - 0x180 || car != (word(ram, 0x1f22a0) & 0x1ffffff) || word(ram, car + 0x10c))
            { cheatNext(ram, ctx, runtime); return; }
        if (extra.time < 3600) { cheatNext(ram, ctx, runtime); return; }
        if (on) rr_touch::cheatUsed = true;
        const uint32_t who = word(ram, car + 0x158) & 0x1ffffff, player = who >= 0x100000 ? ram[who] : 0, hud = iconHud(ram, ctx, player);
        const bool icons = !iconOld() && ram[car + 0xc6] == 1 && player < 2 && hud >= 0x100000 && hud < 0x1fff000;
        // PS2_TEST_PICK=n (a test): a power-up picked up every n updates, through the game's own 180A60 (a free slot, with its icon), every second one a Nitro.
        static const int pick = [] { const char *v = std::getenv("PS2_TEST_PICK"); return v ? std::atoi(v) : 0; }();
        if (int &tick = extra.pickTick; pick > 0 && ++tick % pick == 0)
        {
            gameCall(ram, ctx, runtime, 0x180a60, car, tick / pick % 2 ? 6 : 10);
            std::fprintf(stderr, "[icon] test: pick %d, held %d in use %d in play %d free %d, slots %d %d, hud %x player %u, clock %u%c", tick / pick, int(word(ram, hud + 0xc3c)), int(word(ram, hud + 0xc40)), int(word(ram, hud + 0xc24)), int(word(ram, hud + 0xc28)), int8_t(ram[car + 0x134]), int8_t(ram[car + 0x135]), hud, player, word(ram, 0x1f22b8), 10);
        }
        // A Nitro picked up goes to the Nitro slot (counted), leaving the two power-up slots to the rest; the game moves 2 up into 1.
        for (int k = 1; slot && k >= 0; --k)
            if (ram[car + 0x134 + k] == 6)
            {
                rr_touch::nitros = std::min(rr_touch::nitros.load() + 1, 9);
                if (icons && uint32_t(k) < std::min(word(ram, hud + 0xc3c), 2u)) gameCall(ram, ctx, runtime, 0x1d41f0, player, uint32_t(k)); // its icon goes with it
                if (k == 0) { ram[car + 0x134] = ram[car + 0x135]; put(ram, car + 0x124, word(ram, car + 0x128)); put(ram, car + 0x12c, word(ram, car + 0x130)); }
                ram[car + 0x135] = 0xff; put(ram, car + 0x128, 0); put(ram, car + 0x130, 0);
            }
        // Icons without a power-up (one that went to the list, or whatever else) go too: each left one would stay for the whole race.
        for (uint32_t n = word(ram, hud + 0xc3c), real = (ram[car + 0x134] != 0xff) + (ram[car + 0x135] != 0xff); icons && n > real && n <= 8; --n) gameCall(ram, ctx, runtime, 0x1d41f0, player, n - 1);
        // Unlimited Nitro on a gamepad (no Nitro button, the two slots as on the PS2): slot 1 is always a Nitro. Used, the game
        // moves slot 2 up into slot 1: that one goes back to slot 2 (if empty), and slot 1 gets a Nitro again. Without the cheat
        // nothing changes.
        if (on & rr_touch::cNitro && !extra.shown && ram[car + 0x134] != 6)
        {
            if (ram[car + 0x134] != 0xff && ram[car + 0x135] == 0xff)
                { ram[car + 0x135] = ram[car + 0x134]; put(ram, car + 0x128, word(ram, car + 0x124)); put(ram, car + 0x130, word(ram, car + 0x12c)); }
            ram[car + 0x134] = 6; put(ram, car + 0x124, 36000); put(ram, car + 0x12c, 0);
        }
        for (int k = 0; on & rr_touch::cPowerUps && k < 2; ++k) // both slots: the list's oldest, else a random one, after each use (the game moves 2 up into 1)
            if (ram[car + 0x134 + k] == 0xff)
            {
                if (const uint8_t next = takePowerUp(0); next != 0xff) { ram[car + 0x134 + k] = next; put(ram, car + 0x124 + k * 4, 36000); put(ram, car + 0x12c + k * 4, 0); continue; }
                static constexpr uint8_t kinds[] = {0, 1, 2, 3, 5, 7, 8, 9, 10, 11}; // no Nitro: that has its own slot
                static const int only = [] { const char *v = std::getenv("PS2_TEST_KIND"); return v ? std::atoi(v) : -1; }(); // test: always this kind
                ram[car + 0x134 + k] = only >= 0 ? uint8_t(only) : kinds[(extra.turn++ * 7 + extra.time) % std::size(kinds)]; put(ram, car + 0x124 + k * 4, 36000); put(ram, car + 0x12c + k * 4, 0);
            }
        int &refused = extra.refused, &listRefused = extra.listRefused; bool tapped = false; // a tap the game did not take (in the air?) is tried again for 3/4 s
        int fire = -1; bool kept = false; // one kept power-up a frame; kept: one of the Nitro slot's
        static const int every = [] { const char *v = std::getenv("PS2_TEST_NITRO_EVERY"); return v ? std::atoi(v) : 0; }();
        if (every > 0 && ++extra.tick % every == 0) { rr_touch::nitroTaps++; extra.tap = true; }
        if (extra.tap && rr_touch::nitroTaps.load() > 0) // the Nitro button: a kept Nitro, or endless with the cheat
        {
            rr_touch::nitroTaps--; tapped = true;
            if (on & rr_touch::cNitro) fire = 6;
            else if (rr_touch::nitros.load() > 0) { rr_touch::nitros--; fire = 6; kept = true; }
        }
        int fromList = -1; // a tap on the power-up list: that one, taken off the list once the game used it
        if (fire < 0 && extra.use && rr_touch::keptUse.load() > 0)
        {
            const int i = rr_touch::keptUse.load() - 1; const uint64_t v = rr_touch::kept.load();
            if (i < rr_touch::keptCount(v)) { fire = rr_touch::keptAt(v, i); fromList = i; } else rr_touch::keptUse = 0, listRefused = 0;
        }
        if (fire < 0 && on & rr_touch::cSpeed && !isActive(ram, car, 6)) fire = 6;
        else if (fire < 0 && on & rr_touch::cInvincible && !isActive(ram, car, 8)) fire = 8;
        else if (fire < 0 && on & rr_touch::cGrip && !isActive(ram, car, 10)) fire = 10;
        if (forced) { static uint32_t n = 0; float t, v; std::memcpy(&t, ram + car + 0x114, 4); std::memcpy(&v, ram + car + 0xd8, 4); if (n++ % (word(ram, 0x1f22b8) < 16000 ? 12 : 60) == 0) std::fprintf(stderr, "[cheat] clock %u held %d,%d active %d: %d/%d %d/%d fire %d top %.3f speed %.2f\n", word(ram, 0x1f22b8), int8_t(ram[car + 0x134]), int8_t(ram[car + 0x135]), ram[car + 0x136], int8_t(ram[car + 0x138]), int(word(ram, car + 0x13c)), int8_t(ram[car + 0x140]), int(word(ram, car + 0x144)), fire, t, v); }
        // Test (PS2_TEST_FIRE_EVERY=n, with PS2_TEST_CHEAT=2): the use button pressed every n frames, as a thumb tapping
        // the power-up button with Endless Power-Ups (report #151: one every 0.2 s for a minute, then VU1 XGKICK failures).
        static const int fireEvery = [] { const char *v = std::getenv("PS2_TEST_FIRE_EVERY"); return v ? std::atoi(v) : 0; }();
        if (fire < 0 && fireEvery > 0 && ++extra.fireTick % fireEvery == 0 && ram[car + 0x134] != 0xff)
        {
            static uint32_t fired = 0; std::fprintf(stderr, "[cheat] fire %u kind %d clock %u\n", ++fired, ram[car + 0x134], word(ram, 0x1f22b8));
            SET_GPR_U32(ctx, 6, getRegU32(ctx, 6) | 1u);
        }
        if (fire < 0) { cheatNext(ram, ctx, runtime); return; }
        const uint8_t had = ram[car + 0x134]; const uint32_t hadTime = word(ram, car + 0x124), hadHold = word(ram, car + 0x12c);
        ram[car + 0x134] = uint8_t(fire); put(ram, car + 0x124, 36000); put(ram, car + 0x12c, 0);
        SET_GPR_U32(ctx, 6, getRegU32(ctx, 6) | 1u);
        { const EeScheduler::Whole whole(runtime->eeScheduler()); iconFire = fire; cheatNext(ram, ctx, runtime); iconFire = -1; }
        if (fromList >= 0 && ram[car + 0x134] == uint8_t(fire) && ++listRefused >= 45) rr_touch::keptUse = 0, listRefused = 0; // not taken for 3/4 s: let go
        if (fromList >= 0 && ram[car + 0x134] != uint8_t(fire)) { takePowerUp(fromList); rr_touch::keptUse = 0; listRefused = 0; }
        if (ram[car + 0x134] == uint8_t(fire)) { if (tapped && ++refused < 45) { rr_touch::nitroTaps++; if (kept) rr_touch::nitros++; } else { refused = 0; if (kept) rr_touch::nitros++; } if (forced && refused == 1) std::fprintf(stderr, "[cheat] nitro refused, wheels %d\n", ram[(word(ram, car + 0xec) & 0x1ffffff) + 0x6b0]); ram[car + 0x134] = had; put(ram, car + 0x124, hadTime); put(ram, car + 0x12c, hadHold); return; } // not used this frame
        refused = 0;
        // used: the game moved slot 2 up into slot 1; it goes back to slot 2, and slot 1 gets back its own
        ram[car + 0x135] = ram[car + 0x134]; put(ram, car + 0x128, word(ram, car + 0x124)); put(ram, car + 0x130, word(ram, car + 0x12c));
        ram[car + 0x134] = had; put(ram, car + 0x124, hadTime); put(ram, car + 0x12c, hadHold);
    }
    // Power-up 5 (146F50 calls 14B4F0 with kind 11) scatters pieces that stay 120 seconds (the kinds of debris: 72 bytes each
    // from 1EA780, +14 the seconds), each tested against the road every step. With endless power-ups that became hundreds (190
    // uses: 1249 moving objects instead of 16, the race 8 times slower, more than the 300 objects there is room to draw). With
    // that cheat only: about five scatters at a time, so the faster they come the sooner each one goes.
    PS2Runtime::RecompiledFunction scatterNext;
    void scatterUpdate(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        auto &uses = extra.scatters; unsigned &at = extra.scatter;
        constexpr uint32_t kSeconds = 0x1ea780 + 11 * 72 + 0x14; constexpr float kStay = 120;
        if (getRegU32(ctx, 8) == 11)
        {
            const uint32_t clock = extra.time; float stay = kStay;
            if (extra.on & rr_touch::cPowerUps && uses[at]) stay = std::clamp((clock - uses[at]) / 1200.0f, 1.5f, kStay);
            uses[at] = clock; at = (at + 1) % uses.size();
            std::memcpy(ram + kSeconds, &stay, 4);
        }
        scatterNext(ram, ctx, runtime);
    }
    // 143150 moves a vehicle (a0 not the vehicle; the player's is told by its body moving). Its rigid body (vehicle +C): +A0 +B0 +C0
    // the rows of its turn (unit vectors; B0 up), +D0 its place (+100 the place before), +60 its speed in the world, held under
    // the car's top speed inside 143150 (tested: pushed past it, back to it after 143150). So the cheats work on what one run of
    // it did: super speed moves the car on 1.7 times as far (about 330 mph with the Nitro it keeps), fast stunts turn it on 5 times as far while a stunt
    // is held in the air (vehicle +A14 roll, +A15 flip; +6B0 wheels touching).
    // Where the 0.7 goes matters. 143150 keeps the place before the step (collider, vehicle +10, its +130), steps the body (148760,
    // called from 143354) and only then looks whether the car left the world (collider +1A0 bit 08000000): if so it is put back to
    // the kept place and bounced off the wall (14CC40). Added after all that, as it was up to 1.0.4, a place behind the wall became the
    // kept one, and a car thrown at a wall ended outside the track for good (#648, #612). Now the step itself is longer.
    PS2Runtime::RecompiledFunction moveNext, stepNext, backNext;
    uint32_t pushBody = 0; float pushFast = 0; // the body to push in this run; how fast it went (units a second), 0: not pushed
    const bool pushOld = std::getenv("PS2_TEST_PUSH_OLD") != nullptr; // a test: the way up to 1.0.4
    float pushOn(uint8_t *ram, uint32_t body, float dx, float dz)
    {
        // This run's time: the frame's step (1/1200 s; with 120 FPS or a split frame, 10-20). The limits were for 1/60 s a run
        // (0.08 and 1.0 units): with shorter runs the push went on and off run by run (reports #145 120 FPS, #158 split frames).
        const float dt = std::clamp(float(word(ram, 0x1f22b4)), 1.0f, 120.0f) / 1200.0f, fast = std::hypot(dx, dz) / dt;
        if (!(fast > 4.8f && fast < 60.0f)) return 0; // moving (about 5 units a second and more), not a reset
        for (uint32_t at : {0xd0u, 0x100u}) { float p[3]; std::memcpy(p, ram + body + at, 12); p[0] += dx * 0.7f; p[2] += dz * 0.7f; std::memcpy(ram + body + at, p, 12); }
        return fast;
    }
    void stepUpdate(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t body = getRegU32(ctx, 4) & 0x1ffffff;
        if (!pushBody || body != pushBody || getRegU32(ctx, 31) != 0x14335c || ctx->pc != 0x148760) { stepNext(ram, ctx, runtime); return; }
        float was[3], now[3]; std::memcpy(was, ram + body + 0xd0, 12);
        { const EeScheduler::Whole whole(runtime->eeScheduler()); stepNext(ram, ctx, runtime); }
        std::memcpy(now, ram + body + 0xd0, 12); pushFast = pushOn(ram, body, now[0] - was[0], now[2] - was[2]);
    }
    void backUpdate(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime) // a test only: every reset onto the road
    {
        std::fprintf(stderr, "[back] clock %u vehicle %x from %x\n", word(ram, 0x1f22b8), getRegU32(ctx, 4), getRegU32(ctx, 31));
        static const bool stay = std::getenv("PS2_TEST_NO_BACK") != nullptr; // the autopilot (179C70) does not save itself: a player cannot either
        if (stay && getRegU32(ctx, 31) == 0x179d80) { ctx->pc = 0x179d80; return; }
        backNext(ram, ctx, runtime);
    }
    float slantAt = 0; // fast stunts: the angle between the nose and the flip axis when a slant began (0: none going)
    void moveUpdate(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const bool forced = std::getenv("PS2_TEST_CHEAT") != nullptr;
        const uint32_t on = extra.on & (rr_touch::cSpeed | rr_touch::cStunt | 128u); // 128: test only
        const uint32_t car = word(ram, 0x1f22a0) & 0x1ffffff, vehicle = on && car >= 0x100000 && car < 0x1fff000 ? word(ram, car + 0xec) & 0x1ffffff : 0;
        const uint32_t body = vehicle >= 0x100000 && vehicle < 0x1fff000 ? word(ram, vehicle + 0xc) & 0x1ffffff : 0;
        if (body < 0x100000 || body >= 0x1fff000 || extra.time < 3600 || word(ram, car + 0x10c)) { moveNext(ram, ctx, runtime); return; }
        static const int roll = [] { const char *v = std::getenv("PS2_TEST_ROLL"); return v ? std::max(1, std::atoi(v)) : 0; }(); // test: roll in every jump (2: roll and flip, a slant)
        if ((roll == 1 || roll == 2) && !ram[vehicle + 0x6b0]) { ram[vehicle + 0xa14] = 1; if (roll == 2) ram[vehicle + 0xa15] = 1; }
        float was[3], turn[3][4]; std::memcpy(was, ram + body + 0xd0, 12); std::memcpy(turn, ram + body + 0xa0, 48);
        const bool spinning = !ram[vehicle + 0x6b0] && (ram[vehicle + 0xa14] || ram[vehicle + 0xa15]), slant = ram[vehicle + 0xa14] && ram[vehicle + 0xa15]; // read first: 143150 clears the stunt way (+A14 +A15, 1447A0)
        // Test: PS2_TEST_SHOVE="every speed [from [up]]": throws the car in another direction every so many clocks (a tornado, a blast).
        static const std::array<float, 4> shove = [] { std::array<float, 4> a{0, 0, 7200, 0}; if (const char *v = std::getenv("PS2_TEST_SHOVE")) std::sscanf(v, "%f %f %f %f", &a[0], &a[1], &a[2], &a[3]); return a; }();
        static uint32_t lastShove = 0; static uint32_t dice = [] { const char *v = std::getenv("PS2_TEST_SEED"); return v ? uint32_t(std::atoi(v)) * 7919u + 1 : 1u; }();
        if (const uint32_t c = word(ram, 0x1f22b8); shove[0] > 0 && float(c) > shove[2] && float(c - lastShove) >= shove[0])
        {
            lastShove = c; dice = dice * 1103515245u + 12345u; const float a = float(dice >> 16 & 0x3fff) / 16384.0f * 6.2831853f, v[2] = {std::cos(a) * shove[1], std::sin(a) * shove[1]};
            std::memcpy(ram + body + 0x60, &v[0], 4); std::memcpy(ram + body + 0x68, &v[1], 4); if (shove[3] > 0) std::memcpy(ram + body + 0x64, &shove[3], 4);
        }
        pushBody = on & rr_touch::cSpeed && !pushOld ? body : 0; pushFast = 0;
        { const EeScheduler::Whole whole(runtime->eeScheduler()); moveNext(ram, ctx, runtime); }
        pushBody = 0;
        if (shove[0] > 0) // the game's own mark that the car is nowhere in the world
            if (const uint32_t col = word(ram, vehicle + 0x10) & 0x1ffffff; col >= 0x100000 && col < 0x1fff000)
            {
                static bool lost = false; const bool out = word(ram, col + 0x1a0) & 0x08000000u;
                if (out != lost) { float p[3]; std::memcpy(p, ram + body + 0xd0, 12); std::fprintf(stderr, "[lost] clock %u %s at %.1f %.1f %.1f\n", word(ram, 0x1f22b8), out ? "outside" : "inside", p[0], p[1], p[2]); lost = out; }
            }
        float now[3]; std::memcpy(now, ram + body + 0xd0, 12);
        if (now[0] == was[0] && now[1] == was[1] && now[2] == was[2]) return; // another vehicle's run
        if (roll) { static bool told = false; if (!told) { told = true; std::fprintf(stderr, "[spin] masks"); for (int i = 0; i < 13; ++i) std::fprintf(stderr, " %d=%x", i, word(ram, 0x1f2800 + i * 4)); std::fprintf(stderr, "\n"); } }
        if (roll && spinning) // test: this run's turn as an axis in the car's own frame (x right?, y up, z forward?) and an angle
        {
            float after[3][4]; std::memcpy(after, ram + body + 0xa0, 48); float w[3][3]{};
            for (int i = 0; i < 3; ++i) for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) w[r][c] += after[i][r] * turn[i][c];
            const float ax[3] = {w[2][1] - w[1][2], w[0][2] - w[2][0], w[1][0] - w[0][1]}, l = std::sqrt(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]);
            const float tr = w[0][0] + w[1][1] + w[2][2], ang = std::atan2(l, tr - 1) * 57.29578f; float own[3];
            for (int i = 0; i < 3; ++i) own[i] = l > 1e-6f ? (after[i][0] * ax[0] + after[i][1] * ax[1] + after[i][2] * ax[2]) / l : 0;
            if (roll == 3) { std::fprintf(stderr, "[vdump] clock %u", word(ram, 0x1f22b8)); for (uint32_t o = 0; o < 0x200; o += 4) { float f; std::memcpy(&f, ram + body + o, 4); std::fprintf(stderr, " %x:%g", o, f); } std::fprintf(stderr, "\n"); }
            std::fprintf(stderr, "[spin] clock %u a14 %d a15 %d angle %.2f axis %.2f %.2f %.2f\n", word(ram, 0x1f22b8), int8_t(ram[vehicle + 0xa14]), int8_t(ram[vehicle + 0xa15]), ang, own[0], own[1], own[2]);
        }
        if (roll < 3 && roll && !ram[vehicle + 0x6b0]) { float a[4], b[4], c[4]; std::memcpy(a, ram + body + 0x80, 16); std::memcpy(b, ram + body + 0x90, 16); std::memcpy(c, ram + body + 0xb0, 16);
            std::fprintf(stderr, "[air] clock %u a14 %d a15 %d up %.3f %.3f %.3f  +80 %.3f %.3f %.3f  +90 %.3f %.3f %.3f\n", word(ram, 0x1f22b8), int8_t(ram[vehicle + 0xa14]), int8_t(ram[vehicle + 0xa15]), c[0], c[1], c[2], a[0], a[1], a[2], b[0], b[1], b[2]); }
        if (std::getenv("PS2_TEST_FIND")) // test: where the speedometer's number may be: kept only while it follows the speed
        {
            static int looks = 0; static std::vector<uint32_t> left; float sp; std::memcpy(&sp, ram + car + 0xd8, 4); const uint32_t c = word(ram, 0x1f22b8);
            if (looks < 12 && sp > 3 && c % 600 < 20 && c > 3600)
            {
                const float want = sp * 16.72f; std::vector<uint32_t> keep;
                const auto near = [&](uint32_t a) { float f; std::memcpy(&f, ram + a, 4); int32_t i; std::memcpy(&i, ram + a, 4); int16_t h; std::memcpy(&h, ram + a, 2);
                    return std::abs(f - want) < 4 || std::abs(float(i) - want) < 4 || std::abs(float(h) - want) < 4; };
                if (!looks) { for (uint32_t a = 0x100000; a < 0x2000000; a += 2) if (near(a)) keep.push_back(a); }
                else for (uint32_t a : left) if (near(a)) keep.push_back(a);
                left = keep; ++looks; std::fprintf(stderr, "[find] look %d speed %.2f want %.0f left %zu\n", looks, sp, want, left.size());
                if (left.size() < 20) for (uint32_t a : left) { float f; std::memcpy(&f, ram + a, 4); std::fprintf(stderr, "[find]   %x float %.2f int %d short %d\n", a, f, int(word(ram, a)), int(int16_t(ram[a] | ram[a + 1] << 8))); }
            }
        }
        if (on & rr_touch::cSpeed) // on the road and in the air (the climb and fall stay as they are)
        {
            if (pushOld) pushFast = pushOn(ram, body, now[0] - was[0], now[2] - was[2]);
            if (const float fast = pushFast; fast > 0)
            {
                float shown; std::memcpy(&shown, ram + car + 0xd8, 4); // the speedometer's speed: as far as the car really goes
                if (const float real = fast * 1.7f; real > shown)
                {
                    std::memcpy(ram + car + 0xd8, &real, 4);
                    // (body +154, +74 and +60 are not what the speedometer shows: written, they stop the car or grow in the air)
                }
                if (forced) { static uint32_t n = 0; if (n++ % 30 == 0) std::fprintf(stderr, "[super] step %u (x1.7 = %.2f a second) racer %.2f\n", word(ram, 0x1f22b4), fast * 1.7f, shown); }
            }
        }
        if (on & rr_touch::cStunt && spinning)
        {
            float after[3][4]; std::memcpy(after, ram + body + 0xa0, 48);
            float w[3][3]{}; // this run's turn: W = sum of after_i * before_i (outer products)
            for (int i = 0; i < 3; ++i) for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) w[r][c] += after[i][r] * turn[i][c];
            float spin[3]; std::memcpy(spin, ram + body + 0x80, 12); // the spin (+80 the world one, +90 the car's own) turns along
            const auto turnBy = [&](const float n[3], float angle) { // Rodrigues: the rows and the spin about a world axis
                const float cs = std::cos(angle), sn = std::sin(angle);
                const auto one = [&](float *v) { const float d = n[0] * v[0] + n[1] * v[1] + n[2] * v[2], x[3] = {n[1] * v[2] - n[2] * v[1], n[2] * v[0] - n[0] * v[2], n[0] * v[1] - n[1] * v[0]};
                    for (int r = 0; r < 3; ++r) v[r] = v[r] * cs + x[r] * sn + n[r] * d * (1 - cs); };
                for (int i = 0; i < 3; ++i) one(after[i]); one(spin); };
            // A slant: 1378D0 flips about a level world axis across the way the car flies, (vz, 0, -vx) from +60, and rolls about the
            // car's nose (+C0). Both keep the angle between the nose and that axis, so the game's turn is split into the two and each
            // is done 4 more times on its own. The whole turn done again instead slowly laid the nose on the flip axis and the slant
            // ended in a plain roll (tested on the PC, PS2_TEST_ROLL=3 with the pad holding R2 and up-right).
            float speed[3]; std::memcpy(speed, ram + body + 0x60, 12); const float level = std::hypot(speed[0], speed[2]);
            const float ax[3] = {w[2][1] - w[1][2], w[0][2] - w[2][0], w[1][0] - w[0][1]}, l = std::sqrt(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]);
            const float angle = std::atan2(l, w[0][0] + w[1][1] + w[2][2] - 1);
            const float f[3] = {level > 1e-3f ? speed[2] / level : 0, 0, level > 1e-3f ? -speed[0] / level : 0}, u[3] = {after[2][0], after[2][1], after[2][2]};
            const float cfu = f[0] * u[0] + f[1] * u[1] + f[2] * u[2], det = 1 - cfu * cfu;
            if (slant && level > 1e-3f && l > 1e-6f && det > 0.05f)
            {
                const float v[3] = {ax[0] / l * angle, ax[1] / l * angle, ax[2] / l * angle}, vf = v[0] * f[0] + v[1] * f[1] + v[2] * f[2], vu = v[0] * u[0] + v[1] * u[1] + v[2] * u[2];
                const float flip = (vf - cfu * vu) / det, rollBy = (vu - cfu * vf) / det;
                turnBy(u, 4 * rollBy); turnBy(f, 4 * flip);
                // What little the nose still drifts toward the axis (second-order) is put back to the angle the slant began with.
                if (!slantAt) slantAt = std::acos(std::clamp(cfu, -1.0f, 1.0f));
                const float now = std::acos(std::clamp(after[2][0] * f[0] + after[2][1] * f[1] + after[2][2] * f[2], -1.0f, 1.0f));
                float n[3] = {after[2][1] * f[2] - after[2][2] * f[1], after[2][2] * f[0] - after[2][0] * f[2], after[2][0] * f[1] - after[2][1] * f[0]};
                if (const float nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]); nl > 1e-4f) { for (float &x : n) x /= nl; turnBy(n, now - slantAt); }
            }
            if (!slant) slantAt = 0;
            else if (l > 1e-6f) { const float n[3] = {ax[0] / l, ax[1] / l, ax[2] / l}; turnBy(n, 4 * angle); } // one way: the same turn 4 more times
            for (int i = 0; i < 3; ++i) // back to unit rows at right angles
            {
                for (int j = 0; j < i; ++j) { const float d = after[i][0] * after[j][0] + after[i][1] * after[j][1] + after[i][2] * after[j][2]; for (int r = 0; r < 3; ++r) after[i][r] -= d * after[j][r]; }
                const float l = std::sqrt(after[i][0] * after[i][0] + after[i][1] * after[i][1] + after[i][2] * after[i][2]); if (l > 1e-4f) for (int r = 0; r < 3; ++r) after[i][r] /= l;
            }
            std::memcpy(ram + body + 0x80, spin, 12);
            float own[3];
            for (int i = 0; i < 3; ++i) own[i] = after[i][0] * speed[0] + after[i][1] * speed[1] + after[i][2] * speed[2];
            std::memcpy(ram + body + 0x70, own, 12);
            std::memcpy(ram + body + 0xa0, after, 48); rr_touch::cheatUsed = true;
            if (forced) { static uint32_t n = 0; if (n++ % 10 == 0) std::fprintf(stderr, "[stunt] up %.2f %.2f %.2f\n", after[1][0], after[1][1], after[1][2]); }
        }
    }
    // Test (PS2_TEST_CLAMP=1, with PS2_TEST_CHEAT=4): which function brings the player's body speed back down to the cap.
    constexpr uint32_t kClampTried[] = {0x1424c0, 0x143150, 0x125200, 0x127e70, 0x130510, 0x131150, 0x134bb0, 0x1361f0, 0x137600, 0x137780, 0x139910, 0x139a40, 0x13a6d0, 0x13f580,
        0x141500, 0x142320, 0x147930, 0x148700, 0x148760, 0x14cc40, 0x14cff0, 0x172f70, 0x175f20, 0x1cb720, 0x1cb750, 0x17cc60, 0x181b90, 0x1760b0, 0x177800, 0x1447a0};
    PS2Runtime::RecompiledFunction clampNext[std::size(kClampTried)];
    float bodySpeed(uint8_t *ram)
    {
        const uint32_t car = word(ram, 0x1f22a0) & 0x1ffffff; if (car < 0x100000 || car >= 0x1fff000) return -1;
        const uint32_t vehicle = word(ram, car + 0xec) & 0x1ffffff; if (vehicle < 0x100000 || vehicle >= 0x1fff000) return -1;
        const uint32_t body = word(ram, vehicle + 0xc) & 0x1ffffff; if (body < 0x100000 || body >= 0x1fff000) return -1;
        float v[3]; std::memcpy(v, ram + body + 0x60, 12); return std::hypot(v[0], v[2]);
    }
    template <size_t I> void clampWatch(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const float before = bodySpeed(ram); clampNext[I](ram, ctx, runtime); const float after = bodySpeed(ram);
        if (kClampTried[I] == 0x143150)
            if (const uint32_t car = word(ram, 0x1f22a0) & 0x1ffffff, vehicle = car >= 0x100000 && car < 0x1fff000 ? word(ram, car + 0xec) & 0x1ffffff : 0; vehicle >= 0x100000 && vehicle < 0x1fff000)
            {
                const uint32_t body = word(ram, vehicle + 0xc) & 0x1ffffff; static uint32_t n = 0; float f[16];
                static uint32_t lastClock = 0; const uint32_t clock = word(ram, 0x1f22b8); (void)n;
                const bool dump = clock != lastClock && clock >= 6000 && n < 3; if (dump) ++n; lastClock = clock;
                if (dump) for (uint32_t at = 0; at < 0x200; at += 16)
                    { std::memcpy(f, ram + body + at, 16); std::fprintf(stderr, "[body] %u +%x %.3f %.3f %.3f %.3f\n", clock, at, f[0], f[1], f[2], f[3]); }
            }
        static int told = 0;
        if (before > 9.6f && after >= 0 && after < before - 0.2f && told < 40) { ++told; std::fprintf(stderr, "[clamp] %x: %.2f -> %.2f (a0 %x)\n", kClampTried[I], before, after, getRegU32(ctx, 4)); }
    }
    template <size_t... I> void clampHooks(PS2Runtime &runtime, std::index_sequence<I...>)
    {
        ((runtime.hasFunction(kClampTried[I]) ? (clampNext[I] = runtime.lookupFunction(kClampTried[I]), runtime.replaceFunction(kClampTried[I], clampWatch<I>), 0) : 0), ...);
    }
    // Race object lists (the power-up freeze, #151 garbage). G = *(gp-0x6648) (word 1EB0A8); viewports at G+8, 0x119C
    // apart, *(G+0x2340) of them; *(G+4) is the current one. Per viewport V: V+818 count A and V+81C its array, filled by
    // 16B160 (race update 166110) with NO capacity check; V+CCC count B and V+CD4 its 300 pointers, filled by 16BA20
    // (stops at exactly 300) and drawn by 16B4C0 through 168580. 16B120 clears both counts first. So the 301st object in
    // list A lands on count B as a pointer. Tested (PC, PS2_TEST_CHEAT=2 + PS2_TEST_FIRE_EVERY=6, Flip Out): count B
    // became 0x163A350 at race 105.8 s, 16BA20 kept adding past it (pointers written all over RAM) and 16B4C0 looped
    // over 23 million objects: the freeze. Fix: after 16B160, a list A over 300 is cut to 300 and what it wrote past its
    // array is put back. Second guard: a count B over 300 is cleared before 16BA20 or 16B4C0 use it.
    // The film player (1B9090) waits for each picture's time by asking the clock (163E60) over and over until 30.3 ms have gone by. The
    // clock only runs with the instructions done, so on a slow or hot phone the asking itself took longer than that: films at 12 to 20
    // pictures a second and broken sound (#615, #543, #483; Adreno 505/610). Each question now counts as 0.07 ms; the vsyncs still keep
    // to the real time. PS2_FILM_SPIN=1: as before (a test).
    PS2Runtime::RecompiledFunction clockNext;
    void filmWait(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (uint32_t(GPR_U64(ctx, 31)) == 0x1b9368u) runtime->eeScheduler().accountCycles(20000);
        clockNext(ram, ctx, runtime);
    }
    PS2Runtime::RecompiledFunction listFillNext, drawListNext, addListNext;
    constexpr uint32_t kViewSize = 0x119c, kListMax = 300, kKeep = 0x4000;
    uint32_t viewRoot(uint8_t *ram)
    {
        const uint32_t root = word(ram, 0x1eb0a8) & 0x1ffffff;
        return root >= 0x100000 && root < 0x1f00000 ? root : 0;
    }
    int listTold = 0;
    void listFillGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t root = viewRoot(ram);
        const uint32_t views = root ? std::min<uint32_t>(word(ram, root + 0x2340), 4) : 0;
        static std::vector<uint8_t> before;
        const uint32_t from = root + 8 + 0xccc, to = std::min<uint32_t>(root + 8 + views * kViewSize + kKeep, 0x2000000);
        if (views) before.assign(ram + from, ram + to);
        { const EeScheduler::Whole whole(runtime->eeScheduler()); listFillNext(ram, ctx, runtime); }
        for (uint32_t k = 0; k < views; ++k)
        {
            const uint32_t view = root + 8 + k * kViewSize, count = word(ram, view + 0x818);
            if (count <= kListMax) continue;
            const uint32_t end = std::min<uint32_t>(view + 0x81c + 4 * count, to);
            std::memcpy(ram + view + 0xccc, before.data() + (view + 0xccc - from), end - (view + 0xccc));
            put(ram, view + 0x818, kListMax);
            if (listTold++ < 8) std::fprintf(stderr, "[drawlist] viewport %u: %u objects, cut to %u (clock %u)%s\n", k, count, kListMax,
                word(ram, 0x1f22b8), view + 0x81c + 4 * count > to ? ", wrote past what was kept" : "");
        }
    }
    void listCheck(uint8_t *ram, const char *where)
    {
        const uint32_t root = viewRoot(ram);
        const uint32_t view = root ? word(ram, root + 4) & 0x1ffffff : 0;
        if (view < 0x100000 || view > 0x1f00000 || word(ram, view + 0xccc) <= kListMax) return;
        if (listTold++ < 8) std::fprintf(stderr, "[drawlist] %s: count %x cleared (clock %u)\n", where, word(ram, view + 0xccc), word(ram, 0x1f22b8));
        put(ram, view + 0xccc, 0);
    }
    void drawListGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime) { listCheck(ram, "draw"); drawListNext(ram, ctx, runtime); }
    void addListGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime) { listCheck(ram, "add"); addListNext(ram, ctx, runtime); }
    // 16B3F0 (from 166480, each race picture) calls +AC of every object on list A of the current viewport (*(G+4)) with no check.
    // Report #2288 (1.0.8, Mali-G52, 48 minutes of play, start of a race): object 96B8B0 held 0 there; the jump to 0 stopped the
    // game for good ("can't move at all"). Who left it there is not known (a DMA chain of 65536 tags came just before). Objects
    // that cannot be called are now taken off the list before 16B3F0 walks it, and logged. PS2_OBJ_GUARD=0 leaves it alone.
    PS2Runtime::RecompiledFunction objCallNext; int objTold = 0;
    void objCallGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t root = viewRoot(ram), view = root ? word(ram, root + 4) & 0x1ffffff : 0;
        if (view >= 0x100000 && view < 0x1f00000)
        {
            const uint32_t count = std::min<uint32_t>(word(ram, view + 0x818), kListMax);
            static const int spoilAt = [] { const char *t = std::getenv("PS2_TEST_OBJ0"); return t ? std::atoi(t) * 1200 : 0; }(); // a test: one object's +AC made 0
            if (static bool spoiled = false; spoilAt && !spoiled && count && int(word(ram, 0x1f22b8)) >= spoilAt)
            { spoiled = true; const uint32_t obj = word(ram, view + 0x81c) & 0x1ffffff; std::fprintf(stderr, "[drawlist] test: +AC of %x made 0\n", obj); put(ram, obj + 0xac, 0); }
            if (std::getenv("PS2_OBJ_GUARD_TESTOFF")) { objCallNext(ram, ctx, runtime); return; }
            uint32_t kept = 0;
            for (uint32_t i = 0; i < count; ++i)
            {
                const uint32_t obj = word(ram, view + 0x81c + 4 * i) & 0x1ffffff, fn = obj >= 0x100000 && obj < 0x1fffff0 ? word(ram, obj + 0xac) : 0;
                if (fn >= 0x100000 && fn < 0x1ef000 && !(fn & 3)) { put(ram, view + 0x81c + 4 * kept++, word(ram, view + 0x81c + 4 * i)); continue; }
                if (objTold++ < 8) std::fprintf(stderr, "[drawlist] object %u of %u (%x) cannot be called (+AC %x): taken off (clock %u)\n", i, count, obj, fn, word(ram, 0x1f22b8));
            }
            if (kept != word(ram, view + 0x818)) put(ram, view + 0x818, kept);
        }
        objCallNext(ram, ctx, runtime);
    }
    // 12C470 (through 12C3F0, each picture) empties a ring of DMA packets: from *(a0+2B13C) (-1: from 0) to *(a0+2B140) (0x3FE at most)
    // it writes one tag each, `for (i = from; i <= to; ++i)`. Report #2288 stood still for good right there (EE pc 12C518, the loop),
    // after "[dma] chain of 65536 tags": one of the two held rubbish, so the loop ran on for billions of turns over the RAM. Both are
    // put back in -1..3FE first; logged. Who spoils them is not known. PS2_RING_GUARD=0 leaves it alone; PS2_TEST_RING=s spoils it at s.
    PS2Runtime::RecompiledFunction ringNext; int ringTold = 0;
    void ringGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t base = uint32_t(GPR_U64(ctx, 4)) & 0x1ffffff;
        if (base >= 0x100000 && base + 0x2b144 < 0x2000000)
        {
            static const int spoilAt = [] { const char *t = std::getenv("PS2_TEST_RING"); return t ? std::atoi(t) * 1200 : 0; }();
            if (static bool spoiled = false; spoilAt && !spoiled && int(word(ram, 0x1f22b8)) >= spoilAt) { spoiled = true; std::fprintf(stderr, "[ring] test: start of %x spoilt\n", base); put(ram, base + 0x2b13c, 0x80000000u); }
            static const bool off = [] { const char *g = std::getenv("PS2_RING_GUARD"); return g && *g == '0'; }();
            for (const uint32_t at : {base + 0x2b13cu, base + 0x2b140u})
                if (const int32_t v = int32_t(word(ram, at)); !off && (v < -1 || v > 0x3fe))
                {
                    if (ringTold++ < 8) std::fprintf(stderr, "[ring] %x held %d (-1..1022): put back (clock %u)\n", at, v, word(ram, 0x1f22b8));
                    put(ram, at, at == base + 0x2b13c ? 0xffffffffu : 0x3feu);
                }
        }
        ringNext(ram, ctx, runtime);
    }
    // 16BD60 (from 166110) sends a message to every object on the list at *(gp+0xF08) (word 1F25F8, next at +A0), calling the same +AC
    // of each one whose +B0 is above 0. An object that cannot be called gets +B0 = 0 there, so the game's own loop passes it by.
    PS2Runtime::RecompiledFunction objSendNext;
    void objSendGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        uint32_t obj = word(ram, 0x1f25f8) & 0x1ffffff;
        for (int n = 0; obj >= 0x100000 && obj < 0x1fffff0 && n < 4096; ++n, obj = word(ram, obj + 0xa0) & 0x1ffffff)
        {
            const uint32_t fn = word(ram, obj + 0xac);
            if (int32_t(word(ram, obj + 0xb0)) <= 0 || (fn >= 0x100000 && fn < 0x1ef000 && !(fn & 3))) continue;
            if (objTold++ < 8) std::fprintf(stderr, "[drawlist] object %x on the message list cannot be called (+AC %x): passed by (clock %u)\n", obj, fn, word(ram, 0x1f22b8));
            put(ram, obj + 0xb0, 0);
        }
        objSendNext(ram, ctx, runtime);
    }
    // The other particles (smoke, dust, the power-ups' fire): emitters on the list at word 1F0F14 (next at +0), moved by 134830 once a step
    // through 131E30. An emitter holds +4 its kind (0 to 3), +170 the oldest particle, +174 room for how many, +178 how many are in play, +184
    // where they are (0x80 bytes each; kind 2 0x110, kind 3 0xC0). realme RMX2101, 1.0.5 (#718, #719, So Refined, endless power-ups): stopped
    // for good in 131E30's loop over the particles (13209C), throwing at a wild address each time round, the race clock overwritten by then:
    // an emitter with rubbish in it, whose "particles" are written all over the RAM. Who writes the rubbish is not known. So the list is
    // looked at before every step, and an emitter that cannot be one is taken out; what it held is logged. PS2_SMOKE_GUARD=0 leaves it
    // alone, PS2_TEST_SMOKE=n spoils one every n seconds (a test).
    PS2Runtime::RecompiledFunction smokeNext, puffNext; int smokeTold = 0;
    bool smokeGood(uint8_t *ram, uint32_t e)
    {
        if ((e & 15) || e < 0x100000 || e > 0x2000000 - 0x190) return false;
        const uint32_t kind = word(ram, e + 4), size = kind == 2 ? 0x110 : kind == 3 ? 0xc0 : 0x80, first = word(ram, e + 0x170), room = word(ram, e + 0x174), live = word(ram, e + 0x178), at = word(ram, e + 0x184);
        if (kind > 3 || room > 0x4000 || (first && first >= room) || live > room) return false;
        return !live || (!(at & 15) && at >= 0x80000 && at < 0x2000000 && at + room * size <= 0x2000000);
    }
    void smokeTell(uint8_t *ram, uint32_t e, const char *who, uint32_t from)
    {
        if (smokeTold++ >= 6) return;
        std::fprintf(stderr, "[smoke] %s: emitter %x is none, left out (clock %u, from %x):", who, e, word(ram, 0x1f22b8), from);
        if (!(e & 3) && e >= 0x80000 && e < 0x2000000 - 0x190) for (uint32_t k = 0; k < 0x190; k += 4) std::fprintf(stderr, "%s%x", k % 16 ? " " : " | ", word(ram, e + k));
        std::fputc(10, stderr);
    }
    bool smokeOn() { static const bool on = [] { const char *v = std::getenv("PS2_SMOKE_GUARD"); return !v || *v != '0'; }(); return on; }
    void heapCheck(uint8_t *ram); bool heapTest();
    std::set<uint32_t> smokeGone, smokeLive; // given back or taken out; made and still there (since the last empty list)
    // Cars and tracks keep the address of their emitters. One taken off the list is therefore also made empty (if it was one once): no
    // particles at address 0, so whoever still holds it marks, draws and frees nothing (the owner's phone, PS2_TEST_SMOKE_STEP: a flag written through
    // the rubbish address turned the draw function 1C1A20 at 1ED904 into 3C1A20).
    void smokeEmpty(uint8_t *ram, uint32_t e, const char *who, uint32_t from)
    {
        smokeTell(ram, e, who, from); e &= 0x1ffffff;
        if (!smokeLive.count(e) || smokeGood(ram, e) || e > 0x2000000 - 0x190) return;
        for (uint32_t k : {0x170u, 0x178u, 0x180u, 0x184u}) put(ram, e + k, 0);
        put(ram, e + 0x174, 1);
    }
    void smokeSweep(uint8_t *ram)
    {
        uint32_t from = 0x1f0f14, n = 0;
        for (uint32_t e = word(ram, from); e && smokeOn(); e = word(ram, from = e))
            if (++n > 4096 || !smokeGood(ram, e)) { smokeEmpty(ram, e, n > 4096 ? "endless list" : "list", from); smokeLive.erase(e & 0x1ffffff); smokeGone.insert(e & 0x1ffffff); const uint32_t next = n <= 4096 && !(e & 15) && e >= 0x100000 && e < 0x1fff000 ? word(ram, e) : 0; put(ram, from, next && smokeGood(ram, next) ? next : 0); break; } // the ones after it stay, when it still leads to them
    }
    uint32_t smokePieces = 0; // steps of the emitters (134830) since they were last drawn, see smokeSeen
    void smokeGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const uint32_t test = [] { const char *v = std::getenv("PS2_TEST_SMOKE"); return v ? uint32_t(std::atoi(v)) : 0u; }();
        if (ctx->pc == 0x134830)
        {
            ++smokePieces;
            if (static uint32_t last = 0; test && word(ram, 0x1f22b8) / (1200 * test) != last)
                if (const uint32_t e = word(ram, 0x1f0f14); e && smokeGood(ram, e)) { last = word(ram, 0x1f22b8) / (1200 * test); put(ram, e + 0x178, 0x3c75c28f); put(ram, e + 0x184, 0xbc75c28f); std::fprintf(stderr, "[smoke] test: %x spoiled%c", e, 10); }
            if (heapTest()) heapCheck(ram);
            smokeSweep(ram);
            // The tint of everything lit (cars, poles) in the drawing context (word 1E9BA0, +4D0): four times 128, set by 12D750 when a race
            // loads and by nothing else (50 races watched). A stray write there makes every car black until the next race (#858, the same
            // picture made by hand with PS2_TEST_RAM_CLEAR=1f0dc0). Put back, and marked as changed (+600, bit 27) so VU1 gets it again.
            if (const uint32_t c = word(ram, 0x1e9ba0) & 0x1ffffff; smokeOn() && c >= 0x100000 && c < 0x1fff000)
                for (int k = 0; k < 16; k += 4)
                    if (word(ram, c + 0x4d0 + k) != 0x43000000)
                    {
                        static int told = 0; if (told++ < 6) std::fprintf(stderr, "[tint] the cars' colour was overwritten: %x %x %x %x (clock %u), put back%c", word(ram, c + 0x4d0), word(ram, c + 0x4d4), word(ram, c + 0x4d8), word(ram, c + 0x4dc), word(ram, 0x1f22b8), 10);
                        for (int i = 0; i < 16; i += 4) put(ram, c + 0x4d0 + i, 0x43000000);
                        put(ram, c + 0x600, word(ram, c + 0x600) | 0x8000000); break;
                    }
#if defined(_WIN32)
            if (static bool cleared = false; !cleared && word(ram, 0x1f22b8) > 15000) // PS2_TEST_RAM_CLEAR=hex[+length]: those bytes become 0 in a race (16)
                if (cleared = true; const char *v = std::getenv("PS2_TEST_RAM_CLEAR"))
                {
                    char *e; const uint32_t at = uint32_t(std::strtoul(v, &e, 16)), n = *e == '+' ? uint32_t(std::strtoul(e + 1, nullptr, 16)) : 16u;
                    std::fprintf(stderr, "[test] %x bytes at %x cleared (drawing context %x), held", n, at, word(ram, 0x1e9ba0));
                    for (uint32_t k = 0; k < n; k += 4) { std::fprintf(stderr, " %x", word(ram, at + k)); put(ram, at + k, 0); }
                    std::fputc(10, stderr);
                    if (at == 0x1f0dc0 && n == 16) put(ram, 0x1f0ef0, word(ram, 0x1f0ef0) | 0x8000000); // the cars' tint in the drawing context: told to be sent again
                }
            if (static bool set = false; !set && word(ram, 0x1f22b8) > 12000) // PS2_TEST_RAM_WATCH=hex: who writes there in a race
                if (set = true; const char *v = std::getenv("PS2_TEST_RAM_WATCH")) rumbleWatch(ram, uint32_t(std::strtoul(v, nullptr, 16)));
#endif
        }
        smokeNext(ram, ctx, runtime);
    }
    // Emitters live on the game's common heap: 1300F0 makes one (and its particles), 1304B0 gives both back. Whoever still holds one
    // given back writes particles into memory that is something else's by then. So those given back are remembered until 1300F0 makes
    // one there again, and neither new particles (131150, 130510) nor a step (131E30) reach them. PS2_SMOKE_GUARD=0: as before.
    PS2Runtime::RecompiledFunction smokeMake, smokeDrop, smokeStep, onePuff, smokeNone, smokeDraw;
    void onSmokeMake(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc != 0x1300f0) { smokeMake(ram, ctx, runtime); return; }
        { const EeScheduler::Whole whole(runtime->eeScheduler()); smokeMake(ram, ctx, runtime); }
        const uint32_t e = getRegU32(ctx, 2) & 0x1ffffff; smokeGone.erase(e); if (e) smokeLive.insert(e);
#if defined(_WIN32)
        static const uint32_t seen = [] { const char *v = std::getenv("PS2_TEST_WATCH"); return v ? uint32_t(std::strtoul(v, nullptr, 16)) : 0u; }(); if (seen && e == seen) rumbleWatch(ram, e); // a test: who writes this emitter
#endif
    }
    // 134A40 empties both lists as a race is set up and as it ends, without giving anything back (the heap goes as a whole): an emitter
    // from before is nobody's from here on, whoever still holds it.
    void onSmokeNone(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime) { if (ctx->pc == 0x134a40) { smokeLive.clear(); smokeGone.clear(); } smokeNone(ram, ctx, runtime); }
    // 134C40 draws what is on the list. One that went bad in the step just before was left out of that step but drawn all the same: the
    // picture's list of millions of particles ran over the RAM, with [vif] rubbish as in #754 (owner phone, PS2_TEST_SMOKE_STEP).
    // PS2_TEST_SMOKELOG=file (tests): each picture its clock, step and every emitter drawn (address:kind:particles in play).
    void smokeLog(uint8_t *ram)
    {
        static std::FILE *f = [] { const char *v = std::getenv("PS2_TEST_SMOKELOG"); return v ? std::fopen(v, "w") : nullptr; }();
        if (!f || !word(ram, 0x1f22b8)) return;
        std::fprintf(f, "%u %u", word(ram, 0x1f22b8), word(ram, 0x1f22b4)); int n = 0;
        for (uint32_t e = word(ram, 0x1f0f14); e && smokeGood(ram, e) && ++n < 400; e = word(ram, e)) if (word(ram, e + 0x178)) std::fprintf(f, " %x:%u:%u", e, word(ram, e + 4), word(ram, e + 0x178));
        std::fputc(10, f); static int lines = 0; if (++lines % 60 == 0) std::fflush(f);
    }
    void onSmokeDraw(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime) { if (ctx->pc == 0x134c40) { smokePieces = 0; smokeSweep(ram); smokeLog(ram);
        if (static const bool tex = std::getenv("PS2_TEST_TEXLOG") != nullptr; tex && word(ram, 0x1f22b8)) graphics_thread::orderedGs([c = word(ram, 0x1f22b8), n = word(ram, 0x1f22b4)] { gsTexLog(c, n); }); } smokeDraw(ram, ctx, runtime); }
    void onSmokeDrop(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // A spoiled one: 1304B0 frees the address at +184, rubbish by then, and the heap breaks (the owner's phone, test PS2_TEST_SMOKE_STEP:
        // rubbish in the draw list 0.2 s after the emitter was taken off). Its particles stay allocated instead.
        if (const uint32_t e = getRegU32(ctx, 4) & 0x1ffffff; ctx->pc == 0x1304b0 && smokeOn() && e >= 0x100000 && e < 0x2000000 - 0x190 && !smokeGood(ram, e)) { smokeTell(ram, e, "given back", getRegU32(ctx, 31)); put(ram, e + 0x180, 0); put(ram, e + 0x184, 0); }
        if (ctx->pc == 0x1304b0) { if (smokeGone.size() > 4096) smokeGone.clear(); smokeGone.insert(getRegU32(ctx, 4) & 0x1ffffff); smokeLive.erase(getRegU32(ctx, 4) & 0x1ffffff); }
        smokeDrop(ram, ctx, runtime);
    }
    // Who wrote the rubbish (found 2026-12-13 with rumble_watch.inl: the write to an emitter's first words, the same in three runs): the
    // power-up icons of the game's HUD. A player's icons (word gp-2820 + 640 + D20 x player): +BB0 the two held (kind, then at +4 the
    // picture's object), how many at +C3C; +BC0 the seven in use (12 bytes each), how many at +C40. 17F790 calls 1D4270 (player, which of
    // the two) when one is used; 1D3570, jumped to from there, moves that icon to those in use and never asks whether there is one. On the
    // PS2 there always is: a power-up in the hand was picked up. The Nitro button of the touch controls and the cheats put one there by
    // themselves, so the object was 0: 1D6600 took the number of its next step from word 11E0, 0 in a first race, anything later on, and
    // copied 0xB0 bytes to 60 + E0 x that: an emitter, the race clock (#718, #754, #755, #762). Nothing to move, then. (Once in a while a race without either does it too, only with the lower door 1D6600: seen twice in 110 s.) PS2_ICON_GUARD=0: as before.
    PS2Runtime::RecompiledFunction iconUse;
    void iconGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const bool on = [] { const char *v = std::getenv("PS2_ICON_GUARD"); return !v || *v != '0'; }();
        if (ctx->pc == 0x1d4270)
        {
            const uint32_t hud = (word(ram, getRegU32(ctx, 28) - 0x2820) + getRegU32(ctx, 4) * 0xd20 + 0x640) & 0x1ffffff, n = getRegU32(ctx, 5), held = word(ram, hud + 0xc3c), used = word(ram, hud + 0xc40), object = n < 2 ? word(ram, hud + 0xbb4 + n * 8) & 0x1ffffff : 0;
            // One used past the slots (the Nitro button, the list, a cheat) has no icon there, and the first one is another power-up's: it
            // gets its own, the slots' are put aside for that moment.
            if (iconFire >= 0 && !iconOld() && n < 2 && held <= 2 && used < 7 && int(word(ram, hud + 0xc28)) > 4)
            {
                const EeScheduler::Whole whole(runtime->eeScheduler()); uint8_t own[16]; std::memcpy(own, ram + hud + 0xbb0, 16);
                put(ram, hud + 0xc3c, 0); gameCall(ram, ctx, runtime, 0x1d38c0, hud, uint32_t(iconFire));
                SET_GPR_U32(ctx, 5, 0); iconUse(ram, ctx, runtime);
                std::memcpy(ram + hud + 0xbb0, own, 16); put(ram, hud + 0xc3c, held); return;
            }
            const bool bad = n >= 2 || held > 2 || n >= held || used >= 7 || object < 0x100000;
            static uint32_t calls = 0, none = 0; ++calls; none += bad;
            if (heapTest()) std::fprintf(stderr, "[icon] hud %x uses %u: held %d in use %d object %x clock %u%c", hud, n, int(held), int(used), object, word(ram, 0x1f22b8), 10);
            if (bad && (none <= 5 || none % 100 == 0)) std::fprintf(stderr, "[icon] power-up %u used without its icon (held %d, in use %d, object %x, clock %u; %u of %u)%c", n, int(held), int(used), object, word(ram, 0x1f22b8), none, calls, 10);
            if (bad && on) { ctx->pc = getRegU32(ctx, 31); return; }
        }
        iconUse(ram, ctx, runtime);
    }
    // 1D42A0 gives a power-up its icon (a0 the player, a1 the kind; 1E5068 + 80 x kind: 0 or 1 one held, 2 or 3 one at work), and counts up
    // without a limit. In 1.0.6 and 1.0.7 the icons of Nitros moved to the Nitro button stayed, and with more than two the guard above
    // let none go: the 15th icon's address became the number of icons in play (+C24), 20 million rounds for every picture (#937), and the
    // 18th the number held, the next written anywhere (#931, the player's car). So never more than the game has room for; 1D40E0 (one at
    // work runs out), 1D41F0 (a held one goes) and 1D4340 (the Joker turns into one) only what is there.
    PS2Runtime::RecompiledFunction iconAdd, iconOver, iconDrop, iconTurn;
    bool iconLeft(uint8_t *ram, R5900Context *ctx, bool left, const char *what)
    {
        if (!left || iconOld()) return false;
        static int told = 0; const uint32_t hud = iconHud(ram, ctx, getRegU32(ctx, 4));
        if (told++ < 8) std::fprintf(stderr, "[icon] %s %u left out (held %d, in use %d, free %d, from %x, clock %u)%c", what, getRegU32(ctx, 5), int(word(ram, hud + 0xc3c)), int(word(ram, hud + 0xc40)), int(word(ram, hud + 0xc28)), getRegU32(ctx, 31), word(ram, 0x1f22b8), 10);
        ctx->pc = getRegU32(ctx, 31); return true;
    }
    void iconAddGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t hud = iconHud(ram, ctx, getRegU32(ctx, 4)); const bool atWork = ram[0x1e5068 + (getRegU32(ctx, 5) & 0xff) * 0x80] >= 2;
        if (ctx->pc != 0x1d42a0 || !iconLeft(ram, ctx, word(ram, hud + (atWork ? 0xc40 : 0xc3c)) >= (atWork ? 7u : 2u) || int(word(ram, hud + 0xc28)) <= 0, "a new icon of kind")) iconAdd(ram, ctx, runtime);
    }
    void iconOverGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime) { if (ctx->pc != 0x1d40e0 || !iconLeft(ram, ctx, getRegU32(ctx, 5) >= word(ram, iconHud(ram, ctx, getRegU32(ctx, 4)) + 0xc40), "the end of icon")) iconOver(ram, ctx, runtime); }
    void iconDropGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime) { if (ctx->pc != 0x1d41f0 || !iconLeft(ram, ctx, getRegU32(ctx, 5) >= word(ram, iconHud(ram, ctx, getRegU32(ctx, 4)) + 0xc3c), "dropping icon")) iconDrop(ram, ctx, runtime); }
    void iconTurnGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime) { if (ctx->pc != 0x1d4340 || !iconLeft(ram, ctx, getRegU32(ctx, 5) >= word(ram, iconHud(ram, ctx, getRegU32(ctx, 4)) + 0xc3c), "the Joker's icon")) iconTurn(ram, ctx, runtime); }
    // 1D6600 adds a step (a1) to an object (a0), for all twelve of the icons' moves (some jump to 1D2910 above it, past a hook there): to none, none.
    PS2Runtime::RecompiledFunction iconMoves;
    void iconMovesGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const bool on = [] { const char *v = std::getenv("PS2_ICON_GUARD"); return !v || *v != '0'; }();
        if (const uint32_t o = getRegU32(ctx, 4) & 0x1ffffff; on && ctx->pc == 0x1d6600 && (o < 0x100000 || word(ram, o + 0x11e0) > 19))
        {
            static int told = 0; if (told++ < 10) std::fprintf(stderr, "[icon] no object for a move (%x, step %u, from %x, clock %u)%c", o, word(ram, o + 0x11e0), getRegU32(ctx, 31), word(ram, 0x1f22b8), 10);
            ctx->pc = getRegU32(ctx, 31); return;
        }
        iconMoves(ram, ctx, runtime);
    }
    // PS2_TEST_HEAP=1 (a test): every piece of the common heap (120E60 gives, 121230 takes back) with who asked; a listed emitter that is
    // not a piece of it, or whose particles are not, is named once with who gave it back.
    struct Piece { uint32_t size, by; }; std::map<uint32_t, Piece> pieces; std::map<uint32_t, Piece> givenBack; PS2Runtime::RecompiledFunction heapGive, heapTake; std::mutex heapLock;
    bool heapTest() { static const bool on = std::getenv("PS2_TEST_HEAP") != nullptr; return on; }
    void onHeapGive(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc != 0x120e60) { heapGive(ram, ctx, runtime); return; }
        const uint32_t size = getRegU32(ctx, 4), by = getRegU32(ctx, 31);
        { const EeScheduler::Whole whole(runtime->eeScheduler()); heapGive(ram, ctx, runtime); }
        const uint32_t at = getRegU32(ctx, 2) & 0x1ffffff; std::lock_guard l(heapLock);
        if (!at) { std::fprintf(stderr, "[heap] none left: %x asked by %x (clock %u)%c", size, by, word(ram, 0x1f22b8), 10); return; }
        static int told = 0;
        if (auto i = pieces.lower_bound(at + 1); i != pieces.begin()) { --i; if (i->first + i->second.size > at && told++ < 20) std::fprintf(stderr, "[heap] %x+%x for %x lies in %x+%x of %x%c", at, size, by, i->first, i->second.size, i->second.by, 10); }
        if (auto i = pieces.upper_bound(at); i != pieces.end() && i->first < at + size && told++ < 20) std::fprintf(stderr, "[heap] %x+%x for %x runs into %x+%x of %x%c", at, size, by, i->first, i->second.size, i->second.by, 10);
        if (static int high = 0; at + size > 0x1f00000u && at < 0x1f40000u && high++ < 20) std::fprintf(stderr, "[heap] %x+%x for %x lies where the runtime keeps its RPC packets (1F00000)%c", at, size, by, 10);
        pieces[at] = {size, by}; givenBack.erase(at);
    }
    void onHeapTake(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == 0x121230)
        {
            const uint32_t at = getRegU32(ctx, 4) & 0x1ffffff, by = getRegU32(ctx, 31); std::lock_guard l(heapLock); static int told = 0;
            if (auto i = pieces.find(at); i != pieces.end()) { givenBack[at] = {i->second.size, by}; pieces.erase(i); }
            else if (at && told++ < 20) { auto g = givenBack.find(at); std::fprintf(stderr, "[heap] %x given back by %x is no piece%s%x (clock %u)%c", at, by, g == givenBack.end() ? "" : ", given back before by ", g == givenBack.end() ? 0u : g->second.by, word(ram, 0x1f22b8), 10); }
        }
        heapTake(ram, ctx, runtime);
    }
    void heapCheck(uint8_t *ram)
    {
        static std::set<uint32_t> told; std::lock_guard l(heapLock); uint32_t n = 0;
        for (uint32_t e = word(ram, 0x1f0f14) & 0x1ffffff; e && n++ < 4096; e = word(ram, e) & 0x1ffffff)
            for (const uint32_t at : {e, word(ram, e + 0x184) & 0x1ffffff})
                if (!pieces.count(at) && told.size() < 20 && told.insert(at).second) { auto g = givenBack.find(at); std::fprintf(stderr, "[heap] listed emitter %x: %x is no piece, given back by %x (clock %u)%c", e, at, g == givenBack.end() ? 0u : g->second.by, word(ram, 0x1f22b8), 10); }
    }
    PS2Runtime::RecompiledFunction iconStep; // 1D6600, with PS2_TEST_HEAP: where an icon's next step goes, and whose memory that is
    void iconStepTest(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == 0x1d6600)
        {
            const uint32_t o = getRegU32(ctx, 4) & 0x1ffffff, at = word(ram, o + 0x60 + 0x1180), to = o + 0x60 + at * 0xe0; std::lock_guard l(heapLock);
            static int told = 0; bool own = false; uint32_t pa = 0, ps = 0, pb = 0;
            if (auto i = pieces.upper_bound(o); i != pieces.begin()) { --i; pa = i->first; ps = i->second.size; pb = i->second.by; own = o >= pa && to + 0xe0 <= pa + ps; }
            if ((!own || at > 19 || smokeLive.count(pa)) && told++ < 40) std::fprintf(stderr, "[heap] icon %x step %u goes to %x, the piece there %x+%x of %x (count %d, from %x, clock %u)%c", o, at, to, pa, ps, pb, int(word(ram, o + 0x60 + 0x1188)), getRegU32(ctx, 31), word(ram, 0x1f22b8), 10);
        }
        iconStep(ram, ctx, runtime);
    }
    bool smokeRefused(uint8_t *ram, R5900Context *ctx, const char *who)
    {
        const uint32_t e = getRegU32(ctx, 4) & 0x1ffffff; if (!e) return false; // none: the game looks itself
        const bool gone = smokeGone.count(e) != 0, old = !gone && !smokeLive.count(e), bad = !smokeGood(ram, e);
        if (!gone && !old && !bad) return false;
        static int told = 0; if ((gone || old) && told++ < 12) std::fprintf(stderr, "[smoke] %s: emitter %x %s (from %x, clock %u, live %u of %u)%c", who, e, gone ? "was given back already" : "is from before this race", getRegU32(ctx, 31), word(ram, 0x1f22b8), word(ram, e + 0x178), word(ram, e + 0x174), 10);
        if (bad) smokeTell(ram, e, who, getRegU32(ctx, 31));
        if (bad && smokeOn()) smokeSweep(ram), smokeEmpty(ram, e, who, getRegU32(ctx, 31)); // off the list at once: it is drawn after this step
        if (!smokeOn()) return false;
        ctx->pc = getRegU32(ctx, 31); return true;
    }
    void puffGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime) { if (ctx->pc != 0x131150 || !smokeRefused(ram, ctx, "new particles")) puffNext(ram, ctx, runtime); }
    void onePuffGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime) { if (ctx->pc != 0x130510 || !smokeRefused(ram, ctx, "a particle")) onePuff(ram, ctx, runtime); }
    // PS2_TEST_SMOKE_STEP=n (a test): one emitter is spoiled every n seconds right at the step's door, behind the look at the list.
    // An emitter knows whether it is on the screen by a mark (+C, 10000000) that 134110 sets when it is drawn. The step 131E30 takes the mark
    // off again, and one that finds none calls the emitter out of sight (+C, 8000): it makes nothing and is not drawn. So the second step of a
    // picture cut into pieces (onRaceUpdate, fixedUpdate) hid every emitter: exhaust flames, fire, smoke and glows were gone in every picture
    // longer than 20/1200 s, a blink whenever one came late (#1326, Adreno 610) and all the time below 60 a second. Tested on the PC, textures
    // drawn per picture: uncut steps of 24 99%, cut 0%. Now the later pieces go by what the first one found. PS2_SMOKE_SEEN=0: as before.
    void smokeSeen(uint8_t *ram, uint32_t e)
    {
        static const bool on = [] { const char *v = std::getenv("PS2_SMOKE_SEEN"); return !v || *v != '0'; }();
        if (!on || smokePieces < 2 || !smokeGood(ram, e)) return;
        if (const uint32_t flags = word(ram, e + 0xc); !(flags & 0x8000)) put(ram, e + 0xc, flags | 0x10000000);
    }
    void smokeStepGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const uint32_t test = [] { const char *v = std::getenv("PS2_TEST_SMOKE_STEP"); return v ? uint32_t(std::atoi(v)) : 0u; }();
        if (ctx->pc == 0x131e30)
        {
            const uint32_t e = getRegU32(ctx, 4) & 0x1ffffff;
            if (static uint32_t last = 0; test && word(ram, 0x1f22b8) / (1200 * test) != last && smokeGood(ram, e)) { last = word(ram, 0x1f22b8) / (1200 * test); put(ram, e + 0x178, 0x3c75c28f); put(ram, e + 0x184, 0xbc75c28f); std::fprintf(stderr, "[smoke] test: %x spoiled at the door%c", e, 10); }
            // PS2_TEST_SMOKE_COUNT=hex: only the number of particles is rubbish. The loop goes round its own ring that often: no wild write,
            // the race clock stays right, the picture stands for seconds and then goes on (#747, #748; #756 the same every frame).
            static const uint32_t many = [] { const char *v = std::getenv("PS2_TEST_SMOKE_COUNT"); return v ? uint32_t(std::strtoul(v, nullptr, 16)) : 0u; }();
            if (static bool once = false; many && !once && word(ram, 0x1f22b8) > 18000 && word(ram, e + 0x178) && smokeGood(ram, e)) { once = true; put(ram, e + 0x178, many); std::fprintf(stderr, "[smoke] test: %x has %x particles%c", e, many, 10); }
            if (smokeRefused(ram, ctx, "a step")) return;
        }
        if (ctx->pc == 0x131e30) smokeSeen(ram, getRegU32(ctx, 4) & 0x1ffffff);
        smokeStep(ram, ctx, runtime);
    }
    // The controllers (list at word 1F0F10, the emitter at +4): 1343D0 writes its speed and size into the emitter, then steps it.
    PS2Runtime::RecompiledFunction smokeHand;
    void smokeHandGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == 0x1343d0 && smokeOn())
            if (const uint32_t c = getRegU32(ctx, 4) & 0x1ffffff; c >= 0x80000 && c < 0x1ffff00 && !(word(ram, c + 0x28) & 4))
                if (const uint32_t e = word(ram, c + 4) & 0x1ffffff; !smokeLive.count(e) || !smokeGood(ram, e))
                {
                    static int told = 0; if (told++ < 6) std::fprintf(stderr, "[smoke] controller %x holds %s emitter %x, left alone (clock %u)%c", c, smokeGone.count(e) ? "a given back" : smokeLive.count(e) ? "a bad" : "an old", e, word(ram, 0x1f22b8), 10);
                    ctx->pc = getRegU32(ctx, 31); return;
                }
        smokeHand(ram, ctx, runtime);
    }
    // Particle emitters (a second freeze, owner phone): 173C10(dt) runs 172A30(emitter, dt) for each emitter on the list at
    // word 1F273C (1CD740 calls it too). 172A30 takes f20 = emitter+18 * dt and, while f20 >= emitter+6C, takes f20 -= +6C,
    // asks the pool at emitter+4 for a particle (155F50, returning to 172EFC) and sets it up (172800). Tested (owner phone,
    // 0.6 test APKs, PS2_TEST_CHEAT=2 + PS2_TEST_FIRE_EVERY=12, inspector): twice the main thread stayed at 172EEC with the
    // same registers for 10 s (166110 > 1358F0 > 173C10 > 172A30; race 100.5 s, then 214 s with the object list guard on).
    // The second time a check of +18, +6C and dt on entry saw nothing wrong, so the loop is counted instead: more than
    // 2000 pool calls from 172EFC in one 172A30 sets what is left (f20, compared with +6C right after the call) to -1, so
    // the loop ends, and logs the values. Only if +6C itself is NaN or <= -1 (no f20 can end the loop) is it set to 1.
    // Told 8 times. Result (owner phone, test3): 4 stops, emitters 19CFAC0/19CFB80 with rate -0.3125, every 0.0625, dt
    // 1/60 or 1/80, f20 NaN by then; the race went on to 341 s and finished.
    PS2Runtime::RecompiledFunction emitNext, poolNext;
    struct { uint32_t emitter = 0, calls = 0; float rate = 0, every = 0, dt = 0; int told = 0; } emit;
    // The particles in play are a list (emitter+8, next at +0); 172A30 walks it at 172B1C and puts the dead ones on the free
    // list (emitter+C, 155F80). itel A666LN, 1.0 (#275, #276, So Refined, 98 s, many power-ups): the race stopped for good in
    // that walk (snapshots at 172D78, checkpoint 172B1C), so the list ran in a circle. How it got there is not known. The walk
    // reads every next before it changes it, so a list that ends when 172A30 starts ends in it too: it is followed here first,
    // and one that does not end (or leaves the RAM) is cut where it comes back; the free list then loses what is still in play.
    // PS2_TEST_PARTICLES=n ties such a circle every n seconds (a test), PS2_EMIT_GUARD=0 leaves it alone.
    int listFixed = 0;
    void particleGuard(uint8_t *ram, uint32_t e)
    {
        const auto ok = [](uint32_t a) { a &= 0x1ffffff; return a >= 0x100000 && a < 0x1fffff0 && !(a & 3); };
        uint32_t n = 0, at = word(ram, e + 8);
        while (at && ok(at) && n < 4096) { at = word(ram, at & 0x1ffffff); ++n; }
        if (!at) return;
        std::set<uint32_t> seen;
        const auto cut = [&](uint32_t from) { // ends the list at the first one seen before
            for (uint32_t p = from, a = word(ram, p); a; a = word(ram, p = a & 0x1ffffff))
                if (!ok(a) || !seen.insert(a & 0x1ffffff).second) { put(ram, p, 0); return; }
        };
        const uint32_t first = at;
        cut(e + 8); const size_t alive = seen.size(); cut(e + 12);
        if (listFixed++ < 8)
            std::fprintf(stderr, "[emitter] %x: its particles ran in a circle (or out of the RAM, %x), cut: %u in play, %u free (clock %u)\n", e, first, unsigned(alive), unsigned(seen.size() - alive), word(ram, 0x1f22b8));
    }
    void emitGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const bool start = ctx->pc == 0x172a30; // else it goes on after a pause of the thread, the emitter then in s4
        const uint32_t e = getRegU32(ctx, start ? 4 : 20) & 0x1ffffff;
        static const bool guard = [] { const char *v = std::getenv("PS2_EMIT_GUARD"); return !v || *v != '0'; }();
        static const uint32_t test = [] { const char *v = std::getenv("PS2_TEST_PARTICLES"); return v ? uint32_t(std::atoi(v)) : 0u; }();
        if (start && e >= 0x100000 && e <= 0x2000000 - 0x80)
        {
            if (test)
                if (static uint32_t last = 0; word(ram, 0x1f22b8) / (1200 * test) != last)
                {
                    uint32_t p = word(ram, e + 8) & 0x1ffffff, n = 0; const uint32_t head = p;
                    while (p && word(ram, p) && n < 4096) { p = word(ram, p) & 0x1ffffff; ++n; }
                    if (n >= 2 && n < 4096) { last = word(ram, 0x1f22b8) / (1200 * test); put(ram, p, head); std::fprintf(stderr, "[emitter] test: %x, %u particles tied into a circle\n", e, n + 1); }
                }
            if (guard) particleGuard(ram, e);
        }
        const auto before = emit;
        emit.emitter = e < 0x100000 || e > 0x2000000 - 0x80 ? 0 : e; emit.calls = 0; emit.dt = ctx->f[12];
        if (emit.emitter) { std::memcpy(&emit.rate, ram + e + 0x18, 4); std::memcpy(&emit.every, ram + e + 0x6c, 4); }
        { const EeScheduler::Whole whole(runtime->eeScheduler()); emitNext(ram, ctx, runtime); }
        const int told = emit.told; emit = before; emit.told = told; // 172A30 does not nest, but keep the outer state if it ever does
    }
    void poolGuard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const bool ours = emit.emitter && getRegU32(ctx, 31) == 0x172efc;
        const uint32_t pool = getRegU32(ctx, 4);
        poolNext(ram, ctx, runtime);
        if (ours && ++emit.calls > 2000)
        {
            const uint32_t e = emit.emitter;
            float rate, every; std::memcpy(&rate, ram + e + 0x18, 4); std::memcpy(&every, ram + e + 0x6c, 4);
            if (emit.calls == 2001 && emit.told++ < 8)
                std::fprintf(stderr, "[emitter] %x: 2000 particles in one update, stopped. On entry rate %g every %g dt %g; now rate %g every %g left %g, pool %x (clock %u)\n",
                    e, emit.rate, emit.every, emit.dt, rate, every, ctx->f[20], pool, word(ram, 0x1f22b8));
            ctx->f[20] = -1.0f;
            if (!(every > -1.0f)) { const float one = 1.0f; std::memcpy(ram + e + 0x6c, &one, 4); }
        }
    }
    void applyCheats(PS2Runtime &runtime)
    {
        static PS2Runtime *done = nullptr;
        if (done == &runtime || !runtime.hasFunction(0x17f790)) return;
        done = &runtime; cheatNext = runtime.lookupFunction(0x17f790); runtime.replaceFunction(0x17f790, cheatUpdate);
        if (const char *spin = std::getenv("PS2_FILM_SPIN"); runtime.hasFunction(0x163e60) && !(spin && *spin == '1')) { clockNext = runtime.lookupFunction(0x163e60); runtime.replaceFunction(0x163e60, filmWait); }
        if (runtime.hasFunction(0x1c8520)) { replayBegin = runtime.lookupFunction(0x1c8520); runtime.replaceFunction(0x1c8520, onReplayBegin); }
        if (runtime.hasFunction(0x1c7c80)) { replayPlay = runtime.lookupFunction(0x1c7c80); runtime.replaceFunction(0x1c7c80, onReplayPlay); }
        if (runtime.hasFunction(0x1c80a0)) { replayKeep = runtime.lookupFunction(0x1c80a0); runtime.replaceFunction(0x1c80a0, onReplayKeep); }
        if (runtime.hasFunction(0x14b4f0)) { scatterNext = runtime.lookupFunction(0x14b4f0); runtime.replaceFunction(0x14b4f0, scatterUpdate); }
        if (runtime.hasFunction(0x180c00)) { orbNext = runtime.lookupFunction(0x180c00); runtime.replaceFunction(0x180c00, orbUpdate); }
        if (runtime.hasFunction(0x16b160) && runtime.hasFunction(0x16b4c0) && runtime.hasFunction(0x16ba20)) // the object list guards, for everyone
        {
            listFillNext = runtime.lookupFunction(0x16b160); runtime.replaceFunction(0x16b160, listFillGuard);
            drawListNext = runtime.lookupFunction(0x16b4c0); runtime.replaceFunction(0x16b4c0, drawListGuard);
            addListNext = runtime.lookupFunction(0x16ba20); runtime.replaceFunction(0x16ba20, addListGuard);
        }
        if (runtime.hasFunction(0x12c470)) { ringNext = runtime.lookupFunction(0x12c470); runtime.replaceFunction(0x12c470, ringGuard); }
        if (const char *g = std::getenv("PS2_OBJ_GUARD"); runtime.hasFunction(0x16b3f0) && !(g && *g == '0')) { objCallNext = runtime.lookupFunction(0x16b3f0); runtime.replaceFunction(0x16b3f0, objCallGuard);
            if (runtime.hasFunction(0x16bd60)) { objSendNext = runtime.lookupFunction(0x16bd60); runtime.replaceFunction(0x16bd60, objSendGuard); } }
        if (runtime.hasFunction(0x134830)) { smokeNext = runtime.lookupFunction(0x134830); runtime.replaceFunction(0x134830, smokeGuard); }
        if (runtime.hasFunction(0x131150)) { puffNext = runtime.lookupFunction(0x131150); runtime.replaceFunction(0x131150, puffGuard); }
        if (runtime.hasFunction(0x130510)) { onePuff = runtime.lookupFunction(0x130510); runtime.replaceFunction(0x130510, onePuffGuard); }
        if (runtime.hasFunction(0x1343d0)) { smokeHand = runtime.lookupFunction(0x1343d0); runtime.replaceFunction(0x1343d0, smokeHandGuard); }
        if (runtime.hasFunction(0x134a40)) { smokeNone = runtime.lookupFunction(0x134a40); runtime.replaceFunction(0x134a40, onSmokeNone); }
        if (runtime.hasFunction(0x134c40)) { smokeDraw = runtime.lookupFunction(0x134c40); runtime.replaceFunction(0x134c40, onSmokeDraw); }
        if (runtime.hasFunction(0x1d4270)) { iconUse = runtime.lookupFunction(0x1d4270); runtime.replaceFunction(0x1d4270, iconGuard); }
        if (runtime.hasFunction(0x1d42a0)) { iconAdd = runtime.lookupFunction(0x1d42a0); runtime.replaceFunction(0x1d42a0, iconAddGuard); }
        if (runtime.hasFunction(0x1d40e0)) { iconOver = runtime.lookupFunction(0x1d40e0); runtime.replaceFunction(0x1d40e0, iconOverGuard); }
        if (runtime.hasFunction(0x1d41f0)) { iconDrop = runtime.lookupFunction(0x1d41f0); runtime.replaceFunction(0x1d41f0, iconDropGuard); }
        if (runtime.hasFunction(0x1d4340)) { iconTurn = runtime.lookupFunction(0x1d4340); runtime.replaceFunction(0x1d4340, iconTurnGuard); }
        if (runtime.hasFunction(0x1d6600)) { iconMoves = runtime.lookupFunction(0x1d6600); runtime.replaceFunction(0x1d6600, iconMovesGuard); }
        if (runtime.hasFunction(0x131e30)) { smokeStep = runtime.lookupFunction(0x131e30); runtime.replaceFunction(0x131e30, smokeStepGuard); }
        if (runtime.hasFunction(0x1304b0)) { smokeDrop = runtime.lookupFunction(0x1304b0); runtime.replaceFunction(0x1304b0, onSmokeDrop); }
        if (heapTest() && runtime.hasFunction(0x120e60)) { iconStep = runtime.lookupFunction(0x1d6600); runtime.replaceFunction(0x1d6600, iconStepTest); heapGive = runtime.lookupFunction(0x120e60); runtime.replaceFunction(0x120e60, onHeapGive); heapTake = runtime.lookupFunction(0x121230); runtime.replaceFunction(0x121230, onHeapTake); }
        if (runtime.hasFunction(0x1300f0)) { smokeMake = runtime.lookupFunction(0x1300f0); runtime.replaceFunction(0x1300f0, onSmokeMake); }
        if (runtime.hasFunction(0x172a30) && runtime.hasFunction(0x155f50)) // the particle loop guard, for everyone
        {
            emitNext = runtime.lookupFunction(0x172a30); runtime.replaceFunction(0x172a30, emitGuard);
            poolNext = runtime.lookupFunction(0x155f50); runtime.replaceFunction(0x155f50, poolGuard);
        }
        if (runtime.hasFunction(0x143150)) { moveNext = runtime.lookupFunction(0x143150); runtime.replaceFunction(0x143150, moveUpdate); } // before the clamp test wraps it
        if (runtime.hasFunction(0x148760)) { stepNext = runtime.lookupFunction(0x148760); runtime.replaceFunction(0x148760, stepUpdate); }
        if (std::getenv("PS2_TEST_SHOVE") && runtime.hasFunction(0x1361f0)) { backNext = runtime.lookupFunction(0x1361f0); runtime.replaceFunction(0x1361f0, backUpdate); }
        if (std::getenv("PS2_TEST_CLAMP")) clampHooks(runtime, std::make_index_sequence<std::size(kClampTried)>{});
    }
    void applySkills(PS2Runtime &runtime)
    {
        const char *v = std::getenv("PS2_RUMBLE_DEV_SKILLS");
        if (!v || !*v || (skills && skills->runtime == &runtime)) return;
        if (!runtime.hasFunction(0x17f790)) throw std::runtime_error("Rumble skills: function missing");
        skills = std::make_shared<Skills>(Skills{&runtime, runtime.lookupFunction(0x17f790), std::strcmp(v, "mixed") == 0, std::strcmp(v, "hold") == 0});
        runtime.replaceFunction(0x17f790, skillUpdate);
        RUNTIME_LOG("[Rumble skills] enabled: " << v);
    }

    void applyUpgrades(PS2Runtime &runtime); // below
#include "rumble_lang.inl"
#include "rumble_touch.inl"

    // Called after retail has sorted the grid, before it loads car resources.
    // +1 identifies a human controller; slot zero is not necessarily the player.
    void upgradeGrid(uint8_t *ram)
    {
        const auto config = word(ram, 0x1f21c0);
        checked(config, 0x30);
        if (ram[0x22871a] != 1 || ram[0x22871b] != 0 || ram[0x228722] ||
            ram[0x228887] || word(ram, config + 0x28) || word(ram, config + 0x2c))
            throw std::runtime_error("Rumble dev upgrades require one-player Single Race");
        const auto count = ram[0x1f2170];
        if (count < 1 || count > 8) throw std::runtime_error("Rumble dev upgrades: invalid grid size");
        std::array<uint8_t, 8> levels{}, models{};
        unsigned humans = 0;
        // Validate the entire grid before modifying any entry.
        for (unsigned slot = 0; slot < count; ++slot)
        {
            const auto entry = 0x1f2170 + slot * 8;
            const auto controller = ram[entry + 1], driver = ram[entry + 2];
            if ((controller != 0 && controller != 255) || driver >= 36 || ram[entry + 3] > 2)
                throw std::runtime_error("Rumble dev upgrades: unrecognized race entry");
            const auto model = ram[0x1eac86 + driver * 28];
            if (model >= 37) throw std::runtime_error("Rumble dev upgrades: invalid model index");
            levels[slot] = controller == 0 ? 2 : 0; // Elite player, Rookie opponents.
            humans += controller == 0;
            models[slot] = static_cast<uint8_t>(model * 3 + levels[slot]);
        }
        if (humans != 1) throw std::runtime_error("Rumble dev upgrades: player identity is ambiguous");
        for (unsigned slot = 0; slot < count; ++slot)
        {
            ram[0x1f2173 + slot * 8] = levels[slot];
            ram[0x1f2176 + slot * 8] = models[slot];
        }
        RUNTIME_LOG("[Rumble dev upgrades] player=Elite opponents=Rookie; original retail loaders retained");
    }

    void prepareGrid(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        auto s = upgrades;
        if (!s || s->runtime != runtime) throw std::runtime_error("Rumble dev upgrades: wrong runtime");
        if (s->calling || getRegU32(ctx, 4) != 0) { s->prepare(ram, ctx, runtime); return; }
        const auto ret = getRegU32(ctx, 31);
        GuestInvocation call{};
        call.kind = GuestInvocationKind::HleCall; call.tag = 0x1877d0;
        call.context = *ctx; call.context.pc = 0x1877d0;
        SET_GPR_U32(&call.context, 29, 0); SET_GPR_U32(&call.context, 31, 0);
        call.onComplete = [s, ram, ret](const R5900Context &, R5900Context &resume)
        {
            s->calling = false;
            // PS2_TEST_GRID=128 hex digits (a "[grid]" log line without spaces): this race's grid instead, to rerun a phone's race on the PC.
            if (const char *g = std::getenv("PS2_TEST_GRID"); g && std::strlen(g) == 128)
            {
                for (int i = 0; i < 64; ++i) { const char b[3] = {g[2 * i], g[2 * i + 1], 0}; ram[0x1f2170 + i] = uint8_t(std::strtoul(b, nullptr, 16)); }
                RUNTIME_LOG("[Rumble dev grid] set from PS2_TEST_GRID");
            }
            else upgradeGrid(ram);
            resume.pc = ret;
        };
        s->calling = true;
        ctx->pc = ret;
        runtime->eeScheduler().bindMainContextForSyscall(*ctx, ram);
        runtime->eeScheduler().invokeCurrent(std::move(call));
    }

    void applyUpgrades(PS2Runtime &runtime)
    {
        const char *enabled = std::getenv("PS2_RUMBLE_DEV_UPGRADES");
        if ((!enabled || std::strcmp(enabled, "player-elite") != 0) && !std::getenv("PS2_TEST_GRID")) return;
        if (upgrades && upgrades->runtime == &runtime && runtime.lookupFunction(0x1877d0) == prepareGrid) return;
        if (!runtime.hasFunction(0x1877d0)) throw std::runtime_error("Rumble dev upgrades: grid function missing");
        upgrades = std::make_shared<UpgradeState>(UpgradeState{&runtime, runtime.lookupFunction(0x1877d0)});
        runtime.replaceFunction(0x1877d0, prepareGrid);
        RUNTIME_LOG("[Rumble dev upgrades] opt-in Elite player / Rookie opponents enabled");
    }
    std::shared_ptr<State> owner(PS2Runtime *runtime)
    {
        if (!active || active->runtime != runtime)
            throw std::runtime_error("Rumble dev AI: unexpected runtime owner");
        return active;
    }

    struct Work : std::enable_shared_from_this<Work>
    {
        std::shared_ptr<State> state;
        uint8_t *ram;
        uint32_t car, returnPc, ticks = 0;
        uint32_t oldHead = 0, oldNext = 0, oldScale = 0, entry = 0;
        uint8_t oldType = 0, oldDifficulty = 0;
        uint8_t oldStart[16]{}, oldDirection[16]{};
        uint32_t oldYaw = 0;
        bool overlay = false, initOverlay = false;
        explicit Work(std::shared_ptr<State> s, uint8_t *r, uint32_t c, uint32_t ret)
            : state(std::move(s)), ram(r), car(c), returnPc(ret)
        {
            if (state->work) throw std::runtime_error("Rumble dev AI: nested operation");
            state->work = this;
        }
        ~Work()
        {
            restore();
            state->initializingPlayer = state->initializingAi = state->originalInput = false;
            state->work = nullptr;
        }
        void restore() noexcept
        {
            if (!overlay) return;
            std::memcpy(ram + car + 0x158, &state->player, 4);
            std::memcpy(ram + kAiHead, &oldHead, 4);
            std::memcpy(ram + car + 0x15c, &oldNext, 4);
            std::memcpy(ram + kDifficultyScale, &oldScale, 4);
            ram[car + 0xc6] = oldType;
            ram[entry + 5] = oldDifficulty;
            if (initOverlay)
            {
                std::memcpy(ram + 0x1f27e0, oldStart, 16);
                std::memcpy(ram + car, oldDirection, 16);
                std::memcpy(ram + car + 0x11c, &oldYaw, 4);
            }
            overlay = initOverlay = false;
        }
        void swap(bool initializing)
        {
            checked(car, 0x160); checked(state->player, 0xe0);
            if (word(ram, car + 0x158) != state->player || ram[car + 0xc6] != 1)
                throw std::runtime_error("Rumble dev AI: player identity changed");
            const auto slot = ram[car + 0x137];
            if (slot >= 8) throw std::runtime_error("Rumble dev AI: invalid player slot");
            entry = 0x1f2170 + slot * 8;
            oldHead = word(ram, kAiHead); oldNext = word(ram, car + 0x15c);
            oldScale = word(ram, kDifficultyScale);
            oldType = ram[car + 0xc6]; oldDifficulty = ram[entry + 5];
            if (initializing)
            {
                std::memcpy(oldStart, ram + 0x1f27e0, 16);
                std::memcpy(oldDirection, ram + car, 16);
                oldYaw = word(ram, car + 0x11c);
            }
            overlay = true; initOverlay = initializing;
            ram[car + 0xc6] = 7;
            ram[entry + 5] = 2; // No Mercy, verified in retail1877D0.
            put(ram, kDifficultyScale, 0x3f333333); // Original No Mercy factor0.7.
            put(ram, car + 0x158, state->ai);
            if (initializing)
                std::memcpy(ram + 0x1f27e0, ram + car + 0x40, 16);
            else
            {
                put(ram, kAiHead, car);
                put(ram, car + 0x15c, 0); // MoveAll processes only this temporary member.
            }
        }
        void invoke(R5900Context &parent, uint32_t address,
                    std::initializer_list<uint32_t> arguments, unsigned next)
        {
            GuestInvocation call{};
            call.kind = GuestInvocationKind::HleCall;
            call.tag = kInput;
            call.context = parent; call.context.pc = address;
            unsigned reg = 4;
            for (auto argument : arguments) { SET_GPR_U32(&call.context, reg, argument); ++reg; }
            SET_GPR_U32(&call.context, 29, 0); SET_GPR_U32(&call.context, 31, 0);
            call.onComplete = [work = shared_from_this(), next](const R5900Context &, R5900Context &resume)
            { work->advance(next, resume); };
            state->runtime->eeScheduler().invokeCurrent(std::move(call));
        }
        // Auto steer mode: anything unexpected ends it for the run, the player's own input already went in.
        void giveUp(R5900Context &parent, const char *why)
        {
            restore(); state->initializingAi = false; rr_touch::aiSteerBroken = true; rr_touch::aiSteerLive = false;
            RUNTIME_LOG("[auto steer] the game's AI is off: " << why << std::endl);
            parent.pc = returnPc;
        }
        void advance(unsigned step, R5900Context &parent)
        {
            switch (step)
            {
            case 1: // The original player initializer owns the enlarged control allocation.
                state->initializingPlayer = false;
                if (!state->extendedAllocation && state->steerOnly) { state->car = 0; parent.pc = returnPc; return; }
                if (!state->extendedAllocation)
                    throw std::runtime_error("Rumble dev AI: player allocation interception was not observed");
                state->car = car; state->player = word(ram, car + 0x158);
                checked(state->player, 0xe0);
                state->ai = state->player + 0x40;
                state->ready = false; state->decisions = 0;
                std::memset(ram + state->ai, 0, 0xa0);
                parent.pc = returnPc;
                RUNTIME_LOG("[Rumble dev AI] player control allocation extended; autopilot pending");
                return;
            case 2:
                state->originalInput = false;
                swap(!state->ready);
                if (!state->ready)
                {
                    state->initializingAi = true;
                    state->reusedAiAllocation = false;
                    invoke(parent, 0x179e50, {car}, 3);
                    return;
                }
                advance(4, parent);
                return;
            case 3:
                state->initializingAi = false;
                if (state->steerOnly && (!state->reusedAiAllocation || word(ram, car + 0x158) != state->ai || ram[state->ai + 0x3e] != 2))
                    { giveUp(parent, "AI setup did not match"); return; }
                if (!state->reusedAiAllocation || word(ram, car + 0x158) != state->ai || ram[state->ai + 0x3e] != 2)
                    throw std::runtime_error("Rumble dev AI: original AI initialization did not match No Mercy");
                restore(); state->ready = true; swap(false);
                RUNTIME_LOG("[Rumble dev AI] original NPC logic active for player; difficulty=No Mercy");
                advance(4, parent);
                return;
            case 4: // Original NPC weapon choice, nearby-object search, goal selection, steering.
            {
                if (state->steerOnly) { advance(5, parent); return; } // the power-ups stay the player's
                const uint32_t weapons = (static_cast<int8_t>(ram[car + 0x134]) >= 0 ? 1u : 0u) |
                                         (static_cast<int8_t>(ram[car + 0x135]) >= 0 ? 2u : 0u);
                invoke(parent, 0x17f790, {car, ticks, weapons}, 5);
                return;
            }
            case 5: invoke(parent, 0x178140, {car, ticks}, 6); return;
            case 6: invoke(parent, 0x178c90, {car, ticks}, 7); return;
            case 7: invoke(parent, 0x1760b0, {ticks}, 8); return;
            case 8:
            {
                const uint32_t physics = word(ram, car + 0xec);
                checked(physics, 0xa20);
                float steering, amount, maximum;
                std::memcpy(&steering, ram + state->ai + 0x2c, 4);
                std::memcpy(&amount, ram + state->ai + 0x34, 4);
                std::memcpy(&maximum, ram + physics + 0x4c, 4);
                const uint8_t mode = ram[state->ai + 0x38];
                if (state->steerOnly)
                {
                    if (!std::isfinite(steering) || !std::isfinite(maximum) || maximum <= 0) { giveUp(parent, "bad steering"); return; }
                    steering = std::clamp(steering / maximum, -1.0f, 1.0f);
                    std::memcpy(ram + physics + 0x38, &steering, 4); // only the wheel: the gas and brake from the player's pad stay
                    rr_touch::aiSteer = steering; rr_touch::aiClock = word(ram, 0x1f22b8); rr_touch::aiSteerLive = true;
                    restore(); ++state->decisions;
                    if (state->decisions == 1) RUNTIME_LOG("[auto steer] the game's own AI steers" << std::endl);
                    parent.pc = returnPc;
                    return;
                }
                if (!std::isfinite(steering) || !std::isfinite(amount) || !std::isfinite(maximum) ||
                    maximum <= 0 || mode > 2)
                    throw std::runtime_error("Rumble dev AI: invalid original steering output");
                // Same AI-to-physics transfer as retail17AE50; retain normal physics.
                ram[physics + 0x34] = static_cast<uint8_t>(1 | (mode == 2 ? 2 : mode == 1 ? 4 : 8));
                std::memcpy(ram + physics + (mode == 0 ? 0x40 : 0x3c), &amount, 4);
                steering /= maximum;
                std::memcpy(ram + physics + 0x38, &steering, 4);
                rr_touch::aiSteer = steering; rr_touch::aiAmount = amount; rr_touch::aiMode = mode; rr_touch::aiClock = word(ram, 0x1f22b8);
                restore(); ++state->decisions;
                if (state->decisions == 1 || state->decisions % 600 == 0)
                    RUNTIME_LOG("[Rumble dev AI] decisions=" << state->decisions << " clock=" << word(ram, 0x1f22b8));
                parent.pc = returnPc;
                return;
            }
            default: throw std::runtime_error("Rumble dev AI: invalid continuation");
            }
        }
    };

    void initialize(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        auto s = owner(runtime);
        if (s->initializingPlayer || (s->steerOnly && s->work)) { s->init(ram, ctx, runtime); return; }
        auto work = std::make_shared<Work>(s, ram, getRegU32(ctx, 4), getRegU32(ctx, 31));
        s->initializingPlayer = true;
        s->extendedAllocation = false;
        const auto descriptor = getRegU32(ctx, 5);
        ctx->pc = work->returnPc;
        runtime->eeScheduler().bindMainContextForSyscall(*ctx, ram);
        work->invoke(*ctx, kInitPlayer, {work->car, descriptor}, 1);
    }
    void allocate(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        auto s = owner(runtime);
        const auto caller = getRegU32(ctx, 31);
        if (s->initializingPlayer && caller == 0x17a6dc && getRegU32(ctx, 4) == 0x40)
        {
            SET_GPR_U32(ctx, 4, 0xe0); // Freed with the original player control block.
            s->extendedAllocation = true;
        }
        if (s->initializingAi && caller == 0x179e88 && getRegU32(ctx, 4) == 0xa0)
        {
            s->reusedAiAllocation = true;
            SET_GPR_U32(ctx, 2, s->ai); ctx->pc = caller; return;
        }
        s->allocate(ram, ctx, runtime);
    }
    void basic(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        auto s = owner(runtime);
        if (s->initializingAi && getRegU32(ctx, 4) == s->car && getRegU32(ctx, 31) == 0x179e78)
        {
            ctx->pc = getRegU32(ctx, 31); return; // Player already owns initialized body/camera/laps.
        }
        s->basic(ram, ctx, runtime);
    }
    void input(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        auto s = owner(runtime);
        const auto car = getRegU32(ctx, 4);
        if (s->originalInput || car != s->car || ram[0x1f21e4] != 4 || word(ram, car + 0x10c))
        { s->input(ram, ctx, runtime); return; }
        const auto config = word(ram, 0x1f21c0);
        if (s->steerOnly && (!rr_touch::aiSteerWanted || rr_touch::aiSteerBroken || s->work || word(ram, 0x1f21d0) != 1 ||
                             word(ram, config + 0x28) || word(ram, config + 0x2c) || car + 0x160 > PS2_RAM_SIZE ||
                             word(ram, car + 0x158) != s->player || ram[car + 0xc6] != 1 || ram[car + 0x137] >= 8))
        { rr_touch::aiSteerLive = false; s->input(ram, ctx, runtime); return; }
        if (word(ram, 0x1f21d0) != 1 || word(ram, config + 0x28) || word(ram, config + 0x2c))
            throw std::runtime_error("Rumble dev AI currently requires one player in a normal race");
        auto work = std::make_shared<Work>(s, ram, car, getRegU32(ctx, 31));
        work->ticks = getRegU32(ctx, 6);
        s->originalInput = true;
        const auto controls = getRegU32(ctx, 5);
        ctx->pc = work->returnPc;
        runtime->eeScheduler().bindMainContextForSyscall(*ctx, ram);
        work->invoke(*ctx, kInput, {car, controls, work->ticks}, 2);
    }
    void apply(PS2Runtime &runtime)
    {
        applyUpgrades(runtime);
        applyPickupObserver(runtime);
        applyObjectTiming(runtime);
        applyBenchmarkSpot(runtime);
        applyDirectRace(runtime);
        applySkills(runtime);
        applyCheats(runtime); // after the skills test: it calls whatever 17F790 is by then
        applyTouch(runtime);
        // PS2_RUMBLE_DEV_AI=no-mercy: the whole car driven by the AI (testing). Otherwise the same hooks serve auto steer (only the
        // AI's steering, asked for by the touch layer); PS2_AUTO_STEER_AI=0 leaves them out.
        const char *enabled = std::getenv("PS2_RUMBLE_DEV_AI"), *steer = std::getenv("PS2_AUTO_STEER_AI");
        const bool full = enabled && std::strcmp(enabled, "no-mercy") == 0;
        if (!full && steer && *steer == '0') return;
        if (active && active->runtime == &runtime && runtime.lookupFunction(kInput) == input) return;
        for (auto at : {kInitPlayer, kInput, kBasic, kAllocate, 0x179e50u, 0x17f790u,
                        0x178140u, 0x178c90u, 0x1760b0u})
            if (!runtime.hasFunction(at)) { if (!full) return; throw std::runtime_error("Rumble dev AI: required guest function missing"); }
        if (active && active->work) { if (!full) return; throw std::runtime_error("Rumble dev AI: another operation is active"); }
        if (std::getenv("PS2_TEST_AISTEER")) rr_touch::aiSteerWanted = true; // PC test: auto steer on from the start
        auto s = std::make_shared<State>(); s->runtime = &runtime; s->steerOnly = !full;
        s->init = runtime.lookupFunction(kInitPlayer); s->input = runtime.lookupFunction(kInput);
        s->basic = runtime.lookupFunction(kBasic); s->allocate = runtime.lookupFunction(kAllocate);
        active = std::move(s);
        runtime.replaceFunction(kInitPlayer, initialize); runtime.replaceFunction(kInput, input);
        runtime.replaceFunction(kBasic, basic); runtime.replaceFunction(kAllocate, allocate);
        RUNTIME_LOG((full ? "[Rumble dev AI] opt-in No Mercy autopilot hooks installed" : "[auto steer] AI steering hooks installed") << std::endl);
    }
}
namespace ps2_game_overrides
{
    bool parseDevelopmentRaceSpot(std::string_view text, DevelopmentRaceSpot &spot)
    {
        if (text.size() > 1024) return false;
        std::istringstream input{std::string(text)};
        input.imbue(std::locale::classic());
        DevelopmentRaceSpot candidate{};
        if (!(input >> candidate.track) || candidate.track >= 15) return false;
        for (auto &v : candidate.matrix) if (!(input >> v) || !std::isfinite(v)) return false;
        input >> std::ws;
        if (!input.eof()) return false;
        const auto &m = candidate.matrix;
        if (m[3] || m[7] || m[11] || m[15] != 1) return false;
        for (unsigned a = 0; a < 3; ++a)
            for (unsigned b = a; b < 3; ++b)
            {
                float dot = 0;
                for (unsigned i = 0; i < 3; ++i) dot += m[a*4+i] * m[b*4+i];
                if (std::abs(dot - (a == b ? 1.f : 0.f)) > .02f) return false;
            }
        const float determinant = m[0]*(m[5]*m[10]-m[6]*m[9]) - m[1]*(m[4]*m[10]-m[6]*m[8]) + m[2]*(m[4]*m[9]-m[5]*m[8]);
        if (determinant < .98f) return false;
        for (unsigned i = 12; i < 15; ++i) if (std::abs(m[i]) > 100000) return false;
        spot = candidate; return true;
    }

    bool DevelopmentRaceSpotGate::update(uint32_t clock, bool eligible)
    {
        if (clock < previousClock) { observedStart = false; fired = false; }
        previousClock = clock;
        if (!eligible) return false;
        if (clock <= 3600) observedStart = true;
        if (!observedStart || fired || clock < 7200) return false;
        fired = true; return true;
    }

    uint32_t countDevelopmentPickupGroups(const uint8_t *records, uint32_t bytes)
    {
        if (bytes > 160 * 48 || bytes % 48 || (!records && bytes)) return UINT32_MAX;
        const auto word = [](const uint8_t *p) { uint32_t v; std::memcpy(&v, p, 4); return v; };
        const auto format = [](const uint8_t *p, uint8_t type) {
            return p[36] == 0 && p[37] == type && p[38] == 1;
        };
        uint32_t groups = 0;
        for (uint32_t i = 0; i + 3 * 48 <= bytes; i += 48)
        {
            const auto *a = records + i, *b = a + 48, *c = b + 48;
            if (std::memcmp(a, b, 16) || std::memcmp(a, c, 16) ||
                word(a + 16) || word(b + 16) || word(c + 16) ||
                word(a + 20) != 0x60ffa8a8 || word(b + 20) != 0x60ffa8a8 ||
                word(c + 20) != 0x80ffb8b8 || !format(a, 2) || !format(b, 2) || !format(c, 4)) continue;
            ++groups; i += 2 * 48;
        }
        return groups;
    }

    bool applyDevelopmentGlitchFrame(std::vector<uint8_t> &rgba, uint32_t width,
                                    uint32_t height, uint64_t tick, bool enabled)
    {
        if (!enabled || !width || !height || rgba.size() % 4u ||
            rgba.size() / 4u / width != height || rgba.size() / 4u % width) return false;
        // Deliberately imitate a scrambled palette/texture atlas in a host copy.
        // Stable blocks change slowly; no random state, game writes or asset edits.
        const uint32_t phase = static_cast<uint32_t>(tick / 120u);
        for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x)
            {
                auto *p = rgba.data() + (size_t(y) * width + x) * 4u;
                const uint8_t r = p[0], g = p[1], b = p[2];
                if (!(r | g | b)) continue;
                uint32_t tile = (x / 24u) * 0x45d9f3bu ^ (y / 16u) * 0x119de1f3u ^ phase;
                tile ^= tile >> 16u;
                if (tile % 29u == 0u)
                {
                    p[0] = static_cast<uint8_t>(r | 0xb0u);
                    p[1] = static_cast<uint8_t>(g | 0xb0u);
                    p[2] = static_cast<uint8_t>(b | 0xb0u);
                }
                else
                {
                    p[0] = static_cast<uint8_t>((g & 0xe0u) ^ ((tile & 3u) << 5u));
                    p[1] = static_cast<uint8_t>((b & 0xe0u) ^ (((tile >> 2u) & 3u) << 5u));
                    p[2] = static_cast<uint8_t>((r & 0xe0u) ^ (((tile >> 4u) & 3u) << 5u));
                }
                // Preserve source alpha and buffer dimensions exactly.
            }
        return true;
    }

    void registerRumbleDevOverride()
    {
        static std::once_flag once;
        std::call_once(once, [] {
            registerDescriptor({"Rumble Racing USA retail dev AI", "SLUS_201.74", 0x100008, 0x5720d8d8, apply});
        });
    }
}
