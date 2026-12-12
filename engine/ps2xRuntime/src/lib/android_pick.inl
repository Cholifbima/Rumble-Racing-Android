// local: the phone's own file picker (android/java/com/rumble/port/PickFile.java): the player walks through the folders and
// chooses one file. Used by android_setup.inl (the disc image) and android_save.inl (a save). Included by ps2_runtime.cpp.
#if defined(__ANDROID__)
#include <jni.h>
#include <unistd.h>
#include <climits>
#include <string>
#include "android_native_app_glue.h"
extern "C" struct android_app *GetAndroidApp(void);
namespace android_pick
{
    struct Env // this thread's JNI, for one call
    {
        JNIEnv *e = nullptr; bool attached = false; JavaVM *vm = GetAndroidApp()->activity->vm;
        Env() { if (vm->GetEnv(reinterpret_cast<void **>(&e), JNI_VERSION_1_6) != JNI_OK) { attached = vm->AttachCurrentThread(&e, nullptr) == JNI_OK; if (!attached) e = nullptr; } if (e) e->PushLocalFrame(24); }
        ~Env() { if (!e) return; if (e->ExceptionCheck()) e->ExceptionClear(); e->PopLocalFrame(nullptr); if (attached) vm->DetachCurrentThread(); }
    };
    static jclass pickClass(JNIEnv *e) // FindClass does not know the app's own classes on this thread
    {
        static jclass kept = nullptr; if (kept) return kept;
        jobject a = GetAndroidApp()->activity->clazz;
        jobject loader = e->CallObjectMethod(a, e->GetMethodID(e->GetObjectClass(a), "getClassLoader", "()Ljava/lang/ClassLoader;")); if (e->ExceptionCheck() || !loader) return nullptr;
        jobject c = e->CallObjectMethod(loader, e->GetMethodID(e->FindClass("java/lang/ClassLoader"), "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;"), e->NewStringUTF("com.rumble.port.PickFile"));
        if (e->ExceptionCheck() || !c) return nullptr;
        return kept = static_cast<jclass>(e->NewGlobalRef(c));
    }
    static bool open()
    {
        Env j; JNIEnv *e = j.e; jclass c = e ? pickClass(e) : nullptr; if (!c) return false;
        jobject a = GetAndroidApp()->activity->clazz; jclass it = e->FindClass("android/content/Intent");
        e->SetStaticIntField(c, e->GetStaticFieldID(c, "state", "I"), 0);
        jobject intent = e->NewObject(it, e->GetMethodID(it, "<init>", "(Landroid/content/Context;Ljava/lang/Class;)V"), a, c);
        e->CallVoidMethod(a, e->GetMethodID(e->GetObjectClass(a), "startActivity", "(Landroid/content/Intent;)V"), intent);
        return !e->ExceptionCheck();
    }
    // 0 no answer yet, 1 a file (path opens with openFile below, or is the file's real path), -1 closed without one, -2 cannot be read
    static int held = -1; // the file chosen last stays open until the next one
    static int take(std::string &path)
    {
        Env j; JNIEnv *e = j.e; jclass c = e ? pickClass(e) : nullptr; if (!c) return 0;
        const jfieldID stateId = e->GetStaticFieldID(c, "state", "I"); const int state = e->GetStaticIntField(c, stateId);
        if (state < 2) return 0;
        e->SetStaticIntField(c, stateId, 0);
        if (state != 2) return state == 3 ? -1 : -2;
        if (held >= 0) ::close(held);
        held = e->GetStaticIntField(c, e->GetStaticFieldID(c, "fd", "I"));
        std::string name;
        if (auto s = static_cast<jstring>(e->GetStaticObjectField(c, e->GetStaticFieldID(c, "name", "Ljava/lang/String;")))) { const char *t = e->GetStringUTFChars(s, nullptr); name = t; e->ReleaseStringUTFChars(s, t); }
        for (char &ch : name) if (ch == '/') ch = '_';
        if (lseek64(held, 0, SEEK_END) <= 0) return -2; // a cloud file that is only a stream: not on the phone yet
        lseek64(held, 0, SEEK_SET);
        char real[PATH_MAX]{}; const std::string link = "/proc/self/fd/" + std::to_string(held);
        static const bool onlyFd = std::getenv("PS2_PICK_FD") != nullptr; // a test: as on a phone without the all-files permission
        if (!onlyFd && readlink(link.c_str(), real, sizeof real - 1) > 0)
        {
            std::string at = real;
            if (at.rfind("/mnt/user/", 0) == 0) if (const size_t cut = at.find('/', 10); cut != at.npos) at = "/storage" + at.substr(cut);
            if (at.rfind("/storage/", 0) == 0 && access(at.c_str(), R_OK) == 0) { path = at; return 1; }
        }
        path = "fd:" + std::to_string(held) + "/" + name;
        return 1;
    }
    static FILE *openFile(const std::string &path) // a real path, or "fd:N/name" from take(); one reader at a time
    {
        if (path.rfind("fd:", 0) != 0) return std::fopen(path.c_str(), "rb");
        const int fd = dup(std::atoi(path.c_str() + 3)); if (fd < 0) return nullptr;
        lseek64(fd, 0, SEEK_SET);
        FILE *f = fdopen(fd, "rb"); if (!f) ::close(fd);
        return f;
    }
}
#endif
