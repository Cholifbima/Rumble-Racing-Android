    // local: a newer release (or pre-release) on GitHub. Checked once per start on a thread when the setting is on;
    // only the release list is asked for (GitHub sees the address and a generic user agent). Shown once on the main menu.
    static constexpr const char *kReleases = "https://api.github.com/repos/Cholifbima/Rumble-Racing-Android/releases?per_page=10";
    struct Update { std::string tag, url, name; bool pre = false; };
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
    static void checkUpdate() // on a thread
    {
        const std::string s = get(kReleases, 1u << 20); Update best;
        // "upload_url" comes once per release, before its html_url, author, tag_name, name, draft and prerelease.
        for (size_t at = s.find("\"upload_url\":"); at != std::string::npos; )
        {
            const size_t next = s.find("\"upload_url\":", at + 1), to = next == std::string::npos ? s.size() : next;
            const std::string tag = jsonField(s, at, to, "tag_name"), url = jsonField(s, at, to, "html_url");
            if (!tag.empty() && url.find("/releases/tag/") != std::string::npos && jsonField(s, at, to, "draft") != "true" && newer(tag, kVersion) && (best.tag.empty() || newer(tag, best.tag.c_str())))
                best = {tag, url, jsonField(s, at, to, "name"), jsonField(s, at, to, "prerelease") == "true"};
            at = next;
        }
        RUNTIME_LOG("[update] " << s.size() << " bytes from GitHub, newest above " << kVersion << ": " << (best.tag.empty() ? "none" : best.tag) << std::endl);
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
        say(line.c_str(), W / 2, box.y + 0.18f * H, 0.046f * H, WHITE, true);
        say(indo() ? "Buka halaman rilis di GitHub untuk mengunduh APK." : "Open the release page on GitHub to download the APK.", W / 2, box.y + 0.25f * H, 0.040f * H, WHITE, true);
        const float w = 0.42f * H; const bool later = pill({W / 2 - w - 0.03f * H, box.y + high - 0.155f * H, w, 0.11f * H}, "Later", false) || padBack(), open = pill({W / 2 + 0.03f * H, box.y + high - 0.155f * H, w, 0.11f * H}, "Open", true);
        if (open) OpenURL(u.url.c_str());
        if (later || open) { updateShown = true; press.armed = false; }
        broad = 1; italic = false;
        return true;
    }
