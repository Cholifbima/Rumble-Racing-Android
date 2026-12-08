// local: in-process sampling profiler for Android. PS2_PROF=DELAY,SECONDS,FILE
#if defined(__ANDROID__)
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <link.h>
#include <sys/syscall.h>
#include <thread>
#include <ucontext.h>
#include <unistd.h>
#include <vector>
extern "C" __attribute__((weak)) int __llvm_profile_write_file(void);
extern "C" __attribute__((weak)) void __llvm_profile_set_filename(const char *);
namespace android_profiler
{
struct Sample { uint64_t pc, lr; uint32_t tid, pad; };
static std::vector<Sample> samples;
static std::atomic<uint32_t> count{0};
static void Handler(int, siginfo_t *, void *uc)
{
    const uint32_t i = count.fetch_add(1, std::memory_order_relaxed);
    if (i >= samples.size()) return;
    const auto &m = static_cast<ucontext_t *>(uc)->uc_mcontext;
    timespec now; clock_gettime(CLOCK_MONOTONIC, &now); // pad = milliseconds, to find a single slow moment
    samples[i] = {m.pc, m.regs[30], uint32_t(syscall(SYS_gettid)), uint32_t(uint64_t(now.tv_sec) * 1000 + now.tv_nsec / 1000000)};
}
static int FindBase(dl_phdr_info *info, size_t, void *out)
{
    if (info->dlpi_name && std::strstr(info->dlpi_name, "libps2EntryRunner")) *static_cast<uint64_t *>(out) = info->dlpi_addr;
    return 0;
}
static void Run(int delay, int seconds, std::string file)
{
    std::this_thread::sleep_for(std::chrono::seconds(delay));
    samples.resize(200000);
    struct sigaction sa{}; sa.sa_sigaction = Handler; sa.sa_flags = SA_SIGINFO | SA_RESTART; sigaction(SIGPROF, &sa, nullptr);
    std::vector<timer_t> timers;
    if (DIR *d = opendir("/proc/self/task"))
    {
        while (auto *e = readdir(d))
        {
            const int tid = std::atoi(e->d_name);
            if (tid <= 0 || tid == int(syscall(SYS_gettid))) continue;
            sigevent ev{}; ev.sigev_notify = SIGEV_THREAD_ID; ev.sigev_signo = SIGPROF;
            ev.sigev_notify_thread_id = tid;
            timer_t t; const clockid_t clock = clockid_t((~uint32_t(tid) << 3) | 6);
            if (timer_create(clock, &ev, &t)) continue;
            itimerspec s{}; s.it_interval.tv_nsec = s.it_value.tv_nsec = 1500000;
            timer_settime(t, 0, &s, nullptr); timers.push_back(t);
        }
        closedir(d);
    }
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    for (auto t : timers) timer_delete(t);
    uint64_t base = 0; dl_iterate_phdr(FindBase, &base);
    if (FILE *f = std::fopen(file.c_str(), "wb"))
    {
        std::fwrite(&base, 8, 1, f);
        std::fwrite(samples.data(), sizeof(Sample), std::min<size_t>(count, samples.size()), f);
        std::fclose(f);
    }
}
void Start()
{
    // PS2_PGO=SECONDS,FILE: in a -fprofile-generate build, write the counters then.
    if (const char *g = std::getenv("PS2_PGO"); g && __llvm_profile_write_file)
    {
        int after = 0; static char target[300];
        if (std::sscanf(g, "%d,%299s", &after, target) == 2)
            std::thread([after] {
                std::this_thread::sleep_for(std::chrono::seconds(after));
                __llvm_profile_set_filename(target); __llvm_profile_write_file();
            }).detach();
    }
    const char *p = std::getenv("PS2_PROF");
    int delay = 0, seconds = 0; char file[300];
    if (p && std::sscanf(p, "%d,%d,%299s", &delay, &seconds, file) == 3) std::thread(Run, delay, seconds, std::string(file)).detach();
}
}
#endif
// local: the EE scheduler switches guest threads with C++ exceptions, and each
// unwound frame walks every loaded library (hundreds on Android). Nearly all
// frames are ours, so offer our own library first.
#if defined(__ANDROID__)
#include <dlfcn.h>
extern "C" __attribute__((visibility("hidden"))) int dl_iterate_phdr(int (*callback)(dl_phdr_info *, size_t, void *), void *data)
{
    using Real = int (*)(int (*)(dl_phdr_info *, size_t, void *), void *);
    static const Real real = reinterpret_cast<Real>(dlsym(RTLD_NEXT, "dl_iterate_phdr"));
    static const dl_phdr_info own = [] {
        dl_phdr_info found{};
        real([](dl_phdr_info *info, size_t, void *out) {
            if (!info->dlpi_name || !std::strstr(info->dlpi_name, "libps2EntryRunner")) return 0;
            std::memcpy(out, info, sizeof(*info)); return 1;
        }, &found);
        return found;
    }();
    if (own.dlpi_phdr)
    {
        dl_phdr_info copy = own;
        if (const int result = callback(&copy, sizeof(copy), data)) return result;
    }
    return real(callback, data);
}
#endif
