package com.rumble.port;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.IntentSender;
import android.content.pm.PackageInfo;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.os.Build;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.security.MessageDigest;
import java.util.Arrays;

// Downloads a newer version's APK when the player asks for it, checks it (size, SHA-256, package, version, the same signing key)
// and hands it to Android's own installer, which asks the player. The game polls state (android_update.inl).
public final class Updater {
    public static volatile int state; // 0 nothing, 1 downloading, 2 checking, 3 Android asks or installs, 4 no download, 5 not the right file, 6 not installed, 7 the player said no
    public static volatile int percent;
    private static volatile int job; // a cancelled download stops when this has moved on
    private static BroadcastReceiver answers;
    private static final String ACTION = "com.rumble.port.INSTALL";

    public static void start(final Activity a, final String url, final long size, final String sha256) {
        final int mine = ++job;
        percent = 0; state = 1;
        new Thread(() -> {
            File f = new File(a.getCacheDir(), "update.apk");
            try {
                String sum = download(url, size, f, mine);
                if (job != mine) return;
                state = 2;
                if (f.length() != size || !sum.equalsIgnoreCase(sha256) || !ours(a, f)) { f.delete(); state = 5; return; }
                install(a, f);
            } catch (Throwable e) {
                android.util.Log.w("RumbleUpdate", e);
                if (job == mine) state = state == 1 ? 4 : 6;
            }
        }, "RumbleUpdate").start();
    }

    public static void cancel() { ++job; state = 0; }

    private static String download(String url, long size, File to, int mine) throws Exception {
        HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
        c.setConnectTimeout(15000); c.setReadTimeout(20000);
        c.setRequestProperty("User-Agent", "RumbleRacingAndroid");
        MessageDigest d = MessageDigest.getInstance("SHA-256");
        try {
            if (c.getResponseCode() != 200) throw new IOException("HTTP " + c.getResponseCode());
            try (InputStream in = c.getInputStream(); OutputStream out = new FileOutputStream(to)) {
                byte[] b = new byte[65536]; long at = 0;
                for (int n; (n = in.read(b)) > 0 && job == mine; ) {
                    at += n; if (at > size) throw new IOException("longer than it should be");
                    out.write(b, 0, n); d.update(b, 0, n); percent = (int) (at * 100 / size);
                }
            }
        } finally { c.disconnect(); }
        StringBuilder s = new StringBuilder();
        for (byte x : d.digest()) s.append(String.format("%02x", x));
        return s.toString();
    }

    @SuppressWarnings("deprecation") // the newer calls start at Android 9
    private static boolean ours(Activity a, File f) throws PackageManager.NameNotFoundException {
        PackageManager m = a.getPackageManager();
        PackageInfo got = m.getPackageArchiveInfo(f.getPath(), PackageManager.GET_SIGNATURES), own = m.getPackageInfo(a.getPackageName(), PackageManager.GET_SIGNATURES);
        return got != null && own.packageName.equals(got.packageName) && got.versionCode >= own.versionCode
            && got.signatures != null && got.signatures.length > 0 && Arrays.equals(got.signatures, own.signatures);
    }

    private static void install(final Activity a, File f) throws IOException {
        final Context app = a.getApplicationContext();
        if (answers == null) {
            answers = new BroadcastReceiver() {
                @Override public void onReceive(Context c, Intent i) {
                    int s = i.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
                    android.util.Log.i("RumbleUpdate", "installer: " + s + " " + i.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE));
                    if (s == PackageInstaller.STATUS_PENDING_USER_ACTION) {
                        Intent ask = i.getParcelableExtra(Intent.EXTRA_INTENT);
                        try { c.startActivity(ask.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)); } catch (RuntimeException e) { state = 6; }
                    } else if (s == PackageInstaller.STATUS_FAILURE_ABORTED) state = 7;
                    else if (s != PackageInstaller.STATUS_SUCCESS) state = 6;
                }
            };
            IntentFilter filter = new IntentFilter(ACTION);
            if (Build.VERSION.SDK_INT >= 33) app.registerReceiver(answers, filter, Context.RECEIVER_NOT_EXPORTED); else app.registerReceiver(answers, filter);
        }
        PackageInstaller installer = app.getPackageManager().getPackageInstaller();
        for (PackageInstaller.SessionInfo old : installer.getMySessions()) try { installer.abandonSession(old.getSessionId()); } catch (RuntimeException e) { /* already gone */ }
        PackageInstaller.SessionParams p = new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
        p.setAppPackageName(app.getPackageName()); p.setSize(f.length());
        int id = installer.createSession(p);
        try (PackageInstaller.Session s = installer.openSession(id)) {
            try (InputStream in = new FileInputStream(f); OutputStream out = s.openWrite("game", 0, f.length())) {
                byte[] b = new byte[65536]; for (int n; (n = in.read(b)) > 0; ) out.write(b, 0, n);
                s.fsync(out);
            }
            state = 3;
            int flags = PendingIntent.FLAG_UPDATE_CURRENT | (Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE : 0); // Android writes its answer into it
            IntentSender to = PendingIntent.getBroadcast(app, id, new Intent(ACTION).setPackage(app.getPackageName()), flags).getIntentSender();
            s.commit(to);
        }
        f.delete();
    }
}
