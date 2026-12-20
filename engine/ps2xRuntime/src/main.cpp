#include "ps2_runtime.h"
#include "games_database.h"
#if defined(PS2X_ENABLE_DEBUG_UI) && !defined(PLATFORM_VITA)
#include "ps2_debug_panel.h"
#endif

#ifdef _DEBUG
#include "ps2_log.h"
#endif

#include <iostream>
#include <string>
#include <filesystem>
#include <exception>
#include <algorithm>
#include <cstdlib>

#if defined(__ANDROID__)
#include <android/log.h>
#include "rr_path.h"
#include "rr_test_env.h"
#include "rr_touch.h"
#include <unistd.h>
#include <sched.h>
#include <dirent.h>
#include <thread>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <deque>
#endif

namespace
{
#if defined(__ANDROID__)
    int g_logcatPipeFds[2]{-1, -1};
    std::thread g_logcatThread;

    void stopLogcatRedirect()
    {
        std::fflush(stdout);
        std::fflush(stderr);
        close(STDOUT_FILENO);
        close(STDERR_FILENO);
        if (g_logcatPipeFds[1] >= 0)
        {
            close(g_logcatPipeFds[1]);
            g_logcatPipeFds[1] = -1;
        }
        if (g_logcatThread.joinable())
        {
            g_logcatThread.join();
        }
    }

    void redirectStdioToLogcat()
    {
        if (pipe(g_logcatPipeFds) != 0)
        {
            return;
        }

        setvbuf(stdout, nullptr, _IOLBF, 0);
        setvbuf(stderr, nullptr, _IONBF, 0);
        dup2(g_logcatPipeFds[1], STDOUT_FILENO);
        dup2(g_logcatPipeFds[1], STDERR_FILENO);

        g_logcatThread = std::thread([]()
                                     {
                                         FILE *reader = fdopen(g_logcatPipeFds[0], "r");
                                         if (!reader)
                                         {
                                             return;
                                         }
                                         char line[1024];
                                         // local: the last lines are kept in a file (the app's own folder, no permission needed), so that
                                         // when Android ends the game for memory the next start's automatic report carries them (prevlog.txt).
                                         const std::string own = rr_path::kOld, last = own + "lastlog.txt";
                                         std::rename(last.c_str(), (own + "prevlog.txt").c_str());
                                         std::deque<std::string> kept; size_t keptBytes = 0; auto written = std::chrono::steady_clock::now();
                                         while (fgets(line, sizeof(line), reader))
                                         {
                                             size_t len = std::strlen(line);
                                             if (len > 0 && line[len - 1] == '\n')
                                             {
                                                 line[len - 1] = '\0';
                                             }
                                             __android_log_write(ANDROID_LOG_INFO, "ps2x", line);
                                             rr_touch::keepGameLine(line);
                                             kept.emplace_back(line); keptBytes += kept.back().size() + 1;
                                             while (keptBytes > 48000) { keptBytes -= kept.front().size() + 1; kept.pop_front(); }
                                             if (const auto now = std::chrono::steady_clock::now(); now - written > std::chrono::seconds(2) || std::strstr(line, "[mem]") || std::strstr(line, "[main] "))
                                             {
                                                 written = now;
                                                 if (FILE *f = std::fopen((last + ".new").c_str(), "w"))
                                                 {
                                                     for (const auto &k : kept) { std::fputs(k.c_str(), f); std::fputc(10, f); }
                                                     std::fclose(f); std::rename((last + ".new").c_str(), last.c_str());
                                                 }
                                             }
                                         }
                                         fclose(reader);
                                         g_logcatPipeFds[0] = -1;
                                     });
        if (std::atexit(stopLogcatRedirect) != 0)
        {
            close(STDOUT_FILENO);
            close(STDERR_FILENO);
            close(g_logcatPipeFds[1]);
            g_logcatPipeFds[1] = -1;
            if (g_logcatThread.joinable())
            {
                g_logcatThread.join();
            }
        }
    }
#endif

    void setupTerminateLogger() // to help on release build crashs
    {
        std::set_terminate([]()
                           {
                               std::cerr << "[terminate] unhandled exception" << std::endl;
                               const std::exception_ptr ep = std::current_exception();
                               if (ep)
                               {
                                   try
                                   {
                                       std::rethrow_exception(ep);
                                   }
                                   catch (const std::system_error &e)
                                   {
                                       std::cerr << "[terminate] std::system_error code=" << e.code().value()
                                                 << " category=" << e.code().category().name()
                                                 << " message=" << e.what() << std::endl;
                                   }
                                   catch (const std::exception &e)
                                   {
                                       std::cerr << "[terminate] std::exception: " << e.what() << std::endl;
                                   }
                                   catch (...)
                                   {
                                       std::cerr << "[terminate] non-std exception" << std::endl;
                                   }
                               }
                               std::abort(); });
    }

