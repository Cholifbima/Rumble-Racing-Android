#include "runtime/graphics_thread.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <map>
#ifdef _MSC_VER
#include <intrin.h>
extern "C" __declspec(dllimport) void *__stdcall GetModuleHandleA(const char *);
#endif
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <memory>
#include <mutex>
#include <thread>
#if defined(_M_X64) || defined(__x86_64__)
#include <xmmintrin.h>
#define RR_HOST_FP 1
namespace { unsigned hostFp() { return _mm_getcsr() & ~0x3Fu; } void setHostFp(unsigned v) { _mm_setcsr(v); } }
#elif defined(__aarch64__)
#define RR_HOST_FP 1
namespace { unsigned hostFp() { uint64_t v; __asm__("mrs %0, fpcr" : "=r"(v)); return unsigned(v); }
void setHostFp(unsigned v) { uint64_t w = v; __asm__("msr fpcr, %0" : : "r"(w)); } }
#endif

namespace graphics_thread
{
namespace
{
    thread_local int t_worker = 0; // 0 none, 1 VU, 2 GS
    thread_local uint32_t t_fbrst = 0;

    class Worker
    {
    public:
        explicit Worker(int id) : m_id(id) {}
        void push(Job job)
        {
            unsigned fp = 0;
#ifdef RR_HOST_FP
            fp = hostFp();
#endif
            std::unique_lock lock(m_mutex);
            rethrow();
            if (!m_thread.joinable() && !m_stopping) m_thread = std::thread([this] { run(); });
            m_jobs.push_back({std::move(job), fp});
            const bool wake = m_sleeping;
            lock.unlock();
            if (wake) m_wake.notify_one();
        }
        void wait()
        {
            std::unique_lock lock(m_mutex);
            m_idle.wait(lock, [&] { return m_error || (m_jobs.empty() && !m_busy); });
            rethrow();
        }
        void stop()
        {
            { std::lock_guard lock(m_mutex); m_stopping = true; m_wake.notify_all(); }
            if (m_thread.joinable()) m_thread.join();
        }
        ~Worker() { stop(); }
    private:
        struct Entry { Job job; unsigned fp; };
        void rethrow() { if (m_error) std::rethrow_exception(m_error); }
        void run()
        {
            t_worker = m_id;
            std::unique_lock lock(m_mutex);
            while (true)
            {
                m_sleeping = true;
                m_wake.wait(lock, [&] { return m_stopping || !m_jobs.empty(); });
                m_sleeping = false;
                if (m_jobs.empty()) return;
                Entry entry = std::move(m_jobs.front());
                m_jobs.pop_front();
                m_busy = true;
                lock.unlock();
#ifdef RR_HOST_FP
                setHostFp(entry.fp);
#endif
                std::exception_ptr error;
                try { entry.job(); } catch (...) { error = std::current_exception(); }
                entry.job = nullptr;
                lock.lock();
                m_busy = false;
                if (error) { m_error = error; m_jobs.clear(); m_idle.notify_all(); return; }
                if (m_jobs.empty()) m_idle.notify_all();
            }
        }
        const int m_id;
        std::mutex m_mutex;
        std::condition_variable m_wake, m_idle;
        std::deque<Entry> m_jobs;
        bool m_busy = false, m_stopping = false, m_sleeping = false;
        std::exception_ptr m_error;
        std::thread m_thread;
    };

    Worker g_gs(2), g_vu(1); // VU is destroyed first; it feeds GS.
    std::function<uint32_t()> g_fbrst;
    std::function<void(const uint8_t *, uint32_t)> g_consumer;
    std::atomic<bool> g_pending{false};
    thread_local std::vector<uint8_t> t_gifBatch;

    std::mutex g_frameMutex;
    std::condition_variable g_frameDone;
    int g_frames = 0;

    std::mutex g_poolMutex;
    std::vector<std::vector<uint8_t>> g_pool;

