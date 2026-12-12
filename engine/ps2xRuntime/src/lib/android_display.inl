// local: Android display helpers; included by ps2_runtime.cpp before UploadFrame.
// Shows shared GPU frames, asks for a 60 Hz panel, and reports load through ADPF performance hints.
#if defined(__ANDROID__)
#include "runtime/gs/hw_share.h"
#include "pace_log.h"
#include "rr_gfx.h"
#include "rr_touch.h"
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
#include <android/looper.h>
#include <android/choreographer.h>
#include <fcntl.h>
extern "C" struct android_app *GetAndroidApp(void);
extern ALooper *gRumbleUiLooper; // main.cpp: the UI thread's looper
namespace android_display
{
    // A mouse (Samsung DeX, a mouse on the phone) also tells where it is with no button held, its wheel and each button on its own.
    // raylib took any of these for a finger that never leaves: clicks were not seen and a gamepad stayed off in the menus.
    // A held left button alone is the finger. Before padEvent in the chain, from the window's start (the setup screens too).
    static int32_t (*mouseNext)(android_app *, AInputEvent *) = nullptr;
    static int32_t mouseEvent(android_app *app, AInputEvent *e)
    {
        if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_MOTION)
        {
            const int source = AInputEvent_getSource(e), what = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
            const bool pad = (source & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK;
            if (!pad && (what >= AMOTION_EVENT_ACTION_HOVER_MOVE || !(source & AINPUT_SOURCE_CLASS_POINTER))) return 0; // hover, wheel, button press/release, hover enter/exit
        }
        return mouseNext ? mouseNext(app, e) : 0;
    }
    static void guardMouse()
    {
        if (android_app *app = GetAndroidApp(); app && app->onInputEvent && app->onInputEvent != mouseEvent) { mouseNext = app->onInputEvent; app->onInputEvent = mouseEvent; }
    }
    // Display mode (0.6, Xiaomi 23116PN5BC #141/#154/#157): with 120 FPS chosen the loop stayed at exactly 60 (worst frame
    // 17 ms, race frames 90-120 a second) while the owner phone gets 120: the panel was held at 60 Hz for this app though
    // ANativeWindow_setFrameRate asked for 120. So the window also asks for the panel mode itself (preferredDisplayModeId,
    // the mode of this resolution with the highest rate not above the one wanted), on the UI thread, and the display state
    // is logged then and every 20 s for 3 minutes ("[gs] display ..."). PS2_DISPLAY_MODE=0 leaves the mode alone.
    namespace mode
    {
        static int fd[2] = {-1, -1};
        static std::atomic<float> nowHz{0}, mostHz{0}; // the screen's rate as last looked at, and the highest it has at this size
        static std::atomic<int> want{60};
        static bool clear(JNIEnv *e) { if (!e->ExceptionCheck()) return false; e->ExceptionClear(); return true; }
        static void run(JNIEnv *e, bool set)
        {
            jobject a = GetAndroidApp()->activity->clazz; jclass ac = e->GetObjectClass(a);
            jobject wm = e->CallObjectMethod(a, e->GetMethodID(ac, "getWindowManager", "()Landroid/view/WindowManager;"));
            if (clear(e) || !wm) return;
            jobject disp = e->CallObjectMethod(wm, e->GetMethodID(e->GetObjectClass(wm), "getDefaultDisplay", "()Landroid/view/Display;"));
            if (clear(e) || !disp) return;
            jclass dc = e->GetObjectClass(disp), mc = e->FindClass("android/view/Display$Mode");
            if (clear(e) || !mc) return;
            const jmethodID mId = e->GetMethodID(mc, "getModeId", "()I"), mW = e->GetMethodID(mc, "getPhysicalWidth", "()I"),
                mH = e->GetMethodID(mc, "getPhysicalHeight", "()I"), mHz = e->GetMethodID(mc, "getRefreshRate", "()F");
            jobject cur = e->CallObjectMethod(disp, e->GetMethodID(dc, "getMode", "()Landroid/view/Display$Mode;"));
            if (clear(e) || !cur) return;
            const int cw = e->CallIntMethod(cur, mW), ch = e->CallIntMethod(cur, mH), cid = e->CallIntMethod(cur, mId);
            const float now = e->CallFloatMethod(disp, e->GetMethodID(dc, "getRefreshRate", "()F"));
            auto modes = static_cast<jobjectArray>(e->CallObjectMethod(disp, e->GetMethodID(dc, "getSupportedModes", "()[Landroid/view/Display$Mode;")));
            if (clear(e) || !modes) return;
            const float target = float(want.load()); int best = -1; float bestHz = 0; std::string list; float most = now;
            for (jsize i = 0, n = e->GetArrayLength(modes); i < n; ++i)
            {
                jobject m = e->GetObjectArrayElement(modes, i);
                const int id = e->CallIntMethod(m, mId), w = e->CallIntMethod(m, mW), h = e->CallIntMethod(m, mH); const float hz = e->CallFloatMethod(m, mHz);
                char t[64]; std::snprintf(t, sizeof t, "%s%d:%dx%d@%.0f", list.empty() ? "" : " ", id, w, h, hz); list += t;
                if (w == cw && h == ch) most = std::max(most, hz);
                if (w == cw && h == ch && hz <= target + 1 && hz > bestHz) { best = id; bestHz = hz; }
                e->DeleteLocalRef(m);
            }
            nowHz = now; mostHz = most;
            static const bool off = [] { const char *v = std::getenv("PS2_DISPLAY_MODE"); return v && *v == '0'; }();
            bool asked = false;
            if (set && !off && best >= 0)
            {
                jobject win = e->CallObjectMethod(a, e->GetMethodID(ac, "getWindow", "()Landroid/view/Window;"));
                jobject attrs = win ? e->CallObjectMethod(win, e->GetMethodID(e->GetObjectClass(win), "getAttributes", "()Landroid/view/WindowManager$LayoutParams;")) : nullptr;
                if (!clear(e) && attrs)
                {
                    const jfieldID f = e->GetFieldID(e->GetObjectClass(attrs), "preferredDisplayModeId", "I");
                    if (!clear(e) && f) { e->SetIntField(attrs, f, best); e->CallVoidMethod(win, e->GetMethodID(e->GetObjectClass(win), "setAttributes", "(Landroid/view/WindowManager$LayoutParams;)V"), attrs); asked = !clear(e); }
                }
            }
            std::fprintf(stderr, "[gs] display %s: now %.1f Hz (mode %d, %dx%d); wanted %.0f: mode %d (%.0f Hz)%s; modes %s%c", set ? "mode" : "check", now, cid, cw, ch, target,
                best, bestHz, set ? (off ? ", left alone (PS2_DISPLAY_MODE=0)" : asked ? ", asked" : ", not asked") : "", list.c_str(), 10);
        }
        static int onUi(int f, int, void *)
        {
            char c; JNIEnv *e = GetAndroidApp()->activity->env; // the activity's env belongs to the UI thread
            while (read(f, &c, 1) == 1) { e->PushLocalFrame(64); run(e, c == 'm'); clear(e); e->PopLocalFrame(nullptr); }
            return 1;
        }
        static void ask(char c)
        {
            if (fd[1] < 0)
            {
                if (!gRumbleUiLooper || pipe2(fd, O_NONBLOCK | O_CLOEXEC) != 0) return;
                ALooper_addFd(gRumbleUiLooper, fd[0], ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, onUi, nullptr);
            }
            if (write(fd[1], &c, 1) != 1) {}
        }
    }
    // PS2_TEST_LAG (rr_lag.h): when each picture really reached the panel (EGL_ANDROID_get_frame_timestamps).
    static rr_lag::Mark shownMark;
    namespace lag
    {
        struct Wait { EGLuint64KHR id; rr_lag::Mark mark; int64_t swap; };
        static std::vector<Wait> waits; static std::vector<float> parts[7]; static int64_t lastEvent = 0, lastStep = 0, since = 0; static int pictures = 0, lost = 0; static std::vector<int64_t> gaps; // when each picture came on the panel
        static EGLuint64KHR id = 0; static bool known = false;
        static void before()
        {
            if (!rr_lag::on()) return;
            static const auto next = reinterpret_cast<PFNEGLGETNEXTFRAMEIDANDROIDPROC>(eglGetProcAddress("eglGetNextFrameIdANDROID"));
            const EGLDisplay d = eglGetCurrentDisplay(); const EGLSurface s = eglGetCurrentSurface(EGL_DRAW);
            static EGLSurface asked = EGL_NO_SURFACE; if (asked != s) { asked = s; std::fprintf(stderr, "[lag] timestamps %d%c", int(eglSurfaceAttrib(d, s, EGL_TIMESTAMPS_ANDROID, EGL_TRUE)), 10); }
            known = next && next(d, s, &id) == EGL_TRUE;
        }
        static void after()
        {
            if (!rr_lag::on()) return;
            static const auto get = reinterpret_cast<PFNEGLGETFRAMETIMESTAMPSANDROIDPROC>(eglGetProcAddress("eglGetFrameTimestampsANDROID"));
            const int64_t now = rr_lag::now();
            if (known && shownMark.event && shownMark.step != lastStep) { lastStep = shownMark.step; waits.push_back({id, shownMark, now}); }
            for (size_t i = 0; get && i < waits.size();)
            {
                const EGLint name = EGL_DISPLAY_PRESENT_TIME_ANDROID; EGLnsecsANDROID at = 0; const auto &w = waits[i];
                const bool ok = get(eglGetCurrentDisplay(), eglGetCurrentSurface(EGL_DRAW), w.id, 1, &name, &at) == EGL_TRUE;
                if (ok && at == EGL_TIMESTAMP_PENDING_ANDROID && now - w.swap < 300000000) { ++i; continue; }
                if (ok && at > 0)
                {
                    ++pictures; gaps.push_back(at);
                    const rr_lag::Mark &m = w.mark;
                    if (m.event != lastEvent) // the first picture with this input
                    {
                        lastEvent = m.event; const int64_t t[8] = {m.event, m.publish, m.read, m.step, m.latch, m.pick, w.swap, at};
                        if (at - m.event < 1000000000) { for (int k = 0; k < 6; ++k) parts[k].push_back(float(t[k + 1] - t[k]) * 1e-6f); parts[5].back() = float(at - m.pick) * 1e-6f; parts[6].push_back(float(at - m.event) * 1e-6f); }
                    }
                }
                else ++lost;
                waits.erase(waits.begin() + i);
            }
            if (now - since < 3000000000ll) return;
            const double span = double(now - since) * 1e-9; since = now;
            if (parts[6].size() > 5)
            {
                static constexpr const char *kPart[7] = {"to the state", "game reads", "step starts", "drawn, queued", "display takes", "on the panel", "ALL"}; std::string line;
                for (int k = 0; k < 7; ++k) { auto &p = parts[k]; std::sort(p.begin(), p.end()); char t[64]; std::snprintf(t, sizeof t, "%s %.1f (%.1f)%s", kPart[k], p[p.size() / 2], p[p.size() * 9 / 10], k < 6 ? ", " : ""); line += t; }
                std::fprintf(stderr, "[lag] %s ms, middle (slowest tenth); %zu inputs, %.0f pictures/s, %d dropped%c", line.c_str(), parts[6].size(), pictures / span, lost, 10);
            }
            if (gaps.size() > 20)
            {
                std::sort(gaps.begin(), gaps.end()); std::vector<float> g; for (size_t i = 1; i < gaps.size(); ++i) g.push_back(float(gaps[i] - gaps[i - 1]) * 1e-6f);
                std::sort(g.begin(), g.end()); const float mid = g[g.size() / 2]; const auto off = std::count_if(g.begin(), g.end(), [&](float v) { return std::abs(v - mid) > 4.0f; });
                std::fprintf(stderr, "[lag] even: every %.1f ms, %d of %zu not, longest %.1f%c", mid, int(off), g.size(), g.back(), 10);
            }
            gaps.clear();
            for (auto &p : parts) p.clear();
            pictures = lost = 0;
        }
    }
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
        if (f.slot != lastSlot) { if (rr_lag::on()) { shownMark = f.mark; shownMark.pick = rr_lag::now(); } lastSlot = f.slot; ++shownFrames; ++newPictures; rr_touch::gameShown = rr_touch::now(); } // #194: the freeze watch saw no game picture on this path
        out = e.tex;
        return true;
    }

    // Panel rate: 60, or 90/120 with that frame rate chosen (a phone without such a panel keeps its own; the game then shows
    // as many pictures as the panel does).
    // For the settings: a frame rate over what the screen shows (0 no, 1 the phone's own setting holds it back, 2 the screen has no more).
    static int rateHeld()
    {
        const int fps = rr_gfx::get(rr_gfx::gFps); const float wish = fps == 2 ? 90.0f : fps == 3 ? 120.0f : 0, now = mode::nowHz, most = mode::mostHz;
        return !wish || now <= 0 || now > wish - 5 ? 0 : most > now + 5 ? 1 : 2;
    }
    static void requestRate()
    {
        static ANativeWindow *asked = nullptr; static float askedRate = 0;
        ANativeWindow *window = GetAndroidApp() ? GetAndroidApp()->window : nullptr;
        const int fps = rr_gfx::get(rr_gfx::gFps); const float rate = fps == 2 ? 90.0f : fps == 3 ? 120.0f : fps == 4 ? 90.0f : 60.0f; // 45: each picture twice on a 90 Hz panel
        if (static int checks = 0; checks < 9 && window) // the display state now and then, for reports
            if (static double next = 0; GetTime() > next) { next = GetTime() + 20; if (checks++) mode::ask('q'); }
        static int askedFps = -1; static double again = 0;
        if (again && GetTime() > again) { again = 0; mode::ask('q'); } // what the screen made of a new wish
        if (!window || (window == asked && rate == askedRate && fps == askedFps)) return;
        asked = window; askedRate = rate; askedFps = fps;
        using Set = int32_t (*)(ANativeWindow *, float, int8_t);
        static const auto set = reinterpret_cast<Set>(dlsym(dlopen("libnativewindow.so", RTLD_NOW), "ANativeWindow_setFrameRate"));
        const bool paced = rr_lag::quick();
        const int32_t said = set ? set(window, rate, 1) : -1;
        mode::want = int(rate); mode::ask('m'); again = GetTime() + 1.5;
        // 60: the panel's vsync paces the loop (80 only as a ceiling). 90/120: the loop no longer waits for the panel and keeps its own
        // pace, so a panel held at 60 Hz still gets the touches read and the pictures made 90/120 times a second (the extra ones are
        // dropped by the compositor), as games with a frame rate above the screen's do: less delay from a touch to the car.
        EGLint swapOk = -1, minSwap = -1;
        if (const EGLDisplay d = eglGetCurrentDisplay(); d != EGL_NO_DISPLAY)
        {
            swapOk = eglSwapInterval(d, paced || (rate > 60 && fps != 4) ? 0 : 1);
            EGLint cfgId = 0; EGLConfig cfg = nullptr; EGLint n = 0;
            if (eglQueryContext(d, eglGetCurrentContext(), EGL_CONFIG_ID, &cfgId)) { EGLint q[] = {EGL_CONFIG_ID, cfgId, EGL_NONE}; if (eglChooseConfig(d, q, &cfg, 1, &n) && n) eglGetConfigAttrib(d, cfg, EGL_MIN_SWAP_INTERVAL, &minSwap); }
        }
        std::fprintf(stderr, "[gs] display: frame rate %.0f asked (setFrameRate %d), swap interval %d (ok %d, smallest allowed %d)%c", rate, int(said), paced || (rate > 60 && fps != 4) ? 0 : 1, int(swapOk), int(minSwap), 10);
        SetTargetFPS(paced ? 0 : fps == 4 ? 150 : rate > 60 ? int(rate) : 80); // 45: the panel paces the loop, whatever rate it has
    }

    // One picture per refresh, paced by the display's own clock (AChoreographer) instead of by a full queue: with swap interval 1 the
    // loop slept inside the swap with 4-5 finished pictures ahead of it, and touches waited with it. Swap interval 0 keeps only the
    // newest picture waiting; until the next refresh this thread handles touches as they come.
    static void waitRefresh(void (*onInput)())
    {
        if (!rr_lag::quick()) return;
        static bool due = false; static AChoreographer *const clock = AChoreographer_getInstance();
        if (!clock) { static const bool told = [] { std::fprintf(stderr, "[gs] display: no choreographer%c", 10); SetTargetFPS(60); return true; }(); (void)told; return; }
        static bool asked = false;
        if (!asked) { asked = true; due = false; AChoreographer_postFrameCallback(clock, [](long, void *) { due = true; asked = false; }, nullptr); }
        onInput();
        for (const int64_t from = rr_lag::now(); !due;)
        {
            const int left = 50 - int((rr_lag::now() - from) / 1000000);
            if (left <= 0) break;
            int events = 0; android_poll_source *source = nullptr;
            if (ALooper_pollOnce(left, nullptr, &events, reinterpret_cast<void **>(&source)) >= 0 && source) { source->process(GetAndroidApp(), source); if (GetAndroidApp()->destroyRequested) break; }
            onInput();
        }
        due = false;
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
