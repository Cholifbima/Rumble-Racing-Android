    // local: the accounts' HTTPS post (android_front.inl): the answer's body, empty without one. JNI as android_report.inl's post.
    static std::string postText(const std::string &url, const std::string &body)
    {
        Jvm j; std::string o; if (!j.env) return o;
        jclass type = j.env->FindClass("java/net/URL"); if (j.bad() || !type) return o;
        jobject u = j.env->NewObject(type, j.env->GetMethodID(type, "<init>", "(Ljava/lang/String;)V"), j.env->NewStringUTF(url.c_str())); if (j.bad()) return o;
        jobject c = j.call(u, "openConnection", "()Ljava/net/URLConnection;"); if (!c) return o;
        j.call(c, "setConnectTimeout", "(I)V", 10000); j.call(c, "setReadTimeout", "(I)V", 15000);
        j.call(c, "setRequestMethod", "(Ljava/lang/String;)V", j.env->NewStringUTF("POST"));
        j.call(c, "setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V", j.env->NewStringUTF("Content-Type"), j.env->NewStringUTF("text/plain"));
        j.call(c, "setDoOutput", "(Z)V", 1); j.call(c, "setFixedLengthStreamingMode", "(I)V", jint(body.size()));
        jobject out = j.call(c, "getOutputStream", "()Ljava/io/OutputStream;"); if (!out) return o;
        jbyteArray bytes = j.env->NewByteArray(jsize(body.size())); if (j.bad() || !bytes) return o;
        j.env->SetByteArrayRegion(bytes, 0, jsize(body.size()), reinterpret_cast<const jbyte *>(body.data()));
        if (!j.call(out, "write", "([B)V", bytes) || !j.call(out, "close", "()V")) return o;
        if (int(reinterpret_cast<intptr_t>(j.call(c, "getResponseCode", "()I"))) != 200) { j.call(c, "disconnect", "()V"); return o; }
        jobject in = j.call(c, "getInputStream", "()Ljava/io/InputStream;"); if (!in) return o;
        jbyteArray buf = j.env->NewByteArray(4096); if (j.bad() || !buf) return o;
        jmethodID read = j.env->GetMethodID(j.env->GetObjectClass(in), "read", "([B)I"); if (j.bad() || !read) return o;
        for (;;)
        {
            const jint n = j.env->CallIntMethod(in, read, buf); if (j.bad() || n <= 0) break;
            const size_t at = o.size(); o.resize(at + size_t(n)); j.env->GetByteArrayRegion(buf, 0, n, reinterpret_cast<jbyte *>(o.data() + at));
            if (o.size() > 16384) break;
        }
        j.call(in, "close", "()V"); j.call(c, "disconnect", "()V");
        return o;
    }
