// local: on-screen performance readout (Android); included by ps2_runtime.cpp after android_display.inl.
// Tap the top left corner: full -> FPS only -> off. PS2_OVERLAY=0/1/2 sets the starting mode.
#if defined(__ANDROID__)
namespace android_overlay
{
    static double seconds(clockid_t clock)
    {
        timespec t{};
        return clock_gettime(clock, &t) ? 0.0 : double(t.tv_sec) + t.tv_nsec * 1e-9;
    }
    static long number(const std::string &path)
    {
        long v = -1;
        if (FILE *f = std::fopen(path.c_str(), "r")) { if (std::fscanf(f, "%ld", &v) != 1) v = -1; std::fclose(f); }
        return v;
    }
    struct Zone { std::string path; int kind; }; // 0 CPU, 1 GPU, 2 back of the phone, 3 battery
    static std::vector<Zone> findZones()
    {
        std::vector<Zone> out;
        for (int i = 0; i < 120; ++i)
        {
            const std::string base = "/sys/class/thermal/thermal_zone" + std::to_string(i);
            char type[64]{};
            FILE *f = std::fopen((base + "/type").c_str(), "r");
            if (!f) continue;
            if (std::fscanf(f, "%63s", type) != 1) type[0] = 0;
            std::fclose(f);
            const std::string t = type;
            const int kind = t.rfind("cpu-", 0) == 0 ? 0 : t.rfind("gpuss", 0) == 0 ? 1 : t == "back_temp" ? 2 : t == "battery" ? 3 : -1;
            if (kind >= 0) out.push_back({base + "/temp", kind});
        }
        return out;
    }

    static std::atomic<int> mode{-1};
    static std::mutex linesMutex; // the readings come from a thread: sysfs can be slow
    static std::vector<std::string> shownLines;
    static std::string shownFps = "FPS --";

    static void read(double elapsed, std::string &fps, std::vector<std::string> &lines)
    {
        char text[96];
        const double shown = android_display::shownFrames.exchange(0) / elapsed;
        std::snprintf(text, sizeof(text), "FPS %.0f", shown);
        fps = text;
        lines.clear();
        if (mode != 2) return;

        static double lastCpu = 0;
        static std::map<int, double> lastThread;
        const double cpu = seconds(CLOCK_PROCESS_CPUTIME_ID), used = cpu - lastCpu;
        lastCpu = cpu;
        static const long cores = std::max(1l, sysconf(_SC_NPROCESSORS_CONF));
        double busiest = 0;
        std::map<int, double> now;
        if (DIR *dir = opendir("/proc/self/task"))
        {
            while (auto *e = readdir(dir))
                if (const int tid = std::atoi(e->d_name); tid > 0)
                {
                    const double t = now[tid] = seconds(clockid_t((~uint32_t(tid) << 3) | 6));
                    if (const auto old = lastThread.find(tid); old != lastThread.end()) busiest = std::max(busiest, t - old->second);
                }
            closedir(dir);
        }
        lastThread = std::move(now);
        std::snprintf(text, sizeof(text), "CPU %.0f%%  (thread %.0f%%)", std::min(100.0, used / elapsed / cores * 100), std::min(100.0, busiest / elapsed * 100));
        lines.push_back(text);
        long clock = -1;
        for (long i = 0; i < cores; ++i) clock = std::max(clock, number("/sys/devices/system/cpu/cpu" + std::to_string(i) + "/cpufreq/scaling_cur_freq"));
        if (clock > 0) { std::snprintf(text, sizeof(text), "CPU clock %.2f GHz", clock / 1e6); lines.push_back(text); }
        if (const uint32_t us = hw_share::gpuMicros.load()) std::snprintf(text, sizeof(text), "GPU %.1f ms  (%.0f%%)", us / 1000.0, std::min(100.0, us / 166.67));
        else std::snprintf(text, sizeof(text), "GPU --");
        if (const int step = hw_share::gpuStep.load(); step >= 0) { const size_t n = std::strlen(text); std::snprintf(text + n, sizeof(text) - n, "  step %d", step); }
        lines.push_back(text);

        long pages = 0, resident = 0, total = 0, available = 0;
        if (FILE *f = std::fopen("/proc/self/statm", "r")) { if (std::fscanf(f, "%ld %ld", &pages, &resident) != 2) resident = 0; std::fclose(f); }
        if (FILE *f = std::fopen("/proc/meminfo", "r"))
        {
            char row[128];
            while (std::fgets(row, sizeof(row), f)) { std::sscanf(row, "MemTotal: %ld", &total); std::sscanf(row, "MemAvailable: %ld", &available); }
            std::fclose(f);
        }
        std::snprintf(text, sizeof(text), "RAM game %ld MB", resident * (sysconf(_SC_PAGESIZE) / 1024) / 1024); lines.push_back(text);
        std::snprintf(text, sizeof(text), "RAM HP %.1f / %.1f GB", (total - available) / 1048576.0, total / 1048576.0); lines.push_back(text);

        static const std::vector<Zone> zones = findZones();
        long heat[4] = {-1, -1, -1, -1};
        for (const auto &z : zones) heat[z.kind] = std::max(heat[z.kind], number(z.path));
        static const char *const names[2][4] = {{"CPU temp", "GPU temp", "Body temp", "Battery temp"}, {"Suhu CPU", "Suhu GPU", "Suhu bodi", "Suhu baterai"}};
        const int id = rr_lang::indonesian();
        for (int i = 0; i < 4; ++i)
            if (heat[i] > 0) { std::snprintf(text, sizeof(text), "%s %.0f C", names[id][i], heat[i] / 1000.0); lines.push_back(text); }
        static void *const lib = dlopen("libandroid.so", RTLD_NOW);
        static const auto acquire = reinterpret_cast<void *(*)()>(dlsym(lib, "AThermal_acquireManager"));
        static const auto status = reinterpret_cast<int (*)(void *)>(dlsym(lib, "AThermal_getCurrentThermalStatus"));
        static void *const manager = acquire ? acquire() : nullptr;
        if (manager && status)
        {
            static const char *const words[2][7] = {{"normal", "warm", "hot", "very hot", "critical", "emergency", "shutdown"}, {"normal", "hangat", "panas", "sangat panas", "kritis", "darurat", "mati"}};
            const int s = status(manager);
            if (s >= 0 && s < 7) lines.push_back(std::string("Status ") + words[id][s]);
        }
    }

