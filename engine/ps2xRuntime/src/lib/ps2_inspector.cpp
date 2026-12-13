#include "ps2_inspector.h"
#include "ps2_runtime.h"
#include "runtime/ee_scheduler.h"
#include "Kernel/Syscalls/Helpers/State.h"
#include "Kernel/Stubs/CD.h"
#include "Kernel/Stubs/MemoryCard.h"
#include "Kernel/Stubs/Pad.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <system_error>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace
{
    using Fields = std::vector<std::pair<std::string, std::string>>;

    std::string quote(const std::string &text)
    {
        std::ostringstream out;
        out << '"';
        for (unsigned char c : text)
        {
            if (c == '"' || c == '\\') out << '\\' << c;
            else if (c < 0x20) out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << unsigned(c);
            else out << c;
        }
        out << '"';
        return out.str();
    }

    std::string object(const Fields &fields)
    {
        std::string out = "{";
        for (const auto &[key, value] : fields)
        {
            if (out.size() > 1) out += ',';
            out += quote(key) + ':' + value;
        }
        return out + '}';
    }

    template<class Range, class Fn> std::string array(const Range &values, Fn fn)
    {
        std::string out = "[";
        for (const auto &value : values)
        {
            if (out.size() > 1) out += ',';
            out += fn(value);
        }
        return out + ']';
    }
    template<class T> std::string number(T value) { return std::to_string(value); }
    std::string boolean(bool value) { return value ? "true" : "false"; }
    std::string hex(uint64_t value, int digits = 8)
    {
        std::ostringstream out;
        out << "0x" << std::hex << std::setfill('0') << std::setw(digits) << value;
        return quote(out.str());
    }
    std::string pathString(const std::filesystem::path &path)
    {
        const auto utf8 = path.u8string();
        return quote(std::string(utf8.begin(), utf8.end()));
    }
    int64_t nowMs()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    }
    const char *statusName(EeThreadStatus value)
    {
        switch (value) {
        case EeThreadStatus::Running: return "running";
        case EeThreadStatus::Ready: return "ready";
        case EeThreadStatus::Waiting: return "waiting";
        case EeThreadStatus::WaitingSuspended: return "waiting_suspended";
        case EeThreadStatus::Suspended: return "suspended";
        default: return "dormant";
        }
    }
    const char *waitName(EeWaitReason value)
    {
        switch (value) {
        case EeWaitReason::Sleep: return "sleep";
        case EeWaitReason::Semaphore: return "semaphore";
        case EeWaitReason::EventFlag: return "event_flag";
        case EeWaitReason::VSync: return "vsync";
        case EeWaitReason::External: return "external";
        case EeWaitReason::Mpeg: return "mpeg";
        default: return "none";
        }
    }

    std::string memoryWatches(PS2Runtime &runtime)
    {
        // Optional physical EE RAM watches: name=0xaddress:length, or
        // name=*0xpointerAddress:length. No MMIO, writes, or unbounded dumps.
        const char *setting = std::getenv("PS2_INSPECTOR_WATCHES");
        if (!setting || !*setting) return "[]";
        std::istringstream specs(std::string(setting).substr(0, 4096));
        std::vector<std::string> rows;
        std::string spec;
        const uint8_t *ram = runtime.memory().getRDRAM();
        const auto readWord = [ram](uint32_t address) {
            return uint32_t(ram[address]) | (uint32_t(ram[address + 1]) << 8) |
                   (uint32_t(ram[address + 2]) << 16) | (uint32_t(ram[address + 3]) << 24);
        };
        while (rows.size() < 16 && std::getline(specs, spec, ';'))
        {
            try
            {
                const auto equals = spec.find('=');
                const auto colon = spec.find(':', equals == std::string::npos ? 0 : equals);
                if (equals == std::string::npos || equals == 0 || equals > 48 || colon == std::string::npos)
                    throw std::runtime_error("expected name=address:length");
                std::string addressText = spec.substr(equals + 1, colon - equals - 1);
                const bool indirect = !addressText.empty() && addressText[0] == '*';
                if (indirect) addressText.erase(0, 1);
                size_t used = 0;
                uint64_t address = std::stoull(addressText, &used, 0);
                if (used != addressText.size()) throw std::runtime_error("invalid address");
                const auto lengthText = spec.substr(colon + 1);
                const uint64_t length = std::stoull(lengthText, &used, 0);
                if (used != lengthText.size() || length == 0 || length > 256 || !ram)
                    throw std::runtime_error("length must be 1..256 and RAM must be initialized");
                if (indirect)
                {
                    if (address > PS2_RAM_SIZE - 4) throw std::runtime_error("pointer outside EE RAM");
                    address = readWord(static_cast<uint32_t>(address));
                    if (address == 0) throw std::runtime_error("null pointer");
                }
                if (address > PS2_RAM_SIZE - length) throw std::runtime_error("range outside EE RAM");
                std::ostringstream bytes;
                std::string ascii;
                for (uint64_t i = 0; i < length; ++i)
                {
                    const uint8_t value = ram[address + i];
                    bytes << std::hex << std::setfill('0') << std::setw(2) << unsigned(value);
                    ascii += value >= 32 && value < 127 ? char(value) : '.';
                }
                rows.push_back(object({{"name", quote(spec.substr(0, equals))}, {"address", hex(address)},
                    {"length", number(length)}, {"bytes", quote(bytes.str())}, {"ascii", quote(ascii)}}));
            }
            catch (const std::exception &e)
            {
                rows.push_back(object({{"spec", quote(spec)}, {"error", quote(e.what())}}));
            }
        }
        return array(rows, [](const auto &row) { return row; });
    }

    std::string collect(PS2Runtime &runtime, const R5900Context &ctx, uint64_t sequence, const std::string &cpuHistory)
    {
        const auto captured = nowMs();
        // Called by the EE executor, outside HLE calls and their state locks.
        const auto kernel = runtime.eeScheduler().snapshot();
        const auto iop = runtime.iopDebugSnapshot();
        const auto cd = ps2_stubs::getCdDebugSnapshot();
        const auto mc = ps2_stubs::getMemoryCardDebugSnapshot();
        const auto pad = ps2_stubs::getPadDebugSnapshot();
        const auto gs = runtime.gs().getDebugSnapshot();
        const auto logs = ps2_log::snapshot_runtime_log_entries();
        std::vector<SifModuleRecord> modules;
        {
            std::lock_guard lock(g_sif_module_mutex);
            for (const auto &[id, row] : g_sif_modules_by_id) modules.push_back(row);
        }
        std::sort(modules.begin(), modules.end(), [](const auto &a, const auto &b) { return a.id < b.id; });
        std::vector<SifRpcDebugEvent> rpc;
        bool rpcInitialized;
        size_t clients, servers;
        {
            std::lock_guard lock(g_rpc_mutex);
            rpcInitialized = g_rpc_initialized;
            clients = g_rpc_clients.size();
            servers = g_rpc_servers.size();
            for (const auto &event : g_sif_rpc_debug_history) if (event.seq) rpc.push_back(event);
        }
        std::sort(rpc.begin(), rpc.end(), [](const auto &a, const auto &b) { return a.seq < b.seq; });
        std::array<std::array<uint32_t, 4>, 32> registers{};
        for (size_t i = 0; i < registers.size(); ++i) std::memcpy(registers[i].data(), &ctx.r[i], 16);
        const auto reg = [&](size_t i) { return hex(registers[i][0]); };
        return object({
            {"sequence", number(sequence)}, {"captured_unix_ms", number(captured)},
            {"cpu_history", cpuHistory}, {"cpu_history_capacity", "60"},
            {"consistency", quote("EE dispatcher boundary; host subsystems sampled separately; optional bounded RAM watches")},
            {"memory_watches", memoryWatches(runtime)},
            {"cpu", object({{"pc", hex(ctx.pc)}, {"ra", reg(31)}, {"sp", reg(29)}, {"gp", reg(28)},
                {"cop0_count", hex(ctx.cop0_count)},
                {"hi", hex(ctx.hi, 16)}, {"lo", hex(ctx.lo, 16)}, {"hi1", hex(ctx.hi1, 16)}, {"lo1", hex(ctx.lo1, 16)},
                {"gpr_words_low_to_high", array(registers, [](const auto &words) {
                    return array(words, [](auto word) { return hex(word); }); })}})},
            {"kernel", object({{"sequence", number(kernel.sequence)}, {"running_thread", number(kernel.runningThreadId)},
                {"ee_cycle", number(kernel.eeCycle)}, {"next_event_cycle", number(kernel.nextEventCycle)},
                {"threads", array(kernel.threads, [](const auto &t) { return object({
                    {"id", number(t.id)}, {"pc", hex(t.pc)}, {"entry", hex(t.entry)},
                    {"stack", hex(t.stack)}, {"stack_size", number(t.stackSize)},
                    {"priority", number(t.currentPriority)}, {"status", quote(statusName(t.status))},
                    {"wait_reason", quote(waitName(t.waitReason))}, {"wait_id", number(t.waitId)}}); })},
                {"semaphores", array(kernel.semaphores, [](const auto &s) { return object({
                    {"id", number(s.id)}, {"count", number(s.count)}, {"max_count", number(s.maxCount)}, {"waiters", number(s.waiters)}}); })},
                {"event_flags", array(kernel.eventFlags, [](const auto &e) { return object({
                    {"id", number(e.id)}, {"bits", hex(e.bits)}, {"waiters", number(e.waiters)}}); })}})},
            {"iop", object({{"profile", quote(iop.activeProfile)}, {"provider", quote(iop.activeProvider)},
                {"diagnostics", array(iop.diagnostics, [](const auto &s) { return quote(s); })},
                {"services", array(iop.services, [](const auto &s) { return object({
                    {"name", quote(s.name)}, {"profile_specific", boolean(s.profileSpecific)},
                    {"sids", array(s.sids, [](auto sid) { return hex(sid); })},
                    {"metrics", array(s.metrics, [](const auto &m) { return object({
                        {"name", quote(m.name)}, {"value", number(m.value)}, {"hexadecimal", boolean(m.hexadecimal)}}); })}}); })},
                {"modules", array(modules, [](const auto &m) { return object({
                    {"id", number(m.id)}, {"path", quote(m.path)}, {"loaded", boolean(m.loaded)}, {"ref_count", number(m.refCount)}}); })}})},
            {"rpc", object({{"initialized", boolean(rpcInitialized)}, {"clients", number(clients)}, {"servers", number(servers)},
                {"history_capacity", number(kSifRpcDebugHistoryCount)},
                {"history", array(rpc, [](const auto &e) { return object({
                    {"sequence", number(e.seq)}, {"operation", quote(e.op ? e.op : "")},
                    {"pc", hex(e.pc)}, {"ra", hex(e.ra)}, {"thread", number(e.threadId)},
                    {"sid", hex(e.sid)}, {"rpc_number", number(e.rpcNum)}, {"result", number(e.result)},
                    {"client", hex(e.clientPtr)}, {"server", hex(e.serverPtr)},
                    {"send_buffer", hex(e.sendBuf)}, {"send_size", number(e.sendSize)},
                    {"receive_buffer", hex(e.recvBuf)}, {"receive_size", number(e.recvSize)},
                    {"flags", hex(e.flags)}, {"mode", hex(e.mode)}, {"callback", hex(e.endFunc)}}); })}})},
            {"disc", object({{"root", pathString(cd.cdRoot)}, {"image", pathString(cd.cdImage)},
                {"initialized", boolean(cd.initialized)}, {"last_error", number(cd.lastError)},
                {"streaming_lbn", number(cd.streamingLbn)}, {"streaming_end_lbn", number(cd.streamingEndLbn)},
                {"files", array(cd.files, [](const auto &f) { return object({
                    {"key", quote(f.key)}, {"host_path", pathString(f.hostPath)}, {"size", number(f.sizeBytes)},
                    {"lbn", number(f.baseLbn)}, {"sectors", number(f.sectors)}}); })}})},
            {"audio", object({{"stereo_frames_submitted", number(runtime.audioBackend().stereoFramesSubmitted())},
                {"stereo_blocks_queued", number(runtime.audioBackend().stereoBlocksQueued())}})},
            {"memory_cards", object({{"last_command", number(mc.lastCmd)}, {"last_result", number(mc.lastResult)},
                {"ports", array(mc.ports, [](const auto &p) { return object({
                    {"port", number(p.port)}, {"root", pathString(p.rootPath)}, {"formatted", boolean(p.formatted)}}); })},
                {"open_files", array(mc.openFiles, [](const auto &f) { return object({
                    {"fd", number(f.fd)}, {"port", number(f.port)}, {"path", pathString(f.hostPath)}}); })}})},
            {"pad", object({{"override_enabled", boolean(pad.overrideEnabled)},
                {"ports", array(pad.ports, [](const auto &slots) { return array(slots, [](const auto &p) { return object({
                    {"open", boolean(p.open)}, {"analog", boolean(p.analogMode)}, {"read_count", number(p.readCount)},
                    {"last_read_ok", boolean(p.lastReadOk)}, {"buttons", hex(p.lastButtons)},
                    {"lx", number(p.lx)}, {"ly", number(p.ly)}, {"rx", number(p.rx)}, {"ry", number(p.ry)}}); }); })}})},
            {"graphics", object({{"presentation_width", number(gs.hostPresentationWidth)},
                {"presentation_height", number(gs.hostPresentationHeight)}, {"has_frame", boolean(gs.hasHostPresentationFrame)},
                {"transfer_pixels", number(gs.transferTotalPixels)}, {"copied_pixels", number(gs.transferCopiedPixels)},
                {"submitted_primitives_by_type", array(gs.submissions.primitives, [](auto n) { return number(n); })},
                {"submitted_textured_triangles", number(gs.submissions.texturedTriangles)},
                {"backend", object({{"name", quote(gs.backend.name)}, {"gpu_draws", number(gs.backend.gpuDraws)},
                    {"cpu_draws", number(gs.backend.cpuDraws)}, {"rounding_fallbacks", number(gs.backend.roundingFallbacks)},
                    {"uploads", number(gs.backend.uploads)}, {"readbacks", number(gs.backend.readbacks)},
                    {"queue_peak", number(gs.backend.queuePeak)}})},
                {"last_triangle_bounds", array(gs.submissions.lastTriangleBounds, [](auto n) { return number(n); })},
                {"last_triangle_depth", array(gs.submissions.lastTriangleDepth, [](auto n) { return number(n); })},
                {"last_triangle_fbp", number(gs.submissions.lastTriangleFbp)},
                {"last_triangle_scissor", object({{"x0", number(gs.submissions.lastTriangleScissor.x0)},
                    {"x1", number(gs.submissions.lastTriangleScissor.x1)}, {"y0", number(gs.submissions.lastTriangleScissor.y0)},
                    {"y1", number(gs.submissions.lastTriangleScissor.y1)}})},
                {"pending_readback_bytes", number(gs.localToHostPendingBytes)}})},
            {"dma_io", object({{"dma_starts", number(runtime.memory().dmaStartCount())},
                {"gif_copies", number(runtime.memory().gifCopyCount())}, {"gs_writes", number(runtime.memory().gsWriteCount())},
                {"vif_writes", number(runtime.memory().vifWriteCount())}})},
            {"logs", object({{"paused", boolean(ps2_log::is_runtime_log_paused())},
                {"capacity", number(ps2_log::kMaxRuntimeLogEntries)},
                {"entries", array(logs, [](const auto &e) { return object({{"sequence", number(e.seq)}, {"text", quote(e.text)}}); })}})}
        });
    }

    void replaceFile(const std::filesystem::path &path, const std::string &text)
    {
        auto temp = path;
        temp += ".tmp";
        try
        {
            std::ofstream out;
            out.exceptions(std::ios::failbit | std::ios::badbit);
            out.open(temp, std::ios::binary | std::ios::trunc);
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
            out.close();
#if defined(_WIN32)
            if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
                throw std::system_error(GetLastError(), std::system_category(), "Inspector file replacement");
#else
            std::filesystem::rename(temp, path);
#endif
        }
        catch (...)
        {
            std::error_code ignored;
            std::filesystem::remove(temp, ignored);
            throw;
        }
    }
}

