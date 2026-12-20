    // local: gamepads. Included by android_touch.inl. Android's own events are read (raylib knows one Xbox-like pad only): whatever a pad sends
    // becomes one of our buttons (by Android's names, or as the player calibrated it), and a button does what the player chose for it.
    enum PadButton { bA, bB, bX, bY, bL1, bR1, bL2, bR2, bL3, bR3, bSelect, bStart, bUp, bDown, bLeft, bRight, bButtons, bLX = bButtons, bLY, bRX, bRY, bAll };
    enum PadAction { aNone, aGas, aBrake, aDrift, aSkill1, aSkill2, aStunt, aRear, aCamera, aHorn, aReset, aPause, aTurnLeft, aTurnRight, aActions };
    // As on the PS2 (the game's first button layout, 1EB910: up horn, X gas, O drift, square brake, select reset, L1/L2 power-ups,
    // R1 look back, R2 stunt, triangle camera, start pause), by place: A = cross, B = circle, X = square, Y = triangle.
    // L3, R3 and down do nothing on the PS2. Up and down still pick the flip with the stunt button held (padY2).
    static constexpr uint8_t kPadFirst[bButtons] = {aGas, aDrift, aBrake, aCamera, aSkill1, aRear, aSkill2, aStunt, aNone, aNone, aReset, aPause, aHorn, aNone, aTurnLeft, aTurnRight};
    static constexpr int kPadVersion = 2; // gamepad.cfg from before (other buttons by default): its button jobs start again from these
    static std::string padFile() { return rr_path::file("gamepad.cfg"); }
    // A raw input: 1.. a key code; 1000 + 2 * axis (+ 1: its negative side); 2000 + axis: a trigger that rests at -1.
    struct Pad
    {
        int id = 0, vendor = 0; std::string name; bool key[400]{}, brief[400]{}, told[400]{}, silent[48]{}, toldAxis[48]{}; float axis[48]{}; // brief: pressed since the last picture, however shortly
         std::vector<int> raw[bAll];
        float read(int r) const
        {
            if (r >= 2000) return (axis[(r - 2000) % 48] + 1) / 2;
            if (r >= 1000) return axis[(r - 1000) / 2 % 48] * (r & 1 ? -1.0f : 1.0f);
            return r > 0 && r < 400 && (key[r] || brief[r]) ? 1.0f : 0.0f;
        }
        float value(int b) const
        {
            float v = 0;
            for (int r : raw[b]) if (const float one = read(r); std::abs(one) > std::abs(v) && (b >= bButtons || one > 0)) v = one;
            return v;
        }
    };
    static std::vector<Pad> pads;
    static std::map<std::string, std::map<int, int>> padCalibration; // by the pad's name
    // The right stick's four ways can do a job too (a tester: gas with the right stick pushed forward). Nothing by default: then it
    // turns the camera; once any way has a job, the camera stays put (the stick would do both).
    enum StickWay { sUp, sDown, sLeft, sRight, sWays };
    static uint8_t padStickMap[sWays]{};
    static float padStickValue(const float *v, int way) { const float x = v[bRX], y = v[bRY]; return way == sUp ? -y : way == sDown ? y : way == sLeft ? -x : x; }
    static bool padStickJobs() { for (int w = 0; w < sWays; ++w) if (padStickMap[w]) return true; return false; }
    static uint8_t padMap[bButtons]; static int padStyle = 0;        // 0 by itself, 1 Xbox, 2 PlayStation, 3 Nintendo
    static bool padMode = false, padPage = false;                    // a pad is being used; its settings are open
    static float padNow[bAll]{}; static bool padDown[bButtons]{}, padHit[bButtons]{}; static bool padStep[4]{}; // up, down, left, right, repeating
    static bool padWizard = false, padUsed = false;
    static int32_t (*padNext)(android_app *, AInputEvent *) = nullptr;

    static void padSave()
    {
        FILE *f = std::fopen(padFile().c_str(), "w");
        if (!f) return;
        std::fprintf(f, "version=%d\nstyle=%d\n", kPadVersion, padStyle);
        for (int b = 0; b < bButtons; ++b) std::fprintf(f, "map %d %d\n", b, padMap[b]);
        for (int w = 0; w < sWays; ++w) std::fprintf(f, "stick %d %d\n", w, padStickMap[w]);
        for (const auto &[name, all] : padCalibration) for (const auto &[b, r] : all) std::fprintf(f, "raw %d %d %s\n", b, r, name.c_str());
        std::fclose(f);
    }
    static void padLoad()
    {
        std::copy(std::begin(kPadFirst), std::end(kPadFirst), padMap); std::fill(std::begin(padStickMap), std::end(padStickMap), uint8_t(aNone));
        FILE *f = std::fopen(padFile().c_str(), "r");
        if (!f) return;
        char row[256], name[160]; int a, b, version = 1; uint8_t mapped[bButtons]; std::copy(std::begin(padMap), std::end(padMap), mapped);
        while (std::fgets(row, sizeof row, f))
        {
            if (std::sscanf(row, "version=%d", &a) == 1) version = a;
            else if (std::sscanf(row, "style=%d", &a) == 1) padStyle = std::clamp(a, 0, 3);
            else if (std::sscanf(row, "map %d %d", &a, &b) == 2) { if (a >= 0 && a < bButtons && b >= 0 && b < aActions) mapped[a] = uint8_t(b); }
            else if (std::sscanf(row, "stick %d %d", &a, &b) == 2) { if (a >= 0 && a < sWays && b >= 0 && b < aActions) padStickMap[a] = uint8_t(b); }
            else if (std::sscanf(row, "raw %d %d %159[^\n]", &a, &b, name) == 3 && a >= 0 && a < bAll && b > 0 && b < 2048) padCalibration[name][a] = b;
        }
        std::fclose(f);
        if (version >= kPadVersion) std::copy(std::begin(mapped), std::end(mapped), padMap);
        else RUNTIME_LOG("[pad] gamepad.cfg version " << version << ": button jobs back to the PS2 ones" << std::endl);
    }
    static void padInputs(Pad &p, const bool *has, const float *low)
    {
        // After the gamepad names: a pad in keyboard mode, or a keyboard (Space/Z gas, X, C, V, Q/E, 1/3, Tab, Enter, arrows or WASD).
        static const std::vector<int> first[bButtons] = {{96, 23, 190, 62, 54}, {97, 189, 52}, {99, 191, 31}, {100, 188, 50}, {102, 192, 45}, {103, 193, 33}, {104, 194, 1000 + 23 * 2, 1000 + 17 * 2, 8}, {105, 195, 1000 + 22 * 2, 1000 + 18 * 2, 10},
            {106, 198}, {107, 199}, {109, 196, 4, 61}, {108, 197, 66, 82, 160}, {19, 1001 + 16 * 2, 51}, {20, 1000 + 16 * 2, 47}, {21, 1001 + 15 * 2, 29}, {22, 1000 + 15 * 2, 32}};
        for (int b = 0; b < bButtons; ++b) p.raw[b] = first[b];
        const bool z = has[11] && has[14], r = has[12] && has[13];
        // A stick goes from -1 to 1; an axis that starts at 0 is a trigger (report #77, OPPO CPH1823: "pressing gas spins",
        // seen as the camera turning when the triggers are Z/RZ and the right stick RX/RY). Then RX/RY are the stick.
        const bool zTriggers = z && r && low[11] > -0.5f && low[14] > -0.5f;
        const bool zStick = z && !zTriggers;
        p.raw[bLX] = {1000}; p.raw[bLY] = {1002}; p.raw[bRX] = {1000 + (zStick || !r ? 11 : 12) * 2}; p.raw[bRY] = {1000 + (zStick || !r ? 14 : 13) * 2};
        if (zTriggers) { p.raw[bL2].push_back(1000 + 11 * 2); p.raw[bR2].push_back(1000 + 14 * 2); }
        if (zStick && r && !has[17] && !has[18] && !has[22] && !has[23]) // older PlayStation pads: the triggers are RX and RY
            for (int i = 0; i < 2; ++i) { const int a = 12 + i; if (low[a] < -0.5f) { p.axis[a] = -1; p.silent[a] = true; } p.raw[bL2 + i].push_back(low[a] < -0.5f ? 2000 + a : 1000 + a * 2); }
        if (const auto c = padCalibration.find(p.name); c != padCalibration.end())
            for (const auto &[b, raw] : c->second) { p.raw[b] = {raw}; if (raw >= 2000 && raw < 2048) { p.axis[raw - 2000] = -1; p.silent[raw - 2000] = true; } }
    }
    static bool padThere(android_app *app, int id) // still connected
    {
        JNIEnv *env = nullptr; JavaVM *vm = app->activity->vm; const bool attached = vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) == JNI_OK;
        if (id <= 0 || (!attached && vm->AttachCurrentThread(&env, nullptr) != JNI_OK)) return true;
        bool there = true; env->PushLocalFrame(8);
        if (jclass type = env->FindClass("android/view/InputDevice"))
            if (jmethodID get = env->GetStaticMethodID(type, "getDevice", "(I)Landroid/view/InputDevice;")) there = env->CallStaticObjectMethod(type, get, id) != nullptr;
        if (env->ExceptionCheck()) { env->ExceptionClear(); there = true; }
        env->PopLocalFrame(nullptr);
        if (!attached) vm->DetachCurrentThread();
        return there;
    }
    // Android can take 2 seconds to answer that (#560, vivo I2219 with a GameSir X5 Lite: the picture stood still for 2 of every
    // 3 seconds), so it is asked on a thread of its own, and a pad is gone only when two answers in a row say so.
    static std::mutex askLock; static std::vector<int> askIds, askGone;
    static void padAsk() // every picture; forgets the pads that were unplugged
    {
        static bool started = false;
        if (pads.empty()) return;
        {
            std::lock_guard<std::mutex> hold(askLock);
            std::erase_if(pads, [](const Pad &p) { return std::find(askGone.begin(), askGone.end(), p.id) != askGone.end(); });
            askGone.clear(); askIds.clear(); for (const auto &p : pads) askIds.push_back(p.id);
        }
        if (started) return;
        started = true;
        std::thread([] {
            JNIEnv *env = nullptr; GetAndroidApp()->activity->vm->AttachCurrentThread(&env, nullptr); // stays: padThere then need not
            for (std::map<int, int> missed;;)
            {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                std::vector<int> ids; { std::lock_guard<std::mutex> hold(askLock); ids = askIds; }
                for (int id : ids)
                {
                    const auto from = std::chrono::steady_clock::now(); const bool there = padThere(GetAndroidApp(), id);
                    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
                    if (static int told = 0; ms > 100 && told < 5) { ++told; RUNTIME_LOG("[pad] Android took " << ms << " ms to say whether a pad is there" << std::endl); }
                    if (there) missed.erase(id);
                    else if (++missed[id] >= 2) { missed.erase(id); std::lock_guard<std::mutex> hold(askLock); askGone.push_back(id); }
                }
            }
        }).detach();
    }
    static Pad &padFind(android_app *app, int id)
    {
        for (auto &p : pads) if (p.id == id) return p;
        Pad p; p.id = id; p.name = "Gamepad"; bool has[48]{}; float low[48]{};
        JNIEnv *env = nullptr; JavaVM *vm = app->activity->vm; const bool attached = vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) == JNI_OK;
        if (attached || vm->AttachCurrentThread(&env, nullptr) == JNI_OK)
        {
            const auto bad = [&] { const bool e = env->ExceptionCheck(); if (e) env->ExceptionClear(); return e; };
            env->PushLocalFrame(64);
            jclass type = env->FindClass("android/view/InputDevice");
            jmethodID get = bad() ? nullptr : env->GetStaticMethodID(type, "getDevice", "(I)Landroid/view/InputDevice;");
            jobject device = bad() || !get ? nullptr : env->CallStaticObjectMethod(type, get, id);
            if (!bad() && device)
            {
                if (jmethodID m = env->GetMethodID(type, "getName", "()Ljava/lang/String;"); !bad() && m)
                    if (auto s = static_cast<jstring>(env->CallObjectMethod(device, m)); !bad() && s)
                        if (const char *t = env->GetStringUTFChars(s, nullptr)) { p.name.clear(); for (const char *c = t; *c && p.name.size() < 100; ++c) p.name += *c >= 32 && *c < 127 ? *c : '?'; env->ReleaseStringUTFChars(s, t); }
                if (jmethodID m = env->GetMethodID(type, "getVendorId", "()I"); !bad() && m) { p.vendor = env->CallIntMethod(device, m); bad(); }
                jmethodID range = env->GetMethodID(type, "getMotionRange", "(I)Landroid/view/InputDevice$MotionRange;"); bad();
                jclass rt = env->FindClass("android/view/InputDevice$MotionRange"); bad();
                jmethodID min = rt ? env->GetMethodID(rt, "getMin", "()F") : nullptr; bad();
                if (range && min)
                    for (int a : {0, 1, 11, 12, 13, 14, 15, 16, 17, 18, 22, 23})
                        if (jobject o = env->CallObjectMethod(device, range, jint(a)); !bad() && o) { has[a] = true; low[a] = env->CallFloatMethod(o, min); bad(); env->DeleteLocalRef(o); }
            }
            env->PopLocalFrame(nullptr);
            if (!attached) vm->DetachCurrentThread();
        }
        if (p.name.empty()) p.name = "Gamepad";
        padInputs(p, has, low);
        std::string ranges; for (int a = 0; a < 48; ++a) if (has[a]) ranges += " " + std::to_string(a) + ":" + std::to_string(int(low[a]));
        RUNTIME_LOG("[pad] " << p.name << " vendor " << p.vendor << ", axes (lowest)" << ranges << ", right stick " << (p.raw[bRX][0] - 1000) / 2 << "/" << (p.raw[bRY][0] - 1000) / 2 << std::endl);
        if (pads.size() >= 8) pads.erase(pads.begin());
        pads.push_back(std::move(p));
        return pads.back();
    }
    // A keyboard device that came from outside the phone (Bluetooth, USB, a pad in keyboard mode); the phone's own buttons,
    // fingerprint gestures and the on-screen keyboard are not. Asked once per device (InputDevice.isExternal, Android 10).
    static bool padExternal(android_app *app, int id)
    {
        static std::map<int, bool> known;
        if (const auto k = known.find(id); k != known.end()) return k->second;
        bool outside = false;
        JNIEnv *env = nullptr; JavaVM *vm = app->activity->vm; const bool attached = vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) == JNI_OK;
        if (attached || vm->AttachCurrentThread(&env, nullptr) == JNI_OK)
        {
            env->PushLocalFrame(16);
            jclass type = env->FindClass("android/view/InputDevice");
            jmethodID get = type ? env->GetStaticMethodID(type, "getDevice", "(I)Landroid/view/InputDevice;") : nullptr;
            jobject device = get ? env->CallStaticObjectMethod(type, get, id) : nullptr;
            if (env->ExceptionCheck()) { env->ExceptionClear(); device = nullptr; }
            if (device)
            {
                if (jmethodID m = env->GetMethodID(type, "isExternal", "()Z")) outside = env->CallBooleanMethod(device, m);
                if (env->ExceptionCheck()) // before Android 10: a full keyboard that is not a virtual one
                {
                    env->ExceptionClear();
                    jmethodID kind = env->GetMethodID(type, "getKeyboardType", "()I"), virt = env->GetMethodID(type, "isVirtual", "()Z");
                    if (env->ExceptionCheck()) env->ExceptionClear();
                    else outside = env->CallIntMethod(device, kind) == 2 && !env->CallBooleanMethod(device, virt);
                    if (env->ExceptionCheck()) { env->ExceptionClear(); outside = false; }
                }
            }
            env->PopLocalFrame(nullptr);
            if (!attached) vm->DetachCurrentThread();
        }
        known[id] = outside;
        RUNTIME_LOG("[pad] keyboard device " << id << (outside ? ": from outside, used as a pad" : ": the phone's own, left alone") << std::endl);
        return outside;
    }
    static int32_t padEvent(android_app *app, AInputEvent *e)
    {
        ++rr_lag::inputs;
        if (rr_lag::on()) rr_lag::event = AInputEvent_getType(e) == AINPUT_EVENT_TYPE_MOTION ? AMotionEvent_getEventTime(e) : AKeyEvent_getEventTime(e);
        const int type = AInputEvent_getType(e), source = AInputEvent_getSource(e), id = AInputEvent_getDeviceId(e);
        const auto from = [&](int s) { return (source & s) == s; };
        if (type == AINPUT_EVENT_TYPE_MOTION && (source & AINPUT_SOURCE_CLASS_JOYSTICK))
        {
            Pad &p = padFind(app, id);
            for (int a = 0; a < 48; ++a)
            {
                const float v = std::clamp(AMotionEvent_getAxisValue(e, a, 0), -1.0f, 1.0f);
                if (v != 0) p.silent[a] = false;
                if (!p.silent[a]) p.axis[a] = v; // silent: a trigger resting at -1 that has not been heard from yet
                if (std::abs(v) > 0.6f && !p.toldAxis[a]) { p.toldAxis[a] = true; RUNTIME_LOG("[pad] " << p.name << ": axis " << a << (v < 0 ? " -" : " +") << std::endl); } // for reports: which axis a stick moves
            }
            return 1;
        }
        if (type == AINPUT_EVENT_TYPE_MOTION && from(AINPUT_SOURCE_TOUCHSCREEN) && (AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) == AMOTION_EVENT_ACTION_DOWN)
        {
            const int wide = app && app->window ? ANativeWindow_getWidth(app->window) : 0, high = wide ? ANativeWindow_getHeight(app->window) : 0;
            ++tapDowns; tapAt = {AMotionEvent_getX(e, 0) * (wide ? GetScreenWidth() / float(wide) : 1), AMotionEvent_getY(e, 0) * (high ? GetScreenHeight() / float(high) : 1)};
        }
        if (type == AINPUT_EVENT_TYPE_KEY)
        {
            if (AKeyEvent_getKeyCode(e) == AKEYCODE_BACK && AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN && AKeyEvent_getRepeatCount(e) == 0) ++backDowns;
            const int code = AKeyEvent_getKeyCode(e); const bool named = (code >= 96 && code <= 110) || (code >= 188 && code <= 203);
            const bool system = code == AKEYCODE_HOME || code == AKEYCODE_POWER || code == AKEYCODE_VOLUME_UP || code == AKEYCODE_VOLUME_DOWN || code == AKEYCODE_VOLUME_MUTE || code <= 0 || code >= 400;
            const bool phoneKey = code == AKEYCODE_BACK || code == AKEYCODE_APP_SWITCH || code == AKEYCODE_MENU || code == AKEYCODE_CAMERA || code == AKEYCODE_FOCUS || code == AKEYCODE_SEARCH
                || code == AKEYCODE_HEADSETHOOK || (code >= 85 && code <= 91) || code == 126 || code == 127 || code == 164 || (code >= 219 && code <= 231) || code >= 260; // media, assistant, sleep, gestures
            // Report #2248 (itel S665L, 1.0.8: "why can't I use my gamepad"): not one pad event in the log. Many cheap pads have a
            // keyboard mode (iOS/PC switch) that sends arrows and letters as a keyboard; those were left to raylib. Keys of a real
            // device (id > 0) from a keyboard are a pad too now, except while the phone's own keyboard is up for typing.
            const bool keyboard = (source & AINPUT_SOURCE_KEYBOARD) == AINPUT_SOURCE_KEYBOARD && id > 0 && !phoneKey && !ime::open && padExternal(app, id);
            if (!system && (named || keyboard || from(AINPUT_SOURCE_GAMEPAD) || from(AINPUT_SOURCE_JOYSTICK) || (from(AINPUT_SOURCE_DPAD) && code >= 19 && code <= 23)))
            {
                Pad &p = padFind(app, id); p.key[code] = AKeyEvent_getAction(e) != AKEY_EVENT_ACTION_UP; if (p.key[code]) p.brief[code] = true;
                if (p.key[code] && !p.told[code]) { p.told[code] = true; RUNTIME_LOG("[pad] " << p.name << ": key " << code << std::endl); } // for reports (L3/R3 that do nothing)
                return 1;
            }
        }
        return padNext ? padNext(app, e) : 0;
    }
    // Leaving the app stops the game and its sound; coming back to a race finds it paused. Not after less than a second: some
    // phones take the app away for a moment by themselves, fingers still down, and the race stood paused (#401, TECNO CM7).
    // PS2_TEST_AWAY_OLD=1: always paused, as before (a test).
    static void (*appNext)(android_app *, int32_t) = nullptr; static bool cameBack = false; static uint32_t leftAt = 0;
    // raylib stops drawing as soon as something over the game takes the focus (notification shade, a game booster's panel, a
    // popup), while the race and its sound went on: the picture stood still, and the watch took it for a stuck GPU (#379, #424,
    // #426, #433: the drawing thread waits for Android in PollInputEvents). Here it draws as long as the app is not left and has
    // a window: raylib is told so with the two focus commands, which only set that in it. PS2_TEST_FOCUS_OLD=1: as before.
    static void drawWhileSeen(android_app *app, int32_t what)
    {
        static const bool old = std::getenv("PS2_TEST_FOCUS_OLD") != nullptr;
        static bool window = true; // the hook comes after InitWindow
        if (what == APP_CMD_INIT_WINDOW) window = app->window != nullptr;
        if (what == APP_CMD_TERM_WINDOW) window = false;
        if (rr_touch::windowless.exchange(!window) && window) rr_touch::backAt = rr_touch::now(); // nothing to draw on is no freeze either (#645)
        // Android takes this window for good (it makes a new one after a change of language, font size, theme): raylib, told the app
        // was left, waited in PollInputEvents for a command that never came, and Android's thread for the game to end: a still
        // picture and "not responding" (#586/#587). Told that it is in front, it returns and the loop in PS2Runtime::run ends.
        if (what == APP_CMD_DESTROY) { if (appNext) appNext(app, APP_CMD_GAINED_FOCUS); return; }
        if (!old && appNext) appNext(app, window && !rr_touch::away ? APP_CMD_GAINED_FOCUS : APP_CMD_LOST_FOCUS);
    }
    static void appEvent(android_app *app, int32_t what)
    {
        if (what == APP_CMD_PAUSE) { rr_touch::away = true; leftAt = rr_touch::now(); if (IsAudioDeviceReady()) SetMasterVolume(0); }
        if (what == APP_CMD_RESUME) {
            static const bool old = std::getenv("PS2_TEST_AWAY_OLD") != nullptr; const bool was = rr_touch::away.load(); const uint32_t gone = rr_touch::now() - leftAt;
            cameBack = was && (old || gone >= 1000); if (was) RUNTIME_LOG("[app] back after " << gone << " ms" << (cameBack ? "" : ", no pause") << std::endl);
            rr_touch::backAt = rr_touch::now(); rr_touch::away = false; if (IsAudioDeviceReady()) SetMasterVolume(1); }
        if (what == APP_CMD_LOST_FOCUS) rr_touch::covered = true;
        if (what == APP_CMD_GAINED_FOCUS) { rr_touch::backAt = rr_touch::now(); rr_touch::covered = false; }
        if (what == APP_CMD_DESTROY) { rr_touch::backAt = rr_touch::now(); rr_touch::away = rr_touch::covered = false; } // backAt: the time away is no freeze (#646)
        if (what == APP_CMD_DESTROY) RUNTIME_LOG("[app] Android ends this window" << std::endl);
        if (appNext) appNext(app, what);
        drawWhileSeen(app, what);
    }
    static void hookApp() // right after InitWindow
    {
        android_app *app = GetAndroidApp(); if (!app || appNext || !app->onAppCmd) return;
        appNext = app->onAppCmd; app->onAppCmd = appEvent;
        // Left while the window was still opening (the first half second): that command came before this hook, so the game and its
        // sound ran on behind the home screen and the still picture was reported as a freeze (#645).
        if (app->activityState == APP_CMD_PAUSE || app->activityState == APP_CMD_STOP) { rr_touch::away = true; leftAt = rr_touch::now(); RUNTIME_LOG("[app] left while it opened" << std::endl); }
        drawWhileSeen(app, app->window ? -1 : int(APP_CMD_TERM_WINDOW));
    }
    static float padStick(float v) { const float a = std::abs(v); return a < 0.14f ? 0.0f : std::copysign(std::min((a - 0.14f) / 0.82f, 1.0f), v); }
    static void padRead(const Pad &p, float *v)
    {
        for (int b = 0; b < bAll; ++b) if (const float x = b >= bButtons ? padStick(p.value(b)) : p.value(b); std::abs(x) > std::abs(v[b])) v[b] = x;
    }
    static bool padDoes(const float *v, int action)
    {
        for (int b = 0; b < bButtons; ++b) if (padMap[b] == action && v[b] > 0.35f) return true;
        for (int w = 0; w < sWays; ++w) if (padStickMap[w] == action && padStickValue(v, w) > 0.5f) return true;
        return false;
    }
    static float padSteer(const float *v) { return padDoes(v, aTurnLeft) ? -1.0f : padDoes(v, aTurnRight) ? 1.0f : v[bLX]; }
    static void padTick(const Game &g)
    {
        if (!padNext)
            if (android_app *app = GetAndroidApp(); app && app->onInputEvent && app->onInputEvent != padEvent) { padLoad(); padNext = app->onInputEvent; app->onInputEvent = padEvent; hookApp(); }
        if (cameBack) { cameBack = false; for (auto &p : pads) std::fill(std::begin(p.key), std::end(p.key), false); if (g.racing && !g.paused) race.pulse[kPause] = GetTime() + 0.15; }
        std::fill(std::begin(padNow), std::end(padNow), 0.0f);
        // Two players (0x1f21d0 = players): the last pad is player 2 (port 1), in the menus and the race; player 1 keeps the
        // touch screen and the other pads. With one pad: touch = player 1, pad = player 2.
        // 0x1F21D0 is 2 only from the race on: on the car screens before it, 2 Players picked in the Multiplayer page says so
        // (#227: there every pad was player 1's). Not on the main menu (screen 100), which also ends it, as does a 1-player race.
        const uint32_t feTwo = peek<uint32_t>(0x1f28fc); const int screenTwo = feTwo >= 0x100000 && feTwo < 0x1fff000 ? peek<int16_t>(feTwo) : -1;
        if (static bool left = false; rr_touch::twoChosen)
        {
            if (screenTwo >= 0 && screenTwo != 100) left = true;
            if ((left && screenTwo == 100) || (g.racing && peek<uint32_t>(0x1f21d0) == 1)) { rr_touch::twoChosen = false; left = false; }
        }
        const bool two = (peek<uint32_t>(0x1f21d0) == 2 || (rr_touch::twoChosen && !g.racing && screenTwo >= 0 && screenTwo != 100)) && !pads.empty();
        const size_t second2 = pads.size() > 1 ? 1 : 0;
        for (size_t i = 0; i < pads.size(); ++i) if (!two || i != second2) padRead(pads[i], padNow);
        if (static bool told = false; two != told) { told = two; RUNTIME_LOG("[pad] two players: " << (two ? "pad " + std::to_string(second2) + " is player 2" : std::string("off")) << " (" << pads.size() << " pads, racing " << g.racing << ")" << std::endl); }
        for (auto &p : pads) std::fill(std::begin(p.brief), std::end(p.brief), false);
        if (!padWizard) padAsk();
        uint64_t second = rr_touch::kIdle;
        if (two && !g.racing)
        {
            float v[bAll]{}; uint32_t mask = 0; padRead(pads[second2], v); // the game's own menus: the pad as a PS2 pad
            auto down = [&](int b) { return v[b] > 0.45f; };
            const float x = v[bLX], y = v[bLY]; // padRead has taken the dead zone off
            if (down(bUp) || y < -0.55f) mask |= 0x1000; else if (down(bDown) || y > 0.55f) mask |= 0x4000;
            else if (down(bRight) || x > 0.55f) mask |= 0x2000; else if (down(bLeft) || x < -0.55f) mask |= 0x8000;
            if (down(bA)) mask |= 0x40; if (down(bB) || down(bSelect)) mask |= 0x10; if (down(bX) || down(bY)) mask |= 0x80; if (down(bStart)) mask |= 0x800;
            second = uint64_t(mask & 0xffff) | 0x80808080ull << 16;
        }
        else if (two)
        {
            float v[bAll]{}; uint32_t mask = 0; padRead(pads[second2], v);
            static constexpr struct { int action, slot; } jobs[] = {{aGas, 3}, {aDrift, 4}, {aBrake, 5}, {aReset, 6}, {aSkill1, 7}, {aSkill2, 8}, {aRear, 9}, {aStunt, 10}, {aCamera, 11}, {aHorn, 0}};
            for (const auto &j : jobs) if (padDoes(v, j.action)) mask |= g.masks[j.slot];
            if (!padStickJobs() && v[bRY] > 0.5f) mask |= g.masks[5]; // right stick down brakes, as up gives gas
            if (padDoes(v, aPause)) mask |= 0x800;
            second = uint64_t(mask & 0xffff) | uint64_t(wheel(padSteer(v))) << 16 | uint64_t(axis(v[bLY])) << 24 | 0x80ull << 32 | uint64_t(padStickJobs() || v[bRY] == 0 ? 0x80 : axis(v[bRY])) << 40;
        }
        // Test without a gamepad: with /sdcard/RumbleRacing/test_p2.txt, two players and no pad, player 2 copies player 1
        // (touch) in the race and confirms by itself in the menus, so a 2-player race can be reached and seen on one phone.
        static const bool copyP1 = [] { if (FILE *f = std::fopen(rr_path::file("test_p2.txt").c_str(), "rb")) { std::fclose(f); return true; } return false; }();
        // In the menus touch goes to the game as requests for player 1, not as pad bits, so there player 2 presses X once a second.
        // 0x1F21D0 is 2 only from the race on (not yet on the car screen); port 2 is unused with one player.
        // Not on the main menu (screen 100): there the game answers port 2's X with "the controller in port 1 is needed".
        const uint32_t feNow = peek<uint32_t>(0x1f28fc); const int screenNow = feNow >= 0x100000 && feNow < 0x1fff000 ? peek<int16_t>(feNow) : -1;
        if (static int told = -2; copyP1 && screenNow != told) { told = screenNow; RUNTIME_LOG("[pad] test: screen " << screenNow << std::endl); }
        if (copyP1 && pads.empty())
            second = g.racing ? peek<uint32_t>(0x1f21d0) == 2 ? rr_touch::state.load(std::memory_order_relaxed) : rr_touch::kIdle
                   : screenNow == 100 || screenNow < 0 ? rr_touch::kIdle : (std::fmod(GetTime(), 1.0) < 0.15 ? 0x40u : 0u) | 0x80808080ull << 16;
        if (static bool told = false; copyP1 && !told) { told = true; RUNTIME_LOG("[pad] test: player 2 copies player 1" << std::endl); }
        rr_touch::second = second;
        bool used = false; static int lastDir = -1; static double nextStep = 0;
        for (int b = 0; b < bButtons; ++b)
        {
            const bool on = padNow[b] > (padDown[b] ? 0.25f : 0.45f);
            padHit[b] = on && !padDown[b]; padDown[b] = on; used = used || on;
        }
        for (int b = bLX; b < bAll; ++b) used = used || std::abs(padNow[b]) > 0.3f;
        padUsed = used;
        if (GetTouchPointCount() > 0) padMode = false; else if (used) padMode = true;
        const float x = padNow[bLX], y = padNow[bLY];
        const int dir = padDown[bUp] ? 0 : padDown[bDown] ? 1 : padDown[bLeft] ? 2 : padDown[bRight] ? 3 : std::abs(y) > 0.55f && std::abs(y) >= std::abs(x) ? (y < 0 ? 0 : 1) : std::abs(x) > 0.55f ? (x < 0 ? 2 : 3) : -1;
        std::fill(std::begin(padStep), std::end(padStep), false);
        if (dir >= 0 && (dir != lastDir || GetTime() > nextStep)) { padStep[dir] = true; nextStep = GetTime() + (dir != lastDir ? 0.38 : 0.11); }
        lastDir = dir;
    }
    static uint32_t padNative() // the game's own screens
    {
        if (!padMode) return 0;
        uint32_t mask = 0; const float x = padNow[bLX], y = padNow[bLY];
        if (padDown[bUp] || y < -0.55f) mask |= 0x1000;
        else if (padDown[bDown] || y > 0.55f) mask |= 0x4000;
        else if (padDown[bRight] || x > 0.55f) mask |= 0x2000;
        else if (padDown[bLeft] || x < -0.55f) mask |= 0x8000;
        if (padDown[bA]) mask |= 0x40;
        if (padDown[bB] || padDown[bSelect]) mask |= 0x10;
        if (padDown[bX] || padDown[bY]) mask |= 0x80;
        if (padDown[bStart]) mask |= 0x800;
        return mask;
    }
    // ---- our own screens with a pad: everything that can be tapped can be chosen
    struct Focus { Rectangle r; bool wide; }; // wide: left and right change it
    static std::vector<Focus> focusList, focusSeen;
    static Rectangle focus{}, focusHint{}; static int focusId = -1; static bool focusSet = false, focusWide = false, focusHinted = false;
    static bool sameBox(Rectangle a, Rectangle b) { return std::abs(a.x - b.x) < 2 && std::abs(a.y - b.y) < 2 && std::abs(a.width - b.width) < 2 && std::abs(a.height - b.height) < 2; }
    static bool focused(Rectangle r) { return padMode && focusSet && !padWizard && sameBox(r, focus); }
    static void focusAdd(Rectangle r, bool wide = false) { focusList.push_back({r, wide}); }
    static void focusFirst(Rectangle r) { if (!focusHinted) { focusHint = r; focusHinted = true; } }
    static void focusPage(int id) { if (id != focusId) { focusId = id; focusSet = false; focusList.clear(); focusHinted = false; } }
    static bool padClick(Rectangle r) { if (!focused(r) || !padHit[bA]) return false; padHit[bA] = false; return true; }
    static int padTurn(Rectangle r) { if (!focused(r)) return 0; return padStep[2] ? -1 : padStep[3] ? 1 : 0; }
    static bool padBack() { const bool b = padMode && !padWizard && (padHit[bB] || padHit[bSelect]); if (b) padHit[bB] = padHit[bSelect] = false; return b; }
    static void focusMove() // before drawing
    {
        focusSeen.swap(focusList); focusList.clear(); focusHinted = false;
        if (!padMode || padWizard || focusSeen.empty()) return;
        for (int d = 0; d < 4; ++d)
        {
            if (!padStep[d] || !focusSet || (focusWide && d > 1)) continue;
            const float cx = focus.x + focus.width / 2, cy = focus.y + focus.height / 2; const bool upright = d < 2; const float sign = d & 1 ? 1.0f : -1.0f;
            const Focus *best = nullptr; float least = 1e9f;
            for (int pass = 0; pass < 2 && !best; ++pass) // the nearest that way, else the farthest the other way
                for (const auto &f : focusSeen)
                {
                    const float dx = f.r.x + f.r.width / 2 - cx, dy = f.r.y + f.r.height / 2 - cy, along = (upright ? dy : dx) * sign;
                    const float gap = upright ? std::max(0.0f, std::abs(dx) - (f.r.width + focus.width) / 2) : std::max(0.0f, std::abs(dy) - (f.r.height + focus.height) / 2), off = std::abs(upright ? dx : dy);
                    if (sameBox(f.r, focus) || (pass == 0 ? along < 4 : along > -4) || (pass == 1 && gap > 0) || (!upright && gap > 0)) continue;
                    if (const float s = along + gap * 4 + off * 0.35f; s < least) { least = s; best = &f; }
                }
            if (best) { focus = best->r; focusWide = best->wide; }
            padStep[d] = false;
        }
    }
    static void focusDone() // after drawing
    {
        if (focusList.empty()) { focusSet = false; return; }
        const Focus *hit = nullptr;
        if (focusSet) for (const auto &f : focusList) if (sameBox(f.r, focus)) { hit = &f; break; }
        if (!hit)
        {
            if (focusSet) // it moved or went away: the nearest
            {
                float least = 1e9f;
                for (const auto &f : focusList) if (const float d = std::abs(f.r.x - focus.x) + std::abs(f.r.y - focus.y); d < least) { least = d; hit = &f; }
            }
            else { for (const auto &f : focusList) if (focusHinted && sameBox(f.r, focusHint)) hit = &f; }
            if (!hit) hit = &focusList.front();
        }
        focus = hit->r; focusWide = hit->wide; focusSet = true;
    }