    std::string normalizeGameId(const std::string &folderName)
    {
        std::string result = folderName;

        size_t underscore = result.find('_');
        if (underscore != std::string::npos)
            result[underscore] = '-';

        size_t dot = result.find('.');
        if (dot != std::string::npos)
            result.erase(dot, 1);

        std::ranges::transform(result, result.begin(), [](unsigned char character)
                               { return static_cast<char>(std::toupper(character)); });

        return result;
    }

    std::filesystem::path getExecutablePath(int argc, char *argv[])
    {
        if (argc >= 2 && argv[1] && argv[1][0] != '\0')
        {
            std::cout << "Using argv boot path" << std::endl;
            return std::filesystem::path(argv[1]);
        }
#if defined(__ANDROID__)
        return rr_path::file("disc/SLUS_201.74");
#elif defined(PS2X_DEFAULT_BOOT_ELF)
        std::cout << "Using default boot file" << std::endl;
        const std::filesystem::path configuredPath = std::filesystem::path(PS2X_DEFAULT_BOOT_ELF);
#if defined(PLATFORM_VITA)
        return configuredPath;
#endif
        if (configuredPath.is_absolute())
        {
            return configuredPath;
        }
        return (std::filesystem::current_path() / configuredPath).lexically_normal();
#else
        throw std::runtime_error("Unable to determine executable path. Pass the guest ELF as argv[1] or define PS2X_DEFAULT_BOOT_ELF.");
#endif
    }
}

