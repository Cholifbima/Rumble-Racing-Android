// A test (PC): who writes a word of the guest's RAM. PS2_TEST_WATCH=address[,address...] in hex; the thread that arms it is watched by
// the processor's debug registers, and every write is told with the host functions it came from (names: the link map).
#if defined(_WIN32)
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
static uint8_t *g_watched[4]{}; static uint32_t g_at[4]{};
static LONG CALLBACK onWatch(EXCEPTION_POINTERS *e)
{
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !(e->ContextRecord->Dr6 & 15)) return EXCEPTION_CONTINUE_SEARCH;
    const auto base = reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr)); static int told = 0;
    for (int i = 0; i < 4; ++i)
        if ((e->ContextRecord->Dr6 >> i & 1) && g_watched[i] && told++ < 400)
        {
            uint32_t v[2]; std::memcpy(v, g_watched[i], 8);
            void *f[24]; const USHORT n = RtlCaptureStackBackTrace(0, 24, f, nullptr);
            char line[700]; int at = std::snprintf(line, sizeof line, "[watch!] %x now %08x %08x by %llx <", g_at[i], v[0], v[1], static_cast<unsigned long long>(e->ContextRecord->Rip - base));
            for (USHORT k = 2; k < n && at < 600; ++k) at += std::snprintf(line + at, sizeof line - at, " %llx", static_cast<unsigned long long>(reinterpret_cast<uint64_t>(f[k]) - base));
            std::fprintf(stderr, "%s\n", line);
        }
    e->ContextRecord->Dr6 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}
void rumbleWatch(uint8_t *ram, uint32_t at)
{
    static void *handler = AddVectoredExceptionHandler(1, onWatch); (void)handler;
    int slot = 0; for (; slot < 4 && g_at[slot] && g_at[slot] != at; ++slot) {}
    if (slot == 4) return;
    g_at[slot] = at; g_watched[slot] = ram + at;
    CONTEXT c{}; c.ContextFlags = CONTEXT_DEBUG_REGISTERS; GetThreadContext(GetCurrentThread(), &c);
    (&c.Dr0)[slot] = reinterpret_cast<DWORD64>(ram + at);
    c.Dr7 = (c.Dr7 & ~(0xFull << (16 + slot * 4))) | 1ull << (slot * 2) | (0x9ull << (16 + slot * 4)); // writes, 8 bytes
    const BOOL ok = SetThreadContext(GetCurrentThread(), &c);
    std::fprintf(stderr, "[watch!] %x watched on thread %lu (%d)\n", at, GetCurrentThreadId(), int(ok));
}
#endif
