package com.rumble.port;

import android.app.Activity;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;

// The phone's own file picker, for the disc image at the first start and for a save to import. NativeActivity gets no results
// back, so this empty page asks and keeps the answer; the game polls state from native code (android_pick.inl).
public final class PickFile extends Activity {
    public static volatile int state; // 0 nothing, 1 the picker is up, 2 a file was chosen, 3 closed without one, 4 no picker or no access
    public static volatile int fd = -1;
    public static volatile String name = "";

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (saved != null) return; // made again while the picker is up: its answer still comes here
        state = 1;
        try {
            startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
                .putExtra(DocumentsContract.EXTRA_INITIAL_URI, DocumentsContract.buildDocumentUri("com.android.externalstorage.documents", "primary:Download")), 1); // not the recent pictures
        } catch (RuntimeException e) { state = 4; finish(); }
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        Uri uri = result == RESULT_OK && data != null ? data.getData() : null;
        if (uri == null) { state = 3; finish(); return; }
        String n = "";
        try (Cursor c = getContentResolver().query(uri, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst() && c.getString(0) != null) n = c.getString(0);
        } catch (RuntimeException e) { /* no name: the file still opens */ }
        try {
            ParcelFileDescriptor p = getContentResolver().openFileDescriptor(uri, "r");
            name = n; fd = p.detachFd(); state = 2;
        } catch (Exception e) { state = 4; }
        finish();
    }

    @Override protected void onDestroy() {
        if (isFinishing() && state == 1) state = 3;
        super.onDestroy();
    }
}
