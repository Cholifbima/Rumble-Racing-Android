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
        static void tick(bool want)
        {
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
        static float steer() // -1 .. 1
        {
            if (!wanted || !works) return 0;
            static constexpr float full[] = {50, 40, 30, 22, 15}; // degrees for a full turn
            const float a = turned == 3 ? -angle : float(angle), most = full[std::clamp(rr_gfx::get(rr_gfx::gTilt), 0, 4)], dead = 1.5f;
            return std::abs(a) < dead ? 0.0f : std::copysign(std::min((std::abs(a) - dead) / (most - dead), 1.0f), a);
        }
    }
