    // local: the phone's own keyboard. Included by android_touch.inl (inside its namespace).
    // NativeActivity has no text field, and its showSoftInput does nothing on recent Android. So an invisible EditText is
    // added to the window; the keyboard types into it like into any app, and the game reads its text back.
    // Views belong to Android's UI thread: the game asks through a pipe that the UI thread's looper watches.
    namespace ime
    {
        static int pipeFd[2] = {-1, -1};
        static jobject edit = nullptr;                    // global reference, UI thread only
        static std::mutex textMutex; static std::string text, seed; // text: what the field holds; seed: to put in it
        static std::atomic<bool> open{false};
        static JNIEnv *uiEnv() { return GetAndroidApp()->activity->env; } // the activity's env belongs to the UI thread
        static bool clear(JNIEnv *e) { if (!e->ExceptionCheck()) return false; e->ExceptionClear(); return true; }
        static jobject inputManager(JNIEnv *e)
        {
            jobject a = GetAndroidApp()->activity->clazz;
            return e->CallObjectMethod(a, e->GetMethodID(e->GetObjectClass(a), "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;"), e->NewStringUTF("input_method"));
        }
        static void make(JNIEnv *e)
        {
            if (edit) return;
            jobject a = GetAndroidApp()->activity->clazz;
            jclass type = e->FindClass("android/widget/EditText");
            jobject v = e->NewObject(type, e->GetMethodID(type, "<init>", "(Landroid/content/Context;)V"), a); if (clear(e) || !v) return;
            e->CallVoidMethod(v, e->GetMethodID(type, "setInputType", "(I)V"), jint(0x4001));            // text, capital first letter
            e->CallVoidMethod(v, e->GetMethodID(type, "setImeOptions", "(I)V"), jint(0x12000006));       // Done; no full-screen editor; no personalised learning
            e->CallVoidMethod(v, e->GetMethodID(type, "setAlpha", "(F)V"), jfloat(0));
            e->CallVoidMethod(v, e->GetMethodID(type, "setFocusableInTouchMode", "(Z)V"), jboolean(true));
            jclass params = e->FindClass("android/view/ViewGroup$LayoutParams");
            jobject p = e->NewObject(params, e->GetMethodID(params, "<init>", "(II)V"), jint(1), jint(1));
            e->CallVoidMethod(a, e->GetMethodID(e->GetObjectClass(a), "addContentView", "(Landroid/view/View;Landroid/view/ViewGroup$LayoutParams;)V"), v, p);
            if (clear(e)) return;
            edit = e->NewGlobalRef(v);
        }
        static int onUi(int fd, int, void *)
        {
            char c; JNIEnv *e = uiEnv();
            while (read(fd, &c, 1) == 1)
            {
                e->PushLocalFrame(32); make(e);
                if (edit)
                {
                    jclass type = e->GetObjectClass(edit);
                    if (c == 's') // show, with the seed as its text
                    {
                        std::string s; { std::lock_guard lock(textMutex); s = seed; }
                        e->CallVoidMethod(edit, e->GetMethodID(type, "setText", "(Ljava/lang/CharSequence;)V"), e->NewStringUTF(s.c_str()));
                        e->CallVoidMethod(edit, e->GetMethodID(type, "setSelection", "(I)V"), jint(s.size()));
                        e->CallBooleanMethod(edit, e->GetMethodID(type, "requestFocus", "()Z"));
                        if (jobject m = inputManager(e)) e->CallBooleanMethod(m, e->GetMethodID(e->GetObjectClass(m), "showSoftInput", "(Landroid/view/View;I)Z"), edit, jint(0));
                    }
                    else if (c == 'h')
                    {
                        if (jobject m = inputManager(e))
                            e->CallBooleanMethod(m, e->GetMethodID(e->GetObjectClass(m), "hideSoftInputFromWindow", "(Landroid/os/IBinder;I)Z"),
                                                 e->CallObjectMethod(edit, e->GetMethodID(type, "getWindowToken", "()Landroid/os/IBinder;")), jint(0));
                        e->CallVoidMethod(edit, e->GetMethodID(type, "clearFocus", "()V"));
                    }
                    else if (c == 'r') // read back
                    {
                        jobject t = e->CallObjectMethod(edit, e->GetMethodID(type, "getText", "()Landroid/text/Editable;"));
                        jobject s = t ? e->CallObjectMethod(t, e->GetMethodID(e->GetObjectClass(t), "toString", "()Ljava/lang/String;")) : nullptr;
                        if (!clear(e) && s)
                            if (const char *u = e->GetStringUTFChars(static_cast<jstring>(s), nullptr)) { std::lock_guard lock(textMutex); text = u; e->ReleaseStringUTFChars(static_cast<jstring>(s), u); }
                    }
                }
                clear(e); e->PopLocalFrame(nullptr);
            }
            return 1;
        }
        static void ask(char c)
        {
            if (pipeFd[1] < 0)
            {
                if (!gRumbleUiLooper || pipe2(pipeFd, O_NONBLOCK | O_CLOEXEC) != 0) return;
                ALooper_addFd(gRumbleUiLooper, pipeFd[0], ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, onUi, nullptr);
            }
            if (write(pipeFd[1], &c, 1) != 1) {}
        }
        static void show(const std::string &start) { { std::lock_guard lock(textMutex); seed = start; text = start; } open = true; ask('s'); }
        static void hide() { if (open.exchange(false)) ask('h'); }
        static std::string current() { if (open) ask('r'); std::lock_guard lock(textMutex); return text; } // one frame behind the field
    }