    void flushGif()
    {
        if (t_gifBatch.empty()) return;
        auto batch = std::make_shared<std::vector<uint8_t>>(std::move(t_gifBatch));
        t_gifBatch = {};
        if (!acquireBuffer(t_gifBatch)) t_gifBatch.reserve(96 * 1024);
        t_gifBatch.clear();
        g_gs.push([batch] {
            for (size_t at = 0; at + 16 <= batch->size();)
            {
                uint32_t size;
                std::memcpy(&size, batch->data() + at, sizeof(size));
                g_consumer(batch->data() + at + 16, size);
                at += 16 + ((size_t(size) + 15) & ~size_t(15));
            }
            releaseBuffer(std::move(*batch));
        });
    }
}

bool enabled()
{
    static const bool value = [] { const char *v = std::getenv("PS2_GRAPHICS_THREADS"); return v && *v == '1'; }();
    return value;
}
bool onWorker() { return t_worker != 0; }

void queue(Job job)
{
    const uint32_t fbrst = g_fbrst ? g_fbrst() : 0u;
    g_pending.store(true, std::memory_order_relaxed);
    g_vu.push([job = std::move(job), fbrst] { t_fbrst = fbrst; job(); flushGif(); });
}

void sync()
{
    if (t_worker != 0 || !g_pending.load(std::memory_order_relaxed)) return;
    static const bool traced = std::getenv("PS2_SYNC_TRACE") != nullptr;
    const auto begin = std::chrono::steady_clock::now();
    g_vu.wait();
    g_gs.wait();
#ifdef _MSC_VER
    if (traced)
    {
        static std::map<void *, std::pair<uint64_t, double>> sites;
        static uint64_t n = 0;
        auto &site = sites[_ReturnAddress()];
        ++site.first;
        site.second += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
        if (++n % 500 == 0)
        {
            for (auto &[address, row] : sites)
                std::fprintf(stderr, "[sync] %llx count %llu ms %.1f%c", (unsigned long long)((char *)address - (char *)GetModuleHandleA(nullptr)), (unsigned long long)row.first, row.second, 10);
            std::fprintf(stderr, "[sync] --%c", 10);
            sites.clear();
        }
    }
#endif
    g_pending.store(false, std::memory_order_relaxed);
}

void stop()
{
    { std::lock_guard lock(g_frameMutex); g_frames = 0; g_frameDone.notify_all(); }
    g_vu.stop();
    g_gs.stop();
}

bool forwardGif(const uint8_t *data, uint32_t size)
{
    if (t_worker != 1) return false;
    // local: append without zero-filling first.
    uint8_t head[16]{};
    std::memcpy(head, &size, sizeof(size));
    t_gifBatch.insert(t_gifBatch.end(), head, head + 16);
    t_gifBatch.insert(t_gifBatch.end(), data, data + size);
    if (size & 15) t_gifBatch.resize((t_gifBatch.size() + 15) & ~size_t(15));
    if (t_gifBatch.size() >= 64 * 1024) flushGif();
    return true;
}

bool forwardGs(Job job)
{
    if (t_worker != 1) return false;
    flushGif();
    g_gs.push(std::move(job));
    return true;
}

void orderedGs(Job job)
{
    if (!enabled() || t_worker != 0) { job(); return; }
    queue([job = std::move(job)] { forwardGs(job); });
}

void beginFrame()
{
    std::unique_lock lock(g_frameMutex);
    while (g_frames > 1)
        if (g_frameDone.wait_for(lock, std::chrono::milliseconds(250)) == std::cv_status::timeout)
        {
            // Surface a worker exception instead of waiting forever.
            lock.unlock(); sync(); lock.lock();
            g_frames = 0;
        }
    ++g_frames;
}
void endFrame()
{
    std::lock_guard lock(g_frameMutex);
    if (g_frames > 0) --g_frames;
    g_frameDone.notify_all();
}

void setFbrstCapture(std::function<uint32_t()> capture) { g_fbrst = std::move(capture); }
uint32_t jobFbrst() { return t_fbrst; }
void setGifConsumer(std::function<void(const uint8_t *, uint32_t)> consumer) { g_consumer = std::move(consumer); }

void releaseBuffer(std::vector<uint8_t> &&bytes)
{
    if (bytes.capacity() == 0 || bytes.capacity() > 2u * 1024u * 1024u) return;
    std::lock_guard lock(g_poolMutex);
    if (g_pool.size() < 24) g_pool.push_back(std::move(bytes));
}
bool acquireBuffer(std::vector<uint8_t> &bytes)
{
    std::lock_guard lock(g_poolMutex);
    if (g_pool.empty()) return false;
    bytes = std::move(g_pool.back());
    g_pool.pop_back();
    return true;
}
}

#include <string>
#include <chrono>
#include <algorithm>
#include "android_profiler.inl"
#include "rr_pack.inl"
