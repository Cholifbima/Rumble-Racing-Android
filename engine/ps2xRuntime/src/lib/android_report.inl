    // local: bug reports. Included by android_touch.inl. Off until the player says yes; nothing leaves the phone before they press Send.
    // A report: a picture of the screen, what the player wrote, this app's own log, the phone's model and the game's settings.
    static constexpr const char *kVersion = "0.4";
    static constexpr const char *kReportServer = "https://rumble-reports.potatorecomp.workers.dev"; // https address of web/reports; empty: reports stay in files/reports
    static bool reportPage = false, reportWanted = false; static double reportSince = 0; static std::string reportText, reportTrack;
    static Texture2D reportPicture{};
    struct Sample { double at; int fps, worst, heat; long memory; int mode; };
    static std::deque<Sample> samples;
    static std::atomic<int> reportState{0}; // 1 sending, 2 sent, 3 kept for later
    static bool reporting() { return rr_gfx::get(rr_gfx::gReport) == 1; }

    static std::string jsonText(const std::string &s)
    {
        std::string o = "\"";
        for (const char ch : s)
        {
            const auto c = uint8_t(ch);
            if (c == '"' || c == '\\') { o += '\\'; o += ch; }
            else if (c == '\n') o += "\\n";
            else if (c < 32 || c > 126) o += c == '\t' ? " " : c < 32 ? "" : "?";
            else o += ch;
        }
        return o + "\"";
    }
    static std::string property(const char *name) { char v[PROP_VALUE_MAX]{}; __system_property_get(name, v); return v; }
    static std::string output(const char *command, size_t limit) // the end of what it prints
    {
        std::string s; char part[4096];
        if (FILE *p = popen(command, "r")) { while (const size_t n = std::fread(part, 1, sizeof part, p)) { s.append(part, n); if (s.size() > limit * 2) s.erase(0, s.size() - limit); } pclose(p); }
        if (s.size() > limit) s.erase(0, s.size() - limit);
        return s;
    }
    static std::string fileText(const char *name) { const auto d = readFile((rr_path::dir() + name).c_str(), 8192); return {d.begin(), d.end()}; }
    struct Jvm
    {
        JNIEnv *env = nullptr; JavaVM *vm; bool mine = false;
        Jvm() : vm(GetAndroidApp()->activity->vm)
        {
            if (vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) != JNI_OK) { env = nullptr; mine = vm->AttachCurrentThread(&env, nullptr) == JNI_OK; }
            if (env) env->PushLocalFrame(64);
        }
        ~Jvm() { if (env) { bad(); env->PopLocalFrame(nullptr); } if (mine) vm->DetachCurrentThread(); }
        bool bad() { if (!env->ExceptionCheck()) return false; env->ExceptionClear(); return true; }
        jobject call(jobject o, const char *name, const char *type, ...)
        {
            if (!o || bad()) return nullptr;
            jmethodID m = env->GetMethodID(env->GetObjectClass(o), name, type);
            if (bad() || !m) return nullptr;
            va_list args; va_start(args, type); jobject r = nullptr;
            switch (std::strrchr(type, ')')[1])
            {
            case 'V': env->CallVoidMethodV(o, m, args); r = o; break;
            case 'I': r = reinterpret_cast<jobject>(intptr_t(env->CallIntMethodV(o, m, args))); break;
            default: r = env->CallObjectMethodV(o, m, args);
            }
            va_end(args);
            return bad() ? nullptr : r;
        }
        std::string text(jobject s)
        {
            std::string o; if (!s) return o;
            if (const char *t = env->GetStringUTFChars(static_cast<jstring>(s), nullptr)) { o = t; env->ReleaseStringUTFChars(static_cast<jstring>(s), t); }
            return o;
        }
    };
    static std::string lastEnds() // how the game last stopped (Android 11 and newer)
    {
        Jvm j; std::string o; if (!j.env) return o;
        jobject manager = j.call(GetAndroidApp()->activity->clazz, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;", j.env->NewStringUTF("activity"));
        jobject list = j.call(manager, "getHistoricalProcessExitReasons", "(Ljava/lang/String;II)Ljava/util/List;", nullptr, 0, 4);
        const int n = int(reinterpret_cast<intptr_t>(j.call(list, "size", "()I")));
        for (int i = 0; i < n && i < 4; ++i) o += j.text(j.call(j.call(list, "get", "(I)Ljava/lang/Object;", i), "toString", "()Ljava/lang/String;")) + "\n";
        return o;
    }
    static int post(const std::string &url, const std::vector<uint8_t> &body) // the server's answer, 0 without one
    {
        Jvm j; if (!j.env) return 0;
        jclass type = j.env->FindClass("java/net/URL"); if (j.bad() || !type) return 0;
        jobject u = j.env->NewObject(type, j.env->GetMethodID(type, "<init>", "(Ljava/lang/String;)V"), j.env->NewStringUTF(url.c_str())); if (j.bad()) return 0;
        jobject c = j.call(u, "openConnection", "()Ljava/net/URLConnection;"); if (!c) return 0;
        j.call(c, "setConnectTimeout", "(I)V", 15000); j.call(c, "setReadTimeout", "(I)V", 30000);
        j.call(c, "setRequestMethod", "(Ljava/lang/String;)V", j.env->NewStringUTF("POST"));
        j.call(c, "setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V", j.env->NewStringUTF("Content-Type"), j.env->NewStringUTF("application/octet-stream"));
        j.call(c, "setDoOutput", "(Z)V", 1); j.call(c, "setFixedLengthStreamingMode", "(I)V", jint(body.size()));
        jobject out = j.call(c, "getOutputStream", "()Ljava/io/OutputStream;"); if (!out) return 0;
        jbyteArray bytes = j.env->NewByteArray(jsize(body.size())); if (j.bad() || !bytes) return 0;
        j.env->SetByteArrayRegion(bytes, 0, jsize(body.size()), reinterpret_cast<const jbyte *>(body.data()));
        if (!j.call(out, "write", "([B)V", bytes) || !j.call(out, "close", "()V")) return 0;
        const int code = int(reinterpret_cast<intptr_t>(j.call(c, "getResponseCode", "()I")));
        j.call(c, "disconnect", "()V");
        return code;
    }
    static std::string reportServer() { const char *v = std::getenv("PS2_REPORT_URL"); return v && *v ? v : kReportServer; }
    static std::mutex sendMutex;
    static void sendReports() // on a thread: everything still waiting in files/reports
    {
        std::lock_guard lock(sendMutex); const std::string dir = rr_path::dir() + "reports/", server = reportServer(); std::vector<std::string> files;
        if (DIR *d = opendir(dir.c_str())) { while (const dirent *e = readdir(d)) if (std::string n = e->d_name; n.size() > 4 && n.substr(n.size() - 4) == ".rpt") files.push_back(n); closedir(d); }
        std::sort(files.begin(), files.end()); int left = int(files.size());
        for (const auto &f : files)
        {
            if (server.empty()) break;
            const auto d = readFile((dir + f).c_str(), 8u << 20); const int code = post(server + "/api/report", d);
            RUNTIME_LOG("[report] " << f << " " << d.size() << " bytes, answer " << code << std::endl);
            if (code == 200 || code == 400 || code == 413) { std::remove((dir + f).c_str()); --left; } // taken, or never will be
            else break;
        }
        if (reportState == 1) reportState = left ? 3 : 2;
    }
    // A crash, a freeze (ANR) or Android ending the game for memory becomes a report by itself, the next time the game
    // starts with reports on. Android keeps those ends (11 and newer), with the native crash's tombstone or the ANR's traces.
    static void crashReports() // on a thread
    {
        Jvm j; if (!j.env) return; JNIEnv *e = j.env;
        jobject manager = j.call(GetAndroidApp()->activity->clazz, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;", e->NewStringUTF("activity"));
        jobject list = j.call(manager, "getHistoricalProcessExitReasons", "(Ljava/lang/String;II)Ljava/util/List;", nullptr, 0, 8);
        if (!list) return;
        const std::string dir = rr_path::dir() + "reports/", mark = dir + "last-exit"; mkdir(dir.c_str(), 0770);
        long long seen = 0; if (FILE *f = std::fopen(mark.c_str(), "r")) { if (std::fscanf(f, "%lld", &seen) != 1) seen = 0; std::fclose(f); }
        if (!seen) seen = (long long)(std::time(nullptr) - 24 * 3600) * 1000; // first time: only the last day
        long long newest = seen; const int n = int(reinterpret_cast<intptr_t>(j.call(list, "size", "()I")));
        static const char *names[] = {"unknown", "exit", "signal", "low memory", "Java crash", "native crash", "freeze (ANR)", "start failed", "too many resources", "dependency died", "stopped by the user", "user stopped", "package updated", "other", "freezer", "package state", "?"};
        for (int i = 0; i < n; ++i)
        {
            jobject x = j.call(list, "get", "(I)Ljava/lang/Object;", i); if (!x) continue;
            jclass type = e->GetObjectClass(x);
            const int reason = e->CallIntMethod(x, e->GetMethodID(type, "getReason", "()I"));
            const long long when = e->CallLongMethod(x, e->GetMethodID(type, "getTimestamp", "()J")); if (j.bad()) continue;
            if (when <= seen || !(reason >= 3 && reason <= 8)) continue;
            newest = std::max(newest, when);
            std::string trace;
            if (jobject in = j.call(x, "getTraceInputStream", "()Ljava/io/InputStream;"))
            {
                jbyteArray buffer = e->NewByteArray(16384); std::vector<jbyte> part(16384);
                for (int got; trace.size() < 400000 && (got = e->CallIntMethod(in, e->GetMethodID(e->GetObjectClass(in), "read", "([B)I"), buffer)) > 0 && !j.bad();)
                    { e->GetByteArrayRegion(buffer, 0, got, part.data()); trace.append(reinterpret_cast<const char *>(part.data()), size_t(got)); }
                j.call(in, "close", "()V");
            }
            const std::string what = names[std::min(reason, 16)];
            std::string s = "{\"version\":" + jsonText(kVersion) + ",\"auto\":1,\"text\":" + jsonText("Otomatis: " + what) + ",\"phone\":" + jsonText(property("ro.product.manufacturer") + " " + property("ro.product.model"))
                + ",\"android\":" + jsonText(property("ro.build.version.release") + " (" + property("ro.build.version.sdk") + ")") + ",\"chip\":" + jsonText(property("ro.soc.model") + " " + property("ro.board.platform"))
                + ",\"ends\":" + jsonText(j.text(j.call(x, "toString", "()Ljava/lang/String;"))) + ",\"crash\":" + jsonText(trace.empty() ? output("logcat -b crash -d -v time 2>/dev/null", 30000) : trace);
            std::string settings; for (const char *f : {"graphics.cfg", "rumble.cfg"}) settings += std::string("[") + f + "]\n" + fileText(f) + "\n";
            s += ",\"settings\":" + jsonText(settings);
            // The game's last lines before this end (kept by main.cpp's log reader): only for the newest end, the one just before this start.
            if (static bool given = false; !given && i == 0) { given = true; const auto d = readFile((std::string(rr_path::kOld) + "prevlog.txt").c_str(), 60000); s += ",\"log\":" + jsonText({d.begin(), d.end()}); }
            s += "}";
            std::vector<uint8_t> body{'R', 'R', 'B', '1'}; const auto size = uint32_t(s.size()); for (int b = 0; b < 4; ++b) body.push_back(uint8_t(size >> 8 * b));
            body.insert(body.end(), s.begin(), s.end());
            writeFile(dir + std::to_string(when / 1000) + "-auto.rpt", body.data(), body.size());
            RUNTIME_LOG("[report] automatic report: " << what << std::endl);
        }
        if (newest != seen || access(mark.c_str(), F_OK) != 0) if (FILE *f = std::fopen(mark.c_str(), "w")) { std::fprintf(f, "%lld\n", newest); std::fclose(f); }
    }
    static bool reportsWaiting()
    {
        bool any = false; const std::string dir = rr_path::dir() + "reports/";
        if (DIR *d = opendir(dir.c_str())) { while (const dirent *e = readdir(d)) if (std::string n = e->d_name; n.size() > 4 && n.substr(n.size() - 4) == ".rpt") any = true; closedir(d); }
        return any;
    }
    static Image reportShot{};
    static void shootReport()
    {
        rlDrawRenderBatchActive(); if (reportShot.data) UnloadImage(reportShot);
        reportShot = Image{rlReadScreenPixels(int(W), int(H)), int(W), int(H), 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
        if (!reportShot.data) return;
        ImageResize(&reportShot, 1200, int(1200 * H / W)); ImageFormat(&reportShot, PIXELFORMAT_UNCOMPRESSED_R8G8B8);
        if (reportPicture.id) UnloadTexture(reportPicture);
        reportPicture = LoadTextureFromImage(reportShot); SetTextureFilter(reportPicture, TEXTURE_FILTER_BILINEAR);
    }
    static void makeReport()
    {
        const uint32_t fe = peek<uint32_t>(0x1f28fc); char t[512];
        const auto *gl = reinterpret_cast<const char *>(glGetString(GL_RENDERER)), *glv = reinterpret_cast<const char *>(glGetString(GL_VERSION));
        std::string s = "{\"version\":" + jsonText(kVersion) + ",\"text\":" + jsonText(reportText) + ",\"phone\":" + jsonText(property("ro.product.manufacturer") + " " + property("ro.product.model")) + ",\"android\":" + jsonText(property("ro.build.version.release") + " (" + property("ro.build.version.sdk") + ")")
            + ",\"chip\":" + jsonText(property("ro.soc.model") + " " + property("ro.board.platform")) + ",\"gpu\":" + jsonText(std::string(gl ? gl : "") + " / " + (glv ? glv : "")) + ",\"track\":" + jsonText(reportTrack);
        std::snprintf(t, sizeof t, ",\"screen\":\"%dx%d\",\"cores\":%ld,\"memoryMB\":%ld,\"menu\":%d,\"phase\":%d,\"raceClock\":%u,\"upSeconds\":%d", int(W), int(H), sysconf(_SC_NPROCESSORS_CONF), long(sysconf(_SC_PHYS_PAGES) / 256), fe ? peek<int16_t>(fe) : -1, peek<uint8_t>(0x1f21e4), peek<uint32_t>(0x1f22b8), int(GetTime())); s += t;
        s += ",\"samples\":[";
        for (size_t i = 0; i < samples.size(); ++i) { const auto &a = samples[i]; std::snprintf(t, sizeof t, "%s[%d,%d,%d,%d,%ld,%d]", i ? "," : "", int(a.at), a.fps, a.worst, a.heat, a.memory, a.mode); s += t; }
        s += "]"; const Image image = reportShot; reportShot = {};
        std::string settings; for (const char *n : {"graphics.cfg", "layout.cfg", "gamepad.cfg", "rumble.cfg"}) settings += std::string("[") + n + "]\n" + fileText(n) + "\n";
        reportState = 1;
        std::thread([s, settings, image] {
            std::string all = s + ",\"settings\":" + jsonText(settings) + ",\"ends\":" + jsonText(lastEnds());
            all += ",\"log\":" + jsonText(output(("logcat -d -v time --pid=" + std::to_string(getpid()) + " 2>/dev/null").c_str(), 150000)) + ",\"crash\":" + jsonText(output("logcat -b crash -d -v time 2>/dev/null", 30000)) + "}";
            int size = 0; unsigned char *png = image.data ? ExportImageToMemory(image, ".png", &size) : nullptr;
            // "RRB1", the length of the text, the text, the picture
            std::vector<uint8_t> body{'R', 'R', 'B', '1'}; const auto n = uint32_t(all.size()); for (int i = 0; i < 4; ++i) body.push_back(uint8_t(n >> 8 * i));
            body.insert(body.end(), all.begin(), all.end()); if (png && size > 0 && size < 1800000) body.insert(body.end(), png, png + size);
            if (png) RL_FREE(png);
            if (image.data) UnloadImage(image);
            const std::string dir = rr_path::dir() + "reports/"; mkdir(dir.c_str(), 0770);
            if (!writeFile(dir + std::to_string(std::time(nullptr)) + ".rpt", body.data(), body.size())) RUNTIME_ERROR("[report] cannot write" << std::endl);
            sendReports();
        }).detach();
    }
    static void closeReport() { reportPage = false; press = {}; for (auto &f : fingers) f.role = kDead; ime::hide(); }
    static void reportScreen()
    {
        feel(); publish(0); focusPage(5200); broad = 1.10f; italic = true;
        DrawRectangle(0, 0, int(W), int(H), Color{4, 4, 16, 235});
        say(indo() ? "Lapor Bug" : "Report a Bug", W / 2, 0.06f * H, 0.062f * H, kYellow, true);
        const float pw = 0.62f * H, ph = pw * H / W, x0 = W / 2 - 0.80f * H, y0 = 0.115f * H;
        if (reportPicture.id) DrawTexturePro(reportPicture, {0, 0, float(reportPicture.width), float(reportPicture.height)}, {x0, y0, pw, ph}, {0, 0}, 0, WHITE);
        DrawRectangleLinesEx({x0, y0, pw, ph}, 2, Color{170, 178, 190, 200});
        const Rectangle field{x0 + pw + 0.03f * H, y0, 1.60f * H - pw - 0.03f * H, ph};
        DrawRectangleRounded(field, 0.06f, 6, Color{6, 6, 30, 255}); DrawRectangleRoundedLinesEx(field, 0.06f, 6, 2, kYellow);
        italic = false;
        if (reportText.empty())
        {
            const auto rows = wrap(indo() ? "Apa yang salah? Ketuk di sini untuk mengetik (boleh kosong)" : "What went wrong? Tap here to type (optional)", 0.036f * H, field.width - 0.07f * H);
            for (size_t i = 0; i < rows.size(); ++i) say(rows[i].c_str(), field.x + 0.03f * H, field.y + 0.04f * H + 0.048f * H * float(i), 0.036f * H, Color{170, 176, 190, 255});
        }
        else
        {
            auto rows = wrap(reportText, 0.036f * H, field.width - 0.07f * H); const size_t from = rows.size() > 5 ? rows.size() - 5 : 0;
            for (size_t i = from; i < rows.size(); ++i) say((rows[i] + (i + 1 == rows.size() ? "_" : "")).c_str(), field.x + 0.03f * H, field.y + 0.04f * H + 0.048f * H * float(i - from), 0.036f * H, WHITE);
        }
        say(indo() ? "Yang dikirim: gambar di atas, tulisanmu, log game, tipe HP, dan pengaturan game." : "Sent: this picture, your words, the game's log, the phone's model and the game's settings.", W / 2, y0 + ph + 0.037f * H, 0.032f * H, Color{190, 196, 210, 255}, true);
        // The phone's own keyboard; it covers the lower half, so the buttons sit beside the title.
        const auto key = [&](Rectangle r, const char *t, bool bright = false) {
            r.x += 4; r.y += 4; r.width -= 8; r.height -= 8; const bool on = held(r);
            DrawRectangleRounded(r, 0.2f, 6, on || bright ? Color{255, 212, 0, 240} : Color{20, 20, 70, 235}); word(t, r.x + r.width / 2, r.y + r.height / 2, 0.042f * H, on || bright ? BLACK : WHITE, true);
            return clicked(r);
        };
        if (!ime::open) ime::show(reportText);
        if (clicked(field)) ime::show(reportText);
        if (std::string t = ime::current(); t != reportText) // printable ASCII only: the server and the game's font know no more
            { reportText.clear(); for (const char c : t) if (uint8_t(c) >= 32 && uint8_t(c) < 127 && reportText.size() < 400) reportText += c; }
        bool leave = padBack() || IsKeyPressed(KEY_BACK); const float bw = 0.36f * H, bh = 0.085f * H, by = 0.017f * H;
        if (key({0.04f * H, by, bw, bh}, indo() ? "Batal" : "Cancel")) leave = true;
        if (key({W - 0.04f * H - bw, by, bw, bh}, indo() ? "Kirim" : "Send", true)) { makeReport(); leave = true; }
        broad = 1; italic = false;
        if (leave) closeReport();
    }
    // Asked once, on the first main menu.
    static bool reportQuestion()
    {
        const uint32_t fe = peek<uint32_t>(0x1f28fc);
        if (rr_gfx::get(rr_gfx::gReportAsked) || !fe || !rr_touch::fresh(rr_touch::menu.listTime) || peek<int16_t>(fe) != 100) return false;
        feel(); publish(0); focusPage(5300); rr_touch::front = 2; rr_touch::busy = rr_touch::now(); broad = 1.10f; italic = true;
        const float wide = 1.50f * H, high = 0.62f * H; const Rectangle box{(W - wide) / 2, (H - high) / 2, wide, high};
        DrawRectangle(0, 0, int(W), int(H), Color{0, 0, 0, 130}); DrawRectangleRec(box, Color{4, 4, 10, 215}); silver(box);
        say(indo() ? "Bantu supaya game makin lancar?" : "Help make the game better?", W / 2, box.y + 0.075f * H, 0.060f * H, kYellow, true); float y = box.y + 0.165f * H;
        for (const char *t : {indo() ? "Kalau dinyalakan, ada tombol kecil di atas layar untuk melaporkan bug. Game bisa sedikit lebih berat." : "If you turn this on, a small button at the top of the screen reports bugs. The game may run slightly slower.",
             indo() ? "Log dan gambar layar hanya dikirim saat kamu menekan Kirim. Bisa diubah di Pengaturan." : "The log and a picture are sent only when you press Send. You can change this in Settings."})
            { for (const auto &r : wrap(t, 0.044f * H, wide - 0.16f * H)) { say(r.c_str(), W / 2, y, 0.044f * H, WHITE, true); y += 0.056f * H; } y += 0.014f * H; }
        const float w = 0.42f * H; const bool no = pill({W / 2 - w - 0.03f * H, box.y + high - 0.155f * H, w, 0.11f * H}, "No", false) || padBack(), yes = pill({W / 2 + 0.03f * H, box.y + high - 0.155f * H, w, 0.11f * H}, "Yes", true);
        if (yes || no) { rr_gfx::value[rr_gfx::gReport] = yes; rr_gfx::value[rr_gfx::gReportAsked] = 1; rr_gfx::save(); press.armed = false; }
        broad = 1; italic = false;
        return true;
    }
    static void reportTick(const Game &g) // every picture, before the controls
    {
        if (!reporting()) { samples.clear(); return; }
        if (static bool once = false; !once) { once = true; std::thread([] { crashReports(); sendReports(); }).detach(); }
        // No signal before: try again every two minutes while the game runs.
        if (static double retry = 0; GetTime() > retry) { retry = GetTime() + 120; if (retry > 130 && reportState != 1) std::thread([] { if (reportsWaiting()) sendReports(); }).detach(); }
        static double from = 0; static int frames = 0; static float worst = 0; const double t = GetTime();
        ++frames; worst = std::max(worst, GetFrameTime());
        if (t - from >= 1)
        {
            static const auto zones = android_overlay::findZones(); long heat = 0, pages = 0, resident = 0;
            for (const auto &z : zones) if (z.kind == 3) heat = std::max(heat, android_overlay::number(z.path));
            if (FILE *f = std::fopen("/proc/self/statm", "r")) { if (std::fscanf(f, "%ld %ld", &pages, &resident) != 2) resident = 0; std::fclose(f); }
            if (from > 0) samples.push_back({t, int(frames / (t - from) + 0.5), int(worst * 1000), int(heat / 1000), resident / 256, g.racing ? g.paused ? 2 : 1 : 0});
            if (samples.size() > 120) samples.pop_front();
            from = t; frames = 0; worst = 0;
        }
    }
    // Open test builds carry a faint mark across the middle of the screen, so a copied APK says what it is.
    static constexpr const char *kMark[] = {"OPEN TEST", "YANPEI", "POTATO RECOMP"};
    static void watermark()
    {
        const Color c{255, 255, 255, 34}; const float sizes[] = {0.080f * H, 0.052f * H, 0.052f * H}; float y = H / 2 - 0.10f * H;
        for (int i = 0; i < 3; ++i, y += sizes[i - 1] * 1.25f)
            if (font.id) word(kMark[i], W / 2, y + sizes[i] / 2, sizes[i], c, true);
            else DrawText(kMark[i], int(W / 2 - float(MeasureText(kMark[i], int(sizes[i]))) / 2), int(y), int(sizes[i]), c);
    }
    static void reportButton(const Game &g) // after everything else is drawn
    {
        if (const int s = reportState; s && !reportPage)
        {
            static int last = 0; static double at = 0; if (s != last) { last = s; at = GetTime(); }
            if (s > 1 && GetTime() - at > 4) { reportState = 0; last = 0; }
            else word(s == 1 ? (indo() ? "Mengirim laporan..." : "Sending the report...") : s == 2 ? (indo() ? "Laporan terkirim, terima kasih!" : "Report sent, thank you!") : (indo() ? "Laporan disimpan, dikirim lagi nanti." : "Report kept, it will be sent later."), W / 2, 0.115f * H, 0.042f * H, kYellow, true);
        }
        static int lastCount = 0; const int count = GetTouchPointCount(); const bool more = count > lastCount; lastCount = count;
        if (reportWanted) { reportWanted = false; shootReport(); reportText.clear(); reportTrack = g.racing ? guestText(0x228724) : ""; reportPage = true; reportSince = GetTime(); if (g.racing && !g.paused) race.pulse[kPause] = GetTime() + 0.15; return; }
        if (!reporting() || reportPage || padPage || editing || rr_touch::fresh(rr_touch::introTime)) return;
        const float x = W / 2, y = 0.042f * H, s = 0.070f * H; const Color c{255, 255, 255, uint8_t(g.racing && !g.paused ? 150 : 220)};
        for (int i = 0; more && i < count; ++i) { const Vector2 p = GetTouchPosition(i); if (std::abs(p.x - x) < 0.06f * H && p.y < 0.085f * H) { reportWanted = true; for (auto &f : fingers) f.role = kDead; press.armed = false; return; } }
        DrawCircleV({x, y}, s / 2, Color{12, 14, 20, 120});
        DrawEllipse(int(x), int(y + s * 0.06f), s * 0.15f, s * 0.21f, c); DrawCircleV({x, y - s * 0.20f}, s * 0.09f, c);
        for (int i = -1; i <= 1; ++i) for (const float d : {-1.0f, 1.0f}) DrawLineEx({x + d * s * 0.12f, y + s * (0.06f + 0.10f * float(i))}, {x + d * s * 0.29f, y + s * (0.06f + 0.16f * float(i))}, s * 0.045f, c);
    }
