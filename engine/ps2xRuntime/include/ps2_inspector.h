#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <deque>
#include <mutex>
#include <string>

class PS2Runtime;
struct R5900Context;

// Opt-in, read-only snapshots. The EE executor captures guest-owned data at a
// dispatcher boundary; the render thread handles file I/O. No debugger commands.
class PS2Inspector
{
public:
    PS2Inspector();
    bool enabled() const { return !m_path.empty(); }
    bool captureRequested() const { return m_requested.load(std::memory_order_relaxed); }
    void capture(PS2Runtime &runtime, const R5900Context &context);
    void poll(bool stopped = false);

private:
    std::filesystem::path m_path;
    std::atomic<bool> m_requested{true};
    std::mutex m_mutex;
    std::string m_snapshot;
    std::string m_error;
    uint64_t m_sequence = 0; // EE executor only
    std::deque<std::string> m_cpuHistory; // Last 60 samples, kept in the same file.
    std::chrono::steady_clock::time_point m_nextPoll{};
};
