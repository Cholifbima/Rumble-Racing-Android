    // local: bug reports. Included by android_touch.inl. Off until the player says yes; nothing leaves the phone before they press Send.
    // A report: a picture of the screen, what the player wrote, this app's own log, the phone's model and the game's settings.
    static constexpr const char *kVersion = "1.1.1";
    // The build, from the time this file was compiled (the whole runtime is one unit): "10.12 19:40". Shown beside the version and
    // sent with reports, so a bug is tied to the APK it was seen in while every open test APK is still 0.4.
    static std::string buildStamp()
    {
        static const std::string stamp = [] {
            static constexpr const char *kMonths[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
            const std::string d = __DATE__, t = __TIME__; int m = 0; for (int i = 0; i < 12; ++i) if (d.compare(0, 3, kMonths[i]) == 0) m = i + 1;
            char out[32]; std::snprintf(out, sizeof out, "%02d.%02d %s", std::atoi(d.c_str() + 4), m, t.substr(0, 5).c_str()); return std::string(out);
        }();
        return stamp;
    }
    static constexpr const char *kReportServer = "https://rumble-reports.potatorecomp.workers.dev"; // https address of web/reports; empty: reports stay in files/reports
    static constexpr const char *kStepsFile = "gpu_steps.log"; // the GPU test, step by step (watchGpuTest)
    static bool reportPage = false, reportWanted = false; static double reportSince = 0; static std::string reportText, reportTrack;
    // The kind of bug, chosen in the form (required), sent as "label" and in front of the words. From what reports have been about.
    static constexpr const char *kBugKinds[12][2] = {{"Performa", "Performance"}, {"Visual", "Visual"}, {"Gameplay", "Gameplay"}, {"Kontrol sentuh", "Touch controls"},
        {"Gamepad", "Gamepad"}, {"Suara", "Sound"}, {"Crash", "Crash"}, {"Macet", "Freeze"}, {"Menu", "Menus"}, {"Save", "Saves"}, {"Bahasa / teks", "Language / text"}, {"Lainnya", "Other"}};
    static int reportKind = -1; static double reportWarnAt = -10; static std::string reportWarn;
    static Texture2D reportPicture{};
    // fps counts the app's own loop (it stays at 60 when the game slows: report #83); shown counts new game pictures,
    // race the game's race frames and step their mean step (20 = 1/60 s, 40 = 1/30 s), all a second.
    struct Sample { double at; int fps, worst, heat; long memory; int mode, shown, race, step; };
    static std::deque<Sample> samples, raced; // raced: the last two minutes of racing, for a report sent from the menu (#917 came without any)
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
    static std::string soundState() // "no sound" (#722): the stream ran there, and nothing said how loud the phone was set
    {
        Jvm j; if (!j.env) return {};
        jobject audio = j.call(GetAndroidApp()->activity->clazz, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;", j.env->NewStringUTF("audio")); if (!audio) return {};
        const int loud = int(reinterpret_cast<intptr_t>(j.call(audio, "getStreamVolume", "(I)I", 3))), most = int(reinterpret_cast<intptr_t>(j.call(audio, "getStreamMaxVolume", "(I)I", 3)));
        return "[sound] media volume " + std::to_string(loud) + " of " + std::to_string(most) + "\n";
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
    // The GS capture (report.gscap, about 20 MB for two race frames) as an LZMA "alone" file, about 1.7 MB:
    // reports/<token>.cap. python: lzma.decompress(data, format=lzma.FORMAT_ALONE) (tools/gscap.py).
    static void packCapture(const std::string &token)
    {
        const auto raw = readFile(rr_path::file("report.gscap").c_str(), 64u << 20); std::remove(rr_path::file("report.gscap").c_str());
        if (raw.empty()) return;
        CLzmaEncProps p; LzmaEncProps_Init(&p); p.level = 5; p.dictSize = 4u << 20; p.writeEndMark = 0; p.numThreads = 1;
        std::vector<uint8_t> z(raw.size() + raw.size() / 2 + 4096); SizeT length = z.size(); Byte props[5]; SizeT propsSize = 5;
        if (LzmaEncode(z.data(), &length, raw.data(), raw.size(), &p, props, &propsSize, 0, nullptr, &rr_pack_make::kAlloc, &rr_pack_make::kAlloc) != SZ_OK) return;
        std::vector<uint8_t> out(props, props + 5); for (int b = 0; b < 8; ++b) out.push_back(uint8_t(uint64_t(raw.size()) >> 8 * b));
        out.insert(out.end(), z.begin(), z.begin() + length);
        const std::string dir = rr_path::dir() + "reports/"; mkdir(dir.c_str(), 0770);
        writeFile(dir + token + ".cap", out.data(), out.size());
        RUNTIME_LOG("[report] capture " << raw.size() << " bytes, packed " << out.size() << std::endl);
    }
    static void sendCaptures(const std::string &dir, const std::string &server) // after the reports: "RRC1", token, part, parts, bytes
    {
        std::vector<std::string> files;
        if (DIR *d = opendir(dir.c_str())) { while (const dirent *e = readdir(d)) if (std::string n = e->d_name; n.size() == 20 && n.substr(16) == ".cap") files.push_back(n); closedir(d); }
        for (const auto &f : files)
        {
            const auto d = readFile((dir + f).c_str(), 32u << 20); constexpr size_t kPart = 1800000;
            const uint16_t parts = uint16_t((d.size() + kPart - 1) / kPart); bool gone = d.empty() || parts > 12, ok = !gone;
            for (uint16_t i = 0; ok && i < parts; ++i)
            {
                std::vector<uint8_t> body{'R', 'R', 'C', '1'}; body.insert(body.end(), f.begin(), f.begin() + 16);
                body.push_back(uint8_t(i)); body.push_back(uint8_t(i >> 8)); body.push_back(uint8_t(parts)); body.push_back(uint8_t(parts >> 8));
                const size_t from = size_t(i) * kPart; body.insert(body.end(), d.begin() + from, d.begin() + std::min(d.size(), from + kPart));
                const int code = post(server + "/api/capture", body);
                RUNTIME_LOG("[report] " << f << " part " << i + 1 << "/" << parts << ", answer " << code << std::endl);
                if (code == 400 || code == 404 || code == 413) gone = true;
                ok = code == 200;
            }
            if (ok || gone) std::remove((dir + f).c_str());
            else break;
        }
    }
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
        if (!left && !server.empty()) sendCaptures(dir, server);
        if (reportState == 1) reportState = left ? 3 : 2;
    }
    // A crash, a freeze (ANR) or Android ending the game for memory becomes a report by itself, the next time the game
    static std::string readable(const std::string &t) // the printable runs of a binary tombstone, one per line
    {
        std::string o; bool gap = false;
        for (const unsigned char c : t)
            if (c >= 0x20 && c < 0x7f) { if (gap && !o.empty()) o += '\n'; o += char(c); gap = false; }
            else if (c == '\n' || c == '\t') { o += char(c); gap = false; }
            else gap = true;
        return o;
    }
    static std::string base64(const std::string &t)
    {
        static const char *k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"; std::string o;
        for (size_t i = 0; i < t.size(); i += 3)
        {
            const uint32_t n = uint32_t(uint8_t(t[i])) << 16 | (i + 1 < t.size() ? uint32_t(uint8_t(t[i + 1])) << 8 : 0) | (i + 2 < t.size() ? uint8_t(t[i + 2]) : 0);
            o += k[n >> 18 & 63]; o += k[n >> 12 & 63]; o += i + 1 < t.size() ? k[n >> 6 & 63] : '='; o += i + 2 < t.size() ? k[n & 63] : '=';
        }
        return o;
    }
    // Reports by themselves that mostly repeat (closed for memory, the picture standing still: 165 of the first 302, from some 60
    // kinds of phone) go once a version from each phone; a crash or an ANR always goes. Kept in reports/auto-sent.
    static bool firstOfVersion(const std::string &kind)
    {
        static std::mutex one; std::lock_guard lock(one);
        const std::string at = rr_path::dir() + "reports/auto-sent", line = std::string(kVersion) + " " + kind + "\n";
        const auto d = readFile(at.c_str(), 20000);
        if (std::string(d.begin(), d.end()).find(line) != std::string::npos) return false;
        mkdir((rr_path::dir() + "reports/").c_str(), 0770);
        if (FILE *f = std::fopen(at.c_str(), "a")) { std::fputs(line.c_str(), f); std::fclose(f); }
        return true;
    }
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
            if (const int importance = e->CallIntMethod(x, e->GetMethodID(type, "getImportance", "()I")); j.bad() || (reason == 3 && importance > 200)) continue; // Android made room while the game was in the background (#261, #266, #271): no crash
            if (reason == 3 && !firstOfVersion("memory")) { RUNTIME_LOG("[report] closed for memory again: no new report" << std::endl); continue; }
            std::string trace;
            if (jobject in = j.call(x, "getTraceInputStream", "()Ljava/io/InputStream;"))
            {
                jbyteArray buffer = e->NewByteArray(16384); std::vector<jbyte> part(16384);
                for (int got; trace.size() < 400000 && (got = e->CallIntMethod(in, e->GetMethodID(e->GetObjectClass(in), "read", "([B)I"), buffer)) > 0 && !j.bad();)
                    { e->GetByteArrayRegion(buffer, 0, got, part.data()); trace.append(reinterpret_cast<const char *>(part.data()), size_t(got)); }
                j.call(in, "close", "()V");
            }
            const std::string what = names[std::min(reason, 16)];
            std::string s = "{\"version\":" + jsonText(kVersion) + ",\"build\":" + jsonText(buildStamp()) + ",\"auto\":1,\"text\":" + jsonText("Otomatis: " + what) + ",\"phone\":" + jsonText(property("ro.product.manufacturer") + " " + property("ro.product.model"))
                + ",\"android\":" + jsonText(property("ro.build.version.release") + " (" + property("ro.build.version.sdk") + ")") + ",\"chip\":" + jsonText(property("ro.soc.model") + " " + property("ro.board.platform"))
                + ",\"ends\":" + jsonText(j.text(j.call(x, "toString", "()Ljava/lang/String;"))) + ",\"crash\":" + jsonText(trace.empty() ? output("logcat -b crash -d -v time 2>/dev/null", 30000) : readable(trace));
            // A native crash's tombstone is protobuf: as text its addresses are lost, so the bytes go too (tools/tomb.py).
            if (!trace.empty() && readable(trace).size() != trace.size()) s += ",\"crash_b64\":\"" + base64(trace) + "\"";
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
        std::string s = "{\"version\":" + jsonText(kVersion) + ",\"build\":" + jsonText(buildStamp()) + ",\"label\":" + jsonText(reportKind >= 0 ? kBugKinds[reportKind][1] : "") + ",\"text\":" + jsonText((reportKind >= 0 ? std::string("[") + kBugKinds[reportKind][1] + "] " : std::string()) + reportText) + ",\"phone\":" + jsonText(property("ro.product.manufacturer") + " " + property("ro.product.model")) + ",\"android\":" + jsonText(property("ro.build.version.release") + " (" + property("ro.build.version.sdk") + ")")
            + ",\"chip\":" + jsonText(property("ro.soc.model") + " " + property("ro.board.platform")) + ",\"gpu\":" + jsonText(std::string(gl ? gl : "") + " / " + (glv ? glv : "")) + ",\"track\":" + jsonText(reportTrack);
        std::snprintf(t, sizeof t, ",\"screen\":\"%dx%d\",\"cores\":%ld,\"memoryMB\":%ld,\"menu\":%d,\"phase\":%d,\"raceClock\":%u,\"upSeconds\":%d", int(W), int(H), sysconf(_SC_NPROCESSORS_CONF), long(sysconf(_SC_PHYS_PAGES) / 256), fe ? peek<int16_t>(fe) : -1, peek<uint8_t>(0x1f21e4), peek<uint32_t>(0x1f22b8), int(GetTime())); s += t;
        s += ",\"samples\":[";
        std::vector<Sample> sent; for (const auto &a : raced) if (samples.empty() || a.at < samples.front().at) sent.push_back(a);
        sent.insert(sent.end(), samples.begin(), samples.end());
        for (size_t i = 0; i < sent.size(); ++i) { const auto &a = sent[i]; std::snprintf(t, sizeof t, "%s[%d,%d,%d,%d,%ld,%d,%d,%d,%d]", i ? "," : "", int(a.at), a.fps, a.worst, a.heat, a.memory, a.mode, a.shown, a.race, a.step); s += t; }
        s += "]"; const Image image = reportShot; reportShot = {};
        // Visual: the GS capture taken when the form opened goes too, after the report (sendReports), joined by a token.
        std::string capture;
        if (reportKind == 1 && rr_touch::captureDone)
        {
            std::random_device rd; std::snprintf(t, sizeof t, "%08x%08x", unsigned(rd()), unsigned(rd())); capture = t;
            s += ",\"capture\":\"" + capture + "\"";
        }
        std::string settings; for (const char *n : {"graphics.cfg", "layout.cfg", "gamepad.cfg", "rumble.cfg", "gpu.cfg"}) settings += std::string("[") + n + "]\n" + fileText(n) + "\n";
        reportState = 1;
        std::thread([s, settings, image, capture] {
            std::string all = s + ",\"settings\":" + jsonText(settings) + ",\"ends\":" + jsonText(lastEnds()) + ",\"game\":" + jsonText(soundState() + rr_touch::gameLines());
            { const auto d = readFile((rr_path::dir() + kStepsFile).c_str(), 60000); if (!d.empty()) all += ",\"steps\":" + jsonText(std::string(d.begin(), d.end())); }
            all += ",\"log\":" + jsonText(output(("logcat -d -v time --pid=" + std::to_string(getpid()) + " 2>/dev/null | grep -v -e BLASTBufferQueue -e 'Input event delivered' -e 'Input routeing'").c_str(), 150000)) + ",\"crash\":" + jsonText(output("logcat -b crash -d -v time 2>/dev/null", 30000)) + "}";
            // A JPEG: a race picture is 100 to 250 KB so, 1 MB as a PNG (the reports' database was full after 800). Made in memory: raylib's ExportImage puts
            // the app's own folder before every path on Android, so in 1.0.6 the file was never there and reports came without a picture.
            std::vector<uint8_t> shot;
            if (image.data && image.format == PIXELFORMAT_UNCOMPRESSED_R8G8B8)
                stbi_write_jpg_to_func([](void *to, void *part, int n) { auto *v = static_cast<std::vector<uint8_t> *>(to); v->insert(v->end(), static_cast<uint8_t *>(part), static_cast<uint8_t *>(part) + n); }, &shot, image.width, image.height, 3, image.data, 90);
            if (image.data && shot.empty()) { int size = 0; if (unsigned char *png = ExportImageToMemory(image, ".png", &size)) { shot.assign(png, png + size); RL_FREE(png); } }
            RUNTIME_LOG("[report] picture " << image.width << "x" << image.height << ", " << shot.size() << " bytes" << std::endl);
            // "RRB1", the length of the text, the text, the picture
            std::vector<uint8_t> body{'R', 'R', 'B', '1'}; const auto n = uint32_t(all.size()); for (int i = 0; i < 4; ++i) body.push_back(uint8_t(n >> 8 * i));
            body.insert(body.end(), all.begin(), all.end()); if (shot.size() < 1800000) body.insert(body.end(), shot.begin(), shot.end());
            if (image.data) UnloadImage(image);
            const std::string dir = rr_path::dir() + "reports/"; mkdir(dir.c_str(), 0770);
            if (!writeFile(dir + std::to_string(std::time(nullptr)) + ".rpt", body.data(), body.size())) RUNTIME_ERROR("[report] cannot write" << std::endl);
            if (!capture.empty()) packCapture(capture);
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
            const auto rows = wrap(indo() ? "Apa yang salah? Ketuk di sini untuk mengetik. Wajib, jelaskan detailnya: apa yang terjadi, di mana, dan kapan." : "What went wrong? Tap here to type. Required: say what happened, where and when.", 0.036f * H, field.width - 0.07f * H);
            for (size_t i = 0; i < rows.size(); ++i) say(rows[i].c_str(), field.x + 0.03f * H, field.y + 0.04f * H + 0.048f * H * float(i), 0.036f * H, Color{170, 176, 190, 255});
        }
        else
        {
            auto rows = wrap(reportText, 0.036f * H, field.width - 0.07f * H); const size_t from = rows.size() > 5 ? rows.size() - 5 : 0;
            for (size_t i = from; i < rows.size(); ++i) say((rows[i] + (i + 1 == rows.size() ? "_" : "")).c_str(), field.x + 0.03f * H, field.y + 0.04f * H + 0.048f * H * float(i - from), 0.036f * H, WHITE);
        }
        say(reportKind == 1 && rr_touch::captureDone ? (indo() ? "Yang dikirim: gambar di atas, tulisanmu, log game, tipe HP, pengaturan, dan rekaman 2 frame gambar game (~1 MB)." : "Sent: this picture, your words, the game's log, the phone's model, the settings and 2 frames of the game's drawing (~1 MB).")
            : indo() ? "Yang dikirim: gambar di atas, tulisanmu, log game, tipe HP, dan pengaturan game." : "Sent: this picture, your words, the game's log, the phone's model and the game's settings.", W / 2, y0 + ph + 0.037f * H, 0.032f * H, Color{190, 196, 210, 255}, true);
        // The phone's own keyboard; it covers the lower half, so the buttons sit beside the title.
        const auto key = [&](Rectangle r, const char *t, bool bright = false) {
            r.x += 4; r.y += 4; r.width -= 8; r.height -= 8; const bool on = held(r);
            DrawRectangleRounded(r, 0.2f, 6, on || bright ? Color{255, 212, 0, 240} : Color{20, 20, 70, 235}); word(t, r.x + r.width / 2, r.y + r.height / 2, 0.042f * H, on || bright ? BLACK : WHITE, true);
            return clicked(r);
        };
        if (clicked(field)) ime::show(reportText); // the keyboard only when the field is tapped (it covers the kinds below)
        { // the kind of bug: required
            const float ky = y0 + ph + 0.085f * H, kw = 0.262f * H, kh = 0.078f * H, gap = 0.014f * H, kx = W / 2 - (kw * 6 + gap * 5) / 2;
            say(indo() ? "Jenis bug (wajib pilih satu):" : "Kind of bug (pick one):", kx, ky + 0.02f * H, 0.036f * H, reportKind < 0 ? kYellow : Color{190, 196, 210, 255});
            for (int i = 0; i < 12; ++i)
            {
                const Rectangle r{kx + (kw + gap) * float(i % 6), ky + 0.055f * H + (kh + gap) * float(i / 6), kw, kh}; const bool on = reportKind == i;
                DrawRectangleRounded(r, 0.3f, 6, on ? Color{255, 212, 0, 240} : held(r) ? Color{40, 40, 110, 240} : Color{14, 14, 50, 235}); DrawRectangleRoundedLinesEx(r, 0.3f, 6, 2, on ? kYellow : Color{150, 156, 170, 160});
                const char *t = kBugKinds[i][indo() ? 0 : 1]; float size = 0.034f * H; if (const float w = wordWidth(t, size); w > kw - 0.02f * H) size *= (kw - 0.02f * H) / w;
                word(t, r.x + kw / 2, r.y + kh / 2, size, on ? BLACK : WHITE, true);
                if (clicked(r)) reportKind = i;
            }
            if (GetTime() - reportWarnAt < 3) say(reportWarn.c_str(), W / 2, ky + 0.055f * H + (kh + gap) * 2 + 0.03f * H, 0.038f * H, Color{255, 110, 90, 255}, true);
        }
        if (std::string t = ime::current(); t != reportText) // printable ASCII only: the server and the game's font know no more
            { reportText.clear(); for (char c : t) { if (c == '\n' || c == '\r' || c == '\t') c = ' '; /* a pasted text stays readable */ if (uint8_t(c) >= 32 && uint8_t(c) < 127 && reportText.size() < 400 && (c != ' ' || reportText.empty() || reportText.back() != ' ')) reportText += c; } }
        bool leave = padBack() || backKey(); const float bw = 0.36f * H, bh = 0.085f * H, by = 0.017f * H;
        if (key({0.04f * H, by, bw, bh}, indo() ? "Batal" : "Cancel")) leave = true;
        const size_t letters = size_t(std::count_if(reportText.begin(), reportText.end(), [](char c) { return c != ' '; })); const bool ready = reportKind >= 0 && letters >= 10;
        if (key({W - 0.04f * H - bw, by, bw, bh}, indo() ? "Kirim" : "Send", ready))
        {
            if (ready) { makeReport(); leave = true; }
            else { reportWarn = reportKind < 0 ? (indo() ? "Pilih jenis bug dulu." : "Pick the kind of bug first.") : (indo() ? "Tulis detail bugnya dulu (minimal 10 huruf)." : "Describe the bug first (10 letters at least)."); reportWarnAt = GetTime(); ime::hide(); }
        }
        broad = 1; italic = false;
        if (leave) closeReport();
    }
    // Asked once, on the first main menu.
    static bool reportQuestion()
    {
        const uint32_t fe = peek<uint32_t>(0x1f28fc);
        // Asked over the opening screen (a phone that stops right after it, as a PowerVR GE8320 did, never reached the menu), else in the main menu.
        if (rr_gfx::get(rr_gfx::gReportAsked)) return false;
        if (!rr_touch::fresh(rr_touch::introTime) && (!fe || !rr_touch::fresh(rr_touch::menu.listTime) || peek<int16_t>(fe) != 100)) return false;
        feel(); publish(0); focusPage(5300); rr_touch::front = 2; rr_touch::busy = rr_touch::now(); broad = 1.10f; italic = true;
        const float wide = 1.50f * H, high = 0.62f * H; const Rectangle box{(W - wide) / 2, (H - high) / 2, wide, high};
        DrawRectangle(0, 0, int(W), int(H), Color{0, 0, 0, 130}); DrawRectangleRec(box, Color{4, 4, 10, 215}); silver(box);
        say(indo() ? "Bantu supaya game makin lancar?" : "Help make the game better?", W / 2, box.y + 0.075f * H, 0.060f * H, kYellow, true); float y = box.y + 0.165f * H;
        for (const char *t : {indo() ? "Kalau dinyalakan, ada tombol kecil di atas layar untuk melaporkan bug. Game bisa sedikit lebih berat." : "If you turn this on, a small button at the top of the screen reports bugs. The game may run slightly slower.",
             indo() ? "Log dikirim saat kamu menekan Kirim, atau sendiri kalau game crash atau macet. Bisa diubah di Pengaturan." : "The log is sent when you press Send, or by itself if the game crashes or freezes. You can change this in Settings."})
            { for (const auto &r : wrap(t, 0.044f * H, wide - 0.16f * H)) { say(r.c_str(), W / 2, y, 0.044f * H, WHITE, true); y += 0.056f * H; } y += 0.014f * H; }
        const float w = 0.42f * H; const bool no = pill({W / 2 - w - 0.03f * H, box.y + high - 0.155f * H, w, 0.11f * H}, "No", false) || padBack(), yes = pill({W / 2 + 0.03f * H, box.y + high - 0.155f * H, w, 0.11f * H}, "Yes", true);
        if (yes || no) { rr_gfx::value[rr_gfx::gReport] = yes; rr_gfx::value[rr_gfx::gReportAsked] = 1; rr_gfx::save(); press.armed = false; }
        broad = 1; italic = false;
        return true;
    }
    // A freeze Android does not end (the picture stops, the player closes the game) left no report: the button is drawn by the
    // stuck thread. A watcher on its own thread sees the pictures stop and sends one by itself, with where the drawing thread stands.
    static std::atomic<double> lastPicture{0}; static pthread_t pictureThread{}; static std::string gpuName;
    static uint64_t stuckAt[40]; static std::atomic<int> stuckCount{-1};
    static double steadySeconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
    static void onStuckSignal(int, siginfo_t *, void *context) // on the drawing thread: its pc, lr and frame chain (arm64)
    {
        int n = 0;
#if defined(__aarch64__)
        const auto &m = static_cast<ucontext_t *>(context)->uc_mcontext;
        stuckAt[n++] = m.pc; stuckAt[n++] = m.regs[30];
        for (uint64_t fp = m.regs[29]; fp && !(fp & 7) && n < 16; ) { const uint64_t *f = reinterpret_cast<const uint64_t *>(fp); const uint64_t next = f[0]; stuckAt[n++] = f[1]; if (next <= fp || next - fp > (1u << 20)) break; fp = next; }
#else
        (void)context;
#endif
        stuckCount = n;
    }
    static std::string stuckOne(pid_t tid) // where one thread of this app stands
    {
        stuckCount = -1;
        if (syscall(SYS_tgkill, getpid(), tid, SIGUSR2) != 0) return "";
        for (int i = 0; i < 50 && stuckCount < 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        std::string o; char line[400];
        for (int i = 0; i < stuckCount; ++i)
        {
            Dl_info d{}; const auto pc = stuckAt[i];
            if (dladdr(reinterpret_cast<void *>(pc), &d) && d.dli_fname) { const char *file = std::strrchr(d.dli_fname, '/'); std::snprintf(line, sizeof line, "#%02d %s+0x%llx %s\n", i, file ? file + 1 : d.dli_fname, (unsigned long long)(pc - uint64_t(d.dli_fbase)), d.dli_sname ? d.dli_sname : ""); }
            else std::snprintf(line, sizeof line, "#%02d 0x%llx\n", i, (unsigned long long)pc);
            o += line;
        }
        return stuckCount < 0 ? "no answer\n" : o;
    }
    static std::string stuckWhere() // every thread of this app (but this one): its name, then where it stands
    {
        struct sigaction a{}; a.sa_sigaction = onStuckSignal; a.sa_flags = SA_SIGINFO | SA_RESTART; sigaction(SIGUSR2, &a, nullptr);
        std::string o; const pid_t self = pid_t(syscall(SYS_gettid)), drawing = pthread_gettid_np(pictureThread);
        if (DIR *d = opendir("/proc/self/task"))
        {
            while (const dirent *e = readdir(d))
            {
                const pid_t tid = pid_t(std::atoi(e->d_name)); if (tid <= 0 || tid == self) continue;
                const auto c = readFile(("/proc/self/task/" + std::to_string(tid) + "/comm").c_str(), 64); std::string name(c.begin(), c.end()); while (!name.empty() && name.back() == '\n') name.pop_back();
                o += "--- " + std::to_string(tid) + " " + name + (tid == drawing ? " (drawing)" : "") + "\n" + stuckOne(tid);
                if (o.size() > 120000) break;
            }
            closedir(d);
        }
        return o;
    }
    // GPU test (PowerVR depth steps): a step that stops the GPU is written to gpu_steps.log with its log lines, and the app
    // opens itself again at the next step, so the player does not close and open it for every step. When a step runs a
    // minute the test is over without a word; when the last one stopped too, the player is asked for a report (with the file as "steps").
    static std::atomic<int> gpuTest{0}; // 2 every step stopped: asking for the report; 3 over
    static void appendSteps(const std::string &text)
    {
        if (FILE *f = std::fopen((rr_path::dir() + kStepsFile).c_str(), "a")) { std::fputs(text.c_str(), f); std::fclose(f); }
    }
    static std::string lastLines(const std::string &all, int n)
    {
        size_t at = all.size(); for (int i = 0; i <= n && at > 0; ++i) { const size_t k = all.rfind(char(10), at - 1); if (k == std::string::npos) { at = 0; break; } at = k; }
        return all.substr(at ? at + 1 : 0);
    }
    static void openAgain() // a new start of the app: the activity again, from a clean process
    {
        android_app *app = GetAndroidApp(); JavaVM *vm = app ? app->activity->vm : nullptr; JNIEnv *env = nullptr;
        if (vm && vm->AttachCurrentThread(&env, nullptr) == JNI_OK)
        {
            const auto clear = [&] { if (env->ExceptionCheck()) env->ExceptionClear(); };
            jobject act = app->activity->clazz; jclass ac = env->GetObjectClass(act);
            jobject pm = env->CallObjectMethod(act, env->GetMethodID(ac, "getPackageManager", "()Landroid/content/pm/PackageManager;")); clear();
            jobject pkg = env->CallObjectMethod(act, env->GetMethodID(ac, "getPackageName", "()Ljava/lang/String;")); clear();
            jobject intent = pm && pkg ? env->CallObjectMethod(pm, env->GetMethodID(env->GetObjectClass(pm), "getLaunchIntentForPackage", "(Ljava/lang/String;)Landroid/content/Intent;"), pkg) : nullptr; clear();
            if (intent)
            {
                env->CallObjectMethod(intent, env->GetMethodID(env->GetObjectClass(intent), "addFlags", "(I)Landroid/content/Intent;"), jint(0x10000000 | 0x00008000)); clear(); // new task, clear task
                // An alarm a moment later as well, in case the start below is lost with the process.
                jclass pic = env->FindClass("android/app/PendingIntent"); clear();
                jobject pi = pic ? env->CallStaticObjectMethod(pic, env->GetStaticMethodID(pic, "getActivity", "(Landroid/content/Context;ILandroid/content/Intent;I)Landroid/app/PendingIntent;"), act, jint(77), intent, jint(0x04000000 | 0x10000000)) : nullptr; clear();
                jobject am = env->CallObjectMethod(act, env->GetMethodID(ac, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;"), env->NewStringUTF("alarm")); clear();
                const jlong when = jlong(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()) + 1500;
                if (am && pi) { env->CallVoidMethod(am, env->GetMethodID(env->GetObjectClass(am), "set", "(IJLandroid/app/PendingIntent;)V"), jint(1), when, pi); clear(); }
                env->CallVoidMethod(act, env->GetMethodID(ac, "startActivity", "(Landroid/content/Intent;)V"), intent); clear();
            }
        }
        std::_Exit(0);
    }
    static void watchGpuTest(int &moving)
    {
        const int step = hw_share::gpuStep.load();
        if (step < 0) return;
        const auto bytes = readFile((rr_path::dir() + kStepsFile).c_str(), 200000); const std::string have(bytes.begin(), bytes.end());
        if (const int next = hw_share::ladderNext.load(); next >= 0)
        {
            if (gpuTest) return;
            std::this_thread::sleep_for(std::chrono::seconds(2)); // the notes of the stop reach the log first
            static constexpr const char *kDepth[] = {"24-bit depth", "32-bit float depth", "16-bit depth, no stencil", "no depth", "without 1a0 1c0 1ac", "without 1a0", "without 1c0", "without 1ac", "no picture reads", "probes", "each pass submitted", "probe signals only"};
            appendSteps("== step " + std::to_string(step) + " (" + kDepth[std::clamp(step, 0, 11)] + "): GPU stopped ==\n" + lastLines(rr_touch::gameLines(), 40));
            if (next <= 11) { RUNTIME_LOG("[gs] GPU test: opening again at step " << next << std::endl); openAgain(); }
            appendSteps("== every step stopped ==\nfinished\n"); gpuTest = 2; return;
        }
        // A test going on (the file is there, not finished): a minute of new pictures at this step ends it.
        const bool running = !gpuTest && !have.empty() && !(have.size() >= 9 && have.compare(have.size() - 9, 9, "finished\n") == 0);
        hw_share::testRunning = running;
        if (!running) return;
        const uint32_t shown = rr_touch::gameShown;
        if (shown && rr_touch::now() - shown < 1500) ++moving;
        if (moving >= 60) { appendSteps("== step " + std::to_string(step) + ": runs (a minute of pictures) ==\nfinished\n"); gpuTest = 3; RUNTIME_LOG("[gs] GPU test: step " << step << " runs" << std::endl); }
    }
    static void watchPictures() // on its own thread, for the whole run
    {
        int moving = 0;
        // PS2_WATCH=seconds (rumble.cfg) shortens both limits, to try this out. One report a run at most.
        static const double limit = [] { const char *v = std::getenv("PS2_WATCH"); return v && *v ? std::atof(v) : 15.0; }();
        for (bool told = false;;)
        {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            watchGpuTest(moving);
            // The time away from the screen is no standstill: count from the return (#240, #236, #231, #226: the watch looked between
            // the return and the first picture, and reported the whole time away as a freeze). backAt is read after away. The
            // same for the time without the focus (#228, #239, #243, #245, #249, #253): the notification shade for 8 s also
            // turned shared pictures off for good, so such a gpu.cfg of 1.0 is not believed any more (sure=1, gs_hw_backend.inl).
            const bool away = rr_touch::away || rr_touch::covered || rr_touch::windowless; const uint32_t backAt = rr_touch::backAt;
            const double sinceBack = backAt ? (rr_touch::now() - backAt) / 1000.0 : 1e9;
            const double still = std::min(steadySeconds() - lastPicture.load(), sinceBack);
            // The loop may still run while the game's own picture stays old: the GPU never says it finished one.
            const uint32_t shown = rr_touch::gameShown; const double gameStill = shown ? std::min((rr_touch::now() - shown) / 1000.0, sinceBack) : 0;
            // A stalled GPU with shared pictures: keep them off from the next start, and ask the player to start again.
            // Not while the app is away or just back: the screen turned off and on again also stops the pictures for a while
            // (seen on a Samsung test phone: gpu.cfg written after the screen woke).
            // And only with a picture the GPU really has not finished: the owner's Adreno 710 (#379) stood still for 15 s with the
            // GPU idle, and lost the fast way for good: 9 MB copied through the CPU for every frame, 92 MB more memory.
            if (!rr_touch::settling() && (still >= limit || gameStill >= 8) && ((rr_touch::sharedOn && hw_share::stalled()) || rr_touch::gpuSafe == 1))
            {
                { const std::string at = rr_path::file(rr_touch::kGpuFile); std::string keep; // the other lines (drop=) stay
                  if (FILE *f = std::fopen(at.c_str(), "r")) { char line[300]; while (std::fgets(line, sizeof line, f)) if (std::strncmp(line, "shared=", 7) && std::strncmp(line, "sure=", 5) && std::strncmp(line, "real=", 5)) keep += line; std::fclose(f); }
                  if (FILE *f = std::fopen(at.c_str(), "w")) { std::fputs("shared=0\nsure=2\nreal=1\n", f); std::fputs(keep.c_str(), f); std::fclose(f); } }
                if (rr_touch::gpuSafe != 2) RUNTIME_LOG("[gs] the picture stays still: shared pictures off from the next start" << std::endl);
                rr_touch::sharedOn = false; rr_touch::gpuSafe = 2;
            }
            // A shorter stop leaves a note only (#756: one picture every 10 s for a minute, #747: none for 6 s; nothing said where they stood).
            if (static int notes = 0; notes < 3 && !away && !rr_touch::covered && gameStill >= 4 && gameStill < 5.5)
            {
                ++notes; std::string short_; int frame = 0; bool skip = false;
                std::istringstream all(stuckWhere());
                for (std::string l; std::getline(all, l) && short_.size() < 5000;)
                {
                    if (l.rfind("--- ", 0) == 0) { frame = 0; skip = false; for (const char *n : {" Jit", " Final", " Referen", " HeapTask", " binder", " Signal", " ADB", " perfetto", " Profile", " hwui"}) skip = skip || l.find(n) != std::string::npos; }
                    if (!skip && frame++ < 5) short_ += "[stall] " + l + "\n"; // every line with the tag: reports keep only those
                }
                std::string ee; { std::istringstream lines(rr_touch::eeState ? rr_touch::eeState() : std::string()); int n = 0; for (std::string l; std::getline(lines, l) && n++ < 16;) ee += "[stall] " + l + "\n"; }
                RUNTIME_LOG("[stall] no new game picture for " << int(gameStill) << " s; gpu fence " << rr_touch::gpuDone.load() << " of " << rr_touch::gpuSent.load() << "\n" << ee << short_ << std::flush);
            }
            if (told || away || rr_touch::away || rr_touch::covered || (still < limit && gameStill < limit + 10) || !reporting() || hw_share::ladderNext >= 0) continue;
            told = true;
            const std::string where = (rr_touch::eeState ? "=== game (EE) ===\n" + rr_touch::eeState() : std::string()) + stuckWhere();
            const std::string what = still >= limit ? "gambar berhenti " + std::to_string(int(still)) + " detik" : "gambar game tidak berganti " + std::to_string(int(gameStill)) + " detik";
            RUNTIME_LOG("[watch] " << what << "; gpu fence " << rr_touch::gpuDone.load() << " of " << rr_touch::gpuSent.load() << "; the drawing thread is at:\n" << where << std::flush);
            if (!firstOfVersion("picture")) { RUNTIME_LOG("[report] the picture stood still again: no new report" << std::endl); continue; }
            std::string s = "{\"version\":" + jsonText(kVersion) + ",\"build\":" + jsonText(buildStamp()) + ",\"auto\":1,\"text\":" + jsonText("Otomatis: " + what)
                + ",\"phone\":" + jsonText(property("ro.product.manufacturer") + " " + property("ro.product.model")) + ",\"android\":" + jsonText(property("ro.build.version.release") + " (" + property("ro.build.version.sdk") + ")")
                + ",\"chip\":" + jsonText(property("ro.soc.model") + " " + property("ro.board.platform")) + ",\"gpu\":" + jsonText(gpuName) + ",\"memoryMB\":" + std::to_string(long(sysconf(_SC_PHYS_PAGES) / 256));
            std::string settings; for (const char *n : {"graphics.cfg", "rumble.cfg", "gpu.cfg"}) settings += std::string("[") + n + "]\n" + fileText(n) + "\n";
            s += ",\"settings\":" + jsonText(settings) + ",\"ends\":" + jsonText(lastEnds()) + ",\"crash\":" + jsonText(where) + ",\"game\":" + jsonText(rr_touch::gameLines())
                + ",\"log\":" + jsonText(output(("logcat -d -v time --pid=" + std::to_string(getpid()) + " 2>/dev/null | grep -v -e BLASTBufferQueue -e 'Input event delivered' -e 'Input routeing'").c_str(), 150000)) + "}";
            std::vector<uint8_t> body{'R', 'R', 'B', '1'}; const auto size = uint32_t(s.size()); for (int b = 0; b < 4; ++b) body.push_back(uint8_t(size >> 8 * b));
            body.insert(body.end(), s.begin(), s.end());
            const std::string dir = rr_path::dir() + "reports/"; mkdir(dir.c_str(), 0770);
            if (writeFile(dir + std::to_string(std::time(nullptr)) + "-freeze.rpt", body.data(), body.size())) sendReports();
        }
    }
    static void reportTick(const Game &g) // every picture, before the controls
    {
        lastPicture = steadySeconds();
        if (static bool once = false; !once)
        {
            once = true; pictureThread = pthread_self();
            const auto *gl = reinterpret_cast<const char *>(glGetString(GL_RENDERER)), *glv = reinterpret_cast<const char *>(glGetString(GL_VERSION));
            gpuName = std::string(gl ? gl : "") + " / " + (glv ? glv : "");
            std::thread(watchPictures).detach();
        }
        if (!reporting()) { samples.clear(); raced.clear(); return; }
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
            const int shown = android_display::newPictures.exchange(0), race = rr_touch::raceFrames.exchange(0), steps = rr_touch::raceSteps.exchange(0);
            if (from > 0) samples.push_back({t, int(frames / (t - from) + 0.5), int(worst * 1000), int(heat / 1000), resident / 256, g.racing ? g.paused ? 2 : 1 : 0,
                int(shown / (t - from) + 0.5), int(race / (t - from) + 0.5), race ? steps / race : 0});
            if (samples.size() > 120) samples.pop_front();
            if (!samples.empty() && samples.back().mode == 1) { raced.push_back(samples.back()); if (raced.size() > 120) raced.pop_front(); }
            if (static const bool tell = std::getenv("PS2_TEST_SHOWN") != nullptr; tell && from > 0 && g.racing) std::fprintf(stderr, "[shown] loop %d, new pictures %d, race frames %d, longest %d ms%c", samples.back().fps, samples.back().shown, samples.back().race, samples.back().worst, 10);
            from = t; frames = 0; worst = 0;
        }
    }
    // Open test builds carry a faint mark across the middle of the screen, so a copied APK says what it is.
    static constexpr const char *kMark[] = {"OPEN TEST", "YANPEI", "POTATO RECOMP"};
    static void watermark()
    {
        const Color c{255, 255, 255, 34}; const float sizes[] = {0.080f * H, 0.052f * H, 0.052f * H}; float y = H / 2 - 0.10f * H;
        for (int i = 0; i < 3 && false; ++i, y += sizes[i - 1] * 1.25f) // releases carry no mark
            if (font.id) word(kMark[i], W / 2, y + sizes[i] / 2, sizes[i], c, true);
            else DrawText(kMark[i], int(W / 2 - float(MeasureText(kMark[i], int(sizes[i]))) / 2), int(y), int(sizes[i]), c);
        // The version, always (not hidden before the release): top left, right of where the small FPS counter sits (android_overlay).
        // Not over the gamepad and layout pages, whose titles sit there.
        if (padPage || editing || !rr_gfx::get(rr_gfx::gVersion)) return;
        const int small = std::max(16, int(H) / 40), vx = int(H) / 11 + MeasureText("FPS 60", small) + small, vy = int(H) / 60;
        const std::string v = std::string("v") + kVersion + "  " + buildStamp(); const int vw = MeasureText(v.c_str(), small);
        DrawRectangleRounded({float(vx - small / 2), float(vy), float(vw + small), float(small + small / 2)}, 0.4f, 6, Color{0, 0, 0, 90});
        DrawText(v.c_str(), vx, vy + small / 4, small, Color{235, 235, 235, 200});
    }
    // Over everything else, and alone: the note used to be drawn after the menu behind it, whose feel() had already taken the
    // finger's release, so its buttons never worked (#263). The GPU test that finds a step that runs no longer tells the player.
    static bool gpuNote()
    {
        const bool none = gpuTest == 2; // no way of drawing runs on this GPU
        const uint32_t shown = rr_touch::gameShown;
        if (!none && (hw_share::ladderNext >= 0 || rr_touch::gpuSafe != 2 || (shown && rr_touch::now() - shown < 3000))) return false; // ladderNext: the app opens itself again
        feel(); publish(0); focusPage(5400); broad = 1; italic = false;
        const float wide = 1.30f * H, high = 0.50f * H; const Rectangle box{(W - wide) / 2, (H - high) / 2, wide, high};
        DrawRectangle(0, 0, int(W), int(H), Color{0, 0, 0, 160}); DrawRectangleRec(box, Color{4, 4, 10, 225}); silver(box);
        say(indo() ? "Grafis macet" : "The graphics stopped", W / 2, box.y + 0.075f * H, 0.058f * H, kYellow, true); float y = box.y + 0.165f * H;
        const char *text = none ? (indo() ? "Game belum bisa jalan di GPU HP ini. Kirim laporan supaya bisa diperbaiki." : "The game cannot run on this phone's GPU yet. Send a report so it can be fixed.")
                                : (indo() ? "GPU HP ini macet dengan cara gambar yang cepat. Mode aman sudah dipasang: tutup game lalu buka lagi." : "This phone's GPU stopped with the fast way of showing pictures. The safe way is now set: close the game and open it again.");
        for (const auto &r : wrap(text, 0.044f * H, wide - 0.16f * H)) { say(r.c_str(), W / 2, y, 0.044f * H, WHITE, true); y += 0.056f * H; }
        const float w = 0.46f * H, g = 0.06f * H, by = box.y + high - 0.150f * H;
        if (pill({none ? W / 2 - w - g / 2 : W / 2 - w / 2, by, w, 0.11f * H}, indo() ? "Tutup game" : "Close the game", !none))
        {
            if (android_app *app = GetAndroidApp()) ANativeActivity_finish(app->activity);
            std::_Exit(0);
        }
        if (none && pill({W / 2 + g / 2, by, w, 0.11f * H}, indo() ? "Kirim laporan" : "Send a report", true)) { gpuTest = 3; rr_touch::gpuSafe = 0; reportWanted = true; press.armed = false; }
        return true;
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
        // PS2_REPORT_MODES (a test APK, rr_test_env.h): before the form opens, the screen is taken six times, each after half a
        // second drawn another way, and the six go as one picture (3x2) in the report, so one report tells which one draws right
        // (black cars on Adreno 8xx, #161 #164; #167 and #172: variants, runs, anisotropic, shadows, fog, effects, filter, HD and
        // resolution all still black). Round 3 (Pso and Execute in gs_hw_backend.inl): 1 as set, 2 darkening blends left out,
        // 3 each pass submitted on its own, 4 the GPU idled after each pass, 5 stencil off, 6 depth test off.
        static const bool modes = std::getenv("PS2_REPORT_MODES") != nullptr; static int modeStep = -1, modeWait = 0; static Image modeShots[6]{};
        static const auto setMode = [](int m) { rr_touch::hwTestMode = m; };
        if (reportWanted && modes && modeStep < 0) { reportWanted = false; modeStep = 0; modeWait = 0; }
        if (modeStep >= 0)
        {
            if (modeWait > 0) { --modeWait; return; }
            shootReport(); if (modeShots[modeStep].data) UnloadImage(modeShots[modeStep]); modeShots[modeStep] = reportShot.data ? ImageCopy(reportShot) : Image{};
            std::fprintf(stderr, "[test] report picture %d (draw test %d)%c", modeStep, rr_touch::hwTestMode.load(), 10);
            ++modeStep; setMode(modeStep < 6 ? modeStep : 0); modeWait = 30; // new pipelines are made while drawing
            if (modeStep < 6) return;
            modeStep = -1;
            if (modeShots[0].data)
            {
                const int w = modeShots[0].width, h = modeShots[0].height, cw = w / 3, ch = h / 2; Image grid = GenImageColor(w, h, BLACK); ImageFormat(&grid, PIXELFORMAT_UNCOMPRESSED_R8G8B8);
                static constexpr const char *names[6] = {"1 as set", "2 no darken", "3 pass submit", "4 pass idle", "5 stencil off", "6 depth off"};
                for (int i = 0; i < 6; ++i) if (modeShots[i].data)
                {
                    const Rectangle to{float(i % 3 * cw), float(i / 3 * ch), float(cw), float(ch)};
                    ImageDraw(&grid, modeShots[i], Rectangle{0, 0, float(modeShots[i].width), float(modeShots[i].height)}, to, WHITE);
                    ImageDrawRectangle(&grid, int(to.x) + 4, int(to.y) + 4, 190, 28, BLACK); ImageDrawText(&grid, names[i], int(to.x) + 10, int(to.y) + 8, 20, YELLOW);
                    UnloadImage(modeShots[i]); modeShots[i] = {};
                }
                if (reportShot.data) UnloadImage(reportShot);
                reportShot = grid; if (reportPicture.id) UnloadTexture(reportPicture);
                reportPicture = LoadTextureFromImage(reportShot); SetTextureFilter(reportPicture, TEXTURE_FILTER_BILINEAR);
            }
            reportWanted = true; // opens the form below, with the grid as its picture
        }
        if (reportWanted) { reportWanted = false; if (!modes) shootReport(); rr_touch::captureDone = false; rr_touch::captureWanted = true; /* two frames of the game's drawing, for a Visual report */ reportText.clear(); reportKind = -1; reportWarnAt = -10; reportTrack = g.racing ? guestText(0x228724) : ""; reportPage = true; reportSince = GetTime(); if (g.racing && !g.paused) race.pulse[kPause] = GetTime() + 0.15; return; }
        if (!reporting() || reportPage || padPage || editing || rr_touch::fresh(rr_touch::introTime)) return;
        { static bool clean = false; const bool was = clean; clean = g.racing && !g.paused && replayClean(); if (clean || (was && g.racing && !g.paused)) return; } // a replay without buttons (#675)
        const float x = W / 2, y = 0.042f * H, s = 0.070f * H; const Color c{255, 255, 255, uint8_t(g.racing && !g.paused ? 150 : 220)};
        for (int i = 0; more && i < count; ++i) { const Vector2 p = GetTouchPosition(i); if (std::abs(p.x - x) < 0.06f * H && p.y < 0.085f * H) { reportWanted = true; for (auto &f : fingers) f.role = kDead; press.armed = false; return; } }
        DrawCircleV({x, y}, s / 2, Color{12, 14, 20, 120});
        DrawEllipse(int(x), int(y + s * 0.06f), s * 0.15f, s * 0.21f, c); DrawCircleV({x, y - s * 0.20f}, s * 0.09f, c);
        for (int i = -1; i <= 1; ++i) for (const float d : {-1.0f, 1.0f}) DrawLineEx({x + d * s * 0.12f, y + s * (0.06f + 0.10f * float(i))}, {x + d * s * 0.29f, y + s * (0.06f + 0.16f * float(i))}, s * 0.045f, c);
    }
