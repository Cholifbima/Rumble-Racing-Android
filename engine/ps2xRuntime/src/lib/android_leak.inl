// local: how the game's picture gets into OpenGL, and a test of which way the GPU driver does not keep memory for (Android);
// included by ps2_runtime.cpp before UploadFrame.
// PowerVR GE8320 on Android 11 (OPPO CPH2269, #298/#309): the driver's memory grew about 1 MB for every picture shown and 1.2 MB
// for every film frame until Android ended the game, 20-40 s after the start. #373 showed it was our own Vulkan memory, held back
// by one lost fence (cmake/diligent-lost-fences.patch), not the GL driver, so since then no start is spent on this test and
// gpu_mem.cfg is not read; PS2_TEST_LEAK=1 (rumble.cfg) still runs it: it measures each way (about 10 s, "[mem] test" lines).
// The test itself costs memory there (some 25 MB a way), so the safe ways (hardware buffers, used textures) are in the file before it
// begins: a start that Android ended on the way leaves those. Afterwards the game opens itself again with the memory given back.
// PS2_TEST_LEAK=1 measures at every start (2: once, then opens again); PS2_GL_WAY / PS2_FILM_WAY force a way.
#if defined(__ANDROID__)
namespace android_leak
{
    // 0 one texture, written over (as always); 1 four in turn, so none is written while the GPU may still read it; 2 phone hardware
    // buffers written by the CPU, four in turn (the GL driver copies nothing); 3 one texture, with the GPU finished first
    static int way = 0; static constexpr int kWays = 4;
    static constexpr const char *kWay[kWays] = {"one texture", "four textures", "hardware buffers", "one texture, GPU finished first"};

    // The memory the GPU driver holds for this app in KB, as Android counts it ("Graphics" in dumpsys meminfo). Slow (some 50 ms).
    static long graphicsKB()
    {
        android_touch::Jvm j; if (!j.env) return -1;
        jclass debug = j.env->FindClass("android/os/Debug"), type = j.env->FindClass("android/os/Debug$MemoryInfo"); if (j.bad() || !debug || !type) return -1;
        jobject info = j.env->NewObject(type, j.env->GetMethodID(type, "<init>", "()V")); if (j.bad() || !info) return -1;
        j.env->CallStaticVoidMethod(debug, j.env->GetStaticMethodID(debug, "getMemoryInfo", "(Landroid/os/Debug$MemoryInfo;)V"), info); if (j.bad()) return -1;
        const std::string s = j.text(j.call(info, "getMemoryStat", "(Ljava/lang/String;)Ljava/lang/String;", j.env->NewStringUTF("summary.graphics")));
        return s.empty() ? -1 : std::atol(s.c_str());
    }

