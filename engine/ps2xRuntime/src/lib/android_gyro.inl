    // local: steering by tilting the phone like a wheel. Included by android_touch.inl. Gravity says how far it is turned, so it never drifts.
    namespace gyro
    {
        static std::atomic<bool> wanted{false}, works{false};
        static std::atomic<float> angle{0}; // degrees, clockwise above 0, for a phone whose top points left
        static int turned = 1;              // 1 top to the left, 3 top to the right
        static void run()
        {
            ASensorManager *m = ASensorManager_getInstanceForPackage("com.rumble.port");
            const ASensor *s = m ? ASensorManager_getDefaultSensor(m, 9) : nullptr; // gravity
            const bool raw = !s; if (m && raw) s = ASensorManager_getDefaultSensor(m, ASENSOR_TYPE_ACCELEROMETER);
            ASensorEventQueue *q = s ? ASensorManager_createEventQueue(m, ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS), 1, nullptr, nullptr) : nullptr;
            if (!q) { RUNTIME_ERROR("[gyro] no sensor" << std::endl); return; }
            works = true; bool on = false, first = true;
            for (;;)
            {
                if (const bool want = wanted && !rr_touch::away; want != on)
                {
                    on = want; first = true;
                    if (on) { ASensorEventQueue_enableSensor(q, s); ASensorEventQueue_setEventRate(q, s, std::max(8333, ASensor_getMinDelay(s))); }
                    else ASensorEventQueue_disableSensor(q, s);
                }
                ALooper_pollOnce(on ? 50 : 200, nullptr, nullptr, nullptr);
                ASensorEvent e[8];
                for (ssize_t n; (n = ASensorEventQueue_getEvents(q, e, 8)) > 0;)
                    for (ssize_t i = 0; i < n; ++i)
                    {
                        const float a = std::atan2(e[i].data[1], std::hypot(e[i].data[0], e[i].data[2])) * RAD2DEG;
                        angle = first ? a : angle + (a - angle) * (raw ? 0.15f : 0.6f); first = false;
                    }
            }
        }
        // The gamepad's own motion sensor (android/java/com/rumble/port/PadSensor.java, Android 12+): its tilt like a wheel.
        static std::atomic<bool> padWorks{false};
        static std::atomic<float> padAngle{0};
        static void padPoll()
        {
            android_app *app = GetAndroidApp(); JNIEnv *env = nullptr; JavaVM *vm = app->activity->vm; const bool attached = vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) == JNI_OK;
            if (!attached && vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
            static jclass cls = nullptr; static jfieldID fx, fy, fz, fn; static jmethodID start; static bool tried = false;
            env->PushLocalFrame(8);
            if (!cls && !tried)
            {
                tried = true; // the app's own class loader: a native thread's finds only the system's classes
                jobject a = app->activity->clazz;
                jobject loader = env->CallObjectMethod(a, env->GetMethodID(env->GetObjectClass(a), "getClassLoader", "()Ljava/lang/ClassLoader;"));
                jstring name = env->NewStringUTF("com.rumble.port.PadSensor");
                jobject c = loader ? env->CallObjectMethod(loader, env->GetMethodID(env->FindClass("java/lang/ClassLoader"), "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;"), name) : nullptr;
                if (env->ExceptionCheck()) { env->ExceptionClear(); c = nullptr; }
                if (c)
                {
                    cls = static_cast<jclass>(env->NewGlobalRef(c));
                    fx = env->GetStaticFieldID(cls, "x", "F"); fy = env->GetStaticFieldID(cls, "y", "F"); fz = env->GetStaticFieldID(cls, "z", "F"); fn = env->GetStaticFieldID(cls, "count", "I");
                    start = env->GetStaticMethodID(cls, "start", "()Ljava/lang/String;");
                }
                else RUNTIME_ERROR("[gyro] no PadSensor class" << std::endl);
            }
            if (cls)
            {
                static double next = 0; static int lastCount = -1; static std::string lastName;
                if (GetTime() > next) // a gamepad may come or go
                {
                    next = GetTime() + 2;
                    jstring n = static_cast<jstring>(env->CallStaticObjectMethod(cls, start));
                    if (env->ExceptionCheck()) { env->ExceptionClear(); n = nullptr; }
                    std::string name; if (n) { const char *c = env->GetStringUTFChars(n, nullptr); name = c; env->ReleaseStringUTFChars(n, c); }
                    if (name != lastName) { lastName = name; RUNTIME_LOG("[gyro] gamepad motion sensor: " << (name.empty() ? "none" : name) << std::endl); }
                    if (name.empty()) padWorks = false;
                }
                const int count = env->GetStaticIntField(cls, fn);
                if (count != lastCount)
                {
                    lastCount = count; padWorks = true;
                    const float x = env->GetStaticFloatField(cls, fx), y = env->GetStaticFloatField(cls, fy), z = env->GetStaticFloatField(cls, fz);
                    const float a = -std::atan2(x, std::hypot(y, z)) * RAD2DEG; // held flat, tilted like a wheel; right down = right
                    padAngle = padAngle + (a - padAngle) * 0.5f;
                }
            }
            env->PopLocalFrame(nullptr); if (!attached) vm->DetachCurrentThread();
        }
        static void tick(bool want)
        {
            if (want) padPoll(); else padWorks = false;
            if (want) if (static bool started = false; !started) { started = true; std::thread(run).detach(); }
            wanted = want;
            if (static double next = 0; want && GetTime() > next) // which way up the phone is held
            {
                next = GetTime() + 1;
                android_app *app = GetAndroidApp(); JNIEnv *env = nullptr; JavaVM *vm = app->activity->vm; const bool attached = vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) == JNI_OK;
                if (!attached && vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
                env->PushLocalFrame(8); int r = 1;
                const auto ask = [&](jobject o, const char *name, const char *type) { return env->GetMethodID(env->GetObjectClass(o), name, type); };
                if (jobject windows = env->CallObjectMethod(app->activity->clazz, ask(app->activity->clazz, "getWindowManager", "()Landroid/view/WindowManager;")))
                    if (jmethodID m = env->GetMethodID(env->FindClass("android/view/WindowManager"), "getDefaultDisplay", "()Landroid/view/Display;"))
                        if (jobject d = env->CallObjectMethod(windows, m)) r = env->CallIntMethod(d, ask(d, "getRotation", "()I"));
                if (env->ExceptionCheck()) env->ExceptionClear();
                env->PopLocalFrame(nullptr); if (!attached) vm->DetachCurrentThread();
                turned = r;
            }
        }
        // Straight ahead is how the phone is held in the countdown, not level: lying down or with the phone leaning, the car always
        // pulled to one side whenever no thumb steered (#499). After a pause: how it is held then, if that is clearly another way.
        static float middle = 0;
        static float tilt(bool pad) { return pad ? float(padAngle) : turned == 3 ? -angle : float(angle); }
        static void settle(bool countdown, bool paused, bool gamepad)
        {
            static bool was = false, held = false; static float seen = 0;
            const bool pad = gamepad && padWorks;
            if (!wanted || (!works && !pad)) { held = false; return; }
            const float a = std::clamp(tilt(pad), -45.0f, 45.0f);
            if (countdown) { middle = held ? middle + (a - middle) * 0.1f : a; held = true; }
            else held = false;
            if (paused) seen = was ? seen + (a - seen) * 0.1f : a;
            else if (was && std::abs(seen - middle) > 10) middle = seen;
            was = paused;
        }
        static float steer(bool gamepad = false) // -1 .. 1; with a gamepad in use its own sensor, when it has one
        {
            const bool pad = gamepad && padWorks;
            if (!wanted || (!works && !pad)) return 0;
            static constexpr float full[] = {50, 40, 30, 22, 15}; // degrees for a full turn
            const float a = tilt(pad) - middle, most = full[std::clamp(rr_gfx::get(rr_gfx::gTilt), 0, 4)], dead = 1.5f;
            return std::abs(a) < dead ? 0.0f : std::copysign(std::min((std::abs(a) - dead) / (most - dead), 1.0f), a);
        }
    }
