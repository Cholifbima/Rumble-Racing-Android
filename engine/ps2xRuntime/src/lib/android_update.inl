    // local: a newer release (or pre-release) on GitHub. Checked once per start on a thread when the setting is on;
    // only the release list is asked for (GitHub sees the address and a generic user agent). Shown once on the main menu; the player may download and install from there (Updater.java).
    static constexpr const char *kReleases = "https://api.github.com/repos/Cholifbima/Rumble-Racing-Android/releases?per_page=10";
    struct Update { std::string tag, url, name; bool pre = false; std::string apk, sha; int64_t size = 0; };
    static std::mutex updateMutex; static Update updateFound; static std::atomic<int> updateState{0}; // 0 not asked, 1 asking, 2 done
    static bool updateShown = false;

    static std::string get(const std::string &url, size_t limit) // the body, empty on any failure
    {
        Jvm j; std::string o; if (!j.env) return o;
        jclass type = j.env->FindClass("java/net/URL"); if (j.bad() || !type) return o;
        jobject u = j.env->NewObject(type, j.env->GetMethodID(type, "<init>", "(Ljava/lang/String;)V"), j.env->NewStringUTF(url.c_str())); if (j.bad()) return o;
        jobject c = j.call(u, "openConnection", "()Ljava/net/URLConnection;"); if (!c) return o;
        j.call(c, "setConnectTimeout", "(I)V", 10000); j.call(c, "setReadTimeout", "(I)V", 15000);
        j.call(c, "setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V", j.env->NewStringUTF("User-Agent"), j.env->NewStringUTF("RumbleRacingAndroid"));
        j.call(c, "setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V", j.env->NewStringUTF("Accept"), j.env->NewStringUTF("application/vnd.github+json"));
        if (int(reinterpret_cast<intptr_t>(j.call(c, "getResponseCode", "()I"))) != 200) { j.call(c, "disconnect", "()V"); return o; }
        jobject in = j.call(c, "getInputStream", "()Ljava/io/InputStream;"); if (!in) return o;
        jbyteArray buf = j.env->NewByteArray(16384); if (j.bad() || !buf) return o;
        jmethodID read = j.env->GetMethodID(j.env->GetObjectClass(in), "read", "([B)I"); if (j.bad() || !read) return o;
        for (;;)
        {
            const jint n = j.env->CallIntMethod(in, read, buf); if (j.bad() || n <= 0) break;
            const size_t at = o.size(); o.resize(at + size_t(n)); j.env->GetByteArrayRegion(buf, 0, n, reinterpret_cast<jbyte *>(o.data() + at));
            if (o.size() > limit) { o.clear(); break; }
        }
        j.call(in, "close", "()V"); j.call(c, "disconnect", "()V");
        return o;
    }
    static std::vector<int> versionParts(const std::string &t) // "v0.3.1-beta" -> 0, 3, 1
    {
        std::vector<int> v; size_t i = t.find_first_of("0123456789");
        while (i < t.size() && std::isdigit(uint8_t(t[i]))) { int n = 0; while (i < t.size() && std::isdigit(uint8_t(t[i]))) n = n * 10 + (t[i++] - '0'); v.push_back(n); if (i < t.size() && t[i] == '.') ++i; else break; }
        return v;
    }
    static bool newer(const std::string &tag, const char *mine)
    {
        auto a = versionParts(tag), b = versionParts(mine); const size_t n = std::max(a.size(), b.size()); a.resize(n); b.resize(n);
        return !a.empty() && a > b;
    }
    static std::string jsonField(const std::string &s, size_t from, size_t to, const char *key) // a string or literal value inside [from, to)
    {
        const std::string k = std::string("\"") + key + "\":"; size_t p = s.find(k, from); if (p == std::string::npos || p >= to) return {};
        p += k.size(); while (p < to && s[p] == ' ') ++p;
        if (p < to && s[p] == '"') { std::string o; for (++p; p < to && s[p] != '"'; ++p) { if (s[p] == '\\' && p + 1 < to) ++p; o += s[p]; } return o; }
        const size_t e = s.find_first_of(",}", p); return s.substr(p, (e == std::string::npos ? to : e) - p);
    }
    // The release's APK, with the size and SHA-256 that GitHub gives for it. Only from this game's own releases; without all
    // three the box offers the release page as before.
    static void updateFile(const std::string &s, size_t from, size_t to, Update &u)
    {
        static const std::string key = "\"browser_download_url\":", home = "https://github.com/Cholifbima/Rumble-Racing-Android/releases/download/";
        for (size_t at = s.find(key, from); at < to; at = s.find(key, at + 1))
        {
            const std::string url = jsonField(s, at, to, "browser_download_url");
            if (url.rfind(home, 0) != 0 || url.size() < 4 || url.compare(url.size() - 4, 4, ".apk") != 0) continue;
            const size_t size = s.rfind("\"size\":", at), digest = s.rfind("\"digest\":", at); if (size == s.npos || digest == s.npos || size < from || digest < from) return;
            const std::string sum = jsonField(s, digest, at, "digest"); const int64_t bytes = std::atoll(jsonField(s, size, at, "size").c_str());
            if (sum.rfind("sha256:", 0) == 0 && sum.size() == 71 && bytes > 1000000 && bytes < 200000000) { u.apk = url; u.sha = sum.substr(7); u.size = bytes; }
            return;
        }
    }
    // android/java/com/rumble/port/Updater.java: 0 nothing, 1 downloading, 2 checking, 3 Android's installer, 4 no download, 5 not the right file, 6 not installed, 7 the player said no
    static jclass updater(JNIEnv *e)
    {
        static jclass kept = nullptr; if (kept) return kept;
        jobject a = GetAndroidApp()->activity->clazz;
        jobject loader = e->CallObjectMethod(a, e->GetMethodID(e->GetObjectClass(a), "getClassLoader", "()Ljava/lang/ClassLoader;")); if (e->ExceptionCheck() || !loader) return nullptr;
        jobject k = e->CallObjectMethod(loader, e->GetMethodID(e->FindClass("java/lang/ClassLoader"), "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;"), e->NewStringUTF("com.rumble.port.Updater"));
        if (e->ExceptionCheck() || !k) return nullptr;
        return kept = static_cast<jclass>(e->NewGlobalRef(k));
    }
    static int updateJob(int &percent)
    {
        Jvm j; jclass k = j.env ? updater(j.env) : nullptr; if (!k) return 0;
        percent = j.env->GetStaticIntField(k, j.env->GetStaticFieldID(k, "percent", "I"));
        return j.env->GetStaticIntField(k, j.env->GetStaticFieldID(k, "state", "I"));
    }
    static bool updateStart(const Update &u)
    {
        Jvm j; jclass k = j.env ? updater(j.env) : nullptr; if (!k) return false;
        j.env->CallStaticVoidMethod(k, j.env->GetStaticMethodID(k, "start", "(Landroid/app/Activity;Ljava/lang/String;JLjava/lang/String;)V"), GetAndroidApp()->activity->clazz, j.env->NewStringUTF(u.apk.c_str()), jlong(u.size), j.env->NewStringUTF(u.sha.c_str()));
        return !j.bad();
    }
    static void updateCancel() { Jvm j; if (jclass k = j.env ? updater(j.env) : nullptr) j.env->CallStaticVoidMethod(k, j.env->GetStaticMethodID(k, "cancel", "()V")); }
    static void checkUpdate() // on a thread
    {
        std::string mine = property("debug.rumble.version"); if (mine.empty()) mine = kVersion; // a test: as an older version sees it
        const std::string s = get(kReleases, 1u << 20); Update best;
        // "upload_url" comes once per release, before its html_url, author, tag_name, name, draft and prerelease.
        for (size_t at = s.find("\"upload_url\":"); at != std::string::npos; )
        {
            const size_t next = s.find("\"upload_url\":", at + 1), to = next == std::string::npos ? s.size() : next;
            const std::string tag = jsonField(s, at, to, "tag_name"), url = jsonField(s, at, to, "html_url");
            if (!tag.empty() && url.find("/releases/tag/") != std::string::npos && jsonField(s, at, to, "draft") != "true" && newer(tag, mine.c_str()) && (best.tag.empty() || newer(tag, best.tag.c_str())))
                best = {tag, url, jsonField(s, at, to, "name"), jsonField(s, at, to, "prerelease") == "true"}, updateFile(s, at, to, best);
            at = next;
        }
        RUNTIME_LOG("[update] " << s.size() << " bytes from GitHub, newest above " << mine << ": " << (best.tag.empty() ? "none" : best.tag) << (best.apk.empty() ? "" : ", can be installed from here") << std::endl);
        { std::lock_guard lock(updateMutex); updateFound = best; }
        updateState = 2;
    }
    // On the main menu, after the bug report question: once per start.
    static bool updateQuestion()
    {
        if (!rr_gfx::get(rr_gfx::gUpdate) || updateShown) return false;
        if (updateState == 0) { updateState = 1; std::thread(checkUpdate).detach(); return false; }
        const uint32_t fe = peek<uint32_t>(0x1f28fc);
        if (updateState != 2 || !fe || !rr_touch::fresh(rr_touch::menu.listTime) || peek<int16_t>(fe) != 100) return false;
        Update u; { std::lock_guard lock(updateMutex); u = updateFound; }
        if (u.tag.empty()) { updateShown = true; return false; }
        feel(); publish(0); focusPage(5310); rr_touch::front = 2; rr_touch::busy = rr_touch::now(); broad = 1.10f; italic = true;
        const float wide = 1.40f * H, high = 0.54f * H; const Rectangle box{(W - wide) / 2, (H - high) / 2, wide, high};
        DrawRectangle(0, 0, int(W), int(H), Color{0, 0, 0, 130}); DrawRectangleRec(box, Color{4, 4, 10, 215}); silver(box);
        say(indo() ? "Versi baru tersedia" : "A new version is out", W / 2, box.y + 0.075f * H, 0.060f * H, kYellow, true);
        const std::string line = u.tag + (u.pre ? (indo() ? " (pre-release)" : " (pre-release)") : "") + (indo() ? ", kamu memakai " : ", you have ") + kVersion;
        say(line.c_str(), W / 2, box.y + 0.17f * H, 0.046f * H, WHITE, true);
        static int last = 0; int percent = 0; const int job = u.apk.empty() ? 0 : updateJob(percent);
        if (job != last) { RUNTIME_LOG("[update] step " << job << ", " << percent << "%" << std::endl); last = job; }
        const float w = 0.42f * H, y = box.y + high - 0.155f * H; const Rectangle left{W / 2 - w - 0.03f * H, y, w, 0.11f * H}, right{W / 2 + 0.03f * H, y, w, 0.11f * H}, middle{W / 2 - w / 2, y, w, 0.11f * H};
        const auto text = [&](const char *id, const char *en) { say(indo() ? id : en, W / 2, box.y + 0.25f * H, 0.040f * H, WHITE, true); };
        bool done = false;
        if (job == 1 || job == 2)
        {
            const std::string now = job == 2 ? std::string(indo() ? "Memeriksa file..." : "Checking the file...") : (indo() ? "Mengunduh " : "Downloading ") + std::to_string(percent) + "%";
            say(now.c_str(), W / 2, box.y + 0.24f * H, 0.044f * H, WHITE, true);
            const Rectangle bar{box.x + 0.12f * H, box.y + 0.315f * H, wide - 0.24f * H, 0.022f * H};
            DrawRectangleRec(bar, Color{60, 60, 76, 255}); DrawRectangleRec({bar.x, bar.y, bar.width * (job == 2 ? 100 : percent) / 100.0f, bar.height}, kYellow);
            if (pill(middle, "Cancel", true) || padBack()) { updateCancel(); press.armed = false; }
        }
        else if (job == 3)
        {
            text("Ketuk Update di layar Android. Setelah selesai, buka lagi gamenya.", "Tap Update on Android's screen, then open the game again.");
            if (pill(middle, "Later", true) || padBack()) { updateCancel(); done = true; }
        }
        else if (job >= 4 && job <= 6)
        {
            if (job == 4) text("Unduhan gagal. Coba lagi nanti atau unduh lewat GitHub.", "The download failed. Try later or use GitHub.");
            else if (job == 5) text("File unduhan tidak cocok, jadi tidak dipasang. Coba lewat GitHub.", "The file was not right and was not installed. Try GitHub.");
            else text("Android tidak bisa memasangnya. Coba lewat GitHub.", "Android could not install it. Try GitHub.");
            const bool later = pill(left, "Later", false) || padBack(), open = pill(right, "GitHub", true);
            if (open) OpenURL(u.url.c_str());
            if (later || open) { updateCancel(); done = true; }
        }
        else if (u.apk.empty())
        {
            text("Buka halaman rilis di GitHub untuk mengunduh APK.", "Open the release page on GitHub to download the APK.");
            const bool later = pill(left, "Later", false) || padBack(), open = pill(right, "Open", true);
            if (open) OpenURL(u.url.c_str());
            done = later || open;
        }
        else
        {
            const std::string size = std::to_string((u.size + 500000) / 1000000) + " MB";
            say((indo() ? "Unduh " + size + " dan pasang dari sini. Save tetap ada." : "Download " + size + " and install from here. Saves stay.").c_str(), W / 2, box.y + 0.25f * H, 0.040f * H, WHITE, true);
            const bool later = pill(left, "Later", false) || padBack();
            if (pill(right, "Update", true)) { press.armed = false; if (!updateStart(u)) { OpenURL(u.url.c_str()); done = true; } }
            done = done || later;
        }
        if (done) { updateShown = true; press.armed = false; }
        broad = 1; italic = false;
        return true;
    }