// Render-thread companions: one latest image and one bounded history sheet.
void ps2WriteInspectorFramePng(const void *data, size_t size, bool history)
{
#if defined(_WIN32)
    const auto setting = _wgetenv(L"PS2_INSPECTOR_FILE");
#else
    const auto setting = std::getenv("PS2_INSPECTOR_FILE");
#endif
    if (!setting || !*setting) return;
    auto path = std::filesystem::path(setting);
    path.replace_extension(history ? ".frames.png" : ".png");
    replaceFile(path, std::string(static_cast<const char *>(data), size));
}

PS2Inspector::PS2Inspector()
{
#if defined(_WIN32)
    const auto setting = _wgetenv(L"PS2_INSPECTOR_FILE");
#else
    const auto setting = std::getenv("PS2_INSPECTOR_FILE");
#endif
    if (setting && *setting) m_path = setting;
}

void PS2Inspector::capture(PS2Runtime &runtime, const R5900Context &context)
{
    if (!m_requested.exchange(false, std::memory_order_relaxed)) return;
    try
    {
        ++m_sequence;
        uint32_t ra;
        std::memcpy(&ra, &context.r[31], sizeof(ra));
        m_cpuHistory.push_back(object({{"sequence", number(m_sequence)}, {"captured_unix_ms", number(nowMs())},
            {"pc", hex(context.pc)}, {"ra", hex(ra)}}));
        while (m_cpuHistory.size() > 60) m_cpuHistory.pop_front();
        auto text = collect(runtime, context, m_sequence, array(m_cpuHistory, [](const auto &s) { return s; }));
        std::lock_guard lock(m_mutex);
        m_snapshot = std::move(text);
    }
    catch (const std::exception &e)
    {
        // A failed capture must not be mistaken for a fresh snapshot.
        std::lock_guard lock(m_mutex);
        m_snapshot = object({{"sequence", number(m_sequence)}, {"captured_unix_ms", number(nowMs())}, {"error", quote(e.what())}});
    }
}

void PS2Inspector::poll(bool stopped)
{
    if (!enabled()) return;
    const auto now = std::chrono::steady_clock::now();
    if (!stopped && now < m_nextPoll) return;
    m_nextPoll = now + std::chrono::seconds(1);
    std::string snapshot;
    {
        std::lock_guard lock(m_mutex);
        snapshot = m_snapshot;
    }
    m_requested.store(true, std::memory_order_relaxed);
    if (snapshot.empty()) snapshot = "null";
    try
    {
#if defined(_WIN32)
        const auto pid = GetCurrentProcessId();
#else
        const auto pid = getpid();
#endif
        replaceFile(m_path, object({{"schema_version", "1"}, {"process_id", number(pid)},
            {"written_unix_ms", number(nowMs())}, {"runtime_state", quote(stopped ? "stopped" : "running")}, {"snapshot", snapshot}}));
        m_error.clear();
    }
    catch (const std::exception &e)
    {
        if (m_error != e.what()) RUNTIME_ERROR("[inspector] " << e.what() << std::endl);
        m_error = e.what();
    }
}

#include "rumble_watch.inl"