#if defined(__ANDROID__)
namespace android_profiler { void Start(); }
#include <android_native_app_glue.h>
extern "C" struct android_app *GetAndroidApp(void);
static void (*gFocusChanged)(ANativeActivity *, int) = nullptr;
ALooper *gRumbleUiLooper = nullptr; // local: the UI thread's looper, for work that must run there (android_ime.inl)
static void hideBars(ANativeActivity *activity, int focused) // local: full screen; Android calls this on its UI thread
{
    if (!gRumbleUiLooper && (gRumbleUiLooper = ALooper_forThread())) ALooper_acquire(gRumbleUiLooper);
    if (gFocusChanged) gFocusChanged(activity, focused);
    if (!focused) return;
    JNIEnv *env = activity->env;
    jobject window = env->CallObjectMethod(activity->clazz, env->GetMethodID(env->GetObjectClass(activity->clazz), "getWindow", "()Landroid/view/Window;"));
    if (jobject view = window ? env->CallObjectMethod(window, env->GetMethodID(env->GetObjectClass(window), "getDecorView", "()Landroid/view/View;")) : nullptr)
        env->CallVoidMethod(view, env->GetMethodID(env->GetObjectClass(view), "setSystemUiVisibility", "(I)V"), jint(0x1706));
    if (env->ExceptionCheck()) env->ExceptionClear();
}
#endif
int RunGSReplay(const char *file); // local: gs_replay.inl
bool RumbleSetup(); // local: android_setup.inl
int main(int argc, char *argv[])
{
#if defined(__ANDROID__)
    // local: a second activity in the same process cannot share the globals; end cleanly.
    { static bool started = false; if (started) std::_Exit(0); started = true; }
    redirectStdioToLogcat();
    if (auto *app = GetAndroidApp())
    {
        gFocusChanged = app->activity->callbacks->onWindowFocusChanged; app->activity->callbacks->onWindowFocusChanged = hideBars;
        // local: the screen stays on while the game is in front (gamepad and tilt players touch nothing for minutes).
        ANativeActivity_setWindowFlags(app->activity, 0x00000080 /* AWINDOW_FLAG_KEEP_SCREEN_ON */, 0);
    }
    // local: settings live next to the game data; rumble.cfg overrides the defaults.
    {
        const char *v[] = {"NATIVE_VU", "NATIVE_VU_CLIP", "NATIVE_VU_REFLECT", "NATIVE_VU_LIT", "NATIVE_VU_REFLECT_LIT", "NATIVE_VU_DUAL_BASIS", "NATIVE_VU_QUAD"};
        for (const char *name : v) setenv((std::string("PS2_RUMBLE_") + name).c_str(), "1", 1);
        for (const char *name : {"PS2_GS_GPU_ASYNC_PRESENT", "PS2_GS_ASYNC_LOCAL_COPY", "PS2_GS_ASYNC_TEXFLUSH", "PS2_GS_DEPTH_PREFETCH", "PS2_GS_NO_DRAW_DEBUG", "PS2_GRAPHICS_THREADS"}) setenv(name, "1", 1);
        setenv("PS2_GS_GPU", "vulkan", 1); setenv("PS2_GS_HW", "1", 1);
        setenv("PS2_DISPLAY_ASPECT", "4:3", 1);
        rr_path::pick();
        if (FILE *config = std::fopen(rr_path::file("rumble.cfg").c_str(), "r"))
        {
            char line[512];
            while (std::fgets(line, sizeof(line), config))
            {
                for (char *c = line; *c; ++c) if (*c == 10 || *c == 13) { *c = 0; break; }
                if (char *equals = std::strchr(line, '=')) { *equals = 0; setenv(line, equals + 1, 1); }
            }
            std::fclose(config);
        }
        // online.cfg: one online race, written by the Online page (rr_net::onlineConfig); read once, then gone.
        if (FILE *online = std::fopen(rr_path::file("online.cfg").c_str(), "r"))
        {
            char line[512];
            while (std::fgets(line, sizeof(line), online))
            {
                for (char *c = line; *c; ++c) if (*c == 10 || *c == 13) { *c = 0; break; }
                if (char *equals = std::strchr(line, '=')) { *equals = 0; setenv(line, equals + 1, 1); std::fprintf(stderr, "[online] %s=%s%c", line, equals + 1, 10); }
            }
            std::fclose(online); std::remove(rr_path::file("online.cfg").c_str());
        }
        for (std::string rest = rr_test_env::kText; !rest.empty();) // a test APK's own settings (rr_test_env.h)
        {
            const size_t end = rest.find(';'); const std::string one = rest.substr(0, end); rest = end == std::string::npos ? "" : rest.substr(end + 1);
            if (const size_t eq = one.find('='); eq != std::string::npos) { setenv(one.substr(0, eq).c_str(), one.substr(eq + 1).c_str(), 1); std::fprintf(stderr, "[test] %s%c", one.c_str(), 10); }
        }
    }
    // A test: PS2_TEST_CORES=0f keeps the game on those cores (the small ones), so a fast phone runs as a slow one.
    if (const char *v = std::getenv("PS2_TEST_CORES"))
    {
        // Again and again: Android gives all cores back when the app comes to the front.
        std::thread([mask = std::strtoul(v, nullptr, 16)] {
            cpu_set_t set; CPU_ZERO(&set);
            for (int i = 0; i < 32; ++i) if (mask >> i & 1) CPU_SET(i, &set);
            for (int round = 0;; ++round)
            {
                int done = 0, all = 0;
                if (DIR *d = opendir("/proc/self/task")) { while (auto *e = readdir(d)) if (const int tid = std::atoi(e->d_name); tid > 0) { ++all; done += sched_setaffinity(tid, sizeof set, &set) == 0; } closedir(d); }
                if (round % 20 == 5) std::fprintf(stderr, "[test] cores %lx for %d of %d threads%c", mask, done, all, 10);
                std::this_thread::sleep_for(std::chrono::seconds(1));
            }
        }).detach();
    }
    android_profiler::Start();
#endif
    setupTerminateLogger();

    try
    {
        if (const char *replay = std::getenv("PS2_GS_REPLAY"); replay && *replay) return RunGSReplay(replay);
        std::filesystem::path pathObj = getExecutablePath(argc, argv);

        std::string filePathStr = pathObj.string();
        std::string elfName = pathObj.filename().string();
        std::string normalizedId = normalizeGameId(elfName);

        std::string windowTitle = "PS2-Recomp | ";
        const char *gameName = getGameName(normalizedId);

#if !defined(PLATFORM_VITA)
        if (gameName)
        {
            windowTitle += std::string(gameName) + " | " + elfName;
        }
        else
#endif
        {
            windowTitle += elfName;
        }

        PS2Runtime runtime;
#if defined(PS2X_ENABLE_DEBUG_UI) && !defined(PLATFORM_VITA)
        // This hook is to prevent leak rlimgui deps to recompiler etc
        PS2DebugPanel debugPanel;
        runtime.setDebugUiCallbacks(
            [](PS2Runtime &rt, void *userData)
            {
                (void)rt;
                static_cast<PS2DebugPanel *>(userData)->initialize();
            },
            [](PS2Runtime &rt, void *userData)
            {
                static_cast<PS2DebugPanel *>(userData)->draw(rt);
            },
            [](PS2Runtime &rt, void *userData)
            {
                (void)rt;
                static_cast<PS2DebugPanel *>(userData)->shutdown();
            },
            &debugPanel);
#endif
        if (!runtime.initialize(windowTitle.c_str()))
        {
            std::cerr << "Failed to initialize PS2 runtime" << std::endl;
            return 1;
        }

#if defined(__ANDROID__)
        if (!RumbleSetup()) std::_Exit(0);
        filePathStr = rr_path::file("disc/SLUS_201.74"); // the folder may have changed
#endif
        if (!runtime.loadELF(filePathStr))
        {
            std::cerr << "Failed to load ELF file: " << filePathStr << std::endl;
            return 1;
        }

        runtime.run();

#ifdef _DEBUG
        ps2_log::print_saved_location();
#endif
        std::cout.flush();
        // local: why the game ended must reach lastlog.txt before the process is gone (2026-12-19: it closed itself in the menus, no trace).
        std::cerr << "[main] the game ended by itself, guest pc 0x" << std::hex << runtime.cpu().pc << std::dec << std::endl;
        std::cerr.flush();
#if defined(__ANDROID__)
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
#endif
        std::_Exit(0);
    }
    catch (const std::exception &e)
    {
        std::cerr << "[main] fatal exception: " << e.what() << std::endl;
    }
    catch (...)
    {
        std::cerr << "[main] fatal exception: unknown" << std::endl;
    }

    std::cout.flush();
    std::cerr.flush();
    std::_Exit(1);
}
