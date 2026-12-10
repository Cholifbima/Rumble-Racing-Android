// local: Android display helpers; included by ps2_runtime.cpp before UploadFrame.
// Shows shared GPU frames, asks for a 60 Hz panel, and reports load through ADPF performance hints.
#if defined(__ANDROID__)
#include "runtime/gs/hw_share.h"
#include "pace_log.h"
#include "rr_gfx.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>
#include <ctime>
#include <dirent.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "rlgl.h"
extern "C" struct android_app *GetAndroidApp(void);
namespace android_display
{
    static bool sharedShown = false;
    static int shownSlot = -1;
    static std::atomic<int> shownFrames{0}; // new pictures since the overlay last looked
    static std::atomic<int> newPictures{0}; // the same, for bug reports
    static bool sharedTexture(Texture2D &out)
    {
        hw_share::Frame f;
        static const bool off = [] { const char *v = std::getenv("PS2_HW_SHARE"); return v && *v == '0'; }();
        if (off || !hw_share::latest(f)) return false;
        struct Entry { Texture2D tex{}; uint32_t generation = 0; };
        static Entry entries[hw_share::Slots];
        auto &e = entries[f.slot];
        if (!e.tex.id || e.generation != f.generation)
        {
            static const auto clientBuffer = reinterpret_cast<PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC>(eglGetProcAddress("eglGetNativeClientBufferANDROID"));
            static const auto createImage = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
            static const auto destroyImage = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
            static const auto targetTexture = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));
            if (!clientBuffer || !createImage || !destroyImage || !targetTexture) return false;
            const EGLDisplay display = eglGetCurrentDisplay();
            const EGLint attribs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
            const EGLImageKHR image = createImage(display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, clientBuffer(f.buffer), attribs);
            if (image == EGL_NO_IMAGE_KHR) return false;
            rlDrawRenderBatchActive();
            if (e.tex.id) glDeleteTextures(1, &e.tex.id);
            glGenTextures(1, &e.tex.id);
            glBindTexture(GL_TEXTURE_2D, e.tex.id);
            targetTexture(GL_TEXTURE_2D, image);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glBindTexture(GL_TEXTURE_2D, 0);
            destroyImage(display, image);
            e.tex.width = int(f.width); e.tex.height = int(f.height); e.tex.mipmaps = 1; e.tex.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
            e.generation = f.generation;
        }
        int &lastSlot = shownSlot;
        if (f.slot != lastSlot) { lastSlot = f.slot; ++shownFrames; ++newPictures; }
        out = e.tex;
        return true;
    }

    // Panel rate: 60, or 90/120 with that frame rate chosen (a phone without such a panel keeps its own; the game then shows
    // as many pictures as the panel does).
    static void requestRate()
    {
        static ANativeWindow *asked = nullptr; static float askedRate = 0;
        ANativeWindow *window = GetAndroidApp() ? GetAndroidApp()->window : nullptr;
        const int fps = rr_gfx::get(rr_gfx::gFps); const float rate = fps == 2 ? 90.0f : fps == 3 ? 120.0f : 60.0f;
        if (!window || (window == asked && rate == askedRate)) return;
        asked = window; askedRate = rate;
        using Set = int32_t (*)(ANativeWindow *, float, int8_t);
        static const auto set = reinterpret_cast<Set>(dlsym(dlopen("libnativewindow.so", RTLD_NOW), "ANativeWindow_setFrameRate"));
        if (set) set(window, rate, 1);
        // 60: the panel's vsync paces the loop (80 only as a ceiling). 90/120: the loop no longer waits for the panel and keeps its own
        // pace, so a panel held at 60 Hz still gets the touches read and the pictures made 90/120 times a second (the extra ones are
        // dropped by the compositor), as games with a frame rate above the screen's do: less delay from a touch to the car.
        if (const EGLDisplay d = eglGetCurrentDisplay(); d != EGL_NO_DISPLAY) eglSwapInterval(d, rate > 60 ? 0 : 1);
        SetTargetFPS(rate > 60 ? int(rate) : 80);
    }

    // ADPF: tell the scheduler which threads make a frame and how long they were busy,
    // so it runs the CPU just fast enough instead of racing and overheating.
    static void hint()
    {
        static const bool off = [] { const char *v = std::getenv("PS2_ADPF"); return v && *v == '0'; }();
        if (off) return;
        static int frame = 0;
        static void *session = nullptr;
        static std::vector<clockid_t> clocks;
        static std::vector<uint64_t> last;
        static int (*report)(void *, int64_t) = nullptr;
        if (++frame == 600) // Every worker thread exists by now.
        {
            void *lib = dlopen("libandroid.so", RTLD_NOW);
            const auto manager = reinterpret_cast<void *(*)()>(dlsym(lib, "APerformanceHint_getManager"));
            const auto create = reinterpret_cast<void *(*)(void *, const int32_t *, size_t, int64_t)>(dlsym(lib, "APerformanceHint_createSession"));
            report = reinterpret_cast<int (*)(void *, int64_t)>(dlsym(lib, "APerformanceHint_reportActualWorkDuration"));
            // The three busiest threads so far are EE, VU and GS.
            std::vector<std::pair<uint64_t, int32_t>> busy;
            if (DIR *dir = opendir("/proc/self/task"))
            {
                while (auto *e = readdir(dir))
                {
                    const int tid = std::atoi(e->d_name);
                    timespec t{};
                    if (tid > 0 && tid != int(syscall(SYS_gettid)) && !clock_gettime(clockid_t((~uint32_t(tid) << 3) | 6), &t))
                        busy.push_back({uint64_t(t.tv_sec) * 1000000000ull + t.tv_nsec, tid});
                }
                closedir(dir);
            }
            std::sort(busy.rbegin(), busy.rend());
            if (busy.size() > 3) busy.resize(3);
            std::vector<int32_t> tids;
            for (auto &b : busy) { tids.push_back(b.second); clocks.push_back(clockid_t((~uint32_t(b.second) << 3) | 6)); last.push_back(b.first); }
            if (manager && create && report && manager()) session = create(manager(), tids.data(), tids.size(), 16666667);
            std::fprintf(stderr, "[adpf] session %s%c", session ? "on" : "unavailable", 10);
        }
        if (!session || frame % 2) return;
        uint64_t most = 0;
        for (size_t i = 0; i < clocks.size(); ++i)
        {
            timespec t{};
            if (clock_gettime(clocks[i], &t)) continue;
            const uint64_t now = uint64_t(t.tv_sec) * 1000000000ull + t.tv_nsec;
            most = std::max(most, now - last[i]); last[i] = now;
        }
        static const int busy = [] { const char *v = std::getenv("PS2_ADPF_BUSY"); return std::clamp(v ? std::atoi(v) : 68, 40, 100); }();
        if (most) report(session, int64_t(most / 2 * 100 / busy)); // Aim for 68% busy: at 85% the clock sank too low for spikes.
    }
}
#endif