    static void draw()
    {
        if (mode < 0) { const char *v = std::getenv("PS2_OVERLAY"); mode = v && *v >= '0' && *v <= '2' ? *v - '0' : 1; }
        static bool held = false;
        const bool touching = GetTouchPointCount() > 0;
        if (touching && !held)
        {
            const Vector2 p = GetTouchPosition(0);
            if (p.x < GetScreenHeight() * 0.16f && p.y < GetScreenHeight() * 0.07f) { mode = (mode + 2) % 3; } // the top left corner, away from the bug report button
        }
        held = touching;
        hw_share::wantGpu.store(mode == 2, std::memory_order_relaxed);
        static bool started = false;
        if (!started)
        {
            started = true;
            std::thread([] {
                for (double last = seconds(CLOCK_MONOTONIC);;)
                {
                    std::this_thread::sleep_for(std::chrono::seconds(1));
                    const double t = seconds(CLOCK_MONOTONIC);
                    std::string fps; std::vector<std::string> lines;
                    read(t - last, fps, lines); last = t;
                    std::lock_guard lock(linesMutex);
                    shownFps.swap(fps); shownLines.swap(lines);
                }
            }).detach();
        }
        if (!mode) return;
        static std::string fps; static std::vector<std::string> lines;
        { std::lock_guard lock(linesMutex); fps = shownFps; lines = shownLines; }
        if (mode != 2) lines.clear();
        if (mode == 1) // small, in the top left corner
        {
            // in from the corner: phones round their corners and put cameras there
            const int small = std::max(16, GetScreenHeight() / 40), w = MeasureText(fps.c_str(), small), x = GetScreenHeight() / 11, y = GetScreenHeight() / 60;
            DrawRectangleRounded({float(x - small / 2), float(y), float(w + small), float(small + small / 2)}, 0.4f, 6, Color{0, 0, 0, 90});
            DrawText(fps.c_str(), x, y + small / 4, small, Color{120, 255, 140, 220});
            return;
        }
        constexpr int size = 30, gap = 38;
        const int x = 24, width = 388, top = 310;
        DrawRectangle(x - 16, top, width, gap * int(1 + lines.size()) + 20, Color{0, 0, 0, 150});
        DrawText(fps.c_str(), x, top + 12, size, Color{120, 255, 140, 255});
        for (size_t i = 0; i < lines.size(); ++i) DrawText(lines[i].c_str(), x, top + 12 + gap * int(i + 1), size, RAYWHITE);
    }
}
#endif