    struct Ring
    {
        Texture2D tex[4]{}; AHardwareBuffer *buffer[4]{}; int at = 0, w = 0, h = 0, made = -1;
        void clear()
        {
            rlDrawRenderBatchActive();
            for (auto &t : tex) { if (t.id) glDeleteTextures(1, &t.id); t = {}; }
            for (auto &b : buffer) { if (b) AHardwareBuffer_release(b); b = nullptr; }
            made = -1;
        }
        bool owns(unsigned id) const { for (const auto &t : tex) if (id && t.id == id) return true; return false; }
        bool make(int how, int width, int height)
        {
            clear(); w = width; h = height; at = 0;
            static const auto clientBuffer = reinterpret_cast<PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC>(eglGetProcAddress("eglGetNativeClientBufferANDROID"));
            static const auto createImage = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
            static const auto destroyImage = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
            static const auto targetTexture = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));
            if (how == 2 && (!clientBuffer || !createImage || !destroyImage || !targetTexture)) return false;
            for (int i = 0; i < (how == 1 || how == 2 ? 4 : 1); ++i)
            {
                auto &t = tex[i]; glGenTextures(1, &t.id); glBindTexture(GL_TEXTURE_2D, t.id);
                t.width = w; t.height = h; t.mipmaps = 1; t.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
                if (how == 2)
                {
                    AHardwareBuffer_Desc d{}; d.width = uint32_t(w); d.height = uint32_t(h); d.layers = 1; d.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
                    d.usage = AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE;
                    if (AHardwareBuffer_allocate(&d, &buffer[i])) { buffer[i] = nullptr; clear(); return false; }
                    const EGLint attribs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE}; const EGLDisplay display = eglGetCurrentDisplay();
                    const EGLImageKHR image = createImage(display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, clientBuffer(buffer[i]), attribs);
                    if (image == EGL_NO_IMAGE_KHR) { clear(); return false; }
                    while (glGetError()) {}
                    targetTexture(GL_TEXTURE_2D, image); const bool good = !glGetError(); destroyImage(display, image);
                    if (!good) { clear(); return false; }
                }
                else glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            }
            glBindTexture(GL_TEXTURE_2D, 0); made = how; return true;
        }
        bool put(int how, const void *rgba, int width, int height, Texture2D &out) // false: this phone cannot do it that way
        {
            rlDrawRenderBatchActive();
            if ((made != how || w != width || h != height) && !make(how, width, height)) return false;
            if (how == 1 || how == 2) at = (at + 1) % 4; else at = 0;
            if (how == 2)
            {
                void *p = nullptr; AHardwareBuffer_Desc d{}; AHardwareBuffer_describe(buffer[at], &d);
                if (AHardwareBuffer_lock(buffer[at], AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, nullptr, &p) || !p) return false;
                for (int y = 0; y < h; ++y) std::memcpy(static_cast<uint8_t *>(p) + size_t(y) * d.stride * 4, static_cast<const uint8_t *>(rgba) + size_t(y) * w * 4, size_t(w) * 4);
                AHardwareBuffer_unlock(buffer[at], nullptr);
            }
            else
            {
                if (how == 3) glFinish();
                glBindTexture(GL_TEXTURE_2D, tex[at].id); glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba); glBindTexture(GL_TEXTURE_2D, 0);
            }
            out = tex[at]; return true;
        }
    };
    static Ring ring;

    // The game's picture for UploadFrame: false = written the usual way by the caller.
    static bool put(Texture2D &tex, const void *rgba, int width, int height)
    {
        if (!way) return false;
        Texture2D t{}; const unsigned old = ring.owns(tex.id) ? 0 : tex.id;
        if (!ring.put(way, rgba, width, height, t))
        {
            RUNTIME_LOG("[mem] picture upload \"" << kWay[way] << "\" refused, the usual one again" << std::endl);
            way = 0; ring.clear(); if (!old) { Image i = GenImageColor(FB_WIDTH, FB_HEIGHT, BLACK); tex = LoadTextureFromImage(i); UnloadImage(i); }
            return false;
        }
        if (old) UnloadTexture(tex);
        tex = t; return true;
    }

    static void frame(const Texture2D *t)
    {
        BeginDrawing(); ClearBackground(BLACK);
        if (t) DrawTexturePro(*t, {0, 0, float(t->width), float(t->height)}, {0, 0, float(GetScreenWidth()), float(GetScreenHeight())}, {0, 0}, 0, WHITE);
        const char *s = rr_lang::indonesian() ? "Memeriksa memori GPU, sekali saja..." : "Checking the GPU's memory, only once...";
        const int size = GetScreenHeight() / 18; DrawText(s, (GetScreenWidth() - MeasureText(s, size)) / 2, (GetScreenHeight() - size) / 2, size, RAYWHITE);
        EndDrawing();
    }
    static void start() // once, before the game's thread
    {
        const auto number = [](const char *name) { const char *v = std::getenv(name); return v && *v ? std::atoi(v) : -1; };
        const int test = number("PS2_TEST_LEAK"); const bool forced = test > 0; const std::string file = rr_path::file("gpu_mem.cfg");
        hw_share::gpuKB = graphicsKB;
        int film = 0, known = 0;
        if (forced)
        {
            std::string notes;
            if (FILE *f = std::fopen(file.c_str(), "r"))
            {
                char row[200]; int a, b, v;
                while (std::fgets(row, sizeof row, f)) { if (std::sscanf(row, "v=%d gl=%d film=%d", &v, &a, &b) == 3 && v == 1) { known = 1; way = std::clamp(a, 0, kWays - 1); film = b; } else notes += row; }
                std::fclose(f);
            }
            if (known && test != 1) for (size_t at = 0, to; (to = notes.find('\n', at)) != std::string::npos; at = to + 1) RUNTIME_LOG("[mem] kept " << notes.substr(at, to - at) << std::endl);
            else
            {
                notes.clear(); way = 0;
                const auto keep = [&](int gl, int f) { if (FILE *o = std::fopen(file.c_str(), "w")) { std::fprintf(o, "v=1 gl=%d film=%d\n%s", gl, f, notes.c_str()); std::fclose(o); } };
                const auto say = [&](const std::string &s) { notes += s + "\n"; keep(2, 1); RUNTIME_LOG("[mem] " << s << std::endl); };
                constexpr int n = 20, w = FB_WIDTH, h = FB_HEIGHT; std::vector<uint32_t> px(size_t(w) * h);
                for (int i = 0; i < 10; ++i) frame(nullptr);
                glFinish(); long from = graphicsKB(); char line[160];
                for (int i = 0; i < n; ++i) frame(nullptr);
                glFinish(); long to = graphicsKB(); const double idle = double(to - from) / n;
                std::snprintf(line, sizeof line, "test: graphics %ld MB; no picture %+.0f KB a frame", from >> 10, idle); say(line);
                double best = 1e9; int choice = 0;
                for (int k = 0; k < kWays && from >= 0; ++k)
                {
                    Ring r; Texture2D t{}; bool good = true;
                    const auto turn = [&](int i) { std::fill(px.begin(), px.end(), 0xff000000u | uint32_t(i % 8) * 0x010101u); good = good && r.put(k, px.data(), w, h, t); if (good) frame(&t); };
                    for (int i = 0; i < 4 && good; ++i) turn(i);
                    glFinish(); const long a = graphicsKB(); for (int i = 0; i < n && good; ++i) turn(i);
                    glFinish(); const long b = graphicsKB(); r.clear(); glFinish(); frame(nullptr); const long c = graphicsKB();
                    const double each = double(b - a) / n;
                    if (good) std::snprintf(line, sizeof line, "test: picture by %s %+.0f KB each, %ld MB back when dropped", kWay[k], each, (b - c) >> 10);
                    else std::snprintf(line, sizeof line, "test: picture by %s: refused", kWay[k]);
                    say(line);
                    if (good && best > 250 && each < best - 150) { best = each; choice = k; } // the first that does not grow
                }
                way = choice;
                if (hw_share::leakTest) film = hw_share::leakTest(say);
                std::snprintf(line, sizeof line, "test: done, graphics %ld MB; picture by %s, film way %d", graphicsKB() >> 10, kWay[way], film); say(line);
                keep(way, film);
                if (test == 2) android_touch::openAgain();
            }
        }
        if (const int v = number("PS2_GL_WAY"); v >= 0) way = std::min(v, kWays - 1);
        if (const int v = number("PS2_FILM_WAY"); v >= 0) film = v;
        hw_share::filmWay = film;
        if (way || film) RUNTIME_LOG("[mem] picture by " << kWay[way] << ", film way " << film << std::endl);
    }
}
#endif
